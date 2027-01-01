#include "lsp/client.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "lsp/convert.h"
#include "rpc/channel.h"

namespace lsp {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

using Clock = std::chrono::steady_clock;
using OnReply = rpc::Channel::OnReply;
using json::Value;

constexpr auto kInitTimeout = 30s;  // 最初の 1 回は、ウイルス対策の検査などで exe の読み込みに時間がかかることがある
constexpr auto kQuick = 5s;         // 補完・引数・説明
constexpr auto kSlow = 30s;         // 参照・名前の変更
constexpr auto kNormal = 10s;
constexpr auto kGoodbye = 150ms;   // exit を送ってから止めるまで
constexpr auto kReap = 280ms;      // ~Client が後始末を待つ上限
constexpr size_t kTail = 2048;

Value object() { return Value::makeObject(); }

Value strings(std::initializer_list<const char*> list) {
    Value v = Value::makeArray();
    for (const char* s : list) v.push(s);
    return v;
}

Value initializeParams(const Options& o) {
    const Value plain = strings({"plaintext"});
    Value signature = object();
    signature.set("documentationFormat", plain).set("parameterInformation", object().set("labelOffsetSupport", true));
    Value tokens = object();
    tokens.set("requests", object().set("full", true)).set("formats", strings({"relative"}));
    if (o.exe.empty()) {
        tokens.set("tokenTypes", Value::makeArray()).set("tokenModifiers", Value::makeArray());
    } else {  // 知らせた種類だけを返すサーバーがある (空だと何も届かない)
        tokens.set("tokenTypes", strings({"namespace", "type", "class", "enum", "interface", "struct", "typeParameter", "parameter",
                                          "variable", "property", "enumMember", "event", "function", "method", "macro", "keyword",
                                          "modifier", "comment", "string", "number", "regexp", "operator", "decorator"}));
        tokens.set("tokenModifiers", strings({"declaration", "definition", "readonly"}));
    }
    Value text = object();
    text.set("publishDiagnostics",
             object().set("codeActionsInline", true).set("relatedInformation", true).set("versionSupport", true));
    text.set("diagnostic", object().set("dynamicRegistration", false).set("relatedDocumentSupport", false));
    text.set("completion", object().set("completionItem", object().set("snippetSupport", false).set("documentationFormat", plain)));
    text.set("hover", object().set("contentFormat", plain));
    text.set("signatureHelp", object().set("signatureInformation", signature));
    text.set("codeAction", object().set("codeActionLiteralSupport",
                                        object().set("codeActionKind", object().set("valueSet", strings({"quickfix"})))));
    text.set("definition", object().set("linkSupport", false));
    text.set("semanticTokens", tokens);
    text.set("inlayHint", object());

    // 位置の単位は新旧どちらの言い方でも頼み、応答で確かめる
    Value caps = object();
    caps.set("general", object().set("positionEncodings", strings({"utf-8", "utf-16"})));
    if (o.exe.empty()) caps.set("offsetEncoding", strings({"utf-8"}));
    caps.set("window", object().set("workDoneProgress", true));
    caps.set("workspace", object().set("workspaceEdit", object().set("documentChanges", true)));
    caps.set("textDocument", text);

    Value p = object();
    p.set("processId", static_cast<int64_t>(GetCurrentProcessId()));
    p.set("rootUri", o.root.empty() ? Value() : Value(core::pathToUri(o.root)));
    if (!o.root.empty()) {
        std::string folderName = core::pathUtf8(o.root.filename());
        if (folderName.empty()) folderName = core::pathUtf8(o.root.parent_path().filename());
        if (folderName.empty()) folderName = core::pathUtf8(o.root);
        Value folders = Value::makeArray();
        folders.push(object().set("uri", core::pathToUri(o.root)).set("name", std::move(folderName)));
        p.set("workspaceFolders", std::move(folders));
    }
    if (o.exe.empty()) {
        p.set("initializationOptions", object().set("fallbackFlags", strings({"-std=c++20"})));
    } else if (!o.initializationOptions.isNull()) {
        p.set("initializationOptions", o.initializationOptions);
    }
    p.set("capabilities", caps);
    return p;
}

bool hasCap(const Value& caps, std::string_view key) {
    const Value* v = caps.find(key);
    if (!v || v->isNull()) return false;
    if (v->isBool()) return v->boolean;
    return true;
}

uint32_t computeFeatures(const Value& caps, bool isClangd) {
    uint32_t mask = 0;
    auto set = [&](Feature f, bool on) {
        if (on) mask |= (1u << static_cast<unsigned>(f));
    };
    set(Feature::Completion, hasCap(caps, "completionProvider"));
    set(Feature::SignatureHelp, hasCap(caps, "signatureHelpProvider"));
    set(Feature::Hover, hasCap(caps, "hoverProvider"));
    set(Feature::Definition, hasCap(caps, "definitionProvider"));
    set(Feature::References, hasCap(caps, "referencesProvider"));
    set(Feature::Rename, hasCap(caps, "renameProvider"));
    set(Feature::Format, hasCap(caps, "documentFormattingProvider"));
    set(Feature::CodeAction, hasCap(caps, "codeActionProvider"));
    set(Feature::SemanticTokens, hasCap(caps["semanticTokensProvider"], "full"));  // 全体の要求だけを使う
    set(Feature::InlayHints, hasCap(caps, "inlayHintProvider"));
    set(Feature::SwitchSourceHeader, isClangd);
    return mask;
}

std::vector<std::wstring> arguments(const Options& o) {
    std::vector<std::wstring> a = {L"--background-index",
                                   L"--background-index-priority=low",
                                   L"--clang-tidy",
                                   L"--header-insertion=iwyu",
                                   L"--header-insertion-decorators=0",
                                   L"--completion-style=detailed",
                                   L"--function-arg-placeholders=0",
                                   L"--limit-results=100",  // std:: は 3400 件あり、全部もらうと 1.5MB になる
                                   L"--limit-references=0",  // 打ち切られても、届いた側では分からない (既定は 1000)
                                   L"--rename-file-limit=0",  // 既定は 50 ファイルで、超えると失敗する
                                   L"--pch-storage=disk",
                                   L"--log=error"};
    if (!o.compileCommandsDir.empty()) a.push_back(L"--compile-commands-dir=" + o.compileCommandsDir.wstring());
    if (!o.queryDriver.empty()) {
        // C と C++ でコンパイラの名前が違うので、隣のもう一方も許す
        const std::wstring ext = o.queryDriver.extension().wstring();
        std::wstring list = o.queryDriver.wstring();
        for (const wchar_t* name : {L"em++", L"emcc"}) {
            const fs::path p = o.queryDriver.parent_path() / (name + ext);
            if (!core::samePath(p, o.queryDriver)) list += L"," + p.wstring();
        }
        a.push_back(L"--query-driver=" + list);
    }
    return a;
}

}  // namespace

