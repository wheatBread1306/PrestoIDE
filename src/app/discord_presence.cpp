#include "app/discord_presence.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>

#include "core/i18n.h"

namespace app {

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kMaxFrameBytes = 1024u * 1024u;
constexpr int kDefaultRetryMs = 15000;
constexpr int kDefaultMinSendMs = 1000;
constexpr int kPollIntervalMs = 200;
constexpr int kStopTimeoutMs = 200;

void appendLe32(std::string& dst, uint32_t v) {
    const char bytes[4] = {
        static_cast<char>(v & 0xFFu),
        static_cast<char>((v >> 8) & 0xFFu),
        static_cast<char>((v >> 16) & 0xFFu),
        static_cast<char>((v >> 24) & 0xFFu),
    };
    dst.append(bytes, 4);
}

uint32_t readLe32(const char* p) {
    return static_cast<uint32_t>(static_cast<unsigned char>(p[0])) |
           (static_cast<uint32_t>(static_cast<unsigned char>(p[1])) << 8) |
           (static_cast<uint32_t>(static_cast<unsigned char>(p[2])) << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(p[3])) << 24);
}

std::wstring readEnvW(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n <= 1) return {};
    std::wstring buf(n, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, buf.data(), n);
    buf.resize(got);
    return buf;
}

int readEnvInt(const wchar_t* name, int fallback, int minVal, int maxVal) {
    const std::wstring s = readEnvW(name);
    if (s.empty()) return fallback;
    try {
        const int v = std::stoi(s);
        return std::clamp(v, minVal, maxVal);
    } catch (...) {
        return fallback;
    }
}

bool writeAll(HANDLE pipe, std::string_view data) {
    size_t offset = 0;
    while (offset < data.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - offset, 65536));
        DWORD written = 0;
        if (!WriteFile(pipe, data.data() + offset, chunk, &written, nullptr) || written == 0) return false;
        offset += written;
    }
    return true;
}

constexpr int kReadyTimeoutMs = 10000;

// 届いた返事の中で、送り方に関わるもの
struct Replies {
    bool ready = false;   // DISPATCH READY。これより前の命令は Discord に捨てられる
    bool rejected = false;  // 命令が ERROR で返った (送り直す)
};

// 届いた返事をあるだけ読む。op 2 (CLOSE) やパイプ切断なら false
bool drainPipe(HANDLE pipe, std::string& readBuf, Replies& replies) {
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) return false;
        if (avail == 0) break;
        char chunk[4096];
        const DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(chunk)));
        DWORD got = 0;
        if (!ReadFile(pipe, chunk, want, &got, nullptr) || got == 0) return false;
        readBuf.append(chunk, got);
        for (;;) {
            DiscordFrame frame;
            size_t consumed = 0;
            const DiscordDecodeStatus st = decodeDiscordFrame(readBuf, frame, consumed);
            if (st == DiscordDecodeStatus::Incomplete) break;
            if (st == DiscordDecodeStatus::Invalid) return false;
            readBuf.erase(0, consumed);
            if (frame.op == kDiscordOpClose) return false;
            if (frame.op == kDiscordOpFrame) {
                std::string evt;
                try {
                    evt = json::parse(frame.payload)["evt"].str();
                } catch (const std::exception&) {
                }
                if (evt == "READY") replies.ready = true;
                else if (evt == "ERROR") replies.rejected = true;
            }
            if (frame.op == kDiscordOpPing) {
                const std::string pong = encodeDiscordFrame(kDiscordOpPong, frame.payload);
                if (!writeAll(pipe, pong)) return false;
            }
        }
    }
    return true;
}

HANDLE tryConnect(const std::wstring& prefix) {
    if (prefix.empty()) return INVALID_HANDLE_VALUE;
    const bool hasDash = prefix.back() == L'-';
    const std::string handshake = encodeDiscordFrame(kDiscordOpHandshake, json::dump(buildDiscordHandshake()));
    for (int i = 0; i < 10; ++i) {
        std::wstring path = prefix;
        if (!hasDash) path.push_back(L'-');
        path += std::to_wstring(i);
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        if (writeAll(h, handshake)) return h;
        CloseHandle(h);
    }
    return INVALID_HANDLE_VALUE;
}

}  // namespace

