// PrestoIDE プラグイン SDK: 子プロセス。すべて 1 つの Job Object に入れるので、自分が強制終了されても子は残らない。
// 窓は出さず、子へ引き継ぐハンドルは標準入出力だけ。バッチは cmd.exe の規則で引用する (launcher/batch.h)
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "launcher/batch.h"
#include "presto_text.h"

namespace presto {

struct ProcessOptions {
    std::filesystem::path exe;  // 絶対パス
    std::vector<std::wstring> args;
    std::filesystem::path cwd;  // 空なら自分と同じ
    bool mergeStderr = false;   // true なら標準エラーも onStdout に届く
    size_t maxOutput = SIZE_MAX;  // run() が溜める 1 つの出力の上限。超えた分は捨てる
};

namespace detail {

namespace fs = std::filesystem;

constexpr DWORD kPipeBytes = 64 * 1024;
constexpr ULONGLONG kGraceMs = 100;  // 本体が終わった後も、パイプを握っている孫の出力を待つ時間

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) : h_(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    Handle(Handle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
    Handle& operator=(Handle&& o) noexcept {
        std::swap(h_, o.h_);
        return *this;
    }
    ~Handle() { reset(); }
    void reset() {
        if (h_) CloseHandle(std::exchange(h_, nullptr));
    }
    HANDLE get() const { return h_; }
    explicit operator bool() const { return h_ != nullptr; }

private:
    HANDLE h_ = nullptr;
};

inline std::string errorText(DWORD code) {
    return ensureUtf8(std::system_category().message(static_cast<int>(code))) + " (" + std::to_string(code) + ")";
}

inline Handle makeEvent() { return Handle(CreateEventW(nullptr, TRUE, FALSE, nullptr)); }

inline HANDLE jobObject() {
    static const HANDLE job = [] {
        HANDLE h = CreateJobObjectW(nullptr, nullptr);
        if (h) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(h, JobObjectExtendedLimitInformation, &info, sizeof info);
        }
        return h;  // 閉じない。自分が終わるときに OS が閉じて、子も終わる
    }();
    return job;
}

// 匿名パイプは非同期にできないので、名前付きパイプで作る。parent は非同期、child は同期で継承可能。
// 成功なら 0、失敗なら Win32 のエラー番号
inline DWORD makePipe(bool childReads, Handle& parent, Handle& child) {
    static std::atomic<unsigned> counter{0};
    LARGE_INTEGER tick{};
    QueryPerformanceCounter(&tick);
    const std::wstring name = L"\\\\.\\pipe\\presto-plugin-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                              std::to_wstring(++counter) + L"-" + std::to_wstring(tick.QuadPart);
    const DWORD direction = childReads ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND;
    parent = Handle(CreateNamedPipeW(name.c_str(), direction | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                     PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                                     kPipeBytes, kPipeBytes, 0, nullptr));
    if (!parent) return GetLastError();
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    const DWORD access = childReads ? GENERIC_READ | FILE_WRITE_ATTRIBUTES : GENERIC_WRITE | FILE_READ_ATTRIBUTES;
    child = Handle(CreateFileW(name.c_str(), access, 0, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    return child ? 0 : GetLastError();
}

inline bool isBatch(const fs::path& exe) {
    // Windows は末尾の '.' と空白を無視して開くので、"a.bat." もバッチ
    std::wstring name = exe.filename().wstring();
    name.erase(name.find_last_not_of(L". ") + 1);
    const std::wstring e = fs::path(name).extension().wstring();
    return _wcsicmp(e.c_str(), L".bat") == 0 || _wcsicmp(e.c_str(), L".cmd") == 0;
}

template <class F, class... A>
void callSafely(const F& f, A&&... a) {
    if (!f) return;
    try {
        f(std::forward<A>(a)...);
    } catch (...) {
        OutputDebugStringW(L"Process: コールバックから例外が出ました\n");
    }
}

// PROC_THREAD_ATTRIBUTE_HANDLE_LIST だけを持つ属性リスト。handles は CreateProcess が終わるまで生かしておく
class AttributeList {
public:
    // jobs は外側から順に。作成と同時に Job へ入れる。後から入れると、その間に自分が終わったとき、止まったままの子が残る
    AttributeList(std::vector<HANDLE>& handles, std::vector<HANDLE>& jobs) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
        storage_.resize(size);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (!InitializeProcThreadAttributeList(list, 2, 0, &size)) return;
        list_ = list;
        ok_ = UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                        handles.size() * sizeof(HANDLE), nullptr, nullptr) != 0 &&
              UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, jobs.data(), jobs.size() * sizeof(HANDLE),
                                        nullptr, nullptr) != 0;
    }
    ~AttributeList() {
        if (list_) DeleteProcThreadAttributeList(list_);
    }
    AttributeList(const AttributeList&) = delete;
    AttributeList& operator=(const AttributeList&) = delete;
    LPPROC_THREAD_ATTRIBUTE_LIST get() const { return ok_ ? list_ : nullptr; }

private:
    std::vector<char> storage_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_ = nullptr;
    bool ok_ = false;
};

}  // namespace detail

