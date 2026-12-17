// CodeLLDB との 1 セッション。
//
// 状態はすべて 1 本の専用スレッド (loop) だけが触る。公開 API、アダプタの出力、時間切れは、どれも dispatch() で
// そのスレッドへ仕事として渡す。だから公開 API は待たず、状態を守るロックも要らない。外への通知は emit() だけを通る。
#include "dap/session.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <deque>
#include <format>
#include <mutex>
#include <optional>
#include <thread>

#include "core/files.h"
#include "core/i18n.h"
#include "core/process.h"
#include "core/text.h"
#include "dap/wire.h"
#include "rpc/channel.h"

#pragma comment(lib, "ws2_32")

namespace dap {

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Deadline = std::optional<Clock::time_point>;
namespace fs = std::filesystem;

constexpr auto kConnectLimit = 10s;
constexpr auto kRequestLimit = 30s;                    // 大きなプログラムでは、最初の変数の読み込みに数秒かかる
constexpr auto kLaunchLimit = std::chrono::hours(24);  // 応答は起動が済むまで来ない
constexpr std::chrono::milliseconds kEndLimit = 2s;
constexpr std::chrono::milliseconds kAbandonLimit = 120ms;  // 破棄されたとき、アダプタが自分で片付けるのを待つ上限
constexpr auto kStepSilence = 1s;
constexpr int kIntoLimit = 24;

json::Value object(std::initializer_list<std::pair<std::string_view, json::Value>> members) {
    json::Value v = json::Value::makeObject();
    for (const auto& [key, value] : members) v.set(key, value);
    return v;
}

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

// "int ns::add(int, int)" → "ns::add"。枠の名前と逆アセンブルの名前は、戻り値や引数の書き方が違う
std::string_view baseName(std::string_view name) {
    name = name.substr(0, name.find('('));
    const size_t space = name.find('<') == std::string_view::npos ? name.rfind(' ') : std::string_view::npos;
    return space == std::string_view::npos ? name : name.substr(space + 1);
}

}  // namespace

struct Session::Impl : std::enable_shared_from_this<Impl> {
    enum class Phase { Starting, Active, Ending, Ended };

    struct FileBreakpoints {
        fs::path path;  // 最初に使った綴り。違う綴りで送ると、別のファイルとして扱われてしまう
        std::vector<Breakpoint> list;
        std::vector<int> ids;  // list と同じ順
        std::vector<BreakpointStatus> status;
        int generation = 0;
    };

    // 1 回の step() の間に、何度か止めて進めることがある。その途中経過
    struct Stepping {
        Step kind = Step::Over;
        int count = 0;
        bool continued = false;  // onContinued を出したか
        bool afterOut = false;   // 次の停止は、入ってしまった関数から出た所
        bool thunk = false;      // Step::Out の前に、踏み台を 1 命令で抜けている
        Frame origin;            // Step::Into を始めた所
        int thread = 0;
        bool returning = false;  // 戻り先に置いた一時的な停止点へ向かっている
    };

    // ---- 作成時に決まるもの ----
    fs::path adapter;
    project::LaunchSpec launch;
    core::Post post;
    Events events;

    // ---- どのスレッドからも触るもの ----
    std::mutex inboxMutex;
    std::deque<core::Task> inbox;
    bool loopFinished = false;
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::mutex postMutex;  // post を呼んでいる間に破棄が終わらないようにする
    std::atomic<bool> alive{true};

    // ---- loop のスレッドだけが触るもの ----
    DWORD loopThread = 0;
    Phase phase = Phase::Starting;
    bool completing = false;
    bool configured = false;
    bool running = true;
    SOCKET listener = INVALID_SOCKET, peer = INVALID_SOCKET;
    WSAEVENT netEvent = WSA_INVALID_EVENT;
    bool peerClosed = false;
    std::string outgoing;
    std::unique_ptr<core::Process> process;
    std::unique_ptr<rpc::Channel> channel;
    Deadline connectDeadline, endDeadline, stepDeadline;
    std::map<std::wstring, FileBreakpoints> files;
    std::optional<Stepping> stepping;
    bool pausing = false;
    int lastThread = 0;
    std::optional<wire::ExceptionInfo> fatal;  // 例外で止まっている。続けると無かったことになるので、続けさせない
    std::optional<int> exitCode;
    std::pair<int, std::string> result{-1, ""};
    std::string carry[2];      // 標準出力と標準エラーの、文字の途中で切れた末尾
    std::string startupError;  // つながる前の標準エラー

    ~Impl() {
        CloseHandle(wake);
        CloseHandle(finished);
    }

    // ---- スレッドの間の受け渡し ----

