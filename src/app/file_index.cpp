#include "app/file_index.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace app {

namespace fs = std::filesystem;

namespace {

std::wstring lower(std::wstring_view s) {
    std::wstring r(s);
    CharLowerBuffW(r.data(), static_cast<DWORD>(r.size()));
    return r;
}

}  // namespace

bool ignoredDir(std::wstring_view name) {
    const std::wstring n = lower(name);
    static constexpr std::array<std::wstring_view, 9> list{L".git", L".vs", L".idea", L".vscode", L".cache",
                                                           L"node_modules", L"__pycache__", L"out", L"build"};
    return std::ranges::find(list, n) != list.end() || n.starts_with(L"build-") || n.starts_with(L"cmake-build-");
}

bool ignoredFile(std::wstring_view name) {
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring_view::npos) return false;
    const std::wstring e = lower(name.substr(dot));
    static constexpr std::array<std::wstring_view, 58> list{
        L".exe", L".dll", L".lib", L".obj", L".o", L".a", L".so", L".pdb", L".ilk", L".exp", L".idb", L".pch", L".res", L".bin",
        L".dat", L".wasm", L".sys", L".msi", L".class", L".pyc", L".ifc", L".png", L".jpg", L".jpeg", L".gif", L".bmp", L".ico",
        L".cur", L".webp", L".tga", L".dds", L".psd", L".tif", L".tiff", L".wav", L".mp3", L".ogg", L".flac", L".m4a", L".mp4",
        L".avi", L".mov", L".mkv", L".webm", L".zip", L".7z", L".rar", L".gz", L".xz", L".tar", L".tgz", L".bz2", L".zst", L".ttf",
        L".otf", L".ttc", L".woff", L".woff2"};
    return std::ranges::find(list, e) != list.end();
}

struct FileIndex::Impl {
    fs::path root;
    core::Post post;
    std::vector<fs::path> files;                                        // 持ち主のスレッドだけが触る
    std::shared_ptr<Impl*> alive = std::make_shared<Impl*>(this);       // 同じく
    std::mutex m;
    std::condition_variable cv;
    bool stop = false, wanted = true, first = true;
    std::atomic<bool> cancel = false;
    std::thread thread;

    std::vector<fs::path> scan() {
        constexpr size_t kMax = 100000;
        std::vector<fs::path> found;
        std::vector<fs::path> dirs{fs::path()};
        while (!dirs.empty() && found.size() < kMax && !cancel) {
            const fs::path rel = std::move(dirs.back());
            dirs.pop_back();
            WIN32_FIND_DATAW d;
            const HANDLE h = FindFirstFileExW((root / rel / L"*").c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr,
                                              FIND_FIRST_EX_LARGE_FETCH);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                const std::wstring_view name = d.cFileName;
                if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    if (name == L"." || name == L".." || (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || ignoredDir(name)) continue;
                    dirs.push_back(rel / name);
                } else if (!ignoredFile(name)) {
                    found.push_back(rel / name);
                }
            } while (found.size() < kMax && FindNextFileW(h, &d));
            FindClose(h);
        }
        std::ranges::sort(found);
        return found;
    }

    void loop() {
        std::unique_lock lock(m);
        while (true) {
            cv.wait(lock, [&] { return stop || wanted; });
            if (!stop && !first) cv.wait_for(lock, std::chrono::milliseconds(500), [&] { return stop; });
            if (stop) return;
            first = wanted = false;
            lock.unlock();
            try {
                auto result = std::make_shared<std::vector<fs::path>>(scan());
                if (!cancel)
                    post([weak = aliveForThread, result] {
                        if (const auto self = weak.lock()) (*self)->files = std::move(*result);
                    });
            } catch (const std::exception&) {
                // 読めない名前などで失敗しても、前の一覧を使い続ける
            }
            lock.lock();
        }
    }
    std::weak_ptr<Impl*> aliveForThread = alive;
};

FileIndex::FileIndex(fs::path root, core::Post post) : impl_(std::make_unique<Impl>()) {
    impl_->root = std::move(root);
    impl_->post = std::move(post);
    impl_->thread = std::thread([i = impl_.get()] { i->loop(); });
}

FileIndex::~FileIndex() {
    impl_->alive.reset();
    impl_->cancel = true;
    {
        std::lock_guard lock(impl_->m);
        impl_->stop = true;
    }
    impl_->cv.notify_one();
    impl_->thread.join();
}

const std::vector<fs::path>& FileIndex::files() const { return impl_->files; }

void FileIndex::refresh() {
    {
        std::lock_guard lock(impl_->m);
        impl_->wanted = true;
    }
    impl_->cv.notify_one();
}

}  // namespace app
