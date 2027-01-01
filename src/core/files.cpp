#include "core/files.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <new>
#include <set>
#include <system_error>
#include <thread>

#include "core/i18n.h"
#include "core/text.h"

namespace core {

namespace fs = std::filesystem;

namespace {

constexpr std::wstring_view kTempPrefix = L"~cpp-editor-";

std::string errorText(DWORD code) {
    return ensureUtf8(std::system_category().message(static_cast<int>(code))) + " (" + std::to_string(code) + ")";
}

bool present(const fs::path& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

fs::path tempPathFor(const fs::path& target) {
    static std::atomic<unsigned> counter{0};
    std::wstring name(kTempPrefix);
    name += std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) + L"-" +
            std::to_wstring(++counter) + L".tmp";
    return target.parent_path() / name;
}

// 成功なら 0、失敗なら Win32 のエラー番号
DWORD writeNewFile(const fs::path& p, std::string_view bytes) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD err = 0;
    while (!bytes.empty() && !err) {
        const DWORD n = static_cast<DWORD>(std::min<size_t>(bytes.size(), 1 << 20));
        DWORD written = 0;
        if (!WriteFile(h, bytes.data(), n, &written, nullptr)) err = GetLastError();
        bytes.remove_prefix(written);
    }
    if (!err && !FlushFileBuffers(h)) err = GetLastError();
    CloseHandle(h);
    if (err) DeleteFileW(p.c_str());
    return err;
}

// temp を target の位置に置く
DWORD replaceWith(const fs::path& temp, const fs::path& target) {
    DWORD err = 0;
    // ウイルス対策などが一瞬だけ開いていることがあるので、少しだけやり直す
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (attempt) Sleep(10);
        if (present(target)) {
            // ReplaceFile は元の属性、アクセス権、作成日時を引き継ぐ
            if (ReplaceFileW(target.c_str(), temp.c_str(), nullptr,
                             REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, nullptr, nullptr))
                return 0;
        } else if (MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
            return 0;
        }
        err = GetLastError();
    }
    return err;
}

}  // namespace

fs::path exeDir() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n < buf.size()) {
            buf.resize(n);
            return fs::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
}

fs::path findTool(const fs::path& relative) {
    fs::path dir = exeDir();
    for (int up = 0; up <= 6; ++up) {
        fs::path candidate = (dir / L"tools" / relative).make_preferred();
        if (present(candidate)) return candidate;
        if (dir == dir.parent_path()) break;
        dir = dir.parent_path();
    }
    return {};
}

// 名前が cpp-editor だったころの設定と、フォルダーごとの状態を 1 回だけ写す。元のものは消さない。
// builds は絶対パスを含み、作り直せるので写さない
static void takeOverOldData(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    if (fs::exists(to / L"state.json", ec) || !fs::exists(from / L"state.json", ec)) return;
    fs::create_directories(to, ec);
    fs::copy(from / L"sessions", to / L"sessions", fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
    fs::copy_file(from / L"state.json", to / L"state.json", fs::copy_options::skip_existing, ec);
}

fs::path dataDir() {
    fs::path dir;
    std::error_code ec;
    if (const DWORD n = GetEnvironmentVariableW(L"CPP_EDITOR_DATA", nullptr, 0); n > 1) {
        std::wstring buf(n, L'\0');
        buf.resize(GetEnvironmentVariableW(L"CPP_EDITOR_DATA", buf.data(), n));
        dir = fs::absolute(buf, ec);
    }
    if (dir.empty()) {
        PWSTR local = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) {
            dir = fs::path(local) / L"wheatBread1306" / L"PrestoIDE";
            static std::once_flag once;
            std::call_once(once, [&] { takeOverOldData(fs::path(local) / L"cpp-editor", dir); });
        }
        CoTaskMemFree(local);
    }
    if (dir.empty()) dir = fs::temp_directory_path(ec) / L"PrestoIDE";
    fs::create_directories(dir, ec);
    return dir;
}

std::optional<std::string> readFile(const fs::path& p, uint64_t maxBytes) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;
    const std::unique_ptr<void, decltype(&CloseHandle)> closer(h, &CloseHandle);
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || static_cast<uint64_t>(size.QuadPart) > maxBytes) return std::nullopt;
    std::string out;
    try {
        out.resize(static_cast<size_t>(size.QuadPart));
    } catch (const std::bad_alloc&) {
        return std::nullopt;
    }
    size_t got = 0;
    while (got < out.size()) {
        const DWORD want = static_cast<DWORD>(std::min<size_t>(out.size() - got, 1 << 26));
        DWORD n = 0;
        if (!ReadFile(h, out.data() + got, want, &n, nullptr)) return std::nullopt;
        if (n == 0) break;  // 読んでいる間に短くなった
        got += n;
    }
    out.resize(got);
    return out;
}

