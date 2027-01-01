// WebView2 の実装。COM の型はこのファイルだけに閉じ込める
#include "app/web_view.h"

#include "app/media_view.h"

#include <windows.h>

#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <wrl/event.h>

#pragma warning(push, 0)
#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"
#pragma warning(pop)

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "core/i18n.h"

#include "core/files.h"
#include "core/safe_path.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr const char* kRuntimeUrl = "https://developer.microsoft.com/microsoft-edge/webview2/";
constexpr const wchar_t* kTempFolderName = L"cpp-editor-web";

std::string takeCoString(LPWSTR raw) {
    if (!raw) return {};
    std::string s = core::toUtf8(raw);
    CoTaskMemFree(raw);
    return s;
}

std::string toLowerAscii(std::string_view s) {
    std::string r(s);
    for (char& c : r)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return r;
}

COREWEBVIEW2_COLOR toWebColor(ui::Color c) {
    return {static_cast<BYTE>(c.alpha <= 0.0f ? 0 : 255),
            static_cast<BYTE>((c.rgb >> 16) & 255),
            static_cast<BYTE>((c.rgb >> 8) & 255),
            static_cast<BYTE>(c.rgb & 255)};
}

fs::path tempRootDir() {
    wchar_t buf[MAX_PATH + 2]{};
    const DWORD n = GetTempPathW(MAX_PATH + 1, buf);
    if (n == 0 || n > MAX_PATH) return fs::temp_directory_path() / kTempFolderName;
    return fs::path(buf, buf + n) / kTempFolderName;
}

fs::path nextUserDataDir() {
    static std::atomic<uint64_t> seq{0};
    const std::wstring name = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++seq);
    return tempRootDir() / name;
}

bool isProcessAlive(DWORD pid) {
    if (pid == 0) return false;
    const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;  // 権限不足なら存在している
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(h, &code) != FALSE && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

// 前の異常終了の残り (動いていない PID のフォルダ) を裏で消す。1 プロセスで 1 回だけ
void sweepStaleTempDirsOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        const fs::path root = tempRootDir();
        const DWORD selfPid = GetCurrentProcessId();
        std::thread([root, selfPid] {
            std::error_code ec;
            if (!fs::exists(root, ec)) return;
            for (const auto& entry : fs::directory_iterator(root, ec)) {
                if (ec) break;
                if (!entry.is_directory(ec)) continue;
                const std::wstring name = entry.path().filename().wstring();
                const size_t dash = name.find(L'-');
                if (dash == std::wstring::npos || dash == 0) continue;
                DWORD pid = 0;
                bool ok = true;
                for (size_t i = 0; i < dash; ++i) {
                    if (name[i] < L'0' || name[i] > L'9') {
                        ok = false;
                        break;
                    }
                    pid = pid * 10 + static_cast<DWORD>(name[i] - L'0');
                }
                if (!ok || pid == 0 || pid == selfPid || isProcessAlive(pid)) continue;
                fs::remove_all(entry.path(), ec);
            }
        }).detach();
    });
}

void removeDirWithRetry(const fs::path& dir, int maxAttempts, DWORD intervalMs) {
    if (dir.empty()) return;
    std::error_code ec;
    for (int i = 0; i < maxAttempts; ++i) {
        if (!fs::exists(dir, ec)) break;
        fs::remove_all(dir, ec);
        if (!fs::exists(dir, ec)) break;
        if (i + 1 < maxAttempts) Sleep(intervalMs);
    }
    // 親フォルダが空なら一緒に片付ける (空でなければ何もしない)
    fs::remove(dir.parent_path(), ec);
}

// 破棄済みの環境と一時フォルダの掃除を管理する。
// WebView の破棄後も BrowserProcessExited を受け取るため env を一時的に保持し、プロセス終了後に裏スレッドで消す
struct PendingCleanup {
    ComPtr<ICoreWebView2Environment> env;
    EventRegistrationToken exitToken{};
    bool hasExitToken = false;
    fs::path dir;
    DWORD browserPid = 0;
    std::atomic<bool> exited{false};
};

struct CleanupManager {
    std::mutex mu;
    std::vector<std::shared_ptr<PendingCleanup>> items;

    static CleanupManager& get() {
        static CleanupManager m;
        return m;
    }

    void add(std::shared_ptr<PendingCleanup> item) {
        std::lock_guard lock(mu);
        items.push_back(std::move(item));
    }

    void remove(const std::shared_ptr<PendingCleanup>& item) {
        std::lock_guard lock(mu);
        std::erase(items, item);
    }

    std::vector<std::shared_ptr<PendingCleanup>> snapshot() {
        std::lock_guard lock(mu);
        return items;
    }
};

void finishCleanupAsync(std::shared_ptr<PendingCleanup> item) {
    if (item->env && item->hasExitToken) {
        ComPtr<ICoreWebView2Environment5> env5;
        if (SUCCEEDED(item->env.As(&env5))) env5->remove_BrowserProcessExited(item->exitToken);
        item->hasExitToken = false;
    }
    item->env.Reset();
    const fs::path dir = item->dir;
    CleanupManager::get().remove(item);
    std::thread([dir] { removeDirWithRetry(dir, 15, 100); }).detach();
}

