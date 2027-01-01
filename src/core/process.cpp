#include "core/process.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include "core/i18n.h"
#include "core/text.h"

namespace core {

namespace fs = std::filesystem;

namespace {

constexpr DWORD kPipeBytes = 64 * 1024;
// 本体が終わった後も、パイプを握っている孫の出力を待つ時間
constexpr ULONGLONG kGraceMs = 100;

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

std::string errorText(DWORD code) {
    return ensureUtf8(std::system_category().message(static_cast<int>(code))) + " (" + std::to_string(code) + ")";
}

Handle makeEvent() { return Handle(CreateEventW(nullptr, TRUE, FALSE, nullptr)); }

// 匿名パイプは非同期にできないので、名前付きパイプで作る。parent は非同期、child は同期で継承可能。
// 成功なら 0、失敗なら Win32 のエラー番号
DWORD makePipe(bool childReads, Handle& parent, Handle& child) {
    static std::atomic<unsigned> counter{0};
    LARGE_INTEGER tick{};
    QueryPerformanceCounter(&tick);
    const std::wstring name = L"\\\\.\\pipe\\cpp-editor-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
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

bool isBatch(const fs::path& exe) {
    // Windows は末尾の '.' と空白を無視して開くので、"a.bat." もバッチ
    std::wstring name = exe.filename().wstring();
    name.erase(name.find_last_not_of(L". ") + 1);
    const std::wstring e = fs::path(name).extension().wstring();
    return _wcsicmp(e.c_str(), L".bat") == 0 || _wcsicmp(e.c_str(), L".cmd") == 0;
}

std::wstring quoteAlways(std::wstring_view arg) {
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

// バッチの引数は cmd.exe が読む。'"' は '""' にして引用符を閉じさせない。
// '%' は引用符の中でも展開されるので、空になる %cd:~,% を挟んで変数名にならないようにする
std::wstring quoteBatch(std::wstring_view arg, bool escapePercent, bool always = false) {
    if (!always && !arg.empty() && arg.back() != L'\\' &&
        arg.find_first_of(L" \t\v\f&|<>^()@!,;=%\"'`+~[]{}") == std::wstring_view::npos)
        return std::wstring(arg);
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
        } else {
            if (c == L'"') {
                out.append(slashes, L'\\');
                out += L'"';
            } else if (c == L'%' && escapePercent) {
                out += L"%%cd:~,";
            }
            slashes = 0;
        }
        out += c;
    }
    out.append(slashes, L'\\');
    out += L'"';
    return out;
}

// バッチの行。'%' の打ち消しは、cmd のコマンド行に直接書くときだけ要る (環境変数の値はもう一度展開されない)
std::wstring batchLine(const fs::path& exe, const std::vector<std::wstring>& args, bool escapePercent) {
    std::wstring out = quoteBatch(fs::path(exe).make_preferred().wstring(), escapePercent, true);
    for (const auto& a : args) out += L' ' + quoteBatch(a, escapePercent);
    return out;
}

// 改行と NUL は cmd に渡す方法がない
bool hasLineBreak(const std::vector<std::wstring>& args) {
    for (const auto& a : args)
        if (a.find_first_of(std::wstring_view(L"\r\n\0", 3)) != std::wstring::npos) return true;
    return false;
}

// CreateProcess に任せると、引数にも引用符があるときに cmd が外側の引用符を取り違える。/s と全体の引用符で防ぐ
Command throughCmd(const std::wstring& line) {
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const fs::path cmd = fs::path(system) / L"cmd.exe";
    return {cmd, L'"' + cmd.wstring() + L"\" /e:ON /v:OFF /d /s /c \"" + line + L'"'};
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

}  // namespace

// ---- 環境変数 ----

Environment currentEnvironment() {
    Environment env;
    wchar_t* block = GetEnvironmentStringsW();
    if (!block) return env;
    for (const wchar_t* p = block; *p;) {
        const std::wstring_view line(p);
        // "=C:=C:\dir" のように '=' で始まる名前があるので、2 文字目から探す
        const size_t eq = line.find(L'=', 1);
        if (eq != std::wstring_view::npos) env[std::wstring(line.substr(0, eq))] = std::wstring(line.substr(eq + 1));
        p += line.size() + 1;
    }
    FreeEnvironmentStringsW(block);
    return env;
}

std::wstring environmentBlock(const Environment& env) {
    std::wstring out;
    for (const auto& [name, value] : env) {
        out += name;
        out += L'=';
        out += value;
        out += L'\0';
    }
    if (out.empty()) out += L'\0';
    out += L'\0';
    return out;
}

void prependPath(Environment& env, const fs::path& dir) {
    std::wstring d = dir.wstring();
    if (d.find(L';') != std::wstring::npos) d = L'"' + d + L'"';
    std::wstring& path = env[L"PATH"];
    path = path.empty() ? d : d + L';' + path;
}

fs::path findOnPath(const Environment& env, std::wstring_view exeName) {
    const auto it = env.find(L"PATH");
    if (it == env.end() || exeName.empty() || exeName.find_first_of(L"\\/:") != std::wstring_view::npos) return {};

    // 拡張子がなければ .exe だけを探す。"emcc" のような同名のシェルスクリプトを拾わないため
    std::vector<std::wstring> names;
    if (fs::path(exeName).has_extension()) names.emplace_back(exeName);
    names.push_back(std::wstring(exeName) + L".exe");

    const auto search = [&](const fs::path& dir) -> fs::path {
        if (!dir.is_absolute()) return {};
        for (const auto& name : names) {
            fs::path candidate = dir / name;
            // ストア版アプリの別名 (再解析ポイント) も見つかるよう、属性だけを見る
            const DWORD a = GetFileAttributesW(candidate.c_str());
            if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return candidate.make_preferred();
        }
        return {};
    };
    std::wstring dir;
    bool quoted = false;
    for (const wchar_t c : it->second + L';') {
        if (c == L'"') {
            quoted = !quoted;
        } else if (c == L';' && !quoted) {
            if (fs::path found = search(dir); !found.empty()) return found;
            dir.clear();
        } else {
            dir += c;
        }
    }
    return {};
}

// ---- コマンドライン ----

std::wstring quoteArg(std::wstring_view arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) return std::wstring(arg);
    return quoteAlways(arg);
}

std::wstring buildCommandLine(const fs::path& exe, const std::vector<std::wstring>& args) {
    if (isBatch(exe)) return batchLine(exe, args, true);
    // 先頭だけは '\' を特別扱いしない規則なので、単に囲む
    // 区切りは '\' に揃える。cmd.exe は自分のコマンド行から /c を探すので、"System32/cmd.exe" のままだと読み違える
    std::wstring out = L'"' + fs::path(exe).make_preferred().wstring() + L'"';
    for (const auto& a : args) out += L' ' + quoteArg(a);
    return out;
}

std::optional<Command> createCommand(const fs::path& exe, const std::vector<std::wstring>& args) {
    if (!isBatch(exe)) return Command{exe, buildCommandLine(exe, args)};
    if (hasLineBreak(args)) return std::nullopt;
    return throughCmd(buildCommandLine(exe, args));
}

std::wstring cmdEscape(std::wstring_view text) {
    std::wstring out;
    for (const wchar_t c : text) {
        if (std::wstring_view(L"()!^\"<>&|").find(c) != std::wstring_view::npos) out += L'^';
        out += c;
    }
    return out;
}

std::optional<std::wstring> cmdExpandedLine(const fs::path& exe, const std::vector<std::wstring>& args) {
    if (hasLineBreak(args)) return std::nullopt;  // cmd は改行から後ろを捨てる
    if (isBatch(exe)) return batchLine(exe, args, false);
    // cmd に引用符の中と思わせないよう '"' ごと '^' で打ち消す。'^' を cmd が外すと、CRT の規則の行が残る。
    // 先頭のパスは '"' を含めないので、普通に囲めば足りる
    std::wstring out = buildCommandLine(exe, {});
    for (const auto& a : args) out += L' ' + cmdEscape(quoteArg(a));
    return out;
}

// ---- Job ----

HANDLE jobObject() {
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

bool assignToJob(HANDLE process) { return jobObject() && AssignProcessToJobObject(jobObject(), process); }

// ---- Process ----

struct Process::Impl {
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
        if (n && !abandoned) callSafely(*s.callback, std::string_view(s.buffer.data(), n));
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
                graceEnd = GetTickCount64() + kGraceMs;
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
        if (!abandoned) callSafely(onExit, static_cast<int>(code));
    }

    // ---- 書き込み ----

    bool writeAll(std::string_view data) {
        while (!data.empty()) {
            OVERLAPPED ov{};
            ov.hEvent = stdinEvent.get();
            const DWORD want = static_cast<DWORD>(std::min<size_t>(data.size(), kPipeBytes));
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

Process::Process(std::unique_ptr<Impl> i) : impl_(std::move(i)) {}
Process::~Process() = default;

std::unique_ptr<Process> Process::start(const ProcessOptions& o, OnData onStdout, OnData onStderr, OnExit onExit,
                                        std::string* error) {
    const auto fail = [&](const std::string& why) -> std::unique_ptr<Process> {
        if (error) *error = core::trf("起動できません: {}: {}", pathUtf8(o.exe), why);
        return nullptr;
    };
    if (!o.exe.is_absolute()) return fail(core::tr("絶対パスではありません"));

    auto impl = std::make_unique<Impl>();
    impl->onStdout = std::move(onStdout);
    impl->onStderr = std::move(onStderr);
    impl->onExit = std::move(onExit);

    Handle childIn, childOut, childErr;
    Impl::Stream& out = impl->streams[0];
    Impl::Stream& err = impl->streams[1];
    out.callback = &impl->onStdout;
    err.callback = &impl->onStderr;
    if (const DWORD e = makePipe(true, impl->stdinPipe, childIn)) return fail(errorText(e));
    if (const DWORD e = makePipe(false, out.pipe, childOut)) return fail(errorText(e));
    if (!o.mergeStderr)
        if (const DWORD e = makePipe(false, err.pipe, childErr)) return fail(errorText(e));
    for (auto& s : impl->streams) {
        if (!s.pipe) continue;
        s.event = makeEvent();
        if (!s.event) return fail(errorText(GetLastError()));
        s.buffer.resize(kPipeBytes);
    }
    impl->stdinEvent = makeEvent();
    if (!impl->stdinEvent) return fail(errorText(GetLastError()));
    impl->job = Handle(CreateJobObjectW(nullptr, nullptr));
    if (!impl->job) return fail(errorText(GetLastError()));

    std::vector<HANDLE> inherit = {childIn.get(), childOut.get()};
    if (childErr) inherit.push_back(childErr.get());
    std::vector<HANDLE> jobs = {jobObject(), impl->job.get()};
    if (!jobs[0]) return fail(core::tr("Job を作れません"));
    const AttributeList attributes(inherit, jobs);
    if (!attributes.get()) return fail(errorText(GetLastError()));

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = childIn.get();
    si.StartupInfo.hStdOutput = childOut.get();
    si.StartupInfo.hStdError = childErr ? childErr.get() : childOut.get();
    si.lpAttributeList = attributes.get();

    Command command{o.exe, {}};
    if (o.rawArgs.empty()) {
        auto built = createCommand(o.exe, o.args);
        if (!built) return fail(core::tr("バッチファイルの引数に改行や NUL は使えません"));
        command = std::move(*built);
    } else {
        command.commandLine = buildCommandLine(o.exe, {}) + L' ' + o.rawArgs;
        if (isBatch(o.exe)) command = throughCmd(command.commandLine);
    }
    if (std::error_code ec; isBatch(o.exe) && !fs::is_regular_file(o.exe, ec)) return fail(core::tr("ファイルがありません"));
    std::wstring environment = o.env ? environmentBlock(*o.env) : std::wstring();
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(command.application.c_str(), command.commandLine.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                        o.env ? environment.data() : nullptr, o.cwd.empty() ? nullptr : o.cwd.c_str(), &si.StartupInfo, &pi))
        return fail(errorText(GetLastError()));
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
    if (ResumeThread(mainThread.get()) == static_cast<DWORD>(-1)) return abandon(errorText(GetLastError()));
    return std::unique_ptr<Process>(new Process(std::move(impl)));
}

bool Process::write(std::string_view bytes) {
    {
        std::lock_guard lock(impl_->m);
        if (impl_->stopped || impl_->closing) return false;
        if (bytes.empty()) return true;
        impl_->queue.emplace_back(bytes);
    }
    impl_->cv.notify_all();
    return true;
}

void Process::closeStdin() {
    {
        std::lock_guard lock(impl_->m);
        impl_->closing = true;
    }
    impl_->cv.notify_all();
}

void Process::kill() { impl_->terminate(); }
bool Process::running() const { return !impl_->exited(); }
DWORD Process::pid() const { return impl_->pid; }

RunResult run(const ProcessOptions& o, DWORD timeoutMs, std::string_view input, size_t maxOutput) {
    RunResult r;
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    int code = -1;
    std::string error;
    bool overflow = false;  // m で守る
    const auto append = [&](std::string& to, std::string_view s) {
        const size_t room = maxOutput - std::min(to.size(), maxOutput);
        to += s.substr(0, room);
        if (s.size() <= room) return;
        std::lock_guard lock(m);
        overflow = true;
        cv.notify_all();
    };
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
        const auto finished = [&] { return done || overflow; };
        if (timeoutMs == INFINITE) cv.wait(lock, finished);
        else r.timedOut = !cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), finished);
        r.tooLarge = overflow;
    }
    if (r.timedOut || r.tooLarge) p->kill();
    p.reset();  // コールバックが終わるのを待つ。この後 r を触るスレッドはない
    r.tooLarge = overflow;  // 終わりと同時に超えた場合も
    if (!r.timedOut && !r.tooLarge) r.exitCode = code;
    return r;
}

}  // namespace core
