// 一般の DAP アダプター用セッション (stdio / TCP、startDebugging の子セッション対応)
#include "dap/generic_session.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "dap/wire.h"
#include "rpc/channel.h"

namespace dap {

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

constexpr auto kConnectLimit = 10s;
constexpr auto kRequestLimit = 30s;
constexpr auto kStopLimit = 2s;
constexpr size_t kMaxChildren = 128;  // startDebugging でつなぐ子の数。アダプターが送り続けてもスレッドを増やし続けない

json::Value object(std::initializer_list<std::pair<std::string_view, json::Value>> members) {
    json::Value v = json::Value::makeObject();
    for (const auto& [key, value] : members) v.set(key, value);
    return v;
}

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

SOCKET connectLoopback(int port, HANDLE stopEvent, Clock::duration limit) {
    const auto deadline = Clock::now() + limit;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<u_short>(port));

    while (Clock::now() < deadline) {
        if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) return INVALID_SOCKET;
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s != INVALID_SOCKET) {
            if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0) return s;
            closesocket(s);
        }
        if (WaitForSingleObject(stopEvent, 100) == WAIT_OBJECT_0) return INVALID_SOCKET;
    }
    return INVALID_SOCKET;
}

}  // namespace

int freeTcpPort() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int port = 0;
    if (s != INVALID_SOCKET) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0) {
            int len = sizeof(addr);
            if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0) port = ntohs(addr.sin_port);
        }
        closesocket(s);
    }
    WSACleanup();
    return port;
}

struct GenericSession::Impl : std::enable_shared_from_this<Impl> {
    // js-debug は親と子のつながりの両方に送る。親の答えは未確認のままなので、つながりごとに持って合わせる
    struct Answer {
        std::vector<int> ids;
        std::vector<BreakpointStatus> status;
        int generation = 0;
    };
    struct FileBreakpoints {
        fs::path path;
        std::vector<Breakpoint> list;
        std::map<int, Answer> answers;  // つながりの id ごと
        int generation = 0;
        // 行ごとに、確認済みのつながりがあればそれを、なければ一番新しいつながりの答えを使う
        std::vector<BreakpointStatus> merged() const {
            std::vector<BreakpointStatus> out;
            for (size_t i = 0; i < list.size(); ++i) {
                const BreakpointStatus* pick = nullptr;
                for (auto it = answers.rbegin(); it != answers.rend(); ++it) {
                    if (i >= it->second.status.size()) continue;
                    const BreakpointStatus& s = it->second.status[i];
                    if (!pick) pick = &s;
                    if (s.verified) {
                        pick = &s;
                        break;
                    }
                }
                out.push_back(pick ? *pick : BreakpointStatus{list[i].line, list[i].line, false, ""});
            }
            return out;
        }
    };

    struct Conn {
        int id = 0;
        bool isParent = false;
        bool configured = false;
        std::atomic<bool> closed{false};
        std::mutex writeMutex;
        SOCKET sock = INVALID_SOCKET;
        std::unique_ptr<rpc::Channel> channel;
        std::thread recvThread;
    };

    GenericOptions opts;
    core::Post post;
    Events events;
    bool winsock = false;
    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    std::mutex postMutex;
    std::atomic<bool> alive{true};

    std::mutex stateMutex;
    std::unique_ptr<core::Process> process;
    std::vector<std::shared_ptr<Conn>> conns;
    std::shared_ptr<Conn> parentConn;
    std::shared_ptr<Conn> activeConn;
    std::vector<std::thread> retiredThreads;
    int nextConnId = 0;
    std::map<std::wstring, FileBreakpoints> files;
    std::string carry[2];
    int lastThread = 0;
    std::optional<int> exitCode;
    bool ended = false;
    bool stopping = false;
    bool launchedNotified = false;

    std::mutex workerMutex;
    std::condition_variable workerCv;
    std::deque<std::function<void()>> workerTasks;
    bool workerStop = false;
    std::thread workerThread;