    void dispatch(core::Task task) {
        {
            std::lock_guard lock(inboxMutex);
            if (!loopFinished) {
                inbox.push_back(std::move(task));
                SetEvent(wake);
                return;
            }
        }
        task();  // loop はもう無いので、状態はこのスレッドだけのもの (終わった後の要求に空を返すため)
    }
    void onLoop(core::Task task) {
        if (GetCurrentThreadId() == loopThread) task();
        else dispatch(std::move(task));
    }
    void drainInbox() {
        for (;;) {
            core::Task t;
            {
                std::lock_guard lock(inboxMutex);
                if (inbox.empty()) return;
                t = std::move(inbox.front());
                inbox.pop_front();
            }
            guarded(t);
        }
    }
    template <class F>
    void guarded(F&& f) {
        try {
            f();
        } catch (const std::exception& e) {
            console(core::trf("デバッガーの処理で問題が起きました: {}\n", e.what()));
        }
    }

    // 持ち主のスレッドで f を呼ぶ。破棄された後は呼ばない
    void emit(core::Task f) {
        std::lock_guard lock(postMutex);
        if (!alive) return;
        post([self = shared_from_this(), f = std::move(f)] {
            if (self->alive) f();
        });
    }
    void console(std::string text) { output("console", std::move(text)); }
    void output(std::string category, std::string text) {
        if (text.empty() || !events.onOutput) return;
        emit([this, category = std::move(category), text = std::move(text)] { events.onOutput(category, text); });
    }
    void childOutput(int stream, std::string_view bytes) {
        if (phase == Phase::Starting && stream == 1) {
            startupError += bytes;
            if (startupError.size() > 2048) startupError.erase(0, startupError.size() - 2048);
        }
        std::string all = std::exchange(carry[stream], {});
        all += bytes;
        if (const size_t tail = wire::incompleteTail(all)) {
            carry[stream] = all.substr(all.size() - tail);
            all.resize(all.size() - tail);
        }
        if (!all.empty()) output(stream ? "stderr" : "stdout", core::ensureUtf8(all));
    }
    void flushOutput() {
        for (int i = 0; i < 2; ++i)
            if (!carry[i].empty()) output(i ? "stderr" : "stdout", core::ensureUtf8(std::exchange(carry[i], {})));
    }

    // ---- loop ----

    void run() {
        loopThread = GetCurrentThreadId();
        WSADATA data;
        const bool winsock = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        netEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        guarded([&] { start(); });
        while (phase != Phase::Ended) {
            const HANDLE handles[] = {wake, netEvent};
            WaitForMultipleObjects(2, handles, FALSE, waitTime());
            drainInbox();
            if (phase == Phase::Ended) break;
            guarded([&] { serviceNetwork(); });
            guarded([&] { serviceDeadlines(); });
        }
        closeListener();
        if (peer != INVALID_SOCKET) closesocket(peer);
        CloseHandle(netEvent);
        if (winsock) WSACleanup();
        for (;;) {
            drainInbox();
            std::lock_guard lock(inboxMutex);
            if (!inbox.empty()) continue;
            loopFinished = true;
            break;
        }
        SetEvent(finished);
    }

    DWORD waitTime() const {
        Deadline next;
        for (const Deadline& d : {connectDeadline, endDeadline, stepDeadline})
            if (d && (!next || *d < *next)) next = d;
        if (!next) return INFINITE;
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(*next - Clock::now()).count();
        return static_cast<DWORD>(std::clamp<long long>(left, 0, 60000));
    }
    void serviceDeadlines() {
        const auto now = Clock::now();
        const auto due = [&](Deadline& d) {
            if (!d || now < *d) return false;
            d.reset();
            return true;
        };
        if (due(connectDeadline)) finish(-1, core::tr("デバッガー (CodeLLDB) が 10 秒たっても応答しません"));
        if (due(stepDeadline)) probeStopped();
        if (due(endDeadline)) complete();
    }

