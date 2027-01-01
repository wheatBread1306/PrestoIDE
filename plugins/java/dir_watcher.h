// フォルダー以下 (再帰) の変更の監視。約 150ms ごとにまとめて知らせる。paths が空なら「取りこぼしたので全部見直す」
#pragma once
#include <windows.h>

#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace java {

class DirWatcher {
public:
    using OnChange = std::function<void(std::vector<std::filesystem::path> paths)>;
    // cb は監視のスレッドで呼ぶ
    DirWatcher(const std::filesystem::path& path, OnChange cb) : callback_(std::move(cb)) {
        std::error_code ec;
        dir_ = std::filesystem::absolute(path, ec).make_preferred();
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ov_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        handle_ = CreateFileW(dir_.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        // 最初の要求はここで出す。コンストラクタから戻った後の変更を取りこぼさないため
        if (!stop_ || !ov_.hEvent || handle_ == INVALID_HANDLE_VALUE || !arm()) return;
        thread_ = std::thread([this] {
            try {
                loop();
            } catch (...) {
                OutputDebugStringW(L"DirWatcher: 例外で監視を終了しました\n");
            }
        });
    }
    ~DirWatcher() {
        if (stop_) SetEvent(stop_);
        if (thread_.joinable()) thread_.join();
        if (pending_) {
            DWORD n = 0;
            CancelIoEx(handle_, &ov_);
            GetOverlappedResult(handle_, &ov_, &n, TRUE);
        }
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
        if (ov_.hEvent) CloseHandle(ov_.hEvent);
        if (stop_) CloseHandle(stop_);
    }
    DirWatcher(const DirWatcher&) = delete;
    DirWatcher& operator=(const DirWatcher&) = delete;

private:
    static constexpr DWORD kBufferBytes = 64 * 1024;  // ネットワークの先ではこれが上限
    static constexpr size_t kMaxPaths = 4096;         // これより多ければ「全部見直す」にまとめる
    static constexpr DWORD kBatchMs = 150;

    bool arm() {
        pending_ = ReadDirectoryChangesW(handle_, buffer_.data(), kBufferBytes, TRUE,
                                         FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                             FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE,
                                         nullptr, &ov_, nullptr) != 0;
        return pending_;
    }

    void collect(DWORD bytes) {
        if (bytes == 0) lost_ = true;  // バッファがあふれた
        if (lost_) return;
        const char* p = reinterpret_cast<const char*>(buffer_.data());
        for (;;) {
            const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(p);
            const std::filesystem::path relative(std::wstring_view(info->FileName, info->FileNameLength / sizeof(wchar_t)));
            // IDE の自動のビルド先の中は、量が多く要らないので知らせない
            if (!(relative.has_parent_path() && relative.begin()->wstring().starts_with(L"cmake-build-presto-"))) paths_.insert(dir_ / relative);
            if (!info->NextEntryOffset) break;
            p += info->NextEntryOffset;
        }
        if (paths_.size() > kMaxPaths) lost_ = true;
    }

    void flush() {
        if (!lost_ && paths_.empty()) return;
        std::vector<std::filesystem::path> list;
        if (!lost_) list.assign(paths_.begin(), paths_.end());
        paths_.clear();
        lost_ = false;
        callback_(std::move(list));
    }

    void loop() {
        const HANDLE events[] = {stop_, ov_.hEvent};
        ULONGLONG deadline = 0;  // 0 は、溜まっている変更なし
        for (;;) {
            DWORD timeout = INFINITE;
            if (deadline) {
                const ULONGLONG now = GetTickCount64();
                if (now >= deadline) {  // 変更が続いていても、期限が来たら先に知らせる
                    flush();
                    deadline = 0;
                } else {
                    timeout = static_cast<DWORD>(deadline - now);
                }
            }
            const DWORD r = WaitForMultipleObjects(2, events, FALSE, timeout);
            if (r == WAIT_TIMEOUT) continue;
            if (r != WAIT_OBJECT_0 + 1) return;

            DWORD bytes = 0;
            const DWORD err = GetOverlappedResult(handle_, &ov_, &bytes, FALSE) ? 0 : GetLastError();
            pending_ = false;
            if (err) lost_ = true;
            else collect(bytes);
            // ERROR_OPERATION_ABORTED は、最初の要求を出したスレッドが先に終わった場合。出し直せば続けられる
            const bool dead = err && err != ERROR_NOTIFY_ENUM_DIR && err != ERROR_OPERATION_ABORTED;
            if (dead || !arm()) {  // 監視しているフォルダ自体が消えたなど
                lost_ = true;
                flush();
                return;
            }
            if (!deadline && (lost_ || !paths_.empty())) deadline = GetTickCount64() + kBatchMs;
        }
    }

    OnChange callback_;
    std::filesystem::path dir_;
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    HANDLE stop_ = nullptr;
    OVERLAPPED ov_{};
    bool pending_ = false;
    std::vector<DWORD> buffer_ = std::vector<DWORD>(kBufferBytes / sizeof(DWORD));
    std::set<std::filesystem::path> paths_;
    bool lost_ = false;
    std::thread thread_;
};

}  // namespace java