bool writeFileAtomic(const fs::path& p, std::string_view bytes, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error) *error = core::trf("書き込めません ({}): {}", why, pathUtf8(p));  // 長いと末尾が省略されるので、理由を先に出す
        return false;
    };
    std::error_code ec;
    fs::path target = fs::absolute(p, ec);
    if (ec) return fail(errorText(static_cast<DWORD>(ec.value())));
    // シンボリックリンクはリンク先を書き換える (リンク自体を普通のファイルに変えない)
    if (fs::is_symlink(target, ec)) {
        fs::path real = fs::canonical(target, ec);
        if (ec) return fail(errorText(static_cast<DWORD>(ec.value())));
        target = std::move(real);
    }
    const DWORD attributes = GetFileAttributesW(target.c_str());
    const bool existed = attributes != INVALID_FILE_ATTRIBUTES;
    if (existed && (attributes & FILE_ATTRIBUTE_DIRECTORY)) return fail(core::tr("フォルダーです"));
    if (existed && (attributes & FILE_ATTRIBUTE_READONLY)) return fail(core::tr("読み取り専用です"));

    const fs::path temp = tempPathFor(target);
    if (const DWORD e = writeNewFile(temp, bytes)) return fail(errorText(e));
    if (const DWORD e = replaceWith(temp, target)) {
        // 元のファイルまで無くなっていたら、一時ファイルが唯一の内容なので消さない
        if (existed && !present(target)) return fail(core::trf("{}。内容は {} に残っています", errorText(e), pathUtf8(temp)));
        DeleteFileW(temp.c_str());
        return fail(errorText(e));
    }
    return true;
}

// ---- DirWatcher ----

struct DirWatcher::Impl {
    // post 済みのタスクと共有する。alive は持ち主のスレッドだけが触る
    struct Shared {
        bool alive = true;
        OnChange callback;
    };

    static constexpr DWORD kBufferBytes = 64 * 1024;  // ネットワークの先ではこれが上限
    static constexpr size_t kMaxPaths = 4096;         // これより多ければ「全部見直す」にまとめる
    static constexpr DWORD kBatchMs = 150;

    fs::path dir;
    Post post;
    std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    HANDLE handle = INVALID_HANDLE_VALUE;
    HANDLE stop = nullptr;
    OVERLAPPED ov{};
    bool pending = false;
    std::vector<DWORD> buffer = std::vector<DWORD>(kBufferBytes / sizeof(DWORD));
    std::thread thread;

    std::set<fs::path> paths;
    bool lost = false;

    bool arm() {
        pending = ReadDirectoryChangesW(handle, buffer.data(), kBufferBytes, TRUE,
                                        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                            FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE,
                                        nullptr, &ov, nullptr) != 0;
        return pending;
    }

    static bool insideBuildDir(const fs::path& relative) {
        return relative.has_parent_path() && relative.begin()->wstring().starts_with(kBuildDirPrefix);
    }

    void collect(DWORD bytes) {
        if (bytes == 0) lost = true;  // バッファがあふれた
        if (lost) return;
        const char* p = reinterpret_cast<const char*>(buffer.data());
        for (;;) {
            const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(p);
            const fs::path relative(std::wstring_view(info->FileName, info->FileNameLength / sizeof(wchar_t)));
            // writeFileAtomic の一時ファイルは知らせない
            if (!relative.filename().wstring().starts_with(kTempPrefix) && !insideBuildDir(relative)) paths.insert(dir / relative);
            if (!info->NextEntryOffset) break;
            p += info->NextEntryOffset;
        }
        if (paths.size() > kMaxPaths) lost = true;
    }

    void flush() {
        if (!lost && paths.empty()) return;
        std::vector<fs::path> list;
        if (!lost) list.assign(paths.begin(), paths.end());
        paths.clear();
        lost = false;
        post([s = shared, list = std::move(list)]() mutable {
            if (s->alive) s->callback(std::move(list));
        });
    }

    void loop() {
        const HANDLE events[] = {stop, ov.hEvent};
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
            const DWORD err = GetOverlappedResult(handle, &ov, &bytes, FALSE) ? 0 : GetLastError();
            pending = false;
            if (err) lost = true;
            else collect(bytes);
            // ERROR_OPERATION_ABORTED は、最初の要求を出したスレッドが先に終わった場合。出し直せば続けられる
            const bool dead = err && err != ERROR_NOTIFY_ENUM_DIR && err != ERROR_OPERATION_ABORTED;
            if (dead || !arm()) {  // 監視しているフォルダ自体が消えたなど
                lost = true;
                flush();
                return;
            }
            if (!deadline && (lost || !paths.empty())) deadline = GetTickCount64() + kBatchMs;
        }
    }

    ~Impl() {
        shared->alive = false;
        if (stop) SetEvent(stop);
        if (thread.joinable()) thread.join();
        if (pending) {
            DWORD n = 0;
            CancelIoEx(handle, &ov);
            GetOverlappedResult(handle, &ov, &n, TRUE);
        }
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        if (ov.hEvent) CloseHandle(ov.hEvent);
        if (stop) CloseHandle(stop);
    }
};

DirWatcher::DirWatcher(const fs::path& dir, Post post, OnChange cb) : impl_(std::make_unique<Impl>()) {
    Impl& m = *impl_;
    std::error_code ec;
    m.dir = fs::absolute(dir, ec).make_preferred();
    m.post = std::move(post);
    m.shared->callback = std::move(cb);
    m.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m.ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m.handle = CreateFileW(m.dir.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    // 最初の要求はここで出す。コンストラクタから戻った後の変更を取りこぼさないため
    if (!m.stop || !m.ov.hEvent || m.handle == INVALID_HANDLE_VALUE || !m.arm()) return;
    m.thread = std::thread([&m] {
        try {
            m.loop();
        } catch (...) {
            OutputDebugStringW(L"DirWatcher: 例外で監視を終了しました\n");
        }
    });
}

DirWatcher::~DirWatcher() = default;

}  // namespace core