    void start() {
        if (adapter.empty()) adapter = core::findTool("codelldb/extension/adapter/codelldb.exe");
        if (adapter.empty())
            return finish(-1, core::tr("デバッガー (CodeLLDB) が見つかりません: tools/codelldb/extension/adapter/codelldb.exe"));

        // 標準入出力で話すと、デバッグ対象の出力が本文に混ざって壊れる。こちらで待ち受けて、つないでもらう
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        const BOOL on = TRUE;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int length = sizeof address;
        if (listener == INVALID_SOCKET ||
            setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof on) != 0 ||
            bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 || listen(listener, 1) != 0 ||
            getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) != 0 ||
            WSAEventSelect(listener, netEvent, FD_ACCEPT) != 0)
            return finish(-1, core::trf("デバッガーとの接続を用意できません (Winsock {})", WSAGetLastError()));

        // 対象はアダプタの環境を受け継ぐ。アダプタのためだけに変えたものは、launch の env で元に戻す
        core::Environment env = launch.env.empty() ? core::currentEnvironment() : launch.env;
        for (const wchar_t* name : {L"PYTHONHOME", L"PYTHONPATH"}) env.erase(name);
        env[L"RUST_LOG"] = L"off";  // 記録が対象の標準エラーに混ざらないように

        core::ProcessOptions o;
        o.exe = adapter;
        o.args = {std::format(L"--connect={}", ntohs(address.sin_port))};
        o.cwd = adapter.parent_path();
        o.env = &env;
        const auto reader = [this](int stream) {
            return [weak = weak_from_this(), stream](std::string_view bytes) {
                if (const auto self = weak.lock())
                    self->dispatch([impl = self.get(), stream, text = std::string(bytes)] { impl->childOutput(stream, text); });
            };
        };
        std::string error;
        process = core::Process::start(
            o, reader(0), reader(1),
            [weak = weak_from_this()](int code) {
                if (const auto self = weak.lock()) self->dispatch([impl = self.get(), code] { impl->adapterExited(code); });
            },
            &error);
        if (!process) return finish(-1, core::trf("デバッガー (CodeLLDB) を起動できません: {}", error));
        process->closeStdin();  // 対象はこの標準入力を受け継ぐ。入力待ちのまま固まらず、EOF になる
        connectDeadline = Clock::now() + kConnectLimit;
    }

    void adapterExited(int code) {
        if (phase == Phase::Starting || phase == Phase::Active) {
            std::string why = core::trf("デバッガー (CodeLLDB) が予期せず終了しました (終了コード {})", code);
            if (phase == Phase::Starting && !startupError.empty()) why += ": " + trimmed(core::ensureUtf8(startupError));
            result = {-1, std::move(why)};
        }
        complete();
    }

    // ---- 通信 ----

    void closeListener() {
        if (listener != INVALID_SOCKET) closesocket(listener);
        listener = INVALID_SOCKET;
    }
    void serviceNetwork() {
        ResetEvent(netEvent);
        if (listener != INVALID_SOCKET) {
            const SOCKET s = accept(listener, nullptr, nullptr);
            if (s == INVALID_SOCKET) return;
            closeListener();
            peer = s;
            const BOOL on = TRUE;
            setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
            WSAEventSelect(peer, netEvent, FD_READ | FD_WRITE | FD_CLOSE);
            connectDeadline.reset();
            connected();
        }
        if (peer == INVALID_SOCKET || peerClosed) return;
        flushSocket();
        std::vector<char> buffer(65536);
        for (;;) {
            const int n = recv(peer, buffer.data(), static_cast<int>(buffer.size()), 0);
            if (n > 0) {
                if (channel) channel->receive({buffer.data(), static_cast<size_t>(n)});
                continue;
            }
            if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) return;
            break;
        }
        peerClosed = true;
        // 先に終わりへ向かわせる。そうしないと、残りの要求の失敗を見て次の要求を出してしまう
        finish(-1, core::tr("デバッガー (CodeLLDB) との接続が切れました"));
        if (channel) channel->close(core::tr("接続が切れました"));
    }
    bool flushSocket() {
        while (!outgoing.empty()) {
            const int n = send(peer, outgoing.data(), static_cast<int>(std::min<size_t>(outgoing.size(), 1 << 20)), 0);
            if (n < 0) return WSAGetLastError() == WSAEWOULDBLOCK;  // 空いたら FD_WRITE で起こされる
            outgoing.erase(0, static_cast<size_t>(n));
        }
        return true;
    }

    using OnReply = std::function<void(const rpc::Reply&)>;

    // done は必ず loop で呼ぶ (時間切れは rpc のスレッドから届く)
    void request(std::string_view command, json::Value arguments, OnReply done, std::chrono::milliseconds limit = kRequestLimit) {
        if (!channel) return done({});
        channel->request(command, std::move(arguments), limit, [weak = weak_from_this(), done = std::move(done)](rpc::Reply r) {
            if (const auto self = weak.lock()) self->onLoop([done, r = std::move(r)] { done(r); });
        });
    }

    void connected() {
        phase = Phase::Active;
        rpc::Handlers h;
        h.onEvent = [this](const std::string& name, const json::Value& body) { guarded([&] { onEvent(name, body); }); };
        h.onBroken = [this](std::string reason) { finish(-1, core::trf("デバッガー (CodeLLDB) の応答が壊れています: {}", reason)); };
        channel = std::make_unique<rpc::Channel>(
            rpc::Dialect::Dap,
            [this](std::string_view bytes) {
                if (peerClosed) return false;
                outgoing += bytes;
                return flushSocket();
            },
            std::move(h));
        request("initialize",
                object({{"clientID", "PrestoIDE"},
                        {"adapterID", "lldb"},
                        {"linesStartAt1", true},
                        {"columnsStartAt1", true},
                        {"pathFormat", "path"},
                        {"supportsVariableType", true},
                        {"supportsMemoryReferences", true},
                        {"supportsRunInTerminalRequest", false}}),
                [this](const rpc::Reply& r) {
                    if (phase != Phase::Active) return;
                    if (!r.ok) return finish(-1, core::trf("デバッガー (CodeLLDB) を初期化できません: {}", r.error));
                    sendLaunch();
                });
    }

    void sendLaunch() {
        json::Value args = json::Value::makeArray();
        for (const auto& a : launch.args) args.push(core::toUtf8(a));
        // start() でアダプタ用に変えたものを、対象のために戻す
        json::Value env = object({{"RUST_LOG", ""}});
        for (const wchar_t* name : {L"RUST_LOG", L"PYTHONHOME", L"PYTHONPATH"})
            if (const auto it = launch.env.find(name); it != launch.env.end()) env.set(core::toUtf8(name), core::toUtf8(it->second));
        json::Value init = json::Value::makeArray();
        init.push("settings set target.x86-disassembly-flavor intel");
        init.push("script import logging; logging.disable(100)");
        const fs::path cwd = launch.cwd.empty() ? launch.exe.parent_path() : launch.cwd;
        request("launch",
                object({{"program", core::pathUtf8(launch.exe)},
                        {"args", args},
                        {"cwd", core::pathUtf8(cwd)},
                        {"env", env},
                        {"terminal", "console"},
                        {"initCommands", init}}),
                [this](const rpc::Reply& r) {
                    if (!r.ok) finish(-1, core::trf("起動できません: {}", trimmed(r.error)));
                },
                kLaunchLimit);
    }

    void onEvent(const std::string& name, const json::Value& body) {
        if (phase != Phase::Active) return;
        if (name == "initialized") {
            configured = true;
            for (const auto& [key, file] : files) sendBreakpoints(key);
            // 空を明示する。省くと、既定の「投げたら止まる」が有効とみなされる
            request("setExceptionBreakpoints", object({{"filters", json::Value::makeArray()}}), [](const rpc::Reply&) {});
            request(
                "configurationDone", json::Value(),
                [this](const rpc::Reply& r) {
                    if (r.ok && phase == Phase::Active && events.onLaunched) emit([this] { events.onLaunched(); });
                },
                kLaunchLimit);
        } else if (name == "output") {
            adapterOutput(body);
        } else if (name == "breakpoint") {
            updateBreakpoint(body["breakpoint"]);
        } else if (name == "continued") {
            onContinued();
        } else if (name == "stopped") {
            onStopped(body);
        } else if (name == "exited") {
            exitCode = wire::toExitCode(body["exitCode"].num(-1));
        } else if (name == "terminated") {
            // exited が無いまま来るのは起動の失敗のとき。理由は launch の応答にある
            if (exitCode) finish(*exitCode, "");
        }
    }

    // 対象の出力はパイプから届くので、ここに来るのはデバッガ自身の言葉だけ
    void adapterOutput(const json::Value& body) {
        const std::string text = body["output"].str();
        if (body["category"].str() == "telemetry") return;
        for (const char* noise : {"Console is in 'commands' mode", "Executing script: initCommands", "Stop reason: "})
            if (text.starts_with(noise)) return;
        console(text);
    }

    // ---- 停止点 ----

    void setBreakpoints(const fs::path& file, std::vector<Breakpoint> list) {
        const std::wstring key = core::pathKey(file);
        FileBreakpoints& f = files[key];
        if (f.path.empty()) f.path = file;
        f.list = std::move(list);
        if (configured && phase == Phase::Active) sendBreakpoints(key);
    }
    void sendBreakpoints(const std::wstring& key) {
        FileBreakpoints& f = files[key];
        const int generation = ++f.generation;
        json::Value list = json::Value::makeArray();
        for (const auto& b : f.list) {
            json::Value item = object({{"line", b.line}});
            if (!b.condition.empty()) item.set("condition", b.condition);
            list.push(std::move(item));
        }
        request("setBreakpoints", object({{"source", object({{"path", core::pathUtf8(f.path)}})}, {"breakpoints", list}}),
                [this, key, generation](const rpc::Reply& r) {
                    FileBreakpoints& target = files[key];
                    if (phase != Phase::Active || target.generation != generation) return;
                    target.ids.clear();
                    target.status.clear();
                    const auto& answers = r.result["breakpoints"].array;  // 要求と同じ順
                    for (size_t i = 0; i < target.list.size(); ++i) {
                        const json::Value& a = i < answers.size() ? answers[i] : json::Value::kNull;
                        target.ids.push_back(a["id"].integer(-1));
                        target.status.push_back(toStatus(target.list[i].line, a));
                        if (!r.ok) target.status.back().message = trimmed(r.error);
                    }
                    emitBreakpoints(target);
                });
    }
    void updateBreakpoint(const json::Value& b) {
        const int id = b["id"].integer(-1);
        if (id < 0) return;
        for (auto& [key, f] : files) {
            const auto it = std::find(f.ids.begin(), f.ids.end(), id);
            if (it == f.ids.end()) continue;
            const size_t i = static_cast<size_t>(it - f.ids.begin());
            f.status[i] = toStatus(f.status[i].requestedLine, b);
            emitBreakpoints(f);
            return;
        }
    }
    static BreakpointStatus toStatus(int requested, const json::Value& b) {
        BreakpointStatus s;
        s.requestedLine = requested;
        s.actualLine = b["line"].integer(requested);
        s.message = b["message"].str();
        s.verified = b["verified"].truthy();
        if (s.message.starts_with("Resolved locations: ")) {  // 利用者には意味の無い文なので、言い直す
            const bool none = s.message == "Resolved locations: 0";
            s.message = !s.verified ? core::tr("この行に対応する命令が見つかりません")
                        : none      ? core::tr("まだ読み込まれていません")
                                    : "";
            if (none) s.verified = false;
        }
        return s;
    }
    void emitBreakpoints(const FileBreakpoints& f) {
        if (events.onBreakpoints) emit([this, path = f.path, status = f.status] { events.onBreakpoints(path, status); });
    }

    // ---- 実行と停止 ----

    void resume() {
        if (phase != Phase::Active || running) return;
        if (fatal) return finishFatal();
        running = true;
        request("continue", object({{"threadId", lastThread}}), [this](const rpc::Reply& r) {
            if (r.ok || phase != Phase::Active) return;
            console(core::trf("続行できません: {}\n", trimmed(r.error)));
            probeStopped();
        });
    }
    void pause() {
        if (phase != Phase::Active || !running || pausing) return;
        pausing = true;
        request("pause", object({{"threadId", lastThread}}), [this](const rpc::Reply& r) {
            if (r.ok || phase != Phase::Active) return;
            pausing = false;
            console(core::trf("一時停止できません: {}\n", trimmed(r.error)));
        });
    }
    void step(Step kind) {
        if (phase != Phase::Active || running) return;
        if (fatal) return finishFatal();
        stepping = Stepping{kind};
        stepping->thread = lastThread;
        running = true;
        switch (kind) {
            case Step::Over: return sendStep("next", "line");
            case Step::Into:
                // 要求は順に処理されるので、応答を待たずに進めてよい
                request("stackTrace", object({{"threadId", lastThread}, {"startFrame", 0}, {"levels", 1}}), [this](const rpc::Reply& r) {
                    const auto list = wire::frames(r.result);
                    if (stepping && !list.empty()) stepping->origin = list[0];
                });
                return stepIntoLine();
            case Step::InstructionOver: return sendStep("next", "instruction");
            case Step::InstructionInto: return sendStep("stepIn", "instruction");
            case Step::Out: break;
        }
        // 踏み台からの stepOut は、成功の応答だけが返って何も起きない。先に 1 命令進めて抜ける
        inspectTop([this](const Frame* f, bool jump) {
            if (f && jump) {
                stepping->thunk = true;
                sendStep("stepIn", "instruction");
            } else {
                sendStep("stepOut", "line");
            }
        });
    }
    void stepIntoLine() {
        ++stepping->count;
        stepping->afterOut = false;
        sendStep("stepIn", "line");
    }
    void sendStep(const char* command, const char* granularity) {
        stepDeadline = Clock::now() + kStepSilence;
        request(command, object({{"threadId", lastThread}, {"granularity", granularity}}), [this](const rpc::Reply& r) {
            if (r.ok || phase != Phase::Active) return;
            stepDeadline.reset();
            if (stepping && stepping->kind == Step::Into && stepping->afterOut) return runToReturnAddress();
            console(core::trf("進められません: {}\n", trimmed(r.error)));
            probeStopped();
        });
    }

    // シンボルの無い DLL の入口では、呼び出し元を辿れず stepOut が失敗する。入った直後なら、戻り先は [rsp] にある。
    // 始めた関数の中を指していると確かめてから、そこに一時的な停止点を置いて走らせる
    void runToReturnAddress() {
        request("evaluate", object({{"expression", "/nat *(unsigned long long*)$rsp"}, {"context", "watch"}}), [this](const rpc::Reply& r) {
            if (phase != Phase::Active || !stepping) return;
            uint64_t address = 0;
            const std::string value = r.result["result"].str();
            std::from_chars(value.data(), value.data() + value.size(), address);
            if (!r.ok || !address) return reportStep();
            request("disassemble",
                    object({{"memoryReference", wire::formatAddress(address)}, {"instructionOffset", 0}, {"instructionCount", 1}, {"resolveSymbols", true}}),
                    [this, address](const rpc::Reply& d) {
                        if (phase != Phase::Active || !stepping) return;
                        const auto code = wire::instructions(d.result);
                        if (code.empty() || code[0].function.find(baseName(stepping->origin.name)) == std::string::npos) return reportStep();
                        stepping->returning = true;
                        json::Value list = json::Value::makeArray();
                        list.push(object({{"instructionReference", wire::formatAddress(address)}}));
                        request("setInstructionBreakpoints", object({{"breakpoints", list}}), [](const rpc::Reply&) {});
                        request("continue", object({{"threadId", lastThread}}), [this](const rpc::Reply& c) {
                            if (!c.ok && phase == Phase::Active) probeStopped();
                        });
                    });
        });
    }
    // 一時的な停止点を消す。自分が向かっていた所に着いたのなら true
    bool finishReturning(int thread) {
        if (!stepping || !std::exchange(stepping->returning, false)) return false;
        request("setInstructionBreakpoints", object({{"breakpoints", json::Value::makeArray()}}), [](const rpc::Reply&) {});
        return thread == stepping->thread;
    }

    // 先頭の枠 (取れなければ nullptr) と、その命令が jmp かどうか (自分のソースの中では調べず false)。
    // 途中で手順が終わっていたら next は呼ばない
    void inspectTop(std::function<void(const Frame*, bool jump)> next) {
        request("stackTrace", object({{"threadId", lastThread}, {"startFrame", 0}, {"levels", 1}}),
                [this, next = std::move(next)](const rpc::Reply& r) {
                    if (phase != Phase::Active || !stepping) return;
                    const auto list = wire::frames(r.result);
                    if (list.empty()) return next(nullptr, false);
                    const Frame f = list[0];
                    if (wire::isUserSource(f.file)) return next(&f, false);
                    request("disassemble",
                            object({{"memoryReference", wire::formatAddress(f.address)}, {"instructionOffset", 0}, {"instructionCount", 1}}),
                            [this, next, f](const rpc::Reply& d) {
                                if (phase != Phase::Active || !stepping) return;
                                const auto code = wire::instructions(d.result);
                                next(&f, !code.empty() && code[0].text.starts_with("jmp"));
                            });
                });
    }

    // 続きの手順があれば進めて true
    bool continueStepping() {
        if (!stepping || pausing) return false;
        if (stepping->kind == Step::Out && stepping->thunk) {
            stepping->thunk = false;
            sendStep("stepOut", "line");
            return true;
        }
        if (stepping->kind != Step::Into) return false;
        // 自分のソースに着くまで、踏み台 (CMake の Debug は /INCREMENTAL) と標準ライブラリを通り抜ける
        inspectTop([this](const Frame* f, bool jump) {
            if (!f || wire::isUserSource(f->file) || stepping->count >= kIntoLimit || pausing) {
                // 入ってしまった関数から出た所が、まだ始めた行の途中なら、同じ行の次の呼び出しに入るか、次の行へ進む
                const bool sameLine = f && f->line == stepping->origin.line && f->name == stepping->origin.name;
                if (sameLine && stepping->afterOut && stepping->count < kIntoLimit && !pausing) return stepIntoLine();
                return reportStep();
            }
            ++stepping->count;
            stepping->afterOut = !jump;
            sendStep(jump ? "stepIn" : "stepOut", jump ? "instruction" : "line");
        });
        return true;
    }
    void reportStep() { reportStopped({lastThread, pausing ? "pause" : "step", ""}); }

    // 進めたはずなのに何も届かない、または進めるのに失敗した。止まっているかどうかを、枠が取れるかで確かめる
    void probeStopped() {
        request("stackTrace", object({{"threadId", lastThread}, {"startFrame", 0}, {"levels", 1}}), [this](const rpc::Reply& r) {
            if (r.ok && phase == Phase::Active && running) reportStep();
        });
    }

    void onContinued() {
        stepDeadline.reset();
        running = true;
        if (stepping && std::exchange(stepping->continued, true)) return;
        if (events.onContinued) emit([this] { events.onContinued(); });
    }

    bool isUserBreakpoint(const json::Value& hit) const {
        for (const auto& id : hit.array)
            for (const auto& [key, f] : files)
                if (std::find(f.ids.begin(), f.ids.end(), id.integer(-1)) != f.ids.end()) return true;
        return false;
    }
    void onStopped(const json::Value& body) {
        stepDeadline.reset();
        Stopped s;
        s.threadId = body["threadId"].integer();
        s.reason = body["reason"].str();
        s.description = body["description"].str(body["text"].str());
        lastThread = s.threadId;
        const bool userBreakpoint = isUserBreakpoint(body["hitBreakpointIds"]);
        if (finishReturning(s.threadId) && s.reason == "breakpoint" && !userBreakpoint) s.reason = "step";
        if (s.reason == "step") {
            if (!continueStepping()) reportStep();
            return;
        }
        if (const auto e = wire::parseException(s.description); e && s.reason == "exception") {
            if (pausing && e->code == 0x80000003) return reportPaused();
            s.description = e->text;
            if (!e->isTrap()) fatal = e;
        }
        reportStopped(std::move(s));
    }

    // 一時停止は、対象の中に作られた専用のスレッドで起きる。見たいのは自分のコードなので、最初のスレッドを選ぶ
    void reportPaused() {
        stepping.reset();
        request("threads", json::Value::makeObject(), [this](const rpc::Reply& r) {
            if (phase != Phase::Active || !running) return;
            for (const Thread& t : wire::threads(r.result))
                if (t.id != 0 && t.name.starts_with("1: ")) lastThread = t.id;
            reportStopped({lastThread, "pause", ""});
        });
    }
    void reportStopped(Stopped s) {
        stepping.reset();
        stepDeadline.reset();
        pausing = false;
        running = false;
        if (events.onStopped) emit([this, s = std::move(s)] { events.onStopped(s); });
    }

    // ---- 終わり ----

    void finishFatal() { finish(static_cast<int>(fatal->code), fatal->text); }

    // 対象を終わらせ、アダプタが消えるのを待って complete() へ進む。最初の 1 回だけが有効
    void finish(int code, std::string error) {
        if (phase == Phase::Ending || phase == Phase::Ended) return;
        const bool connectedNow = phase == Phase::Active && !peerClosed;
        phase = Phase::Ending;
        result = {code, std::move(error)};
        stepping.reset();
        connectDeadline.reset();
        stepDeadline.reset();
        closeListener();
        endDeadline = Clock::now();
        if (!process) return;
        if (connectedNow) {
            *endDeadline += kEndLimit;
            request("disconnect", object({{"terminateDebuggee", true}}),
                    // アダプタは、接続を閉じると終了する
                    [this](const rpc::Reply&) { shutdown(peer, SD_BOTH); }, kEndLimit);
        } else if (peerClosed) {
            *endDeadline += 500ms;  // もう終わりかけている。残りの出力を受け取る
        }
    }
    void complete() {
        if (completing) return;  // 下の drainInbox から、アダプタの終了の知らせで再び呼ばれる
        completing = true;
        phase = Phase::Ending;
        process.reset();  // 残っていれば止め、出力を渡し終えるのを待つ
        drainInbox();     // その出力を先に知らせる
        flushOutput();
        channel.reset();  // 返事の来ていない要求は、ここですべて失敗として終わる
        phase = Phase::Ended;
        if (events.onEnded) emit([this] { events.onEnded(result.first, result.second); });
    }
    void abandon() {
        finish(-1, "");
        if (endDeadline) endDeadline = std::min(*endDeadline, Clock::now() + kAbandonLimit);
    }

    // ---- 問い合わせ ----

    // 終わった後や失敗のときは空を渡す。cb は必ず 1 回
    template <class T>
    void query(std::string command, json::Value arguments, T (*convert)(const json::Value&), std::function<void(T)> cb) {
        dispatch([this, command = std::move(command), arguments = std::move(arguments), convert, cb = std::move(cb)] {
            const auto answer = [this, cb](T value) { emit([cb, value = std::move(value)] { cb(value); }); };
            if (phase != Phase::Active) return answer({});
            request(command, arguments, [convert, answer](const rpc::Reply& r) { answer(r.ok ? convert(r.result) : T{}); });
        });
    }
    using ValueReply = std::function<void(Variable, std::string)>;
    void answerValue(const ValueReply& cb, Variable v, std::string error) {
        emit([cb, v = std::move(v), error = std::move(error)] { cb(v, error); });
    }
    void evaluate(const std::string& expression, const std::string& sent, int frameId, const ValueReply& cb) {
        if (phase != Phase::Active) return answerValue(cb, {expression, "", "", 0}, core::tr("デバッグ中ではありません"));
        json::Value args = object({{"expression", sent}, {"context", "watch"}});
        if (frameId) args.set("frameId", frameId);
        request("evaluate", std::move(args), [this, expression, sent, frameId, cb](const rpc::Reply& r) {
            const json::Value& b = r.result;
            if (r.ok) return answerValue(cb, {expression, b["result"].str(), b["type"].str(), b["variablesReference"].integer()}, "");
            // 既定の簡易式は関数を呼べない。逆に、本物の式は numbers[1] などが通らないので、後から試す
            if (!sent.starts_with("/") && !r.timedOut && phase == Phase::Active)
                return evaluate(expression, "/nat " + expression, frameId, cb);
            std::string error = trimmed(r.error);
            if (error.starts_with("Ran expression as"))
                if (const size_t line = error.find('\n'); line != std::string::npos) error.erase(0, line + 1);
            answerValue(cb, {expression, "", "", 0}, error.empty() ? std::string(core::tr("評価できません")) : error);
        });
    }
    void setVariable(int reference, const std::string& name, const std::string& value, const ValueReply& cb) {
        if (phase != Phase::Active) return answerValue(cb, {name, "", "", 0}, core::tr("デバッグ中ではありません"));
        request("setVariable", object({{"variablesReference", reference}, {"name", name}, {"value", value}}),
                [this, name, cb](const rpc::Reply& r) {
                    const json::Value& b = r.result;
                    if (r.ok) return answerValue(cb, {name, b["value"].str(), b["type"].str(), b["variablesReference"].integer()}, "");
                    const std::string error = trimmed(r.error);
                    answerValue(cb, {name, "", "", 0}, error.empty() ? std::string(core::tr("変更できません")) : error);
                });
    }
};