    Impl(GenericOptions o, std::map<std::filesystem::path, std::vector<Breakpoint>> breakpoints, core::Post p, Events e)
        : opts(std::move(o)), post(std::move(p)), events(std::move(e)) {
        WSADATA wsa{};
        winsock = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
        for (auto& [file, list] : breakpoints) {
            const std::wstring key = core::pathKey(file);
            FileBreakpoints& f = files[key];
            if (f.path.empty()) f.path = file;
            f.list = std::move(list);
        }
    }

    ~Impl() {
        if (stopEvent) CloseHandle(stopEvent);
        if (winsock) WSACleanup();
    }

    void start() {
        workerThread = std::thread([this] { workerLoop(); });
        enqueueWorker([this] { startAdapter(); });
    }

    void enqueueWorker(std::function<void()> task) {
        {
            std::lock_guard lock(workerMutex);
            if (workerStop) return;
            workerTasks.push_back(std::move(task));
        }
        workerCv.notify_one();
    }

    void workerLoop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(workerMutex);
                workerCv.wait(lock, [this] { return workerStop || !workerTasks.empty(); });
                if (workerStop && workerTasks.empty()) return;
                task = std::move(workerTasks.front());
                workerTasks.pop_front();
            }
            if (task) task();
        }
    }

    void emit(core::Task f) {
        std::lock_guard lock(postMutex);
        if (!alive) return;
        post([self = shared_from_this(), f = std::move(f)] {
            if (self->alive) f();
        });
    }

    void output(std::string category, std::string text) {
        if (text.empty() || !events.onOutput) return;
        emit([this, category = std::move(category), text = std::move(text)] { events.onOutput(category, text); });
    }

    void console(std::string text) { output("console", std::move(text)); }

    void processStream(int stream, std::string_view bytes) {
        std::string ready;
        {
            std::lock_guard lock(stateMutex);
            std::string all = std::exchange(carry[stream], {});
            all += bytes;
            if (const size_t tail = wire::incompleteTail(all)) {
                carry[stream] = all.substr(all.size() - tail);
                all.resize(all.size() - tail);
            }
            ready = std::move(all);
        }
        if (!ready.empty()) output("console", core::ensureUtf8(ready));
    }

    void flushProcessStreams() {
        std::string rest[2];
        {
            std::lock_guard lock(stateMutex);
            for (int i = 0; i < 2; ++i) rest[i] = std::exchange(carry[i], {});
        }
        for (int i = 0; i < 2; ++i)
            if (!rest[i].empty()) output("console", core::ensureUtf8(rest[i]));
    }

    void startAdapter() {
        core::ProcessOptions po;
        po.exe = opts.exe;
        po.args = opts.args;
        po.cwd = opts.cwd;
        if (!opts.env.empty()) po.env = &opts.env;

        std::string startError;
        auto proc = core::Process::start(
            po,
            [this](std::string_view bytes) {
                if (opts.tcp) {
                    processStream(0, bytes);
                    return;
                }
                std::shared_ptr<Conn> parent;
                {
                    std::lock_guard lock(stateMutex);
                    parent = parentConn;
                }
                if (parent && parent->channel && !parent->closed) parent->channel->receive(bytes);
            },
            [this](std::string_view bytes) { processStream(1, bytes); },
            [this](int) {
                flushProcessStreams();
                endSession(-1, core::trf("{} が終了しました", opts.name));
            },
            &startError);

        if (!proc) {
            endSession(-1, core::trf("{} を起動できません: {}", opts.name, startError));
            return;
        }

        {
            std::lock_guard lock(stateMutex);
            if (ended || stopping) {
                // 起動中に破棄された
            } else {
                process = std::move(proc);
            }
        }
        if (proc) {
            proc->kill();
            proc.reset();
            return;
        }

        SOCKET sock = INVALID_SOCKET;
        if (opts.tcp) {
            sock = connectLoopback(opts.port, stopEvent, kConnectLimit);
            if (sock == INVALID_SOCKET) {
                bool wasStopping = false;
                {
                    std::lock_guard lock(stateMutex);
                    wasStopping = stopping || ended;
                }
                if (!wasStopping) endSession(-1, core::trf("{} に接続できません", opts.name));
                return;
            }
        }

        auto conn = createConn(true, sock);
        if (!conn) {
            if (sock != INVALID_SOCKET) closesocket(sock);
            return;
        }

        const std::string requestName = opts.launch["request"].str() == "attach" ? "attach" : "launch";
        initializeConn(conn, requestName, opts.launch);
    }

    std::shared_ptr<Conn> createConn(bool isParent, SOCKET sock) {
        auto conn = std::make_shared<Conn>();
        conn->isParent = isParent;
        conn->sock = sock;

        rpc::Handlers h;
        h.onEvent = [this, weak = std::weak_ptr<Conn>(conn)](const std::string& name, const json::Value& body) {
            if (auto c = weak.lock()) onEvent(c, name, body);
        };
        h.onRequest = [this, weak = std::weak_ptr<Conn>(conn)](const std::string& name, const json::Value& body) -> json::Value {
            if (name == "startDebugging") {
                const json::Value config = body["configuration"];
                const std::string req = body["request"].str() == "attach" ? "attach" : "launch";
                enqueueWorker([this, config, req] { startChildConn(req, config); });
                return json::Value::makeObject();
            }
            throw std::runtime_error(core::tr("対応していない要求です"));
        };
        h.onBroken = [this, weak = std::weak_ptr<Conn>(conn)](std::string reason) {
            auto c = weak.lock();
            if (!c || c->closed) return;
            if (c->isParent) {
                endSession(-1, core::trf("{} の応答が壊れています: {}", opts.name, reason));
            } else {
                console(core::trf("{} の応答が壊れています: {}", opts.name, reason) + "\n");
                closeChildConn(c);
            }
        };

        auto write = [this, weak = std::weak_ptr<Conn>(conn)](std::string_view bytes) -> bool {
            auto c = weak.lock();
            if (!c || c->closed) return false;
            std::lock_guard lock(c->writeMutex);
            if (c->closed) return false;
            if (opts.tcp) {
                if (c->sock == INVALID_SOCKET) return false;
                size_t sent = 0;
                while (sent < bytes.size()) {
                    const int chunk = static_cast<int>(std::min<size_t>(bytes.size() - sent, 65536));
                    const int n = send(c->sock, bytes.data() + sent, chunk, 0);
                    if (n <= 0) return false;
                    sent += static_cast<size_t>(n);
                }
                return true;
            }
            std::lock_guard procLock(stateMutex);
            return process && process->write(bytes);
        };

        conn->channel = std::make_unique<rpc::Channel>(rpc::Dialect::Dap, std::move(write), std::move(h));

        std::lock_guard lock(stateMutex);
        if (ended || stopping) return nullptr;
        conn->id = nextConnId++;
        conns.push_back(conn);
        if (isParent) parentConn = conn;
        activeConn = conn;
        // すぐ閉じられても closeChildConn が取りこぼさないように、ロックの中で始める
        if (opts.tcp && sock != INVALID_SOCKET) {
            conn->recvThread = std::thread([this, conn] { recvLoop(conn); });
        }
        return conn;
    }

    void recvLoop(std::shared_ptr<Conn> conn) {
        char buf[16384];
        for (;;) {
            const int n = recv(conn->sock, buf, sizeof(buf), 0);
            if (n <= 0) break;
            if (conn->closed) break;
            conn->channel->receive(std::string_view(buf, static_cast<size_t>(n)));
        }
        if (conn->closed) return;
        if (conn->isParent) {
            endSession(-1, core::trf("{} が終了しました", opts.name));
        } else {
            closeChildConn(conn);
        }
    }

    void startChildConn(std::string req, json::Value config) {
        if (!opts.tcp) {
            console(std::string(core::tr("子デバッガーは TCP 接続でのみ使えます")) + "\n");
            return;
        }
        bool tooMany = false;
        {
            std::lock_guard lock(stateMutex);
            if (ended || stopping) return;
            tooMany = conns.size() > kMaxChildren;
        }
        if (tooMany) {
            console(core::trf("子デバッガーが多すぎるので、これ以上はつなぎません (上限 {})", kMaxChildren) + "\n");
            return;
        }
        const SOCKET sock = connectLoopback(opts.port, stopEvent, kConnectLimit);
        if (sock == INVALID_SOCKET) {
            bool wasStopping = false;
            {
                std::lock_guard lock(stateMutex);
                wasStopping = stopping || ended;
            }
            if (!wasStopping) console(core::trf("{} に接続できません", opts.name) + "\n");
            return;
        }
        auto conn = createConn(false, sock);
        if (!conn) {
            closesocket(sock);
            return;
        }
        initializeConn(conn, req, config);
    }

    void initializeConn(std::shared_ptr<Conn> conn, std::string launchRequest, json::Value launchArgs) {
        json::Value initArgs = object({
            {"clientID", "PrestoIDE"},
            {"adapterID", opts.adapterId},
            {"linesStartAt1", true},
            {"columnsStartAt1", true},
            {"pathFormat", "path"},
            {"supportsVariableType", true},
            {"supportsRunInTerminalRequest", false},
            {"supportsStartDebuggingRequest", true},
        });
        conn->channel->request("initialize", std::move(initArgs), kRequestLimit,
                               [this, conn, launchRequest = std::move(launchRequest), launchArgs = std::move(launchArgs)](const rpc::Reply& r) {
                                   if (!r.ok) {
                                       if (conn->isParent) endSession(-1, trimmed(r.error));
                                       else closeChildConn(conn);
                                       return;
                                   }
                                   if (conn->closed) return;
                                   conn->channel->request(launchRequest, launchArgs, kRequestLimit, [this, conn](const rpc::Reply& lr) {
                                       if (!lr.ok && conn->isParent) endSession(-1, trimmed(lr.error));
                                   });
                               });
    }

    void onEvent(const std::shared_ptr<Conn>& conn, const std::string& name, const json::Value& body) {
        if (name == "initialized") {
            std::vector<std::wstring> keys;
            {
                std::lock_guard lock(stateMutex);
                if (ended) return;
                for (const auto& [key, _] : files) keys.push_back(key);
            }
            for (const auto& key : keys) sendBreakpointsToConn(conn, key);
            conn->channel->request("setExceptionBreakpoints", object({{"filters", json::Value::makeArray()}}), kRequestLimit,
                                   [](const rpc::Reply&) {});
            conn->channel->request("configurationDone", json::Value(), kRequestLimit, [this, conn](const rpc::Reply& r) {
                if (!r.ok) return;
                bool notifyLaunched = false;
                {
                    std::lock_guard lock(stateMutex);
                    if (ended) return;
                    conn->configured = true;
                    if (!launchedNotified) {
                        launchedNotified = true;
                        notifyLaunched = true;
                    }
                }
                if (notifyLaunched && events.onLaunched) emit([this] { events.onLaunched(); });
            });
        } else if (name == "stopped") {
            Stopped s;
            s.threadId = body["threadId"].integer(0);
            s.reason = body["reason"].str();
            s.description = body["description"].str();
            if (s.description.empty()) s.description = body["text"].str();
            {
                std::lock_guard lock(stateMutex);
                if (ended) return;
                if (s.threadId != 0) lastThread = s.threadId;
                activeConn = conn;
            }
            if (events.onStopped) emit([this, s = std::move(s)] { events.onStopped(s); });
        } else if (name == "continued") {
            if (events.onContinued) emit([this] { events.onContinued(); });
        } else if (name == "output") {
            const std::string cat = body["category"].str();
            if (cat == "telemetry") return;
            const std::string mapped = (cat == "stdout" || cat == "stderr") ? cat : "console";
            output(mapped, body["output"].str());
        } else if (name == "breakpoint") {
            updateBreakpoint(body["breakpoint"]);
        } else if (name == "exited") {
            std::lock_guard lock(stateMutex);
            exitCode = wire::toExitCode(body["exitCode"].num(-1));
        } else if (name == "terminated") {
            if (conn->isParent) {
                int code = 0;
                {
                    std::lock_guard lock(stateMutex);
                    code = exitCode.value_or(0);
                }
                endSession(code, "");
            } else {
                closeChildConn(conn);
            }
        }
    }

    void closeConnSocket(const std::shared_ptr<Conn>& conn) {
        conn->closed = true;
        std::lock_guard lock(conn->writeMutex);
        if (conn->sock != INVALID_SOCKET) {
            ::shutdown(conn->sock, SD_BOTH);
            closesocket(conn->sock);
            conn->sock = INVALID_SOCKET;
        }
    }

    void closeChildConn(const std::shared_ptr<Conn>& conn) {
        closeConnSocket(conn);
        {
            std::lock_guard lock(stateMutex);
            const auto it = std::find(conns.begin(), conns.end(), conn);
            if (it != conns.end()) {
                conns.erase(it);
                // shutdown() が先に conns を引き取っていたら、スレッドはそちらで待つ (ここで移すと待つ人がいなくなる)
                if (conn->recvThread.joinable()) retiredThreads.push_back(std::move(conn->recvThread));
            }
            for (auto& [key, f] : files) f.answers.erase(conn->id);  // 閉じた子の答えで「確認済み」を残さない
            if (activeConn == conn) {
                std::shared_ptr<Conn> fallback = parentConn;
                for (auto rit = conns.rbegin(); rit != conns.rend(); ++rit) {
                    if (!(*rit)->isParent && !(*rit)->closed) {
                        fallback = *rit;
                        break;
                    }
                }
                activeConn = fallback;
            }
        }
        if (conn->channel) conn->channel->close(core::tr("接続が切れました"));
    }

    void endSession(int code, std::string error) {
        std::vector<std::shared_ptr<Conn>> toClose;
        {
            std::lock_guard lock(stateMutex);
            if (ended) return;
            ended = true;
            toClose = conns;
        }
        SetEvent(stopEvent);
        for (const auto& c : toClose) closeConnSocket(c);
        if (events.onEnded) {
            emit([this, code, error = std::move(error)] { events.onEnded(code, error); });
        }
    }

    // ---- ブレークポイント ----

    static BreakpointStatus toStatus(int requested, const json::Value& b) {
        BreakpointStatus s;
        s.requestedLine = requested;
        s.actualLine = b["line"].integer(requested);
        s.message = b["message"].str();
        s.verified = b["verified"].truthy();
        return s;
    }

    void setBreakpoints(const fs::path& file, std::vector<Breakpoint> list) {
        std::wstring key = core::pathKey(file);
        std::vector<std::shared_ptr<Conn>> targets;
        {
            std::lock_guard lock(stateMutex);
            if (ended) return;
            FileBreakpoints& f = files[key];
            if (f.path.empty()) f.path = file;
            f.list = std::move(list);
            for (const auto& c : conns) {
                if (c->configured && !c->closed) targets.push_back(c);
            }
        }
        for (const auto& c : targets) sendBreakpointsToConn(c, key);
    }

    void sendBreakpointsToConn(const std::shared_ptr<Conn>& conn, const std::wstring& key) {
        fs::path path;
        int generation = 0;
        json::Value list = json::Value::makeArray();
        {
            std::lock_guard lock(stateMutex);
            if (ended) return;
            FileBreakpoints& f = files[key];
            path = f.path;
            generation = ++f.generation;
            f.answers[conn->id].generation = generation;
            for (const auto& b : f.list) {
                json::Value item = object({{"line", b.line}});
                if (!b.condition.empty()) item.set("condition", b.condition);
                list.push(std::move(item));
            }
        }
        conn->channel->request(
            "setBreakpoints", object({{"source", object({{"path", core::pathUtf8(path)}})}, {"breakpoints", std::move(list)}}),
            kRequestLimit, [this, key, generation, connId = conn->id](const rpc::Reply& r) {
                fs::path emitPath;
                std::vector<BreakpointStatus> emitStatus;
                {
                    std::lock_guard lock(stateMutex);
                    if (ended) return;
                    FileBreakpoints& target = files[key];
                    Answer& mine = target.answers[connId];
                    if (mine.generation != generation) return;  // このつながりに、もっと新しい一覧を送った
                    mine.ids.clear();
                    mine.status.clear();
                    const auto& answers = r.result["breakpoints"].array;
                    for (size_t i = 0; i < target.list.size(); ++i) {
                        const json::Value& a = i < answers.size() ? answers[i] : json::Value::kNull;
                        mine.ids.push_back(a["id"].integer(-1));
                        mine.status.push_back(toStatus(target.list[i].line, a));
                        if (!r.ok) mine.status.back().message = trimmed(r.error);
                    }
                    emitPath = target.path;
                    emitStatus = target.merged();
                }
                if (events.onBreakpoints) {
                    emit([this, emitPath = std::move(emitPath), emitStatus = std::move(emitStatus)] {
                        events.onBreakpoints(emitPath, emitStatus);
                    });
                }
            });
    }

    void updateBreakpoint(const json::Value& b) {
        const int id = b["id"].integer(-1);
        if (id < 0) return;
        fs::path emitPath;
        std::vector<BreakpointStatus> emitStatus;
        bool found = false;
        {
            std::lock_guard lock(stateMutex);
            if (ended) return;
            for (auto& [key, f] : files) {
                for (auto& [connId, ans] : f.answers) {
                    const auto it = std::find(ans.ids.begin(), ans.ids.end(), id);
                    if (it == ans.ids.end()) continue;
                    const size_t i = static_cast<size_t>(it - ans.ids.begin());
                    if (i < ans.status.size()) {
                        ans.status[i] = toStatus(ans.status[i].requestedLine, b);
                        emitPath = f.path;
                        emitStatus = f.merged();
                        found = true;
                    }
                    break;
                }
                if (found) break;
            }
        }
        if (found && events.onBreakpoints) {
            emit([this, emitPath = std::move(emitPath), emitStatus = std::move(emitStatus)] {
                events.onBreakpoints(emitPath, emitStatus);
            });
        }
    }

    // ---- 制御・問い合わせ ----

    std::pair<std::shared_ptr<Conn>, int> currentTarget() {
        std::lock_guard lock(stateMutex);
        if (ended) return {{}, 0};
        auto c = activeConn ? activeConn : parentConn;
        if (!c || c->closed) return {{}, 0};
        return {c, lastThread};
    }

    void resume() {
        const auto [conn, threadId] = currentTarget();
        if (!conn) return;
        conn->channel->request("continue", object({{"threadId", threadId}}), kRequestLimit, [this](const rpc::Reply& r) {
            if (!r.ok) console(core::trf("続行できません: {}\n", trimmed(r.error)));
        });
    }

    void pause() {
        const auto [conn, threadId] = currentTarget();
        if (!conn) return;
        conn->channel->request("pause", object({{"threadId", threadId}}), kRequestLimit, [this](const rpc::Reply& r) {
            if (!r.ok) console(core::trf("一時停止できません: {}\n", trimmed(r.error)));
        });
    }

    void step(Step kind) {
        const auto [conn, threadId] = currentTarget();
        if (!conn) return;
        const char* cmd = "next";
        switch (kind) {
            case Step::Over:
            case Step::InstructionOver: cmd = "next"; break;
            case Step::Into:
            case Step::InstructionInto: cmd = "stepIn"; break;
            case Step::Out: cmd = "stepOut"; break;
        }
        conn->channel->request(cmd, object({{"threadId", threadId}}), kRequestLimit, [this](const rpc::Reply& r) {
            if (!r.ok) console(core::trf("進められません: {}\n", trimmed(r.error)));
        });
    }

    void stop() {
        std::shared_ptr<Conn> parent;
        {
            std::lock_guard lock(stateMutex);
            if (ended || stopping) return;
            stopping = true;
            parent = parentConn;
        }
        if (!parent || parent->closed || !parent->channel) {
            std::unique_ptr<core::Process> proc;
            {
                std::lock_guard lock(stateMutex);
                proc = std::move(process);
            }
            if (proc) proc->kill();
            endSession(-1, "");
            return;
        }
        parent->channel->request("disconnect", object({{"terminateDebuggee", true}}), kStopLimit, [this](const rpc::Reply&) {
            int code = -1;
            {
                std::lock_guard lock(stateMutex);
                code = exitCode.value_or(-1);
            }
            endSession(code, "");
        });
        enqueueWorker([this] {
            if (WaitForSingleObject(stopEvent, static_cast<DWORD>(kStopLimit.count())) == WAIT_TIMEOUT) {
                std::unique_ptr<core::Process> proc;
                {
                    std::lock_guard lock(stateMutex);
                    if (ended) return;
                    proc = std::move(process);
                }
                if (proc) proc->kill();
                endSession(-1, "");
            }
        });
    }

    template <class T>
    void query(std::string command, json::Value arguments, T (*convert)(const json::Value&), std::function<void(T)> cb) {
        const auto answer = [this, cb = std::move(cb)](T value) {
            emit([cb, value = std::move(value)] { cb(value); });
        };
        const auto [conn, _] = currentTarget();
        if (!conn) return answer({});
        conn->channel->request(command, std::move(arguments), kRequestLimit,
                               [convert, answer](const rpc::Reply& r) { answer(r.ok ? convert(r.result) : T{}); });
    }

    void answerValue(std::function<void(Variable, std::string)> cb, Variable v, std::string error) {
        emit([cb = std::move(cb), v = std::move(v), error = std::move(error)] { cb(v, error); });
    }

    void evaluate(const std::string& expr, int frameId, std::function<void(Variable, std::string)> cb) {
        const auto [conn, _] = currentTarget();
        if (!conn) return answerValue(std::move(cb), {expr, "", "", 0}, core::tr("デバッグ中ではありません"));
        json::Value args = object({{"expression", expr}, {"context", "watch"}});
        if (frameId) args.set("frameId", frameId);
        conn->channel->request("evaluate", std::move(args), kRequestLimit, [this, expr, cb = std::move(cb)](const rpc::Reply& r) {
            const json::Value& b = r.result;
            if (r.ok) {
                return answerValue(cb, {expr, b["result"].str(), b["type"].str(), b["variablesReference"].integer()}, "");
            }
            const std::string error = trimmed(r.error);
            answerValue(cb, {expr, "", "", 0}, error.empty() ? std::string(core::tr("評価できません")) : error);
        });
    }

    void setVariable(int reference, const std::string& name, const std::string& value,
                     std::function<void(Variable, std::string)> cb) {
        const auto [conn, _] = currentTarget();
        if (!conn) return answerValue(std::move(cb), {name, "", "", 0}, core::tr("デバッグ中ではありません"));
        conn->channel->request("setVariable", object({{"variablesReference", reference}, {"name", name}, {"value", value}}),
                               kRequestLimit, [this, name, cb = std::move(cb)](const rpc::Reply& r) {
                                   const json::Value& b = r.result;
                                   if (r.ok) {
                                       return answerValue(cb, {name, b["value"].str(), b["type"].str(), b["variablesReference"].integer()}, "");
                                   }
                                   const std::string error = trimmed(r.error);
                                   answerValue(cb, {name, "", "", 0}, error.empty() ? std::string(core::tr("変更できません")) : error);
                               });
    }

    void shutdown() {
        {
            std::lock_guard lock(postMutex);
            alive = false;
        }
        std::vector<std::shared_ptr<Conn>> allConns;
        std::vector<std::thread> retired;
        std::unique_ptr<core::Process> proc;
        {
            std::lock_guard lock(stateMutex);
            stopping = true;
            ended = true;
            allConns = std::move(conns);
            retired = std::move(retiredThreads);
            parentConn.reset();
            activeConn.reset();
            proc = std::move(process);
        }
        {
            std::lock_guard lock(workerMutex);
            workerStop = true;
            workerTasks.clear();
        }
        SetEvent(stopEvent);
        workerCv.notify_all();

        for (const auto& c : allConns) closeConnSocket(c);
        if (proc) {
            proc->kill();
            proc.reset();
        }
        if (workerThread.joinable()) workerThread.join();
        for (auto& t : retired)
            if (t.joinable()) t.join();
        for (const auto& c : allConns)
            if (c->recvThread.joinable()) c->recvThread.join();
        for (const auto& c : allConns) c->channel.reset();
    }
};

