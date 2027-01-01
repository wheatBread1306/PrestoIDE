// 組み込みブラウザ (Side::Browser): WebView2 + 1 行のナビゲーション帯。セッションは閉じると破棄し、何も残さない
#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <string>
#include <utility>

#include "app/browser_service.h"
#include "app/features.h"
#include "app/web_address.h"
#include "app/web_view.h"
#include "core/i18n.h"
#include "core/text.h"
#include "ui/controls.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr const char* kVirtualHost = "app.prestoide.invalid";
constexpr float kBarHeight = 36.0f;
constexpr float kBtnSize = 26.0f;
constexpr float kBtnGap = 2.0f;
constexpr float kBarPad = 6.0f;

// 制限モードで開いた HTML には、仮のホスト自身とページの中のものだけを許す (中のファイルを読んで外へ送れないように)
constexpr const char* kRestrictedCsp =
    "default-src 'self' 'unsafe-inline' 'unsafe-eval' 'wasm-unsafe-eval' data: blob:; form-action 'self'; base-uri 'self'; "
    "frame-ancestors 'self'";
constexpr const char* kNoticeId = "browser.restricted";

std::string emptyPageHtml() {
    return std::format(
        "<!doctype html><html><head><meta charset=\"utf-8\"><title></title>"
        "<style>html,body{{margin:0;height:100%;background:#{:06X};color:#{:06X};"
        "font-family:'Segoe UI','Yu Gothic UI',sans-serif;font-size:13px;"
        "display:flex;align-items:center;justify-content:center;user-select:none;}}</style></head>"
        "<body><div>{}</div></body></html>",
        theme::editorBg.rgb, theme::textDim.rgb, core::tr("アドレスを入力"));
}

// 1 行の操作帯 (戻る・進む・再読み込み/中止・アドレス欄・閉じる) + 下に WebView
class BrowserPane final : public ui::Widget {
public:
    enum class Button { None = -1, Back = 0, Forward = 1, Reload = 2, Close = 3 };

    BrowserPane(HWND parent, core::Post post)
        : Widget(parent),
          post_(std::move(post)),
          address_(hwnd(), core::tr("アドレスを入力")),
          web_(std::make_shared<WebView>(hwnd(), post_, WebViewOptions{})) {
        address_.changed.connect([this] { address_.setInvalid(false); });
        address_.onKey = [this](const ui::KeyChord& k) {
            if (k.vk == VK_RETURN && !k.ctrl && !k.shift && !k.alt) {
                if (onSubmit) onSubmit(address_.text());
                return true;
            }
            if (k.vk == VK_ESCAPE && !k.ctrl && !k.shift && !k.alt) {
                if (onCancelEdit) onCancelEdit();
                return true;
            }
            return false;
        };
    }

    WebView& web() { return *web_; }
    const WebView& web() const { return *web_; }
    bool offline() const { return offline_; }

    // 通信を止めるかどうかは作るときに決まるので、WebView を作り直す。古い方を返す (呼び出し側が後で壊す)
    std::shared_ptr<WebView> replaceWeb(bool offline) {
        offline_ = offline;
        WebViewOptions options;
        options.offline = offline;
        auto old = std::exchange(web_, std::make_shared<WebView>(hwnd(), post_, options));
        old->show(false);
        old->onKey = nullptr;
        old->onNavigate = nullptr;
        old->onStateChanged = nullptr;
        layout();
        web_->show(visible());
        return old;
    }

    std::string addressText() const { return address_.text(); }
    void setAddress(std::string_view text) {
        address_.setInvalid(false);
        address_.setText(text, false);
    }
    void setAddressInvalid(bool invalid) { address_.setInvalid(invalid); }
    void focusAddress(bool selectAll = true) {
        if (selectAll) address_.setText(address_.text(), true);
        address_.focusInput();
    }
    bool addressFocused() const {
        const HWND f = GetFocus();
        return f != nullptr && (f == address_.hwnd() || f == address_.input());
    }