// ページ側で使うキーはアプリに奪われずページへ渡す
bool isPageKey(const ui::KeyChord& k, bool devTools) {
    if (k.ctrl && !k.alt && !k.shift) {
        switch (k.vk) {
            case 'C':
            case 'V':
            case 'X':
            case 'A':
            case 'Z':
            case 'Y':
            case 'F':
            case 'R':
            case VK_F5:
                return true;
            default: break;
        }
    }
    if (k.ctrl && k.shift && !k.alt) {
        if (k.vk == 'Z') return true;
        if (devTools && k.vk == 'I') return true;
    }
    if (!k.ctrl && !k.alt && !k.shift) {
        if (k.vk == VK_F5) return true;
        if (devTools && k.vk == VK_F12) return true;
    }
    if (k.alt && !k.ctrl && !k.shift && (k.vk == VK_LEFT || k.vk == VK_RIGHT)) return true;
    return false;
}

// ---- 仮想ホストのパス検証と MIME ----

const char* mimeForPath(const fs::path& p) {
    const std::string ext = toLowerAscii(core::toUtf8(p.extension().wstring()));
    if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "text/javascript; charset=utf-8";
    if (ext == ".wasm") return "application/wasm";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".gif") return "image/gif";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".webp") return "image/webp";
    if (ext == ".txt") return "text/plain; charset=utf-8";
    if (ext == ".data") return "application/octet-stream";
    return mediaMime(p);  // bmp / ico と、音声・動画 (どれでもなければ application/octet-stream)
}

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::optional<std::string> percentDecode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%') {
            if (i + 2 >= s.size()) return std::nullopt;
            const int hi = hexVal(s[i + 1]), lo = hexVal(s[i + 2]);
            if (hi < 0 || lo < 0) return std::nullopt;
            const char ch = static_cast<char>((hi << 4) | lo);
            if (ch == '\0') return std::nullopt;
            out.push_back(ch);
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

struct ParsedUri {
    std::string host;
    std::string path;
};

std::optional<ParsedUri> parseHttpUri(std::string_view uri) {
    size_t pos = 0;
    if (uri.starts_with("https://")) pos = 8;
    else if (uri.starts_with("http://")) pos = 7;
    else return std::nullopt;

    const size_t slash = uri.find('/', pos);
    std::string_view authority = slash == std::string_view::npos ? uri.substr(pos) : uri.substr(pos, slash - pos);
    if (const size_t user = authority.rfind('@'); user != std::string_view::npos) authority.remove_prefix(user + 1);
    const size_t colon = authority.find(':');
    if (colon != std::string_view::npos) authority = authority.substr(0, colon);
    if (authority.empty()) return std::nullopt;

    std::string_view rest = slash == std::string_view::npos ? std::string_view("/") : uri.substr(slash);
    const size_t cut = rest.find_first_of("?#");
    if (cut != std::string_view::npos) rest = rest.substr(0, cut);
    return ParsedUri{toLowerAscii(authority), std::string(rest)};
}

// フォルダの外に出るパスや、返してはいけないファイルは nullopt を返す
std::optional<fs::path> resolveVirtualPath(const fs::path& root, std::string_view rawPath, bool allowDotNames) {
    const auto decoded = percentDecode(rawPath);
    if (!decoded) return std::nullopt;
    std::string rel = *decoded;
    if (rel.empty() || rel.back() == '/') rel += "index.html";
    return core::resolveUnder(root, rel, allowDotNames);
}

ComPtr<ICoreWebView2WebResourceResponse> makeResponse(ICoreWebView2Environment* env, int status, const wchar_t* reason,
                                                      std::string_view body, const std::string& headers) {
    ComPtr<IStream> stream;
    if (!body.empty()) {
        stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(body.data()), static_cast<UINT>(body.size())));
    }
    ComPtr<ICoreWebView2WebResourceResponse> resp;
    env->CreateWebResourceResponse(stream.Get(), status, reason, core::toWide(headers).c_str(), &resp);
    return resp;
}

// 仮想ホストのファイル 1 本の読み込み結果。Range が付いていれば、その範囲だけ読む (動画・音声のシーク用)
struct LoadedFile {
    bool found = false;
    int status = 200;  // 200 全体 / 206 一部 / 413 大きすぎる / 416 範囲が外
    std::string body;
    std::string contentRange;  // 206 / 416 のときの Content-Range の値
};

// 1 回の応答で返す最大のバイト数 (大きな動画を丸ごとメモリに載せない。続きは次の Range 要求で来る)
constexpr uint64_t kMaxRangeChunk = 16ull * 1024 * 1024;
// 範囲の指定が無いときに、丸ごと返す上限
constexpr uint64_t kMaxWholeFile = 512ull * 1024 * 1024;

void loadWhole(const fs::path& path, LoadedFile& out) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (!ec && size > kMaxWholeFile) {
        out.found = true;
        out.status = 413;
        return;
    }
    if (auto all = core::readFile(path, kMaxWholeFile)) {
        out.found = true;
        out.body = std::move(*all);
    }
}

LoadedFile loadVirtualFile(const fs::path& path, const std::string& rangeHeader) {
    LoadedFile out;
    if (rangeHeader.empty()) {
        loadWhole(path, out);
        return out;
    }
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return out;
    const uint64_t size = static_cast<uint64_t>(fs::file_size(path, ec));
    if (ec) return out;
    ByteRange range;
    const RangeKind kind = parseByteRange(rangeHeader, size, range);
    if (kind == RangeKind::None) {
        loadWhole(path, out);
        return out;
    }
    out.found = true;
    if (kind == RangeKind::Unsatisfiable) {
        out.status = 416;
        out.contentRange = "bytes */" + std::to_string(size);
        return out;
    }
    range.last = std::min(range.last, range.first + kMaxRangeChunk - 1);
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        out.found = false;
        return out;
    }
    in.seekg(static_cast<std::streamoff>(range.first));
    out.body.resize(static_cast<size_t>(range.last - range.first + 1));
    in.read(out.body.data(), static_cast<std::streamsize>(out.body.size()));
    if (in.gcount() <= 0) {
        out.found = false;
        return out;
    }
    out.body.resize(static_cast<size_t>(in.gcount()));
    out.status = 206;
    out.contentRange = "bytes " + std::to_string(range.first) + "-" + std::to_string(range.first + out.body.size() - 1) + "/" + std::to_string(size);
    return out;
}