// CommandLineToArgvW / MSVC CRT の規則で、1 つの引数にする
inline std::wstring quoteArg(std::wstring_view arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) return std::wstring(arg);
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        // '"' の直前の '\' だけが特別扱いされる
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}

// パイプでつないで動かし、出力を別のスレッドで受け取る
class Process {
public:
    using OnData = std::function<void(std::string_view)>;
    using OnExit = std::function<void(int exitCode)>;
    // 失敗なら nullptr と error
    static std::unique_ptr<Process> start(const ProcessOptions& o, OnData onStdout, OnData onStderr, OnExit onExit,
                                          std::string* error = nullptr);
    ~Process();  // 動いていれば子孫ごと終える
    bool write(std::string_view bytes);
    void closeStdin();
    void kill();
    bool running() const;

private:
    struct Impl;
    explicit Process(std::unique_ptr<Impl> i);
    std::unique_ptr<Impl> impl_;
};

struct Process::Impl {
    using Handle = detail::Handle;
    struct Stream {
        Handle pipe;
        Handle event;
        OVERLAPPED ov{};
        std::vector<char> buffer;
        const OnData* callback = nullptr;
        bool pending = false;
        bool startedBeforeExit = false;
        DWORD owed = 0;  // 本体が終わった時点でパイプに残っていて、必ず渡すバイト数
    };

    OnData onStdout, onStderr;
    OnExit onExit;
    Handle process;
    Handle job;  // この子と子孫だけが入る。閉じるだけでは終了させない
    DWORD pid = 0;
    std::atomic<bool> abandoned{false};  // 起動の途中で失敗した。コールバックは呼ばない
    Stream streams[2];
    std::thread reader;

    Handle stdinPipe, stdinEvent;
    std::thread writer;
    std::mutex m;
    std::condition_variable cv;
    std::deque<std::string> queue;
    bool closing = false;  // 溜まっている分を書いたら閉じる
    bool stopped = false;  // すぐやめる

    ~Impl() {
        // 本体が先に終わっていれば、残った孫は止めない。cl が残す mspdbsrv は他のビルドも使うため (全体の Job には入っている)
        if (!exited()) terminate();
        if (reader.joinable()) reader.join();
        stopWriter();
        if (writer.joinable()) writer.join();
    }

    bool exited() const { return !process || WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0; }
    void terminate() {
        if (job) TerminateJobObject(job.get(), 1);
    }

    void stopWriter() {
        {
            std::lock_guard lock(m);
            stopped = true;
        }
        cv.notify_all();
    }

    // ---- 読み取り ----

    void beginRead(Stream& s) {
        s.ov = {};
        s.ov.hEvent = s.event.get();
        const BOOL ok = ReadFile(s.pipe.get(), s.buffer.data(), static_cast<DWORD>(s.buffer.size()), nullptr, &s.ov);
        // すぐ読めた場合もイベントが立つので、待ってから受け取る流れに揃える
        if (ok || GetLastError() == ERROR_IO_PENDING) s.pending = true;
        else s.pipe.reset();
    }

    void finishRead(Stream& s) {
        DWORD n = 0;
        const BOOL ok = GetOverlappedResult(s.pipe.get(), &s.ov, &n, TRUE);
        s.pending = false;
        if (!ok) {
            s.pipe.reset();
            return;
        }
        if (s.startedBeforeExit) s.startedBeforeExit = false;
        else s.owed -= std::min(s.owed, n);
        if (n && !abandoned) detail::callSafely(*s.callback, std::string_view(s.buffer.data(), n));
    }