// 触るスレッド: 利用者 (公開 API)、worker (起動と、起動前に溜めた分)、Process の読み取り、Channel の時間切れ。
// 利用者への通知は、どこからでも必ず deliver() を通す
struct Client::Impl {
    enum class Stage { Starting, Ready, Dead };
    struct Queued {
        std::string method;
        Value params;
        OnReply reply;  // 空なら通知
        Clock::time_point deadline = Clock::time_point::max();
        std::optional<Feature> need;  // 起動前に溜めた分は、サーバーが対応していなければ送らない
    };
    struct Document {
        fs::path path;  // open された綴り
        std::string uri;
        int version = 1;
        std::string text;
        uint64_t diagSeq = 0;
    };

    const Options options;
    const core::Post post;
    const std::shared_ptr<const Events> events;  // 通知の中で Client を作り直しても関数が消えないよう、通知の側でも持つ
    const std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);

    std::mutex postMutex;  // post を呼ぶ間と、alive を下ろす間だけ持つ

    std::mutex mutex;  // 以下を守る
    std::condition_variable changed;
    Stage stage = Stage::Starting;
    bool initialized = false;  // initialize の応答が来た
    bool utf16 = false;
    bool pull = false;
    uint32_t featureMask = 0;
    bool stopping = false;
    bool exited = false;
    std::string deadReason;
    std::string stderrTail;
    std::deque<Queued> queue;
    std::map<std::wstring, Document> documents;

    detail::TokenLegend legend;  // initialize の応答のときに 1 回だけ書く。読むのはその後の応答だけ

    std::mutex processMutex;
    std::unique_ptr<core::Process> process;
    std::unique_ptr<rpc::Channel> channel;
    std::thread worker;

    std::string serverName() const { return options.name.empty() ? std::string("clangd") : options.name; }

    bool isUtf16() {
        std::lock_guard lock(mutex);
        return utf16;
    }

    bool supports(Feature f) {
        std::lock_guard lock(mutex);
        return initialized && (featureMask & (1u << static_cast<unsigned>(f))) != 0;
    }

    bool readyAndUnsupported(Feature f) {
        std::lock_guard lock(mutex);
        return initialized && (featureMask & (1u << static_cast<unsigned>(f))) == 0;
    }

    Impl(Options o, core::Post p, Events e)
        : options(std::move(o)), post(std::move(p)), events(std::make_shared<const Events>(std::move(e))) {
        rpc::Handlers h;
        h.onEvent = [this](const std::string& name, const Value& body) { onEvent(name, body); };
        h.onRequest = [this](const std::string& method, const Value& body) {
            if (method == "workspace/configuration") {
                Value arr = Value::makeArray();
                for (size_t i = 0; i < body["items"].array.size(); ++i) arr.push(Value());
                return arr;
            }
            if (method == "workspace/diagnostic/refresh") {
                pullAllDiagnostics();
                return Value();
            }
            return Value();
        };
        h.onBroken = [this](std::string reason) { fail(core::trf("{} の応答が壊れています: {}", serverName(), reason)); };
        auto write = [this](std::string_view bytes) {
            std::lock_guard lock(processMutex);
            return process && process->write(bytes);
        };
        channel = std::make_unique<rpc::Channel>(rpc::Dialect::JsonRpc, write, std::move(h));
        // プロセスの作成にも時間がかかるので、呼び出し側では行わない
        worker = std::thread([this] {
            try {
                run();
            } catch (const std::exception& ex) {
                fail(core::trf("{} を起動できません: {}", serverName(), ex.what()));
            }
        });
    }

    // 戻った後は post に触らない (持ち主が先に消えることがある)
    void silence() {
        std::lock_guard lock(postMutex);
        alive->store(false);
    }

    ~Impl() {
        silence();
        bool polite = false;
        {
            std::lock_guard lock(mutex);
            stopping = true;
            polite = stage == Stage::Ready;
            changed.notify_all();
        }
        worker.join();
        if (polite) {
            channel->request("shutdown", {}, kNormal, [](rpc::Reply) {});
            channel->notify("exit", {});
            {
                std::lock_guard lock(processMutex);
                if (process) process->closeStdin();
            }
            std::unique_lock lock(mutex);
            changed.wait_for(lock, kGoodbye, [&] { return exited; });
        }
        // 先にプロセスを片付ける (残っていれば止まる)。読み取りのスレッドも processMutex を取るので、持ったまま待たない
        std::unique_ptr<core::Process> last;
        {
            std::lock_guard lock(processMutex);
            last = std::move(process);
        }
        last.reset();
        channel.reset();
    }

    // ---- 利用者への通知 ----

    void deliver(core::Task task) {
        std::lock_guard lock(postMutex);
        if (!alive->load()) return;
        post([flag = alive, task = std::move(task)] {
            if (flag->load()) task();
        });
    }

    void deliverDiagnostics(const fs::path& file, const Value& items) {
        auto list = detail::parseDiagnostics(items);
        if (isUtf16()) {
            LineCache lines(*this);
            for (auto& d : list) d.range = toByteRange(lines, file, d.range);
        }
        deliver([to = events, file, list = std::move(list)] {
            if (to->onDiagnostics) to->onDiagnostics(file, list);
        });
    }

    void onEvent(const std::string& name, const Value& body) {
        if (name == "textDocument/publishDiagnostics") {
            const fs::path file = toPath(body["uri"].str());
            if (file.empty()) return;
            deliverDiagnostics(file, body["diagnostics"]);
        } else if (name == "$/progress") {
            const Value& v = body["value"];
            std::string message;
            if (v["kind"].str() != "end") {
                message = v["message"].str();
                if (message.empty()) message = v["title"].str();
                if (message.empty()) message = core::tr("インデックスを作成中");  // 空は「終わり」の意味なので使わない
            }
            deliver([to = events, message, percent = v["percentage"].integer(-1)] {
                if (to->onProgress) to->onProgress(message, percent);
            });
        }
    }

    // ---- 起動と終了 ----

    void run() {
        const fs::path exe =
            !options.exe.empty() ? options.exe : (options.clangd.empty() ? core::findTool("clangd/bin/clangd.exe") : options.clangd);
        std::error_code ec;
        if (exe.empty() || !fs::is_regular_file(exe, ec)) {
            fail(exe.empty() ? core::trf("{} が見つかりません", serverName())
                             : core::trf("{} が見つかりません: {}", serverName(), core::pathUtf8(exe)));
            return;
        }
        core::ProcessOptions o;
        o.exe = exe;
        o.args = options.exe.empty() ? arguments(options) : options.args;
        o.cwd = exe.parent_path();  // プロジェクトのフォルダを現在の場所にすると、利用者が消したり名前を変えたりできなくなる
        o.env = options.env.empty() ? nullptr : &options.env;
        std::string error;
        auto started = core::Process::start(
            o, [this](std::string_view bytes) { channel->receive(bytes); }, [this](std::string_view bytes) { onStderr(bytes); },
            [this](int code) { onExit(code); }, &error);
        if (!started) {
            fail(core::trf("{} を起動できません: {}", serverName(), error));
            return;
        }
        {
            std::lock_guard lock(processMutex);
            process = std::move(started);
        }
        channel->request("initialize", initializeParams(options), kInitTimeout, [this](rpc::Reply r) { onInitialized(r); });

        // 起動を待つ。その間も、溜めた要求の時間切れは守る
        std::unique_lock lock(mutex);
        while (!stopping && !initialized && stage == Stage::Starting) {
            const auto first = std::min_element(queue.begin(), queue.end(),
                                                [](const Queued& a, const Queued& b) { return a.deadline < b.deadline; });
            if (first == queue.end() || first->deadline == Clock::time_point::max()) {
                changed.wait(lock);
            } else if (const auto when = first->deadline; Clock::now() < when) {
                changed.wait_until(lock, when);
            } else {
                const OnReply reply = std::move(first->reply);
                queue.erase(first);
                lock.unlock();
                expire(reply);
                lock.lock();
            }
        }
        if (stopping || !initialized) return;
        lock.unlock();
        channel->notify("initialized", object());
        lock.lock();
        // 溜めた分を順番どおりに送る。送っている間に来たものは後ろに並ぶので、空になるまで Ready にしない
        while (!stopping && stage == Stage::Starting) {
            if (queue.empty()) {
                stage = Stage::Ready;
                const bool shouldPull = pull;
                lock.unlock();
                if (shouldPull) pullAllDiagnostics();
                return;
            }
            Queued q = std::move(queue.front());
            queue.pop_front();
            lock.unlock();
            if (q.reply && q.deadline <= Clock::now())
                expire(q.reply);
            else if (q.reply && q.need && !supports(*q.need))
                refuse(q.reply, {});
            else
                transmit(std::move(q));
            lock.lock();
        }
    }

    void onInitialized(const rpc::Reply& r) {
        if (!r.ok) {
            fail(core::trf("{} の初期化に失敗しました: {}", serverName(), r.error));
            return;
        }
        const Value& caps = r.result["capabilities"];
        const std::string encoding = caps["positionEncoding"].str(r.result["offsetEncoding"].str("utf-16"));
        if (encoding != "utf-8" && encoding != "utf-16") {
            fail(core::trf("{} が UTF-8 / UTF-16 の位置に対応していません ({})", serverName(), encoding));
            return;
        }
        legend = detail::parseLegend(caps);
        const uint32_t mask = computeFeatures(caps, options.exe.empty());
        const bool hasPull = !options.exe.empty() && hasCap(caps, "diagnosticProvider");  // clangd は publishDiagnostics で届く
        std::lock_guard lock(mutex);
        utf16 = (encoding == "utf-16");
        pull = hasPull;
        featureMask = mask;
        initialized = true;
        changed.notify_all();
    }

    void onStderr(std::string_view bytes) {
        std::lock_guard lock(mutex);
        stderrTail += bytes;
        if (stderrTail.size() <= kTail) return;
        size_t cut = stderrTail.size() - kTail;
        while (cut < stderrTail.size() && (static_cast<unsigned char>(stderrTail[cut]) & 0xC0) == 0x80) ++cut;  // 文字の途中で切らない
        stderrTail.erase(0, cut);
    }

    void onExit(int code) {
        std::string reason = core::trf("{} が終了しました (終了コード {})", serverName(), code);
        {
            std::lock_guard lock(mutex);
            exited = true;
            changed.notify_all();
            if (!stderrTail.empty()) reason += "\n" + core::ensureUtf8(stderrTail);
        }
        fail(reason);
    }

    // 使えなくなった。最初の 1 回だけ、待っている要求を空で終わらせてから知らせる
    void fail(const std::string& reason) {
        std::deque<Queued> rest;
        {
            std::lock_guard lock(mutex);
            if (stage == Stage::Dead || stopping) return;
            stage = Stage::Dead;
            deadReason = reason;
            rest.swap(queue);
            changed.notify_all();
        }
        channel->close(reason);
        for (const auto& q : rest)
            if (q.reply) refuse(q.reply, reason);
        {
            std::lock_guard lock(processMutex);
            if (process) process->kill();
        }
        deliver([to = events, reason] {
            if (to->onExit) to->onExit(reason);
        });
    }

    static void refuse(const OnReply& reply, const std::string& reason) {
        rpc::Reply r;
        r.error = reason;
        reply(std::move(r));
    }

    void expire(const OnReply& reply) const {
        rpc::Reply r;
        r.timedOut = true;
        r.error = core::trf("時間内に {} の準備ができませんでした", serverName());
        reply(std::move(r));
    }

    // ---- 送る ----

    void transmit(Queued q) {
        if (!q.reply) {
            channel->notify(q.method, std::move(q.params));
            return;
        }
        if (isUtf16()) {
            const fs::path file = toPath(q.params["textDocument"]["uri"].str());
            if (!file.empty()) {
                LineCache lines(*this);
                if (const Value* pos = q.params.find("position"); pos && pos->isObject()) {
                    const Pos p{(*pos)["line"].integer(), (*pos)["character"].integer()};
                    q.params.set("position", detail::toJson(toUtf16Pos(lines, file, p)));
                }
                if (const Value* range = q.params.find("range"); range && range->isObject()) {
                    const Range r{{(*range)["start"]["line"].integer(), (*range)["start"]["character"].integer()},
                                  {(*range)["end"]["line"].integer(), (*range)["end"]["character"].integer()}};
                    q.params.set("range", detail::toJson(toUtf16Range(lines, file, r)));
                }
            }
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(q.deadline - Clock::now());
        channel->request(q.method, std::move(q.params), left, std::move(q.reply));
    }

    void submit(Queued q) {
        {
            std::unique_lock lock(mutex);
            if (stage == Stage::Starting) {
                queue.push_back(std::move(q));
                changed.notify_all();
                return;
            }
            if (stage == Stage::Dead) {
                const std::string reason = deadReason;
                lock.unlock();
                if (q.reply) refuse(q.reply, reason);
                return;
            }
        }
        transmit(std::move(q));
    }

    void notify(std::string method, Value params) {
        Queued q;
        q.method = std::move(method);
        q.params = std::move(params);
        submit(std::move(q));
    }

    void request(std::string method, Value params, std::chrono::milliseconds timeout, OnReply reply,
                 std::optional<Feature> need = {}) {
        submit({std::move(method), std::move(params), std::move(reply), Clock::now() + timeout, need});
    }

    // 応答を parse で直して cb に渡す。失敗したら空の T。parse は応答を受けたスレッドで動く
    template <class T, class Parse>
    void ask(std::string method, Value params, std::chrono::milliseconds timeout, std::function<void(T)> cb, Parse parse,
             std::optional<Feature> need = {}) {
        OnReply reply = [this, cb = std::move(cb), parse = std::move(parse)](const rpc::Reply& r) {
            T result{};
            try {
                if (r.ok) result = parse(r.result);
            } catch (const std::exception&) {
                result = T{};
            }
            deliver([cb, result = std::move(result)]() mutable {
                if (cb) cb(std::move(result));
            });
        };
        request(std::move(method), std::move(params), timeout, std::move(reply), need);
    }

    // ---- ファイルと位置変換 ----

    struct LineCache {
        Impl& impl;
        std::map<std::wstring, std::string> files;

        explicit LineCache(Impl& i) : impl(i) {}

        std::string_view line(const fs::path& file, int lineIndex) {
            if (file.empty() || lineIndex < 0) return {};
            const std::wstring key = core::pathKey(file);
            auto it = files.find(key);
            if (it == files.end()) {
                std::string content;
                bool foundOpen = false;
                {
                    std::lock_guard lock(impl.mutex);
                    if (const auto doc = impl.documents.find(key); doc != impl.documents.end()) {
                        content = doc->second.text;
                        foundOpen = true;
                    }
                }
                if (!foundOpen) {
                    if (auto disk = core::readFile(file, 64ull * 1024 * 1024)) {
                        if (disk->size() >= 3 && static_cast<unsigned char>((*disk)[0]) == 0xEF &&
                            static_cast<unsigned char>((*disk)[1]) == 0xBB &&
                            static_cast<unsigned char>((*disk)[2]) == 0xBF) {
                            disk->erase(0, 3);
                        }
                        content = std::move(*disk);
                    }
                }
                it = files.emplace(key, std::move(content)).first;
            }
            const std::string& text = it->second;
            size_t start = 0;
            for (int n = 0; n < lineIndex; ++n) {
                const size_t nl = text.find('\n', start);
                if (nl == std::string::npos) return {};
                start = nl + 1;
            }
            size_t end = text.find('\n', start);
            if (end == std::string::npos) end = text.size();
            if (end > start && text[end - 1] == '\r') --end;
            return std::string_view(text).substr(start, end - start);
        }
    };

    Pos toUtf16Pos(LineCache& lines, const fs::path& file, Pos p) {
        return {p.line, detail::byteToUtf16(lines.line(file, p.line), p.col)};
    }
    Range toUtf16Range(LineCache& lines, const fs::path& file, Range r) {
        return {toUtf16Pos(lines, file, r.start), toUtf16Pos(lines, file, r.end)};
    }
    Pos toBytePos(LineCache& lines, const fs::path& file, Pos p) {
        return {p.line, detail::utf16ToByte(lines.line(file, p.line), p.col)};
    }
    Range toByteRange(LineCache& lines, const fs::path& file, Range r) {
        return {toBytePos(lines, file, r.start), toBytePos(lines, file, r.end)};
    }

    fs::path toPath(const std::string& uri) {
        const fs::path p = core::uriToPath(uri);
        if (p.empty()) return p;
        std::lock_guard lock(mutex);
        const auto it = documents.find(core::pathKey(p));
        return it == documents.end() ? p : it->second.path;
    }
    detail::ToPath pathMaker() {
        return [this](const std::string& uri) { return toPath(uri); };
    }

    std::string textOf(const fs::path& file) {  // 開いている文書の、最後に送った内容
        std::lock_guard lock(mutex);
        const auto it = documents.find(core::pathKey(file));
        return it == documents.end() ? std::string() : it->second.text;
    }

    Value documentId(const fs::path& file) {
        {
            std::lock_guard lock(mutex);
            if (const auto it = documents.find(core::pathKey(file)); it != documents.end()) return object().set("uri", it->second.uri);
        }
        return object().set("uri", core::pathToUri(file));
    }
    Value position(const fs::path& file, Pos pos) {
        return object().set("textDocument", documentId(file)).set("position", detail::toJson(pos));
    }

    // 新しく開くなら didOpen、開いていれば didChange
    void put(const fs::path& file, std::string text, std::string languageId) {
        Value doc = object();
        bool added = false;
        {
            std::lock_guard lock(mutex);
            const auto [it, fresh] = documents.try_emplace(core::pathKey(file), Document{file, core::pathToUri(file), 1, text});
            if (!fresh) {
                ++it->second.version;
                it->second.text = text;
            }
            added = fresh;
            doc.set("uri", it->second.uri).set("version", it->second.version);
        }
        if (added) {
            const std::string lang = languageId.empty() ? (file.extension() == L".c" ? "c" : "cpp") : std::move(languageId);
            doc.set("languageId", lang).set("text", std::move(text));
            notify("textDocument/didOpen", object().set("textDocument", std::move(doc)));
        } else {
            Value changes = Value::makeArray();
            changes.push(object().set("text", std::move(text)));
            notify("textDocument/didChange", object().set("textDocument", std::move(doc)).set("contentChanges", std::move(changes)));
        }
        pullDiagnostics(file);
    }

    void pullDiagnostics(const fs::path& file) {
        Value id;
        uint64_t seq = 0;
        {
            std::lock_guard lock(mutex);
            if (!pull) return;
            const auto it = documents.find(core::pathKey(file));
            if (it == documents.end()) return;
            seq = ++it->second.diagSeq;
            id = object().set("uri", it->second.uri);
        }
        request("textDocument/diagnostic", object().set("textDocument", std::move(id)), kSlow,
                [this, file, seq](const rpc::Reply& r) {
                    if (!r.ok) return;
                    if (r.result["kind"].str() != "full") return;
                    {
                        std::lock_guard lock(mutex);
                        const auto it = documents.find(core::pathKey(file));
                        if (it == documents.end() || it->second.diagSeq != seq) return;
                    }
                    deliverDiagnostics(file, r.result["items"]);
                });
    }

    void pullAllDiagnostics() {
        std::vector<fs::path> files;
        {
            std::lock_guard lock(mutex);
            if (!pull) return;
            files.reserve(documents.size());
            for (const auto& [_, doc] : documents) files.push_back(doc.path);
        }
        for (const auto& file : files) pullDiagnostics(file);
    }
};