std::string describeCreateError(HRESULT hr) {
    if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
        return core::trf("表示には Microsoft Edge WebView2 Runtime が必要です。\nインストールしてから「もう一度試す」を押してください。\n配布元: {}",
                         kRuntimeUrl);
    }
    const std::string code = std::format("0x{:08X}", static_cast<uint32_t>(hr));
    return core::trf("WebView2 を初期化できませんでした ({})。\nMicrosoft Edge WebView2 Runtime が入っているか確かめ、「もう一度試す」を押してください。\n配布元: {}",
                     code, kRuntimeUrl);
}

}  // namespace

struct WebView::Impl {
    WebView* self = nullptr;
    core::Post post;
    WebViewOptions options;
    std::optional<VirtualHost> virtualHost;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    HWND rootHwnd = nullptr;
    bool subclassed = false;

    ComPtr<ICoreWebView2Environment> env;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2Controller2> controller2;
    ComPtr<ICoreWebView2> webview;
    std::shared_ptr<PendingCleanup> cleanup;
    fs::path userDataDir;
    std::wstring registeredFilterHost;

    bool started = false;
    bool ready = false;
    bool failed = false;
    bool loading = false;
    bool pendingFocus = false;
    bool ownHtml = false;  // html() の移動がまだ通知されていない
    bool canGoBack = false;
    bool canGoForward = false;
    struct PendingResource {
        ComPtr<ICoreWebView2WebResourceRequestedEventArgs> args;
        ComPtr<ICoreWebView2Deferral> deferral;
    };
    uint64_t nextResourceId = 0;
    std::map<uint64_t, PendingResource> pendingResources;
    std::string url;
    std::string title;
    std::string errorTitle;
    std::string errorDetail;

    std::optional<std::string> pendingUrl;
    std::optional<std::string> pendingHtml;
    std::vector<std::pair<std::string, std::function<void(bool, std::string)>>> pendingScripts;

    ui::Rect retryRect{};
    ui::Rect linkRect{};
    bool retryHover = false;
    bool linkHover = false;

