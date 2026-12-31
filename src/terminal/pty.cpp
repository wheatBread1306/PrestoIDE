// ConPTY と子プロセス
#include "terminal/pty.h"

#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "core/i18n.h"
#include "core/process.h"
#include "core/text.h"
#include "terminal/screen.h"

namespace terminal {

namespace {

constexpr size_t kReadSize = 64 * 1024;
constexpr size_t kMaxPending = 1024 * 1024;  // これだけ溜まったら読むのを待つ。ConPTY と子も自然に止まる

class Handle {
public:
    Handle() = default;
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return h_; }
    HANDLE* put() {
        reset();
        return &h_;
    }
    void own(HANDLE h) { *put() = h; }
    void reset() {
        if (h_) CloseHandle(std::exchange(h_, nullptr));
    }

private:
    HANDLE h_ = nullptr;
};

std::string systemMessage(DWORD code) {
    wchar_t buffer[512];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, buffer,
                             static_cast<DWORD>(std::size(buffer)), nullptr);
    while (n > 0 && buffer[n - 1] <= L' ') --n;
    if (n == 0) return core::trf("エラー {}", code);
    return core::toUtf8({buffer, n});
}

COORD consoleSize(int cols, int rows) {
    // Screen と同じ下限に丸める。両者の大きさは常に同じにする
    return {static_cast<SHORT>(std::clamp(cols, Screen::kMinCols, 32767)),
            static_cast<SHORT>(std::clamp(rows, Screen::kMinRows, 32767))};
}

}  // namespace

// Pty と 3 本のスレッドが共有する。最後に手放した者がハンドルを閉じる
struct Pty::Shared {
    Handle process, job, input, output;
    DWORD pid = 0;

    std::mutex consoleMutex;  // console と size を守る
    HPCON console = nullptr;
    COORD size{};

    std::mutex mutex;  // 以下を守る
    std::condition_variable spaceReady, inputReady, readerFinished;
    std::function<void()> wake;
    bool wakePending = false;  // 知らせたが、まだ take() されていない
    std::string out;           // 先頭の outHead バイトは渡し終えたもの
    size_t outHead = 0;
    std::string in;
    bool discard = false;  // 受け取る人がいない。待たずに読み捨てる
    bool readerDone = false, inputDone = false, ended = false;
    int exitCode = 0;

    ~Shared() { closeConsole(); }

    void closeConsole() {
        HPCON c = nullptr;
        {
            std::lock_guard lock(consoleMutex);
            c = std::exchange(console, nullptr);
        }
        if (c) ClosePseudoConsole(c);  // 古い Windows では出力を読み切るまで戻らないので、mutex の外で呼ぶ
    }

    // 印を付けて、呼ぶべき関数を返す。呼ぶのは mutex の外
    std::function<void()> claimWake() {
        if (wakePending || !wake) return {};
        wakePending = true;
        return wake;
    }

    static void call(const std::function<void()>& f) {
        try {
            if (f) f();
        } catch (...) {  // 別スレッドから例外を漏らさない
        }
    }

    void store(std::string_view bytes) {
        std::function<void()> notify;
        {
            std::unique_lock lock(mutex);
            spaceReady.wait(lock, [this] { return discard || out.size() - outHead < kMaxPending; });
            if (discard) return;
            const bool wasEmpty = out.size() == outHead;
            if (outHead > 0) {
                out.erase(0, outHead);
                outHead = 0;
            }
            out.append(bytes);
            if (wasEmpty) notify = claimWake();
        }
        call(notify);
    }

    void readLoop() {
        std::vector<char> buffer(kReadSize);
        DWORD n = 0;
        while (ReadFile(output.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &n, nullptr)) {
            try {
                store({buffer.data(), n});
            } catch (const std::bad_alloc&) {  // 入りきらない分は諦めて、読み続ける
            }
        }
    }

    void writeLoop() {
        for (;;) {
            std::string bytes;
            {
                std::unique_lock lock(mutex);
                inputReady.wait(lock, [this] { return inputDone || !in.empty(); });
                if (inputDone) return;
                bytes.swap(in);
            }
            for (size_t at = 0; at < bytes.size();) {
                DWORD n = 0;
                const DWORD count = static_cast<DWORD>(std::min(bytes.size() - at, kReadSize));
                if (!WriteFile(input.get(), bytes.data() + at, count, &n, nullptr)) return;
                at += n;
            }
        }
    }