GenericSession::GenericSession(GenericOptions o, std::map<std::filesystem::path, std::vector<Breakpoint>> breakpoints,
                               core::Post post, Events events)
    : impl_(std::make_shared<Impl>(std::move(o), std::move(breakpoints), std::move(post), std::move(events))) {
    impl_->start();
}

GenericSession::~GenericSession() { impl_->shutdown(); }

void GenericSession::setBreakpoints(const std::filesystem::path& file, std::vector<Breakpoint> list) {
    impl_->setBreakpoints(file, std::move(list));
}
void GenericSession::resume() { impl_->resume(); }
void GenericSession::pause() { impl_->pause(); }
void GenericSession::step(Step kind) { impl_->step(kind); }
void GenericSession::stop() { impl_->stop(); }

void GenericSession::threads(std::function<void(std::vector<Thread>)> cb) {
    impl_->query<std::vector<Thread>>("threads", json::Value::makeObject(), wire::threads, std::move(cb));
}
void GenericSession::stack(int threadId, std::function<void(std::vector<Frame>)> cb) {
    impl_->query<std::vector<Frame>>("stackTrace", object({{"threadId", threadId}, {"startFrame", 0}, {"levels", 200}}),
                                     wire::frames, std::move(cb));
}
void GenericSession::scopes(int frameId, std::function<void(std::vector<Scope>)> cb) {
    impl_->query<std::vector<Scope>>("scopes", object({{"frameId", frameId}}), wire::scopes, std::move(cb));
}
void GenericSession::variables(int reference, std::function<void(std::vector<Variable>)> cb) {
    impl_->query<std::vector<Variable>>("variables", object({{"variablesReference", reference}}), wire::variables, std::move(cb));
}
void GenericSession::evaluate(const std::string& expr, int frameId, std::function<void(Variable, std::string)> cb) {
    impl_->evaluate(expr, frameId, std::move(cb));
}
void GenericSession::setVariable(int reference, const std::string& name, const std::string& value,
                                 std::function<void(Variable, std::string)> cb) {
    impl_->setVariable(reference, name, value, std::move(cb));
}
void GenericSession::disassemble(uint64_t, int, int, std::function<void(std::vector<Instruction>)> cb) {
    impl_->emit([cb = std::move(cb)] { cb({}); });
}

}  // namespace dap