    static LRESULT CALLBACK rootProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
        if (m == WM_NCDESTROY) RemoveWindowSubclass(h, rootProc, id);
        if (m == WM_MOVE || m == WM_MOVING || m == WM_WINDOWPOSCHANGED) {
            auto* impl = reinterpret_cast<Impl*>(data);
            if (impl && impl->controller) impl->controller->NotifyParentWindowPositionChanged();
        }
        return DefSubclassProc(h, m, w, l);
    }

    void attachRoot() {
        if (subclassed || !self->hwnd()) return;
        rootHwnd = GetAncestor(self->hwnd(), GA_ROOT);
        if (rootHwnd) {
            subclassed = SetWindowSubclass(rootHwnd, rootProc, reinterpret_cast<UINT_PTR>(this), reinterpret_cast<DWORD_PTR>(this)) != FALSE;
        }
    }

    void detachRoot() {
        if (subclassed && rootHwnd && IsWindow(rootHwnd)) {
            RemoveWindowSubclass(rootHwnd, rootProc, reinterpret_cast<UINT_PTR>(this));
        }
        subclassed = false;
        rootHwnd = nullptr;
    }

    void notifyState() {
        if (self->onStateChanged) self->onStateChanged();
    }

    void setError(std::string heading, std::string detail) {
        failed = true;
        ready = false;
        loading = false;
        errorTitle = std::move(heading);
        errorDetail = std::move(detail);
        if (controller) controller->put_IsVisible(FALSE);
        self->invalidate();
        notifyState();
    }

    void releaseControllerOnly() {
        auto pending = std::move(pendingResources);
        pendingResources.clear();
        for (auto& [_, r] : pending) {
            if (r.deferral) r.deferral->Complete();
        }
        webview.Reset();
        controller2.Reset();
        if (controller) {
            controller->Close();
            controller.Reset();
        }
        ready = false;
        loading = false;
        registeredFilterHost.clear();
    }

    void handOffCleanup() {
        alive = std::make_shared<bool>(true);  // 前の環境からの通知を、ここから先は捨てる
        releaseControllerOnly();
        if (cleanup) {
            auto item = std::move(cleanup);
            env.Reset();
            if (item->exited.load() || item->browserPid == 0 || !item->hasExitToken) {
                finishCleanupAsync(std::move(item));
            }
            // hasExitToken && browserPid != 0 && !exited のときは BrowserProcessExited で消される (CleanupManager が保持)
        } else if (!userDataDir.empty()) {
            const fs::path dir = userDataDir;
            std::thread([dir] { removeDirWithRetry(dir, 15, 100); }).detach();
        }
        env.Reset();
        userDataDir.clear();
    }

    void start() {
        if (started) return;
        started = true;
        failed = false;
        errorTitle.clear();
        errorDetail.clear();
        self->invalidate();
        sweepStaleTempDirsOnce();

        userDataDir = nextUserDataDir();
        std::error_code ec;
        fs::create_directories(userDataDir, ec);

        const std::weak_ptr<bool> weak = alive;
        const fs::path dir = userDataDir;
        auto envHandler = Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, weak, dir](HRESULT hr, ICoreWebView2Environment* createdEnv) -> HRESULT {
                if (weak.expired()) {
                    // 破棄後に環境作成が終わった場合は即座に一時フォルダを消す
                    std::thread([dir] { removeDirWithRetry(dir, 15, 100); }).detach();
                    return S_OK;
                }
                if (FAILED(hr) || !createdEnv) {
                    setError(hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ? core::tr("WebView2 Runtime が見つかりません")
                                                                            : core::tr("WebView2 を初期化できません"),
                             describeCreateError(hr));
                    std::thread([dir] { removeDirWithRetry(dir, 10, 100); }).detach();
                    userDataDir.clear();
                    return S_OK;
                }
                onEnvironmentCreated(createdEnv);
                return S_OK;
            });

        ComPtr<CoreWebView2EnvironmentOptions> envOptions;
        if (options.offline) {
            envOptions = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
            // WebRTC の UDP は CSP でもプロキシーでも止まらないので、別に止める
            envOptions->put_AdditionalBrowserArguments(
                L"--proxy-server=http://127.0.0.1:1 --proxy-bypass-list=<-loopback> --webrtc-ip-handling-policy=disable_non_proxied_udp "
                L"--force-webrtc-ip-handling-policy=disable_non_proxied_udp");
        }
        const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, userDataDir.c_str(), envOptions.Get(), envHandler.Get());
        if (FAILED(hr)) {
            setError(hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ? core::tr("WebView2 Runtime が見つかりません")
                                                                    : core::tr("WebView2 を初期化できません"),
                     describeCreateError(hr));
            std::thread([dir] { removeDirWithRetry(dir, 10, 100); }).detach();
            userDataDir.clear();
        }
    }

    void onEnvironmentCreated(ICoreWebView2Environment* createdEnv) {
        env = createdEnv;
        cleanup = std::make_shared<PendingCleanup>();
        cleanup->env = env;
        cleanup->dir = userDataDir;
        CleanupManager::get().add(cleanup);

        ComPtr<ICoreWebView2Environment5> env5;
        if (SUCCEEDED(env.As(&env5))) {
            auto item = cleanup;
            const std::weak_ptr<bool> weak = alive;
            auto exitHandler = Callback<ICoreWebView2BrowserProcessExitedEventHandler>(
                [item, weak](ICoreWebView2Environment*, ICoreWebView2BrowserProcessExitedEventArgs* args) -> HRESULT {
                    if (args) {
                        UINT32 pid = 0;
                        if (SUCCEEDED(args->get_BrowserProcessId(&pid)) && pid != 0) item->browserPid = pid;
                    }
                    item->exited.store(true);
                    // すでに WebView が破棄されて手放されていればここでフォルダを消す
                    if (weak.expired()) finishCleanupAsync(item);
                    return S_OK;
                });
            if (SUCCEEDED(env5->add_BrowserProcessExited(exitHandler.Get(), &cleanup->exitToken))) {
                cleanup->hasExitToken = true;
            }
        }

        const std::weak_ptr<bool> weak = alive;
        auto ctrlHandler = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this, weak](HRESULT hr, ICoreWebView2Controller* createdCtrl) -> HRESULT {
                if (weak.expired()) {
                    if (createdCtrl) createdCtrl->Close();
                    return S_OK;
                }
                if (FAILED(hr) || !createdCtrl) {
                    setError(core::tr("WebView2 の表示領域を作れません"), describeCreateError(hr));
                    return S_OK;
                }
                onControllerCreated(createdCtrl);
                return S_OK;
            });

        HRESULT hr = E_FAIL;
        ComPtr<ICoreWebView2Environment10> env10;
        if (SUCCEEDED(env.As(&env10))) {
            ComPtr<ICoreWebView2ControllerOptions> opts;
            if (SUCCEEDED(env10->CreateCoreWebView2ControllerOptions(&opts)) && opts) {
                opts->put_IsInPrivateModeEnabled(TRUE);
                hr = env10->CreateCoreWebView2ControllerWithOptions(self->hwnd(), opts.Get(), ctrlHandler.Get());
            }
        }
        if (FAILED(hr)) {
            hr = env->CreateCoreWebView2Controller(self->hwnd(), ctrlHandler.Get());
        }
        if (FAILED(hr)) {
            setError(core::tr("WebView2 の表示領域を作れません"), describeCreateError(hr));
        }
    }

    void onControllerCreated(ICoreWebView2Controller* createdCtrl) {
        controller = createdCtrl;
        controller.As(&controller2);
        if (FAILED(controller->get_CoreWebView2(&webview)) || !webview) {
            setError(core::tr("WebView2 を取得できません"), describeCreateError(E_FAIL));
            return;
        }
        UINT32 bpid = 0;
        if (SUCCEEDED(webview->get_BrowserProcessId(&bpid)) && cleanup) cleanup->browserPid = bpid;

        applyOptions();
        registerEvents();
        applyVirtualHostFilter();

        RECT rc{};
        GetClientRect(self->hwnd(), &rc);
        controller->put_Bounds(rc);
        controller->put_IsVisible(self->visible() ? TRUE : FALSE);

        ready = true;
        failed = false;
        self->invalidate();
        notifyState();

        if (pendingHtml) {
            const std::string doc = std::move(*pendingHtml);
            pendingHtml.reset();
            ownHtml = SUCCEEDED(webview->NavigateToString(core::toWide(doc).c_str()));
        } else if (pendingUrl) {
            const std::string target = std::move(*pendingUrl);
            pendingUrl.reset();
            webview->Navigate(core::toWide(target).c_str());
        }
        auto scripts = std::move(pendingScripts);
        pendingScripts.clear();
        for (auto& [expr, done] : scripts) runScript(expr, std::move(done));

        if (pendingFocus) {
            pendingFocus = false;
            if (self->visible()) controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        }
    }

    void applyOptions() {
        if (controller2) controller2->put_DefaultBackgroundColor(toWebColor(options.background));
        if (!webview) return;
        ComPtr<ICoreWebView2Settings> s;
        if (SUCCEEDED(webview->get_Settings(&s)) && s) {
            s->put_IsScriptEnabled(options.scriptEnabled ? TRUE : FALSE);
            s->put_AreDevToolsEnabled(options.devToolsEnabled ? TRUE : FALSE);
            s->put_IsStatusBarEnabled(FALSE);
        }
    }

    void applyVirtualHostFilter() {
        if (!webview) return;
        if (!registeredFilterHost.empty()) {
            webview->RemoveWebResourceRequestedFilter((L"https://" + registeredFilterHost + L"/*").c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
            webview->RemoveWebResourceRequestedFilter((L"http://" + registeredFilterHost + L"/*").c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
            registeredFilterHost.clear();
        }
        if (virtualHost && !virtualHost->host.empty()) {
            registeredFilterHost = core::toWide(toLowerAscii(virtualHost->host));
            webview->AddWebResourceRequestedFilter((L"https://" + registeredFilterHost + L"/*").c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
            webview->AddWebResourceRequestedFilter((L"http://" + registeredFilterHost + L"/*").c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
        }
    }

    void syncNavState() {
        if (!webview) return;
        LPWSTR src = nullptr;
        if (SUCCEEDED(webview->get_Source(&src))) url = takeCoString(src);
        LPWSTR docTitle = nullptr;
        if (SUCCEEDED(webview->get_DocumentTitle(&docTitle))) title = takeCoString(docTitle);
        BOOL back = FALSE, fwd = FALSE;
        webview->get_CanGoBack(&back);
        webview->get_CanGoForward(&fwd);
        canGoBack = back != FALSE;
        canGoForward = fwd != FALSE;
        notifyState();
    }

    void registerEvents() {
        const std::weak_ptr<bool> weak = alive;
        EventRegistrationToken tok{};

        // フォーカス
        controller->add_GotFocus(
            Callback<ICoreWebView2FocusChangedEventHandler>([this, weak](ICoreWebView2Controller*, IUnknown*) -> HRESULT {
                if (!weak.expired() && self->onFocusChanged) self->onFocusChanged(true);
                return S_OK;
            }).Get(),
            &tok);
        controller->add_LostFocus(
            Callback<ICoreWebView2FocusChangedEventHandler>([this, weak](ICoreWebView2Controller*, IUnknown*) -> HRESULT {
                if (!weak.expired() && self->onFocusChanged) self->onFocusChanged(false);
                return S_OK;
            }).Get(),
            &tok);

        // キーの横取り
        controller->add_AcceleratorKeyPressed(
            Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
                [this, weak](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
                    if (weak.expired() || !args) return S_OK;
                    COREWEBVIEW2_KEY_EVENT_KIND kind{};
                    UINT vk = 0;
                    if (FAILED(args->get_KeyEventKind(&kind)) || FAILED(args->get_VirtualKey(&vk))) return S_OK;
                    if (kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN && kind != COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN) return S_OK;
                    if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) return S_OK;
                    const ui::KeyChord chord{vk, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_MENU) < 0};
                    if (self->handleAccelerator(chord)) args->put_Handled(TRUE);
                    return S_OK;
                }).Get(),
            &tok);

        // ナビゲーションの横取りと状態更新
        webview->add_NavigationStarting(
            Callback<ICoreWebView2NavigationStartingEventHandler>(
                [this, weak](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                    if (weak.expired() || !args) return S_OK;
                    bool canceled = false;
                    LPWSTR raw = nullptr;
                    if (SUCCEEDED(args->get_Uri(&raw))) {
                        const std::string target = takeCoString(raw);
                        const bool own = std::exchange(ownHtml, false) && (target.starts_with("data:") || target == "about:blank");  // html() で出した自分の内容
                        if (!own && self->onNavigate && self->onNavigate(target, false)) {
                            args->put_Cancel(TRUE);
                            canceled = true;
                        }
                    }
                    if (!canceled) {
                        loading = true;
                        notifyState();
                    }
                    return S_OK;
                }).Get(),
            &tok);

        webview->add_NewWindowRequested(
            Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [this, weak](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                    if (weak.expired() || !args) return S_OK;
                    args->put_Handled(TRUE);  // 新しいウィンドウは開かない
                    LPWSTR raw = nullptr;
                    if (SUCCEEDED(args->get_Uri(&raw))) {
                        const std::string target = takeCoString(raw);
                        if (self->onNavigate && self->onNavigate(target, true)) return S_OK;
                        if (!target.empty() && webview) webview->Navigate(core::toWide(target).c_str());
                    }
                    return S_OK;
                }).Get(),
            &tok);

        webview->add_NavigationCompleted(
            Callback<ICoreWebView2NavigationCompletedEventHandler>([this, weak](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                if (!weak.expired()) {
                    loading = false;
                    syncNavState();
                }
                return S_OK;
            }).Get(),
            &tok);
        webview->add_SourceChanged(
            Callback<ICoreWebView2SourceChangedEventHandler>([this, weak](ICoreWebView2*, ICoreWebView2SourceChangedEventArgs*) -> HRESULT {
                if (!weak.expired()) syncNavState();
                return S_OK;
            }).Get(),
            &tok);
        webview->add_HistoryChanged(
            Callback<ICoreWebView2HistoryChangedEventHandler>([this, weak](ICoreWebView2*, IUnknown*) -> HRESULT {
                if (!weak.expired()) syncNavState();
                return S_OK;
            }).Get(),
            &tok);
        webview->add_DocumentTitleChanged(
            Callback<ICoreWebView2DocumentTitleChangedEventHandler>([this, weak](ICoreWebView2*, IUnknown*) -> HRESULT {
                if (!weak.expired()) syncNavState();
                return S_OK;
            }).Get(),
            &tok);

        webview->add_WebMessageReceived(
            Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                [this, weak](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                    if (weak.expired() || !args || !self->onMessage) return S_OK;
                    LPWSTR rawSource = nullptr, rawJson = nullptr;
                    if (FAILED(args->get_Source(&rawSource))) return S_OK;
                    const std::string source = takeCoString(rawSource);
                    if (FAILED(args->get_WebMessageAsJson(&rawJson))) return S_OK;
                    self->onMessage(source, takeCoString(rawJson));
                    return S_OK;
                }).Get(),
            &tok);

        // 権限要求はすべて拒否
        webview->add_PermissionRequested(
            Callback<ICoreWebView2PermissionRequestedEventHandler>(
                [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
                    if (args) args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
                    return S_OK;
                }).Get(),
            &tok);

        // ほかのアプリの起動 (mailto: や ms-*:) は、iframe の中からも拒否
        ComPtr<ICoreWebView2_18> wv18;
        if (SUCCEEDED(webview.As(&wv18))) {
            wv18->add_LaunchingExternalUriScheme(
                Callback<ICoreWebView2LaunchingExternalUriSchemeEventHandler>(
                    [](ICoreWebView2*, ICoreWebView2LaunchingExternalUriSchemeEventArgs* args) -> HRESULT {
                        if (args) args->put_Cancel(TRUE);
                        return S_OK;
                    }).Get(),
                &tok);
        }

        // ダウンロードは拒否
        ComPtr<ICoreWebView2_4> wv4;
        if (SUCCEEDED(webview.As(&wv4))) {
            wv4->add_DownloadStarting(
                Callback<ICoreWebView2DownloadStartingEventHandler>(
                    [](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) -> HRESULT {
                        if (args) {
                            args->put_Cancel(TRUE);
                            args->put_Handled(TRUE);
                        }
                        return S_OK;
                    }).Get(),
                &tok);
        }

        // プロセス異常終了
        webview->add_ProcessFailed(
            Callback<ICoreWebView2ProcessFailedEventHandler>(
                [this, weak](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                    if (weak.expired()) return S_OK;
                    COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_UNKNOWN_PROCESS_EXITED;
                    if (args) args->get_ProcessFailedKind(&kind);
                    if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED ||
                        kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED ||
                        kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE) {
                        if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) handOffCleanup();
                        setError(core::tr("ブラウザーのプロセスが終了しました"),
                                 core::trf("WebView2 のプロセスが途中で終了しました。「もう一度試す」を押して再起動してください。\n"
                                           "繰り返す場合は Microsoft Edge WebView2 Runtime を入れ直してください。\n配布元: {}",
                                           kRuntimeUrl));
                    }
                    return S_OK;
                }).Get(),
            &tok);

        // 仮想ホストのリソース応答 (ファイルの読み込みは裏スレッドで行い、Post で返す)
        webview->add_WebResourceRequested(
            Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                [this, weak](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                    if (weak.expired() || !args || !virtualHost || !env) return S_OK;
                    ComPtr<ICoreWebView2WebResourceRequest> req;
                    if (FAILED(args->get_Request(&req)) || !req) return S_OK;
                    LPWSTR rawUri = nullptr;
                    if (FAILED(req->get_Uri(&rawUri))) return S_OK;
                    const std::string uri = takeCoString(rawUri);
                    const auto parsed = parseHttpUri(uri);
                    if (!parsed || parsed->host != toLowerAscii(virtualHost->host)) return S_OK;

                    ComPtr<ICoreWebView2Deferral> deferral;
                    if (FAILED(args->GetDeferral(&deferral)) || !deferral) return S_OK;

                    const uint64_t id = ++nextResourceId;
                    pendingResources.emplace(id, PendingResource{args, deferral});
                    VirtualHost vh = *virtualHost;
                    std::string reqPath = parsed->path;
                    core::Post postFn = post;
                    std::string rangeHeader;  // シークする音声・動画の Range 要求
                    {
                        ComPtr<ICoreWebView2HttpRequestHeaders> hdrs;
                        LPWSTR rawRange = nullptr;
                        if (SUCCEEDED(req->get_Headers(&hdrs)) && hdrs && SUCCEEDED(hdrs->GetHeader(L"Range", &rawRange)) && rawRange)
                            rangeHeader = takeCoString(rawRange);
                    }

                    std::thread([this, weak, postFn = std::move(postFn), id, vh = std::move(vh), reqPath = std::move(reqPath),
                                 rangeHeader = std::move(rangeHeader)]() mutable {
                        std::optional<fs::path> filePath;
                        LoadedFile file;
                        try {
                            filePath = resolveVirtualPath(vh.root, reqPath, vh.allowDotNames);
                            if (filePath) file = loadVirtualFile(*filePath, rangeHeader);
                        } catch (const std::exception&) {  // メモリーが足りないなど。無いものとして返す
                            file = {};
                        }
                        postFn([this, weak, id, vh = std::move(vh), filePath, file = std::move(file)]() mutable {
                            if (weak.expired()) return;
                            const auto it = pendingResources.find(id);
                            if (it == pendingResources.end()) return;
                            PendingResource res = std::move(it->second);
                            pendingResources.erase(it);
                            if (env && res.args) {
                                ComPtr<ICoreWebView2WebResourceResponse> resp;
                                if (!filePath) {
                                    resp = makeResponse(env.Get(), 403, L"Forbidden", "Forbidden", "Content-Type: text/plain; charset=utf-8");
                                } else if (!file.found) {
                                    resp = makeResponse(env.Get(), 404, L"Not Found", "Not Found", "Content-Type: text/plain; charset=utf-8");
                                } else if (file.status == 413) {
                                    resp = makeResponse(env.Get(), 413, L"Payload Too Large", "File too large", "Content-Type: text/plain; charset=utf-8");
                                } else {
                                    std::string headers = std::string("Content-Type: ") + mimeForPath(*filePath) + "\r\nAccept-Ranges: bytes";
                                    if (!file.contentRange.empty()) headers += "\r\nContent-Range: " + file.contentRange;
                                    if (vh.crossOriginIsolated) {
                                        headers += "\r\nCross-Origin-Opener-Policy: same-origin";
                                        headers += "\r\nCross-Origin-Embedder-Policy: require-corp";
                                        headers += "\r\nCross-Origin-Resource-Policy: same-origin";
                                    }
                                    if (vh.noStore) headers += "\r\nCache-Control: no-store";
                                    if (!vh.contentSecurityPolicy.empty()) headers += "\r\nContent-Security-Policy: " + vh.contentSecurityPolicy + "\r\nX-Content-Type-Options: nosniff";
                                    resp = makeResponse(env.Get(), file.status,
                                                        file.status == 206 ? L"Partial Content" : file.status == 416 ? L"Range Not Satisfiable" : L"OK",
                                                        file.body, headers);
                                }
                                if (resp) res.args->put_Response(resp.Get());
                            }
                            if (res.deferral) res.deferral->Complete();
                        });
                    }).detach();
                    return S_OK;
                }).Get(),
            &tok);
    }

    void runScript(const std::string& expr, std::function<void(bool, std::string)> done) {
        if (!webview) {
            if (done) done(false, {});
            return;
        }
        const std::weak_ptr<bool> weak = alive;
        auto cb = std::make_shared<std::function<void(bool, std::string)>>(std::move(done));
        auto handler = Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [weak, cb](HRESULT hr, LPCWSTR result) -> HRESULT {
                if (weak.expired() || !*cb) return S_OK;
                (*cb)(SUCCEEDED(hr), result ? core::toUtf8(result) : std::string());
                return S_OK;
            });
        const HRESULT hr = webview->ExecuteScript(core::toWide(expr).c_str(), handler.Get());
        if (FAILED(hr) && *cb) (*cb)(false, {});
    }
};