    void waitLoop() {
        WaitForSingleObject(process.get(), INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(process.get(), &code);
        {
            std::lock_guard lock(mutex);
            inputDone = true;
        }
        inputReady.notify_all();
        // 子が終わっても出力のパイプは閉じない。閉じると残りを流し切って EOF になる
        closeConsole();
        std::function<void()> notify;
        {
            std::unique_lock lock(mutex);
            readerFinished.wait(lock, [this] { return readerDone; });
            exitCode = static_cast<int>(code);
            ended = true;
            notify = claimWake();
        }
        call(notify);
    }

    void finishReader() {
        {
            std::lock_guard lock(mutex);
            readerDone = true;
        }
        readerFinished.notify_all();
    }

    void stop() {
        // 自然に終わっているなら Job には触らない (シェルから起動したウィンドウのアプリを道連れにしない)
        if (WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT) TerminateJobObject(job.get(), 1);
        {
            std::lock_guard lock(mutex);
            discard = true;
            out.clear();
            outHead = 0;
        }
        spaceReady.notify_all();
    }
};

std::unique_ptr<Pty> Pty::start(const project::LaunchSpec& spec, int cols, int rows, std::function<void()> wake,
                                std::string* error) {
    auto fail = [&](DWORD code) -> std::unique_ptr<Pty> {
        if (error) *error = core::trf("{} を起動できません: {}", core::pathUtf8(spec.exe), systemMessage(code));
        return nullptr;
    };

    auto s = std::make_shared<Shared>();
    auto command = core::createCommand(spec.exe, spec.args);
    if (!command) {
        if (error) *error = core::tr("バッチファイルの引数に改行や NUL は使えません");
        return nullptr;
    }
    // バッチは cmd を挟むので、無いことに CreateProcess が気付かない
    if (command->application != spec.exe && GetFileAttributesW(spec.exe.c_str()) == INVALID_FILE_ATTRIBUTES)
        return fail(ERROR_FILE_NOT_FOUND);
    s->wake = std::move(wake);
    s->size = consoleSize(cols, rows);

    Handle consoleIn, consoleOut;
    if (!CreatePipe(consoleIn.put(), s->input.put(), nullptr, 0) ||
        !CreatePipe(s->output.put(), consoleOut.put(), nullptr, 0))
        return fail(GetLastError());
    const HRESULT hr = CreatePseudoConsole(s->size, consoleIn.get(), consoleOut.get(), 0, &s->console);
    if (FAILED(hr)) return fail(static_cast<DWORD>(hr));
    // こちらに残すと、ConPTY が終わっても EOF にならない
    consoleIn.reset();
    consoleOut.reset();

    s->job.own(CreateJobObjectW(nullptr, nullptr));
    if (!s->job.get()) return fail(GetLastError());

    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
    std::vector<std::byte> storage(bytes);
    const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 2, 0, &bytes)) return fail(GetLastError());
    std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, decltype(&DeleteProcThreadAttributeList)> attributesGuard(
        attributes, &DeleteProcThreadAttributeList);
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, s->console, sizeof(HPCON),
                                   nullptr, nullptr))
        return fail(GetLastError());
    // 作成と同時に Job へ入れる (外側は、自分が落ちたときに道連れにする全体の Job)。後から入れると、その間に自分が終わったとき子が残る
    HANDLE jobs[] = {core::jobObject(), s->job.get()};
    if (!jobs[0] || !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, jobs, sizeof(jobs), nullptr, nullptr))
        return fail(GetLastError());

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;  // NULL を渡す。ないと、自分の標準出力へ漏れることがある
    startup.lpAttributeList = attributes;

    std::wstring environment;
    if (!spec.env.empty()) environment = core::environmentBlock(spec.env);

    // 自分が「Ctrl+C を無視する」状態で起動されていると子に引き継がれ、Ctrl+C が効かなくなる
    SetConsoleCtrlHandler(nullptr, FALSE);

    PROCESS_INFORMATION info{};
    if (!CreateProcessW(command->application.c_str(), command->commandLine.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                        environment.empty() ? nullptr : environment.data(),
                        spec.cwd.empty() ? nullptr : spec.cwd.c_str(), &startup.StartupInfo, &info))
        return fail(GetLastError());
    Handle thread;
    thread.own(info.hThread);
    s->process.own(info.hProcess);
    s->pid = info.dwProcessId;

    try {
        std::thread([s] {
            try {
                s->readLoop();
            } catch (...) {
            }
            s->finishReader();
        }).detach();
        std::thread([s] {
            try {
                s->writeLoop();
            } catch (...) {
            }
        }).detach();
        std::thread([s] { s->waitLoop(); }).detach();
    } catch (const std::exception&) {  // スレッドを作れない。動き出したものは、ここで終わらせる
        TerminateJobObject(s->job.get(), 1);
        {
            std::lock_guard lock(s->mutex);
            s->inputDone = true;
            s->discard = true;
        }
        s->inputReady.notify_all();
        s->closeConsole();
        return fail(ERROR_NOT_ENOUGH_MEMORY);
    }
    ResumeThread(info.hThread);
    return std::unique_ptr<Pty>(new Pty(std::move(s)));
}

Pty::Pty(std::shared_ptr<Shared> s) : s_(std::move(s)) {}

Pty::~Pty() {
    {
        std::lock_guard lock(s_->mutex);
        s_->wake = nullptr;
    }
    s_->stop();
}

Pty::Chunk Pty::take(size_t max) {
    Chunk c;
    {
        std::lock_guard lock(s_->mutex);
        Shared& s = *s_;
        const size_t n = std::min(max, s.out.size() - s.outHead);
        c.bytes.assign(s.out, s.outHead, n);
        s.outHead += n;
        if (s.outHead == s.out.size()) {
            s.out.clear();
            s.outHead = 0;
        }
        c.more = !s.out.empty();
        c.ended = s.ended && !c.more;
        if (c.ended) c.exitCode = s.exitCode;
        s.wakePending = false;
    }
    s_->spaceReady.notify_all();
    return c;
}

void Pty::write(std::string_view bytes) {
    if (bytes.empty()) return;
    {
        std::lock_guard lock(s_->mutex);
        if (s_->inputDone) return;
        s_->in.append(bytes);
    }
    s_->inputReady.notify_all();
}

void Pty::resize(int cols, int rows) {
    const COORD size = consoleSize(cols, rows);
    std::lock_guard lock(s_->consoleMutex);
    if (!s_->console || (size.X == s_->size.X && size.Y == s_->size.Y)) return;
    if (SUCCEEDED(ResizePseudoConsole(s_->console, size))) s_->size = size;
}

void Pty::kill() { s_->stop(); }

unsigned long Pty::pid() const { return s_->pid; }

}  // namespace terminal