    void readLoop() {
        bool done = false;  // 本体が終わった
        ULONGLONG graceEnd = 0;
        for (;;) {
            for (auto& s : streams)
                if (s.pipe && !s.pending) beginRead(s);

            HANDLE handles[3];
            DWORD count = 0;
            for (auto& s : streams)
                if (s.pending) handles[count++] = s.event.get();
            if (done && count == 0) return;
            DWORD timeout = INFINITE;
            if (done) {
                const ULONGLONG now = GetTickCount64();
                timeout = now < graceEnd ? static_cast<DWORD>(graceEnd - now) : 0;
            } else {
                handles[count++] = process.get();
            }
            WaitForMultipleObjects(count, handles, FALSE, timeout);

            // 出力が途切れなくても終了に気付けるよう、毎回すべて確かめる
            if (!done && exited()) {
                done = true;
                graceEnd = GetTickCount64() + detail::kGraceMs;
                stopWriter();
                for (auto& s : streams) {
                    if (!s.pipe) continue;
                    s.startedBeforeExit = s.pending;
                    if (!PeekNamedPipe(s.pipe.get(), nullptr, 0, nullptr, &s.owed, nullptr)) s.owed = 0;
                }
            }
            for (auto& s : streams)
                if (s.pending && WaitForSingleObject(s.event.get(), 0) == WAIT_OBJECT_0) finishRead(s);

            if (done && GetTickCount64() >= graceEnd) {
                for (auto& s : streams) {
                    if (!s.pipe || s.owed) continue;
                    if (s.pending) {  // 孫がまだ握っている。待つのをやめる
                        CancelIoEx(s.pipe.get(), &s.ov);
                        finishRead(s);
                    }
                    s.pipe.reset();
                }
            }
        }
    }

    void readerMain() {
        readLoop();
        DWORD code = 0;
        GetExitCodeProcess(process.get(), &code);
        if (!abandoned) detail::callSafely(onExit, static_cast<int>(code));
    }

    // ---- 書き込み ----

    bool writeAll(std::string_view data) {
        while (!data.empty()) {
            OVERLAPPED ov{};
            ov.hEvent = stdinEvent.get();
            const DWORD want = static_cast<DWORD>(std::min<size_t>(data.size(), detail::kPipeBytes));
            if (!WriteFile(stdinPipe.get(), data.data(), want, nullptr, &ov) && GetLastError() != ERROR_IO_PENDING)
                return false;
            const HANDLE handles[] = {stdinEvent.get(), process.get()};
            if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0) CancelIoEx(stdinPipe.get(), &ov);
            DWORD n = 0;
            if (!GetOverlappedResult(stdinPipe.get(), &ov, &n, TRUE) || n == 0) return false;
            data.remove_prefix(n);
        }
        return true;
    }

    void writerMain() {
        std::unique_lock lock(m);
        for (;;) {
            cv.wait(lock, [&] { return stopped || closing || !queue.empty(); });
            if (stopped || queue.empty()) break;
            const std::string data = std::move(queue.front());
            queue.pop_front();
            lock.unlock();
            const bool ok = writeAll(data);
            lock.lock();
            if (!ok) break;
        }
        stopped = true;
        queue.clear();
        stdinPipe.reset();
    }
};

inline Process::Process(std::unique_ptr<Impl> i) : impl_(std::move(i)) {}
inline Process::~Process() = default;