WebView::WebView(HWND parent, core::Post post, WebViewOptions options) : Widget(parent, {.focusable = true}), impl_(std::make_unique<Impl>()) {
    impl_->self = this;
    impl_->post = std::move(post);
    impl_->options = options;
    impl_->attachRoot();
}

WebView::~WebView() {
    impl_->alive.reset();
    impl_->detachRoot();
    impl_->handOffCleanup();
}

void WebView::start() { impl_->start(); }

void WebView::retry() {
    impl_->handOffCleanup();
    impl_->started = false;
    impl_->failed = false;
    impl_->start();
}

void WebView::navigate(const std::string& url) {
    impl_->ownHtml = false;
    impl_->pendingHtml.reset();
    if (impl_->ready && impl_->webview) {
        impl_->webview->Navigate(core::toWide(url).c_str());
    } else {
        impl_->pendingUrl = url;
        impl_->start();
    }
}

void WebView::html(const std::string& document) {
    impl_->pendingUrl.reset();
    if (impl_->ready && impl_->webview) {
        impl_->ownHtml = SUCCEEDED(impl_->webview->NavigateToString(core::toWide(document).c_str()));
    } else {
        impl_->pendingHtml = document;
        impl_->start();
    }
}

void WebView::script(const std::string& expression, std::function<void(bool ok, std::string jsonResult)> done) {
    if (impl_->ready && impl_->webview) {
        impl_->runScript(expression, std::move(done));
    } else {
        impl_->pendingScripts.emplace_back(expression, std::move(done));
        impl_->start();
    }
}

