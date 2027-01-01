// glsl プラグインの検査役 (glsl-check.exe)。診断だけを返す小さな言語サーバーで、中では隣の glslang.exe を動かす。
// 読む役 (wmain) が文書の最新の中身を覚え、検査する役 (worker) が 1 つずつ検査する。打っている間は止まるまで待つ
#include <fcntl.h>
#include <io.h>

#include <chrono>
#include <condition_variable>
#include <map>

#include "glsl_check.h"
#include "presto_lsp.h"
#include "presto_process.h"

namespace {

namespace fs = std::filesystem;
using presto::Json;
using Clock = std::chrono::steady_clock;

std::mutex outMutex;
void send(Json message) {
    message.set("jsonrpc", "2.0");
    const std::string frame = presto::encodeFrame(presto::dumpJson(message));
    std::lock_guard lock(outMutex);
    std::fwrite(frame.data(), 1, frame.size(), stdout);
    std::fflush(stdout);
}

void publish(const std::string& uri, Json list) {
    auto params = Json::makeObject();
    params.set("uri", uri).set("diagnostics", std::move(list));
    send(Json::makeObject().set("method", "textDocument/publishDiagnostics").set("params", std::move(params)));
}

// glslang を動かす。失敗したら nullopt
std::optional<std::string> runGlslang(const fs::path& exe, const std::string& stage, const std::string& input) {
    // stage は stageOf の固定の語だけ
    const auto r = presto::run({.exe = exe, .args = {L"--stdin", L"-S", std::wstring(stage.begin(), stage.end()), L"-d"},
                                .mergeStderr = true, .maxOutput = glsl::kMaxCheckBytes},
                               20000, input);
    if (!r.started || r.timedOut) return std::nullopt;
    return r.out;
}

class Checker {
public:
    explicit Checker(fs::path glslang) : glslang_(std::move(glslang)) {
        worker_ = std::thread([this] { loop(); });
    }
    ~Checker() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        worker_.join();
    }
    void update(const std::string& uri, std::string text, int delayMs) {
        std::lock_guard lock(mutex_);
        texts_[uri] = std::move(text);
        due_[uri] = Clock::now() + std::chrono::milliseconds(delayMs);
        wake_.notify_all();
    }
    void save(const std::string& uri) {
        std::lock_guard lock(mutex_);
        if (texts_.contains(uri)) due_[uri] = Clock::now();
        wake_.notify_all();
    }
    void close(const std::string& uri) {
        std::lock_guard lock(mutex_);
        texts_.erase(uri);
        due_.erase(uri);
        publish(uri, Json::makeArray());
    }

private:
    void loop() {
        std::unique_lock lock(mutex_);
        for (;;) {
            if (stop_) return;
            if (due_.empty()) {
                wake_.wait(lock);
                continue;
            }
            const auto it = std::ranges::min_element(due_, {}, [](const auto& x) { return x.second; });
            if (it->second > Clock::now()) {
                const auto until = it->second;
                wake_.wait_until(lock, until);
                continue;
            }
            const std::string uri = it->first;
            due_.erase(it);
            const std::string text = texts_[uri];
            lock.unlock();
            Json list;
            try {
                list = check(uri, text);
            } catch (const std::exception&) {  // 1 つの文書の失敗 (壊れた URI や大きすぎる入力など) でサーバーを落とさない
                list = glsl::toLsp({{1, false, "GLSL を検査できません"}}, text);
            }
            lock.lock();
            if (texts_.contains(uri) && !due_.contains(uri)) publish(uri, std::move(list));  // 閉じたか古ければ捨てる
        }
    }

    Json check(const std::string& uri, const std::string& text) const {
        const fs::path file = presto::uriToPath(uri);
        const std::string stage = glsl::stageOf(file, text);
        if (stage.empty() || text.size() > glsl::kMaxCheckBytes) return Json::makeArray();
        if (const auto refused = glsl::remoteIncludes(text); !refused.empty()) return glsl::toLsp(refused, text);
        if (!glsl::isCheckable(text)) return Json::makeArray();
        const auto warn = [&](const char* why) { return glsl::toLsp({{1, false, why}}, text); };
        std::error_code ec;
        if (!fs::is_regular_file(glslang_, ec)) return warn("glslang (glslang.exe) が見つからないので、GLSL を検査できません");
        const auto log = runGlslang(glslang_, stage, glsl::checkSource(text));
        if (!log) return warn("glslang を実行できないか、20 秒たっても終わりません");
        return glsl::toLsp(glsl::parseLog(*log), text);
    }

    fs::path glslang_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::map<std::string, std::string> texts_;
    std::map<std::string, Clock::time_point> due_;
    bool stop_ = false;
    std::thread worker_;
};

}  // namespace

int wmain() {
    (void)_setmode(_fileno(stdin), _O_BINARY);
    (void)_setmode(_fileno(stdout), _O_BINARY);
    Checker checker(presto::exeFolder() / L"glslang.exe");
    presto::FrameDecoder decoder(glsl::kMaxFrame);
    char buf[65536];
    for (;;) {
        const int got = _read(_fileno(stdin), buf, sizeof buf);
        if (got <= 0) return 0;
        for (const auto& body : decoder.feed({buf, static_cast<size_t>(got)})) {
            Json m;
            if (!presto::parseJson(body, m)) continue;
            const std::string method = m["method"].asString();
            const Json& params = m["params"];
            const std::string uri = params["textDocument"]["uri"].asString();
            if (method == "exit") return 0;
            if (method == "initialize") {
                auto sync = Json::makeObject();
                sync.set("openClose", true).set("change", 1).set("save", true);
                auto caps = Json::makeObject();
                caps.set("positionEncoding", "utf-8").set("textDocumentSync", std::move(sync));
                send(Json::makeObject().set("id", m["id"]).set("result", Json::makeObject().set("capabilities", std::move(caps))));
            } else if (method == "textDocument/didOpen") {
                checker.update(uri, params["textDocument"]["text"].asString(), 100);
            } else if (method == "textDocument/didChange") {
                const auto& changes = params["contentChanges"].array;
                if (!changes.empty()) checker.update(uri, changes.back()["text"].asString(), 700);
            } else if (method == "textDocument/didSave") {
                checker.save(uri);
            } else if (method == "textDocument/didClose") {
                checker.close(uri);
            } else if (const Json* id = m.find("id"); id && !method.empty()) {
                if (method == "shutdown") send(Json::makeObject().set("id", *id).set("result", Json()));
                else send(Json::makeObject().set("id", *id).set("error", Json::makeObject().set("code", -32601).set("message", "not supported")));
            }
        }
        if (decoder.broken()) return 1;
    }
}