    std::function<void(const std::string&)> onSubmit;
    std::function<void()> onCancelEdit;
    std::function<void()> onBack;
    std::function<void()> onForward;
    std::function<void()> onReloadOrStop;
    std::function<void()> onClose;
    bool focusAddressOnShow = false;

protected:
    void paint(ui::Canvas& c) override {
        const ui::Rect r = client();
        c.fill({0, 0, r.w, kBarHeight}, theme::panelBg);
        c.line(0, kBarHeight - 0.5f, r.w, kBarHeight - 0.5f, theme::border);
        if (r.h > kBarHeight) c.fill({0, kBarHeight, r.w, r.h - kBarHeight}, theme::editorBg);

        const std::array<ui::Icon, 4> icons = {
            ui::Icon::Back,
            ui::Icon::Forward,
            web_->loading() ? ui::Icon::Close : ui::Icon::Refresh,
            ui::Icon::Close,
        };
        for (int i = 0; i < 4; ++i) {
            const auto btn = static_cast<Button>(i);
            const ui::Rect& br = buttonRects_[static_cast<size_t>(i)];
            if (br.w <= 0 || br.h <= 0) continue;
            const bool en = enabled(btn);
            const bool over = hover_ == btn && en;
            if (over) c.fill(br, theme::hover, 4);
            const ui::Color col = !en ? theme::textDisabled : (btn == Button::Close && !over ? theme::textDim : theme::text);
            c.icon(icons[static_cast<size_t>(i)], br, col, 13);
        }
    }

    void layout() override {
        RECT rc{};
        GetClientRect(hwnd(), &rc);
        const ui::Rect r = client();
        const float by = (kBarHeight - kBtnSize) / 2.0f;
        float x = kBarPad;
        for (size_t i = 0; i < 3; ++i) {
            buttonRects_[i] = {x, by, kBtnSize, kBtnSize};
            x += kBtnSize + kBtnGap;
        }
        const float closeX = std::max(x + 8.0f, r.w - kBarPad - kBtnSize);
        buttonRects_[3] = {closeX, by, kBtnSize, kBtnSize};

        const float addrX = x + 4.0f;
        const float addrW = std::max(0.0f, closeX - 6.0f - addrX);
        const int barPx = px(kBarHeight);
        address_.setBounds({px(addrX), px(by), px(addrX + addrW), px(by + kBtnSize)});
        web_->setBounds({0, barPx, rc.right, std::max<LONG>(rc.bottom, barPx)});
        invalidate();
    }

    void mouse(const ui::MouseEvent& e) override {
        using Kind = ui::MouseEvent::Kind;
        const Button h = e.kind == Kind::Leave ? Button::None : hit(e.x, e.y);
        if (h != hover_) {
            hover_ = h;
            invalidate();
        }
        if (e.button != ui::MouseEvent::Button::Left) return;
        if (e.kind == Kind::Down) {
            down_ = (h != Button::None && enabled(h)) ? h : Button::None;
        } else if (e.kind == Kind::Up) {
            const Button pressed = std::exchange(down_, Button::None);
            if (pressed != Button::None && pressed == h && enabled(pressed)) {
                switch (pressed) {
                    case Button::Back:
                        if (onBack) onBack();
                        break;
                    case Button::Forward:
                        if (onForward) onForward();
                        break;
                    case Button::Reload:
                        if (onReloadOrStop) onReloadOrStop();
                        break;
                    case Button::Close:
                        if (onClose) onClose();
                        break;
                    case Button::None: break;
                }
            }
        }
    }