void WebView::postJson(const std::string& json) {
    if (impl_->ready && impl_->webview) impl_->webview->PostWebMessageAsJson(core::toWide(json).c_str());
}

void WebView::back() {
    if (impl_->webview) impl_->webview->GoBack();
}

void WebView::forward() {
    if (impl_->webview) impl_->webview->GoForward();
}

void WebView::reload() {
    if (impl_->webview) impl_->webview->Reload();
}

void WebView::stop() {
    if (impl_->webview) impl_->webview->Stop();
}

bool WebView::ready() const { return impl_->ready; }
bool WebView::failed() const { return impl_->failed; }
bool WebView::loading() const { return impl_->loading; }
bool WebView::canGoBack() const { return impl_->canGoBack; }
bool WebView::canGoForward() const { return impl_->canGoForward; }
std::string WebView::url() const { return impl_->url; }
std::string WebView::title() const { return impl_->title; }
std::string WebView::errorText() const { return impl_->failed ? impl_->errorTitle + "\n" + impl_->errorDetail : std::string(); }

void WebView::setOptions(const WebViewOptions& options) {
    impl_->options = options;
    impl_->applyOptions();
}

void WebView::setVirtualHost(std::optional<VirtualHost> host) {
    impl_->virtualHost = std::move(host);
    impl_->applyVirtualHostFilter();
}