DiscordMode parseDiscordMode(std::string_view text) {
    if (text == "off") return DiscordMode::Off;
    if (text == "details") return DiscordMode::Details;
    return DiscordMode::App;
}

const char* discordModeName(DiscordMode mode) {
    switch (mode) {
        case DiscordMode::Off: return "off";
        case DiscordMode::App: return "app";
        case DiscordMode::Details: return "details";
    }
    return "app";
}

std::string encodeDiscordFrame(uint32_t op, std::string_view payload) {
    std::string out;
    out.reserve(8 + payload.size());
    appendLe32(out, op);
    appendLe32(out, static_cast<uint32_t>(payload.size()));
    out.append(payload);
    return out;
}

DiscordDecodeStatus decodeDiscordFrame(std::string_view buffer, DiscordFrame& out, size_t& consumed) {
    consumed = 0;
    if (buffer.size() < 8) return DiscordDecodeStatus::Incomplete;
    const uint32_t op = readLe32(buffer.data());
    const uint32_t len = readLe32(buffer.data() + 4);
    if (len > kMaxFrameBytes) return DiscordDecodeStatus::Invalid;
    if (buffer.size() - 8 < len) return DiscordDecodeStatus::Incomplete;
    out.op = op;
    out.payload.assign(buffer.data() + 8, len);
    consumed = 8 + static_cast<size_t>(len);
    return DiscordDecodeStatus::Ok;
}

json::Value buildDiscordHandshake(std::string_view clientId) {
    return json::Value::makeObject().set("v", 1).set("client_id", std::string(clientId));
}

json::Value buildDiscordActivity(DiscordMode mode, std::string_view projectName, std::string_view fileName, int64_t startTimeSec) {
    if (mode == DiscordMode::Off) return json::Value();
    // 名前と、一覧の 1 行目に出すもの (0 = 名前) を明示する。送らないと Discord がウィンドウの題などから名前を付けることがある
    auto activity = json::Value::makeObject().set("name", "PrestoIDE").set("type", 0).set("status_display_type", 0);
    if (mode == DiscordMode::Details) {
        if (!projectName.empty()) activity.set("details", std::string(projectName));
        if (!fileName.empty()) activity.set("state", core::trf("{} を編集中", fileName));
    }
    // details も state も無い活動は Discord に表示されない。プロジェクトもファイルも出さないときは決まった一文を入れる
    if (!activity.find("details") && !activity.find("state")) activity.set("details", core::tr("コードを編集中"));
    auto timestamps = json::Value::makeObject();
    timestamps.set("start", startTimeSec);
    activity.set("timestamps", std::move(timestamps));
    return activity;
}

json::Value buildDiscordSetActivity(uint32_t pid, const json::Value& activity, uint64_t nonce) {
    auto args = json::Value::makeObject();
    args.set("pid", pid).set("activity", activity);
    return json::Value::makeObject()
        .set("cmd", "SET_ACTIVITY")
        .set("args", std::move(args))
        .set("nonce", std::to_string(nonce));
}