    bool message(UINT m, WPARAM w, LPARAM, LRESULT&) override {
        if (m == WM_SHOWWINDOW) {
            const bool vis = w != 0;
            address_.show(vis);
            web_->show(vis);
        } else if (m == WM_MOVE || m == WM_WINDOWPOSCHANGED) {
            web_->notifyParentMoved();
        } else if (m == WM_SETFOCUS) {
            if (focusAddressOnShow) address_.focusInput();
            else web_->focus();
        }
        return false;
    }

private:
    bool enabled(Button b) const {
        switch (b) {
            case Button::Back: return web_->canGoBack();
            case Button::Forward: return web_->canGoForward();
            case Button::Reload: return web_->ready();
            case Button::Close: return true;
            case Button::None: break;
        }
        return false;
    }

    Button hit(float x, float y) const {
        for (int i = 0; i < 4; ++i)
            if (buttonRects_[static_cast<size_t>(i)].contains(x, y)) return static_cast<Button>(i);
        return Button::None;
    }

    core::Post post_;
    ui::TextBox address_;
    std::shared_ptr<WebView> web_;
    bool offline_ = false;
    std::array<ui::Rect, 4> buttonRects_{};
    Button hover_ = Button::None;
    Button down_ = Button::None;
};

class BrowserFeature final : public Feature, public BrowserService {
public:
    explicit BrowserFeature(Shell& shell) : shell_(shell) {
        shell_.browser = this;
        const auto folder = [this] { return !shell_.root().empty(); };
        shell_.commands().add({"browser.toggle", core::tr("ブラウザー"), {}, [this] { toggle(); }, folder, true, Focus::Other, Group::View});
        shell_.commands().add({"browser.reload", core::tr("ブラウザー: 再読み込み"), {}, [this] { reloadOrStop(); }, [this] { return pane_ != nullptr; },
                               true, Focus::Other, Group::View});
        shell_.addTestState("browser", [this] { return testState(); });
        shell_.addTestOp("browser", [this](const json::Value& v) { return testOp(v); });
    }

    ~BrowserFeature() override {
        alive_.reset();
        shell_.browser = nullptr;
        if (pane_) {
            shell_.setSide(Side::Browser, nullptr);
            pane_.reset();  // flushCleanup の前に WebView を確実に破棄する
        }
    }

    void navigate(const std::string& rawUrl) override {
        const auto resolved = resolveWebAddress(rawUrl);
        if (!resolved) return;
        navigateResolved(*resolved);
    }

    bool addressFocused() const override { return pane_ && pane_->addressFocused(); }

    void openHtml(const fs::path& path) override {
        if (path.empty()) return;
        if (!pane_) open(false);
        else shell_.showSide(Side::Browser, false);

        const bool restricted = !shell_.trusted();
        setOffline(restricted);
        VirtualHost vh;
        vh.host = kVirtualHost;
        vh.root = path.parent_path();
        vh.crossOriginIsolated = true;
        vh.noStore = true;
        if (restricted) {
            vh.contentSecurityPolicy = kRestrictedCsp;
            restrictedNotice(core::tr("制限モードのため、このページからほかのサイトへの通信を止めています。"));
        }
        pane_->web().setVirtualHost(vh);
        virtualHostActive_ = true;

        const std::string url =
            std::string("https://") + kVirtualHost + "/" + percentEncodePathSegment(core::toUtf8(path.filename().wstring()));
        showingEmpty_ = false;
        pane_->focusAddressOnShow = false;
        if (pane_->web().ready() && pane_->web().url() == url) pane_->web().reload();
        else pane_->web().navigate(url);
        if (!pane_->addressFocused()) pane_->setAddress(url);
        pane_->invalidate();
    }

private:
    void later(std::function<void()> f) {
        shell_.post()([alive = std::weak_ptr<bool>(alive_), f = std::move(f)] {
            if (!alive.expired()) f();
        });
    }

    void toggle() {
        if (!pane_) {
            open(true);
            pane_->focusAddress(false);
            return;
        }
        if (!shell_.sideVisible(Side::Browser)) {
            shell_.showSide(Side::Browser, true);
            return;
        }
        close();
    }

