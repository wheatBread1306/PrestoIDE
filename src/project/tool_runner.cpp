// 子プロセスを、途中で止められる形で待つ
#include <algorithm>
#include <condition_variable>
#include <mutex>

#include "core/text.h"
#include "project/internal.h"

namespace project::detail {

ToolRun runTool(const core::ProcessOptions& o, const Canceled& canceled,
                const std::function<void(const std::string&)>& onLine, const std::function<void()>& tick) {
    ToolRun r;
    // process より先に宣言する (読み取り用スレッドが使い終わってから消えるように)
    std::mutex m;
    std::condition_variable cv;
    std::string incoming, errors;
    bool exited = false;

    const auto process = core::Process::start(
        o,
        [&](std::string_view s) {
            std::lock_guard lock(m);
            incoming += s;
            cv.notify_one();
        },
        [&](std::string_view s) {
            std::lock_guard lock(m);
            errors += s;
        },
        [&](int code) {
            std::lock_guard lock(m);
            r.exitCode = code;
            exited = true;
            cv.notify_one();
        },
        &r.err);
    if (!process) return r;
    r.started = true;
    process->closeStdin();

    std::string partial;
    const auto emitLine = [&](std::string_view raw) {
        while (raw.ends_with('\r')) raw.remove_suffix(1);
        const std::string line = core::ensureUtf8(raw);
        r.out += line;
        r.out += '\n';
        if (onLine) onLine(line);
    };
    for (bool finished = false; !finished;) {
        std::string chunk;
        {
            std::unique_lock lock(m);
            cv.wait_for(lock, std::chrono::milliseconds(50), [&] { return exited || !incoming.empty(); });
            chunk.swap(incoming);
            finished = exited;
        }
        if (canceled && canceled()) {
            r.canceled = true;
            process->kill();
            break;
        }
        partial += chunk;
        size_t from = 0;
        for (size_t nl; (nl = partial.find('\n', from)) != std::string::npos; from = nl + 1) {
            emitLine(std::string_view(partial).substr(from, nl - from));
        }
        partial.erase(0, from);
        if (tick) tick();
    }
    if (!r.canceled && !partial.empty()) emitLine(partial);
    {
        std::lock_guard lock(m);
        r.err = core::ensureUtf8(errors);
    }
    return r;
}

std::string lastLines(std::string_view text, size_t count) {
    std::vector<std::string_view> lines;
    for (size_t from = 0; from < text.size();) {
        size_t nl = text.find('\n', from);
        if (nl == std::string_view::npos) nl = text.size();
        std::string_view line = text.substr(from, nl - from);
        while (line.ends_with('\r') || line.ends_with(' ')) line.remove_suffix(1);
        if (!line.empty()) lines.push_back(line);
        from = nl + 1;
    }
    std::string s;
    for (size_t i = lines.size() > count ? lines.size() - count : 0; i < lines.size(); ++i) {
        if (!s.empty()) s += '\n';
        s += lines[i];
    }
    return s;
}

BuildDirLock::BuildDirLock(const fs::path& buildDir, const Canceled& canceled, const std::function<void()>& onWait,
                           DWORD timeoutMs) {
    handle_ = CreateMutexW(nullptr, FALSE, (L"Local\\cpp-editor-build-" + hash8(buildDir)).c_str());
    if (!handle_) {
        held_ = true;  // 錠を作れなくても、作業は続ける
        return;
    }
    DWORD r = WaitForSingleObject(handle_, 0);
    if (r == WAIT_TIMEOUT && timeoutMs > 0) {
        waited_ = true;
        if (onWait) onWait();
        const ULONGLONG deadline = timeoutMs == INFINITE ? 0 : GetTickCount64() + timeoutMs;
        while (r == WAIT_TIMEOUT && !(canceled && canceled())) {
            DWORD step = 50;
            if (timeoutMs != INFINITE) {
                const ULONGLONG now = GetTickCount64();
                if (now >= deadline) break;
                step = static_cast<DWORD>(std::min<ULONGLONG>(50, deadline - now));
            }
            r = WaitForSingleObject(handle_, step);
        }
    }
    held_ = r != WAIT_TIMEOUT;
}

BuildDirLock::~BuildDirLock() {
    if (!handle_) return;
    if (held_) ReleaseMutex(handle_);
    CloseHandle(handle_);
}

}  // namespace project::detail
