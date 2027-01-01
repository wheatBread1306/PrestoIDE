// WebView2 の共通部品 (Markdown プレビュー、組み込みブラウザで共用)。
// WebView2 の COM の型はこのヘッダに出さない。起動時には環境を作らず、初めて使うときに裏で作る
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "core/post.h"
#include "ui/keys.h"
#include "ui/theme.h"
#include "ui/widget.h"

namespace app {

struct WebViewOptions {
    bool scriptEnabled = true;
    bool devToolsEnabled = true;
    ui::Color background = ui::theme::editorBg;
    // true なら、仮のホストのほかへの通信をすべて止める (DNS の先読みや WebRTC のような、CSP で止まらないものも)。作るときだけ効く
    bool offline = false;
};

// 仮のホスト名でフォルダのファイルを返す設定 (WebResourceRequested)
struct VirtualHost {
    std::string host;                // 例: "app.local" (スキームなし)
    std::filesystem::path root;      // 公開するフォルダ (外に出るパスは拒否)
    bool crossOriginIsolated = false;  // COOP / COEP / CORP ヘッダを付けるか
    bool noStore = true;               // Cache-Control: no-store を付けるか
    // "." で始まるファイルとフォルダー (.env、.git など) も返すか。ページのスクリプトが動くときは false のままにする
    bool allowDotNames = false;
    std::string contentSecurityPolicy;  // 空でなければ Content-Security-Policy ヘッダを付ける
};

class WebView : public ui::Widget {
public:
    WebView(HWND parent, core::Post post, WebViewOptions options = {});
    ~WebView() override;

    // 初めて使うときに裏で環境を作る (navigate / html でも自動で呼ばれる)
    void start();
    void retry();

    void navigate(const std::string& url);
    void html(const std::string& document);
    void script(const std::string& expression, std::function<void(bool ok, std::string jsonResult)> done = {});
    void postJson(const std::string& json);  // chrome.webview の message イベントに渡す。ページが読み込まれていなければ捨てる
    void back();
    void forward();
    void reload();
    void stop();

    bool ready() const;
    bool failed() const;
    bool loading() const;
    bool canGoBack() const;
    bool canGoForward() const;
    std::string url() const;
    std::string title() const;
    std::string errorText() const;

    void setOptions(const WebViewOptions& options);
    void setVirtualHost(std::optional<VirtualHost> host);

    void notifyParentMoved();
    bool handleAccelerator(const ui::KeyChord& chord);

    // アプリ終了時に、残っているブラウザプロセスの終了と一時フォルダの削除を短い時間で終わらせる (使っていなければ即戻る)
    static void flushCleanup(DWORD timeoutMs = 1500);

    // リンク移動の横取り (NavigationStarting / NewWindowRequested)。
    // true を返すと横取り済みとして移動を止める。newWindow が true のとき、false でも新しいウィンドウは開かず同じ場所で開く
    std::function<bool(const std::string& url, bool newWindow)> onNavigate;
    std::function<bool(const ui::KeyChord& chord)> onKey;
    std::function<void()> onStateChanged;
    // ページの chrome.webview.postMessage。source は送った文書の URL。中身は信用しないこと
    std::function<void(const std::string& source, const std::string& json)> onMessage;
    std::function<void(bool)> onFocusChanged;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    HCURSOR cursor(float x, float y) override;
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace app