    void open(bool showEmptyPage) {
        pane_ = std::make_unique<BrowserPane>(shell_.sideParent(), shell_.post());
        pane_->onSubmit = [this](const std::string& input) { submitAddress(input); };
        pane_->onCancelEdit = [this] {
            if (!pane_) return;
            syncAddress(true);
            if (showingEmpty_) shell_.commands().run("view.editor");
            else pane_->web().focus();
        };
        pane_->onBack = [this] {
            if (pane_) pane_->web().back();
        };
        pane_->onForward = [this] {
            if (pane_) pane_->web().forward();
        };
        pane_->onReloadOrStop = [this] { reloadOrStop(); };
        pane_->onClose = [this] { close(); };
        connectWeb();

        virtualHostActive_ = false;
        showingEmpty_ = showEmptyPage;
        pane_->focusAddressOnShow = showEmptyPage;
        shell_.setSide(Side::Browser, pane_.get(), [this] { close(); });
        if (showEmptyPage) pane_->web().html(emptyPageHtml());
        shell_.refreshCommands();
    }

    void connectWeb() {
        pane_->web().onKey = [this](const ui::KeyChord& k) {
            if (k.vk == VK_ESCAPE) return false;  // ページのダイアログや Wasm のアプリが使う
            return shell_.handleKey(k);
        };
        pane_->web().onNavigate = [this](const std::string& target, bool) { return handleNavigate(target); };
        pane_->web().onStateChanged = [this] { onWebStateChanged(); };
    }

    // 通信を止めた WebView と、ふつうの WebView を入れ替える
    void setOffline(bool offline) {
        if (!offline) shell_.editor().clearNotice(kNoticeId);
        if (pane_->offline() == offline) return;
        // キーの通知の途中かもしれないので、古い方の破棄は 1 周後に回す
        later([old = pane_->replaceWeb(offline)] {});
        virtualHostActive_ = false;
        connectWeb();
    }

    void restrictedNotice(std::string text) {
        shell_.editor().showNotice({kNoticeId, std::move(text), theme::warning, {}, nullptr});
    }

    void close() {
        if (!pane_) return;
        shell_.editor().clearNotice(kNoticeId);
        virtualHostActive_ = false;
        showingEmpty_ = false;
        shell_.setSide(Side::Browser, nullptr);
        // クリックやキーの通知の途中かもしれないので、ウィンドウと WebView の破棄は 1 周後に回す
        later([dead = std::shared_ptr<BrowserPane>(std::move(pane_))] {});
        shell_.refreshCommands();
    }

    void reloadOrStop() {
        if (!pane_) return;
        if (pane_->web().loading()) pane_->web().stop();
        else pane_->web().reload();
    }

    void submitAddress(const std::string& input) {
        if (!pane_) return;
        const auto resolved = resolveWebAddress(input);
        if (!resolved) {
            pane_->setAddressInvalid(true);
            return;
        }
        pane_->setAddressInvalid(false);
        navigateResolved(*resolved);
        pane_->web().focus();
    }

    void navigateResolved(const std::string& url) {
        if (!pane_) open(false);
        else shell_.showSide(Side::Browser, false);

        if (urlHost(url) != kVirtualHost) {
            setOffline(false);  // 利用者が別の所へ移る。通信を止めたページは捨てる
            if (virtualHostActive_) {
                pane_->web().setVirtualHost(std::nullopt);
                virtualHostActive_ = false;
            }
        }
        showingEmpty_ = (url == "about:blank");
        pane_->focusAddressOnShow = showingEmpty_;
        pane_->web().navigate(url);
        if (!pane_->addressFocused()) pane_->setAddress(showingEmpty_ ? "" : url);
        pane_->invalidate();
    }