void WebView::notifyParentMoved() {
    if (impl_->controller) impl_->controller->NotifyParentWindowPositionChanged();
}

bool WebView::handleAccelerator(const ui::KeyChord& chord) {
    if (isPageKey(chord, impl_->options.devToolsEnabled)) return false;
    return onKey && onKey(chord);
}

void WebView::flushCleanup(DWORD timeoutMs) {
    auto list = CleanupManager::get().snapshot();
    if (list.empty()) return;

    std::vector<fs::path> dirs;
    std::vector<HANDLE> handles;
    dirs.reserve(list.size());
    for (const auto& item : list) {
        if (!item->dir.empty()) dirs.push_back(item->dir);
        if (!item->exited.load() && item->browserPid != 0) {
            if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, item->browserPid)) handles.push_back(h);
        }
    }

    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    std::optional<int> quitCode;  // 待つ間に受け取った終了の知らせは、後で戻す
    while (!handles.empty()) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) break;
        const DWORD count = static_cast<DWORD>(handles.size());
        const DWORD wait = static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 50));
        const DWORD r = MsgWaitForMultipleObjects(count, handles.data(), FALSE, wait, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0 + count) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                if (m.message == WM_QUIT) {
                    quitCode = static_cast<int>(m.wParam);
                    continue;
                }
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
        if (r == WAIT_FAILED) break;
        // 終了済みのハンドルを外す
        std::erase_if(handles, [](HANDLE h) {
            if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) {
                CloseHandle(h);
                return true;
            }
            return false;
        });
    }
    for (HANDLE h : handles) CloseHandle(h);

    for (const auto& item : CleanupManager::get().snapshot()) {
        if (item->env && item->hasExitToken) {
            ComPtr<ICoreWebView2Environment5> env5;
            if (SUCCEEDED(item->env.As(&env5))) env5->remove_BrowserProcessExited(item->exitToken);
            item->hasExitToken = false;
        }
        item->env.Reset();
        CleanupManager::get().remove(item);
    }
    // 非同期削除に回った分も含め、終了前に確実に消し切る
    for (const auto& dir : dirs) removeDirWithRetry(dir, 15, 40);
    if (quitCode) PostQuitMessage(*quitCode);
}