inline std::unique_ptr<Process> Process::start(const ProcessOptions& o, OnData onStdout, OnData onStderr, OnExit onExit,
                                               std::string* error) {
    using detail::Handle;
    const auto fail = [&](const std::string& why) -> std::unique_ptr<Process> {
        if (error) *error = "起動できません: " + pathUtf8(o.exe) + ": " + why;
        return nullptr;
    };
    if (!o.exe.is_absolute()) return fail("絶対パスではありません");

    auto impl = std::make_unique<Impl>();
    impl->onStdout = std::move(onStdout);
    impl->onStderr = std::move(onStderr);
    impl->onExit = std::move(onExit);

    Handle childIn, childOut, childErr;
    Impl::Stream& out = impl->streams[0];
    Impl::Stream& err = impl->streams[1];
    out.callback = &impl->onStdout;
    err.callback = &impl->onStderr;
    if (const DWORD e = detail::makePipe(true, impl->stdinPipe, childIn)) return fail(detail::errorText(e));
    if (const DWORD e = detail::makePipe(false, out.pipe, childOut)) return fail(detail::errorText(e));
    if (!o.mergeStderr)
        if (const DWORD e = detail::makePipe(false, err.pipe, childErr)) return fail(detail::errorText(e));
    for (auto& s : impl->streams) {
        if (!s.pipe) continue;
        s.event = detail::makeEvent();
        if (!s.event) return fail(detail::errorText(GetLastError()));
        s.buffer.resize(detail::kPipeBytes);
    }
    impl->stdinEvent = detail::makeEvent();
    if (!impl->stdinEvent) return fail(detail::errorText(GetLastError()));
    impl->job = Handle(CreateJobObjectW(nullptr, nullptr));
    if (!impl->job) return fail(detail::errorText(GetLastError()));

    std::vector<HANDLE> inherit = {childIn.get(), childOut.get()};
    if (childErr) inherit.push_back(childErr.get());
    std::vector<HANDLE> jobs = {detail::jobObject(), impl->job.get()};
    if (!jobs[0]) return fail("Job を作れません");
    const detail::AttributeList attributes(inherit, jobs);
    if (!attributes.get()) return fail(detail::errorText(GetLastError()));

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = childIn.get();
    si.StartupInfo.hStdOutput = childOut.get();
    si.StartupInfo.hStdError = childErr ? childErr.get() : childOut.get();
    si.lpAttributeList = attributes.get();

    // 区切りは '\' に揃える。cmd.exe は自分のコマンド行から /c を探すので、"System32/cmd.exe" のままだと読み違える
    std::filesystem::path application = o.exe;
    std::wstring commandLine = L'"' + std::filesystem::path(o.exe).make_preferred().wstring() + L'"';
    if (detail::isBatch(o.exe)) {
        commandLine = launcher::batchCommandLine(o.exe.wstring(), o.args);
        if (commandLine.empty()) return fail("バッチファイルの引数に改行や NUL は使えません");
        if (std::error_code ec; !std::filesystem::is_regular_file(o.exe, ec)) return fail("ファイルがありません");
        wchar_t system[MAX_PATH]{};
        GetSystemDirectoryW(system, MAX_PATH);
        application = std::filesystem::path(system) / L"cmd.exe";
    } else {
        for (const auto& a : o.args) commandLine += L' ' + quoteArg(a);
    }
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(application.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, o.cwd.empty() ? nullptr : o.cwd.c_str(), &si.StartupInfo, &pi))
        return fail(detail::errorText(GetLastError()));
    const Handle mainThread(pi.hThread);
    impl->process = Handle(pi.hProcess);
    impl->pid = pi.dwProcessId;

    // ここから先で失敗したら、止まったままの子を残さない
    const auto abandon = [&](const std::string& why) {
        impl->abandoned = true;
        TerminateProcess(impl->process.get(), 1);
        return fail(why);
    };

    // 子側のパイプを手放す。持ったままだと、子が閉じても読み取りが終わらない
    childIn.reset();
    childOut.reset();
    childErr.reset();
    try {
        impl->writer = std::thread([p = impl.get()] { p->writerMain(); });
        impl->reader = std::thread([p = impl.get()] { p->readerMain(); });
    } catch (const std::system_error& e) {
        return abandon(ensureUtf8(e.what()));
    }
    if (ResumeThread(mainThread.get()) == static_cast<DWORD>(-1)) return abandon(detail::errorText(GetLastError()));
    return std::unique_ptr<Process>(new Process(std::move(impl)));
}

inline bool Process::write(std::string_view bytes) {
    {
        std::lock_guard lock(impl_->m);
        if (impl_->stopped || impl_->closing) return false;
        if (bytes.empty()) return true;
        impl_->queue.emplace_back(bytes);
    }
    impl_->cv.notify_all();
    return true;
}

inline void Process::closeStdin() {
    {
        std::lock_guard lock(impl_->m);
        impl_->closing = true;
    }
    impl_->cv.notify_all();
}

inline void Process::kill() { impl_->terminate(); }
inline bool Process::running() const { return !impl_->exited(); }

struct RunResult {
    bool started = false;
    int exitCode = -1;
    bool timedOut = false;
    std::string out, err;  // 起動できなければ err に理由
};

// 終わるまで待つ。timeoutMs を超えたら子孫ごと終える
inline RunResult run(const ProcessOptions& o, DWORD timeoutMs, std::string_view input = {}) {
    RunResult r;
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    int code = -1;
    std::string error;
    const auto append = [&o](std::string& to, std::string_view s) { to += s.substr(0, o.maxOutput - std::min(o.maxOutput, to.size())); };
    auto p = Process::start(
        o, [&](std::string_view s) { append(r.out, s); }, [&](std::string_view s) { append(r.err, s); },
        [&](int c) {
            std::lock_guard lock(m);
            code = c;
            done = true;
            cv.notify_all();
        },
        &error);
    if (!p) {
        r.err = std::move(error);
        return r;
    }
    r.started = true;
    p->write(input);
    p->closeStdin();
    {
        std::unique_lock lock(m);
        if (timeoutMs == INFINITE) cv.wait(lock, [&] { return done; });
        else r.timedOut = !cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return done; });
    }
    if (r.timedOut) p->kill();
    p.reset();  // コールバックが終わるのを待つ。この後 r を触るスレッドはない
    if (!r.timedOut) r.exitCode = code;
    return r;
}

}  // namespace presto