    bool handleNavigate(const std::string& target) {
        if (!isAllowedNavigationUrl(target)) return true;
        // 制限モードで開いたページからは、リンク、フォーム、window.open のどれでも外へ出さない
        if (pane_ && pane_->offline() && target != "about:blank" && urlHost(target) != kVirtualHost) {
            restrictedNotice(core::tr("制限モードのため、このページからほかのサイトへの移動を止めました。"));
            return true;
        }
        if (target != "about:blank") {
            showingEmpty_ = false;
            if (pane_) pane_->focusAddressOnShow = false;
            if (virtualHostActive_ && urlHost(target) != kVirtualHost) {
                if (pane_) pane_->web().setVirtualHost(std::nullopt);
                virtualHostActive_ = false;
            }
        }
        return false;
    }

    void syncAddress(bool force) {
        if (!pane_) return;
        if (!force && pane_->addressFocused()) return;
        const std::string cur = pane_->web().url();
        if (showingEmpty_ && (cur.empty() || cur == "about:blank")) pane_->setAddress("");
        else if (!cur.empty()) pane_->setAddress(cur);
    }

    void onWebStateChanged() {
        if (!pane_) return;
        syncAddress(false);
        pane_->invalidate();
    }

    // ---- テスト ----

    json::Value testState() const {
        auto o = json::Value::makeObject();
        const WebView* w = pane_ ? &pane_->web() : nullptr;
        o.set("open", pane_ != nullptr)
            .set("ready", w ? w->ready() : false)
            .set("failed", w ? w->failed() : false)
            .set("loading", w ? w->loading() : false)
            .set("url", w ? w->url() : std::string())
            .set("title", w ? w->title() : std::string())
            .set("canGoBack", w ? w->canGoBack() : false)
            .set("canGoForward", w ? w->canGoForward() : false)
            .set("address", pane_ ? pane_->addressText() : std::string())
            .set("virtualHost", virtualHostActive_)
            .set("offline", pane_ && pane_->offline())
            .set("scriptSeq", scriptSeq_)
            .set("scriptOk", scriptOk_)
            .set("scriptResult", scriptResult_);
        return o;
    }

    json::Value testOp(const json::Value& v) {
        const std::string action = v["action"].str();
        if (action == "navigate") {
            const auto resolved = resolveWebAddress(v["url"].str());
            if (!resolved) return json::Value::makeObject().set("accepted", false);
            navigateResolved(*resolved);
            return json::Value::makeObject().set("accepted", true).set("url", *resolved);
        }
        if (action == "openHtml") {
            openHtml(core::pathFromUtf8(v["path"].str()));
            return json::Value::makeObject();
        }
        if (action == "close") {
            close();
            return json::Value::makeObject();
        }
        if (!pane_) return json::Value::makeObject().set("error", "ブラウザーが開いていない");
        if (action == "back") {
            pane_->web().back();
            return json::Value::makeObject();
        }
        if (action == "forward") {
            pane_->web().forward();
            return json::Value::makeObject();
        }
        if (action == "reload") {
            reloadOrStop();
            return json::Value::makeObject();
        }
        if (action == "script") {
            const int nextSeq = ++scriptIssuedSeq_;
            const std::weak_ptr<bool> weak = alive_;
            pane_->web().script(v["code"].str(), [this, weak, nextSeq](bool succeeded, std::string res) {
                if (weak.expired()) return;
                scriptOk_ = succeeded;
                scriptResult_ = std::move(res);
                scriptSeq_ = nextSeq;
            });
            return json::Value::makeObject().set("seq", nextSeq);
        }
        return json::Value::makeObject().set("error", "知らない browser action: " + action);
    }

    Shell& shell_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::unique_ptr<BrowserPane> pane_;
    bool virtualHostActive_ = false;
    bool showingEmpty_ = false;
    int scriptIssuedSeq_ = 0;
    int scriptSeq_ = 0;
    bool scriptOk_ = false;
    std::string scriptResult_;
};

}  // namespace

std::unique_ptr<Feature> makeBrowserFeature(Shell& shell) { return std::make_unique<BrowserFeature>(shell); }

}  // namespace app