void WebView::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, impl_->options.background);
    impl_->retryRect = {};
    impl_->linkRect = {};
    if (impl_->ready) return;

    if (!impl_->failed) {
        if (impl_->started) c.text(core::tr("読み込み中…"), r, theme::textDim, ui::Font::Ui, ui::Align::Center);
        return;
    }

    const float w = std::clamp(r.w - 48, 0.0f, 500.0f);
    const float detailH = std::max(ui::measureParagraph(impl_->errorDetail, w), 20.0f);
    const float totalH = 26 + 8 + detailH + 16 + 30 + 10 + 20;
    const float x = (r.w - w) / 2;
    float y = std::max((r.h - totalH) / 2, 16.0f);

    c.text(impl_->errorTitle, {x, y, w, 26}, theme::error, ui::Font::UiBold, ui::Align::Center);
    y += 34;
    c.paragraph(impl_->errorDetail, {x, y, w, detailH}, theme::textDim);
    y += detailH + 16;

    const float btnW = 110;
    impl_->retryRect = {(r.w - btnW) / 2, y, btnW, 30};
    c.fill(impl_->retryRect, impl_->retryHover ? theme::hover : theme::panelBg, 4);
    c.frame(impl_->retryRect, theme::border, 4);
    c.text(core::tr("もう一度試す"), impl_->retryRect, theme::text, ui::Font::Ui, ui::Align::Center);
    y += 40;

    const char* linkText = core::tr("WebView2 Runtime の配布ページを開く");
    const float linkW = std::min(std::ceil(ui::measureText(linkText, ui::Font::UiSmall)) + 8, w);
    impl_->linkRect = {(r.w - linkW) / 2, y, linkW, 20};
    c.text(linkText, impl_->linkRect, theme::link, ui::Font::UiSmall, ui::Align::Center);
}

void WebView::layout() {
    if (!impl_->controller) return;
    RECT rc{};
    GetClientRect(hwnd(), &rc);
    impl_->controller->put_Bounds(rc);
}

void WebView::mouse(const ui::MouseEvent& e) {
    if (!impl_->failed) return;
    const bool rHit = e.kind != ui::MouseEvent::Kind::Leave && impl_->retryRect.contains(e.x, e.y);
    const bool lHit = e.kind != ui::MouseEvent::Kind::Leave && impl_->linkRect.contains(e.x, e.y);
    if (rHit != impl_->retryHover || lHit != impl_->linkHover) {
        impl_->retryHover = rHit;
        impl_->linkHover = lHit;
        invalidate();
    }
    if (e.kind == ui::MouseEvent::Kind::Up && e.button == ui::MouseEvent::Button::Left) {
        if (rHit) retry();
        else if (lHit) ShellExecuteW(nullptr, L"open", core::toWide(kRuntimeUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

HCURSOR WebView::cursor(float, float) {
    return (impl_->retryHover || impl_->linkHover) ? LoadCursorW(nullptr, IDC_HAND) : nullptr;
}

bool WebView::message(UINT m, WPARAM w, LPARAM, LRESULT&) {
    if (m == WM_SHOWWINDOW && impl_->controller) {
        impl_->controller->put_IsVisible((w != 0 && !impl_->failed) ? TRUE : FALSE);
    } else if (m == WM_SETFOCUS) {
        if (impl_->controller && visible()) {
            impl_->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        } else if (impl_->started && !impl_->failed) {
            impl_->pendingFocus = true;
        }
    }
    return false;
}

}  // namespace app