Client::Client(Options o, core::Post post, Events events)
    : impl_(std::make_shared<Impl>(std::move(o), std::move(post), std::move(events))) {}

// PC が混んでいると、止めた clangd が消えるまで数秒かかることがある。UI を待たせないよう、
// 後始末は別スレッドに任せ、間に合わなければ置いていく (残っても Job が止める)
Client::~Client() {
    if (!impl_) return;
    impl_->silence();
    std::promise<void> promise;
    const std::future<void> done = promise.get_future();
    std::thread([impl = std::move(impl_), promise = std::move(promise)]() mutable {
        impl.reset();
        promise.set_value();
    }).detach();
    done.wait_for(kReap);
}

void Client::stopAsync(std::function<void()> done) {
    if (!impl_) {
        if (done) done();
        return;
    }
    auto impl = std::move(impl_);
    const core::Post post = impl->post;
    impl->silence();
    std::thread([impl = std::move(impl), post, done = std::move(done)]() mutable {
        impl.reset();  // ~Impl がプロセスを完全に終了させるまで待つ
        if (done) post(std::move(done));
    }).detach();
}

bool Client::supports(Feature f) const { return impl_ && impl_->supports(f); }

void Client::open(const fs::path& file, std::string text, std::string languageId) {
    impl_->put(file, std::move(text), std::move(languageId));
}
void Client::change(const fs::path& file, std::string text) { impl_->put(file, std::move(text), {}); }