Session::Session(std::filesystem::path adapter, project::LaunchSpec launch,
                 std::map<std::filesystem::path, std::vector<Breakpoint>> breakpoints, core::Post post, Events events)
    : impl_(std::make_shared<Impl>()) {
    impl_->adapter = std::move(adapter);
    impl_->launch = std::move(launch);
    impl_->post = std::move(post);
    impl_->events = std::move(events);
    for (auto& [file, list] : breakpoints) impl_->setBreakpoints(file, std::move(list));
    std::thread([impl = impl_] { impl->run(); }).detach();  // ~Session が finished で待つ
}

Session::~Session() {
    {
        std::lock_guard lock(impl_->postMutex);
        impl_->alive = false;
    }
    impl_->dispatch([impl = impl_.get()] { impl->abandon(); });
    // ふつうは数十 ms で終わる。遅くても画面は待たせず、残りの片付けは裏で続ける
    WaitForSingleObject(impl_->finished, 200);
}

void Session::setBreakpoints(const std::filesystem::path& file, std::vector<Breakpoint> list) {
    impl_->dispatch([impl = impl_.get(), file, list = std::move(list)] { impl->setBreakpoints(file, list); });
}
void Session::resume() {
    impl_->dispatch([impl = impl_.get()] { impl->resume(); });
}
void Session::pause() {
    impl_->dispatch([impl = impl_.get()] { impl->pause(); });
}
void Session::step(Step kind) {
    impl_->dispatch([impl = impl_.get(), kind] { impl->step(kind); });
}
void Session::stop() {
    impl_->dispatch([impl = impl_.get()] { impl->finish(-1, ""); });
}