int64_t processStartUnixSeconds() {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0;
    const uint64_t ticks = (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    constexpr uint64_t kUnixEpochTicks = 116444736000000000ULL;
    if (ticks <= kUnixEpochTicks) return 0;
    return static_cast<int64_t>((ticks - kUnixEpochTicks) / 10000000ULL);
}

struct DiscordPresence::Shared {
    std::mutex mu;
    std::condition_variable cv;
    std::condition_variable cvDone;

    DiscordMode mode = DiscordMode::App;
    std::string projectName;
    std::string fileName;
    bool dirty = false;
    bool stopping = false;
    bool exited = false;

    bool connected = false;
    json::Value sent;

    std::wstring pipePrefix;
    int retryMs = kDefaultRetryMs;
    int minSendMs = kDefaultMinSendMs;
    int64_t startTimeSec = 0;
    uint32_t pid = 0;

    std::thread worker;

    static void run(std::shared_ptr<Shared> s);
};

void DiscordPresence::Shared::run(std::shared_ptr<Shared> s) {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    std::string readBuf;
    bool hasSent = false;
    bool ready = false;
    auto readyDeadline = Clock::time_point::min();
    std::string lastSentJson;
    uint64_t nonce = 0;
    auto lastSendTime = Clock::time_point::min();
    auto nextConnectTime = Clock::time_point::min();

    const auto disconnect = [&](bool clearSentState) {
        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
        readBuf.clear();
        hasSent = false;
        ready = false;
        lastSentJson.clear();
        std::lock_guard lock(s->mu);
        s->connected = false;
        if (clearSentState) s->sent = json::Value();
    };

    const auto sendClearAndClose = [&] {
        if (pipe != INVALID_HANDLE_VALUE) {
            const std::string payload = json::dump(buildDiscordSetActivity(s->pid, json::Value(), ++nonce));
            writeAll(pipe, encodeDiscordFrame(kDiscordOpFrame, payload));
        }
        disconnect(true);
    };

    for (;;) {
        DiscordMode mode = DiscordMode::Off;
        std::string projectName;
        std::string fileName;
        bool stopping = false;
        {
            std::lock_guard lock(s->mu);
            mode = s->mode;
            projectName = s->projectName;
            fileName = s->fileName;
            stopping = s->stopping;
            s->dirty = false;
        }

        if (stopping) {
            sendClearAndClose();
            std::lock_guard lock(s->mu);
            s->exited = true;
            s->cvDone.notify_all();
            return;
        }

        if (mode == DiscordMode::Off) {
            if (pipe != INVALID_HANDLE_VALUE) {
                sendClearAndClose();
            } else {
                std::lock_guard lock(s->mu);
                s->sent = json::Value();
            }
            std::unique_lock lock(s->mu);
            s->cv.wait(lock, [&] { return s->stopping || s->dirty || s->mode != DiscordMode::Off; });
            continue;
        }

        if (pipe != INVALID_HANDLE_VALUE) {
            Replies r;
            if (!drainPipe(pipe, readBuf, r)) {
                disconnect(false);
                nextConnectTime = Clock::now() + std::chrono::milliseconds(s->retryMs);
            } else {
                if (r.ready) ready = true;
                if (r.rejected) hasSent = false;  // 受け付けられなかったので、同じ内容でも送り直す
                if (!ready && Clock::now() >= readyDeadline) {
                    // READY が来ない。つなぎ直す
                    disconnect(false);
                    nextConnectTime = Clock::now() + std::chrono::milliseconds(s->retryMs);
                }
            }
        }

        if (pipe == INVALID_HANDLE_VALUE && Clock::now() >= nextConnectTime) {
            pipe = tryConnect(s->pipePrefix);
            if (pipe != INVALID_HANDLE_VALUE) {
                readBuf.clear();
                hasSent = false;
                ready = false;
                readyDeadline = Clock::now() + std::chrono::milliseconds(kReadyTimeoutMs);
                lastSentJson.clear();
                lastSendTime = Clock::time_point::min();
                std::lock_guard lock(s->mu);
                s->connected = true;
            } else {
                nextConnectTime = Clock::now() + std::chrono::milliseconds(s->retryMs);
            }
        }

        bool pendingRateLimit = false;
        // 握手の後、READY が届くまでは送らない (それより前の SET_ACTIVITY は Discord に捨てられ、内容が変わるまで出ない)
        if (pipe != INVALID_HANDLE_VALUE && ready) {
            const json::Value activity = buildDiscordActivity(mode, projectName, fileName, s->startTimeSec);
            const std::string activityJson = json::dump(activity);
            if (!hasSent || activityJson != lastSentJson) {
                const auto now = Clock::now();
                const auto minInterval = std::chrono::milliseconds(s->minSendMs);
                if (lastSendTime == Clock::time_point::min() || now - lastSendTime >= minInterval) {
                    const std::string payload = json::dump(buildDiscordSetActivity(s->pid, activity, ++nonce));
                    if (writeAll(pipe, encodeDiscordFrame(kDiscordOpFrame, payload))) {
                        hasSent = true;
                        lastSentJson = activityJson;
                        lastSendTime = Clock::now();
                        {
                            std::lock_guard lock(s->mu);
                            s->sent = activity;
                        }
                        Replies r;
                        if (!drainPipe(pipe, readBuf, r)) {
                            disconnect(false);
                            nextConnectTime = Clock::now() + std::chrono::milliseconds(s->retryMs);
                        } else if (r.rejected) {
                            hasSent = false;
                        }
                    } else {
                        disconnect(false);
                        nextConnectTime = Clock::now() + std::chrono::milliseconds(s->retryMs);
                    }
                } else {
                    pendingRateLimit = true;
                }
            }
        }

        std::unique_lock lock(s->mu);
        if (s->stopping || s->dirty) continue;
        if (pipe == INVALID_HANDLE_VALUE) {
            s->cv.wait_until(lock, nextConnectTime, [&] { return s->stopping || s->dirty; });
        } else if (pendingRateLimit) {
            const auto nextSend = lastSendTime + std::chrono::milliseconds(s->minSendMs);
            s->cv.wait_until(lock, nextSend, [&] { return s->stopping || s->dirty; });
        } else {
            s->cv.wait_for(lock, std::chrono::milliseconds(kPollIntervalMs), [&] { return s->stopping || s->dirty; });
        }
    }
}

DiscordPresence::DiscordPresence() : shared_(std::make_shared<Shared>()) {}

DiscordPresence::~DiscordPresence() { stop(); }

void DiscordPresence::start(DiscordMode mode, std::string projectName, std::string fileName) {
    if (started_) return;
    started_ = true;

    const bool isTest = GetEnvironmentVariableW(L"CPP_EDITOR_TEST", nullptr, 0) > 0;
    std::wstring pipePrefix;
    int retryMs = kDefaultRetryMs;
    int minSendMs = kDefaultMinSendMs;
    if (isTest) {
        // テスト中は CPP_EDITOR_DISCORD_PIPE が指定されたときだけ接続する (本物の Discord にはつながない)
        pipePrefix = readEnvW(L"CPP_EDITOR_DISCORD_PIPE");
        retryMs = readEnvInt(L"CPP_EDITOR_DISCORD_RETRY_MS", kDefaultRetryMs, 50, 60000);
        minSendMs = readEnvInt(L"CPP_EDITOR_DISCORD_MIN_INTERVAL_MS", kDefaultMinSendMs, 50, 10000);
    } else {
        pipePrefix = L"\\\\.\\pipe\\discord-ipc-";
    }

    {
        std::lock_guard lock(shared_->mu);
        shared_->mode = mode;
        shared_->projectName = std::move(projectName);
        shared_->fileName = std::move(fileName);
        shared_->pipePrefix = std::move(pipePrefix);
        shared_->retryMs = retryMs;
        shared_->minSendMs = minSendMs;
        shared_->startTimeSec = processStartUnixSeconds();
        shared_->pid = GetCurrentProcessId();
        shared_->dirty = true;
    }

    if (shared_->pipePrefix.empty()) return;

    shared_->worker = std::thread(Shared::run, shared_);
}

void DiscordPresence::update(DiscordMode mode, std::string projectName, std::string fileName) {
    {
        std::lock_guard lock(shared_->mu);
        if (shared_->mode == mode && shared_->projectName == projectName && shared_->fileName == fileName) return;
        shared_->mode = mode;
        shared_->projectName = std::move(projectName);
        shared_->fileName = std::move(fileName);
        shared_->dirty = true;
    }
    shared_->cv.notify_one();
}

void DiscordPresence::stop() {
    if (!shared_) return;
    std::thread worker;
    {
        std::lock_guard lock(shared_->mu);
        if (shared_->stopping) return;
        shared_->stopping = true;
        worker = std::move(shared_->worker);
    }
    shared_->cv.notify_all();
    if (!worker.joinable()) return;

    bool exited = false;
    {
        std::unique_lock lock(shared_->mu);
        exited = shared_->cvDone.wait_for(lock, std::chrono::milliseconds(kStopTimeoutMs), [&] { return shared_->exited; });
    }
    if (exited) {
        worker.join();
    } else {
        CancelSynchronousIo(worker.native_handle());
        worker.detach();
    }
}

DiscordSnapshot DiscordPresence::snapshot() const {
    std::lock_guard lock(shared_->mu);
    return {shared_->mode, shared_->connected, shared_->sent};
}

}  // namespace app