void Client::save(const fs::path& file) {
    impl_->notify("textDocument/didSave", object().set("textDocument", impl_->documentId(file)));
}

void Client::close(const fs::path& file) {
    Value id = impl_->documentId(file);
    {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->documents.erase(core::pathKey(file))) return;
    }
    impl_->notify("textDocument/didClose", object().set("textDocument", std::move(id)));
}

void Client::completion(const fs::path& file, Pos pos, char trigger, std::function<void(CompletionList)> cb) {
    if (impl_->readyAndUnsupported(Feature::Completion)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    Value context = object();
    if (trigger != '\0' && std::string_view(".<>:\"/*").find(trigger) != std::string_view::npos)
        context.set("triggerKind", 2).set("triggerCharacter", std::string(1, trigger));
    else
        context.set("triggerKind", 1);
    Value params = impl_->position(file, pos);
    params.set("context", std::move(context));
    impl_->ask<CompletionList>("textDocument/completion", std::move(params), kQuick, std::move(cb),
                               [impl = impl_.get(), file, pos](const Value& v) {
                                   const bool u16 = impl->isUtf16();
                                   Pos serverAt = pos;
                                   if (u16) {
                                       Impl::LineCache lines(*impl);
                                       serverAt = impl->toUtf16Pos(lines, file, pos);
                                   }
                                   CompletionList list = detail::parseCompletion(v, serverAt);
                                   if (u16) {
                                       Impl::LineCache lines(*impl);
                                       for (auto& item : list.items) {
                                           item.edit.range = impl->toByteRange(lines, file, item.edit.range);
                                           for (auto& add : item.additional) add.range = impl->toByteRange(lines, file, add.range);
                                       }
                                   }
                                   return list;
                               });
}

void Client::signatureHelp(const fs::path& file, Pos pos, std::function<void(SignatureHelp)> cb) {
    if (impl_->readyAndUnsupported(Feature::SignatureHelp)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    impl_->ask<SignatureHelp>("textDocument/signatureHelp", impl_->position(file, pos), kQuick, std::move(cb),
                              [impl = impl_.get()](const Value& v) { return detail::parseSignature(v, impl->isUtf16()); });
}

void Client::hover(const fs::path& file, Pos pos, std::function<void(std::string)> cb) {
    if (impl_->readyAndUnsupported(Feature::Hover)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    impl_->ask<std::string>("textDocument/hover", impl_->position(file, pos), kQuick, std::move(cb), detail::parseHover);
}

void Client::definition(const fs::path& file, Pos pos, std::function<void(std::vector<Location>)> cb) {
    if (impl_->readyAndUnsupported(Feature::Definition)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    impl_->ask<std::vector<Location>>("textDocument/definition", impl_->position(file, pos), kNormal, std::move(cb),
                                      [impl = impl_.get()](const Value& v) {
                                          auto locs = detail::parseLocations(v, impl->pathMaker());
                                          if (impl->isUtf16()) {
                                              Impl::LineCache lines(*impl);
                                              for (auto& loc : locs) loc.range = impl->toByteRange(lines, loc.file, loc.range);
                                          }
                                          return locs;
                                      });
}

void Client::references(const fs::path& file, Pos pos, std::function<void(std::vector<Location>)> cb) {
    if (impl_->readyAndUnsupported(Feature::References)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    Value params = impl_->position(file, pos);
    params.set("context", object().set("includeDeclaration", true));
    impl_->ask<std::vector<Location>>("textDocument/references", std::move(params), kSlow, std::move(cb),
                                      [impl = impl_.get()](const Value& v) {
                                          auto locs = detail::parseLocations(v, impl->pathMaker());
                                          if (impl->isUtf16()) {
                                              Impl::LineCache lines(*impl);
                                              for (auto& loc : locs) loc.range = impl->toByteRange(lines, loc.file, loc.range);
                                          }
                                          return locs;
                                      });
}

void Client::rename(const fs::path& file, Pos pos, std::string newName, std::function<void(std::vector<FileEdit>, std::string)> cb) {
    if (impl_->readyAndUnsupported(Feature::Rename)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}, {}); });
        return;
    }
    Value params = impl_->position(file, pos);
    params.set("newName", std::move(newName));
    impl_->request("textDocument/rename", std::move(params), kSlow, [impl = impl_.get(), cb = std::move(cb)](const rpc::Reply& r) {
        std::vector<FileEdit> edits;
        std::string error = r.error;
        try {
            if (r.ok) {
                edits = detail::parseWorkspaceEdit(r.result, impl->pathMaker());
                if (impl->isUtf16()) {
                    Impl::LineCache lines(*impl);
                    for (auto& fe : edits) {
                        for (auto& te : fe.edits) te.range = impl->toByteRange(lines, fe.file, te.range);
                    }
                }
            }
        } catch (const std::exception& e) {
            edits.clear();
            error = e.what();
        }
        impl->deliver([cb, edits = std::move(edits), error = std::move(error)]() mutable {
            if (cb) cb(std::move(edits), std::move(error));
        });
    });
}

void Client::format(const fs::path& file, std::function<void(std::vector<TextEdit>)> cb) {
    if (impl_->readyAndUnsupported(Feature::Format)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    Value params = object();
    params.set("textDocument", impl_->documentId(file)).set("options", object().set("tabSize", 4).set("insertSpaces", true));
    impl_->ask<std::vector<TextEdit>>("textDocument/formatting", std::move(params), kNormal, std::move(cb),
                                      [impl = impl_.get(), file](const Value& v) {
                                          auto edits = detail::parseEdits(v);
                                          if (impl->isUtf16()) {
                                              Impl::LineCache lines(*impl);
                                              for (auto& te : edits) te.range = impl->toByteRange(lines, file, te.range);
                                          }
                                          return edits;
                                      });
}

void Client::codeActions(const fs::path& file, Range range, std::vector<Diagnostic> diagnostics,
                         std::function<void(std::vector<CodeAction>)> cb) {
    if (impl_->readyAndUnsupported(Feature::CodeAction)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    Value list = Value::makeArray();
    for (const auto& d : diagnostics) {
        try {
            list.push(json::parse(d.raw));
        } catch (const std::exception&) {  // clangd から受け取ったものでなければ付けない
        }
    }
    Value params = object();
    params.set("textDocument", impl_->documentId(file)).set("range", detail::toJson(range));
    params.set("context", object().set("diagnostics", std::move(list)).set("only", strings({"quickfix"})));
    impl_->ask<std::vector<CodeAction>>("textDocument/codeAction", std::move(params), kNormal, std::move(cb),
                                        [impl = impl_.get()](const Value& v) {
                                            auto actions = detail::parseCodeActions(v, impl->pathMaker());
                                            if (impl->isUtf16()) {
                                                Impl::LineCache lines(*impl);
                                                for (auto& a : actions) {
                                                    for (auto& fe : a.edits) {
                                                        for (auto& te : fe.edits) te.range = impl->toByteRange(lines, fe.file, te.range);
                                                    }
                                                }
                                            }
                                            return actions;
                                        });
}

void Client::semanticTokens(const fs::path& file, std::function<void(std::vector<SemanticToken>)> cb) {
    if (impl_->readyAndUnsupported(Feature::SemanticTokens)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    impl_->ask<std::vector<SemanticToken>>("textDocument/semanticTokens/full", object().set("textDocument", impl_->documentId(file)),
                                           kNormal, std::move(cb),
                                           [impl = impl_.get(), file](const Value& v) {
                                               auto tokens = detail::parseTokens(v, impl->legend);
                                               if (impl->isUtf16()) detail::tokensToByte(tokens, impl->textOf(file));
                                               return tokens;
                                           },
                                           Feature::SemanticTokens);
}

void Client::inlayHints(const fs::path& file, Range range, std::function<void(std::vector<InlayHint>)> cb) {
    if (impl_->readyAndUnsupported(Feature::InlayHints)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    Value params = object();
    params.set("textDocument", impl_->documentId(file)).set("range", detail::toJson(range));
    impl_->ask<std::vector<InlayHint>>("textDocument/inlayHint", std::move(params), kNormal, std::move(cb), detail::parseInlayHints);
}

void Client::switchSourceHeader(const fs::path& file, std::function<void(fs::path)> cb) {
    if (impl_->readyAndUnsupported(Feature::SwitchSourceHeader)) {
        impl_->deliver([cb = std::move(cb)] { if (cb) cb({}); });
        return;
    }
    impl_->ask<fs::path>("textDocument/switchSourceHeader", impl_->documentId(file), kNormal, std::move(cb),
                         [to = impl_->pathMaker()](const Value& v) { return v.isString() ? to(v.string) : fs::path(); });
}

}  // namespace lsp