void Session::threads(std::function<void(std::vector<Thread>)> cb) {
    impl_->query<std::vector<Thread>>("threads", json::Value::makeObject(), wire::threads, std::move(cb));
}
void Session::stack(int threadId, std::function<void(std::vector<Frame>)> cb) {
    impl_->query<std::vector<Frame>>("stackTrace", object({{"threadId", threadId}, {"startFrame", 0}, {"levels", 200}}),
                                     wire::frames, std::move(cb));
}
void Session::scopes(int frameId, std::function<void(std::vector<Scope>)> cb) {
    impl_->query<std::vector<Scope>>("scopes", object({{"frameId", frameId}}), wire::scopes, std::move(cb));
}
void Session::variables(int reference, std::function<void(std::vector<Variable>)> cb) {
    impl_->query<std::vector<Variable>>("variables", object({{"variablesReference", reference}}), wire::variables, std::move(cb));
}
void Session::evaluate(const std::string& expr, int frameId, std::function<void(Variable, std::string)> cb) {
    impl_->dispatch([impl = impl_.get(), expr, frameId, cb = std::move(cb)] { impl->evaluate(expr, expr, frameId, cb); });
}
void Session::setVariable(int reference, const std::string& name, const std::string& value,
                          std::function<void(Variable, std::string)> cb) {
    impl_->dispatch([impl = impl_.get(), reference, name, value, cb = std::move(cb)] { impl->setVariable(reference, name, value, cb); });
}
void Session::disassemble(uint64_t address, int before, int after, std::function<void(std::vector<Instruction>)> cb) {
    before = std::max(before, 0);
    after = std::max(after, 0);
    impl_->query<std::vector<Instruction>>("disassemble",
                                           object({{"memoryReference", wire::formatAddress(address)},
                                                   {"instructionOffset", -before},
                                                   {"instructionCount", before + 1 + after},
                                                   {"resolveSymbols", true}}),
                                           wire::instructions, std::move(cb));
}

}  // namespace dap
