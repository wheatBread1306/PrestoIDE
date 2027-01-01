// Markdown のプレビュー (右側 Side::Markdown に WebView2 で表示)
#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "app/browser_service.h"
#include "app/features.h"
#include "app/markdown.h"
#include "app/web_view.h"
#include "core/i18n.h"
#include "core/safe_path.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr const char* kVirtualHost = "markdown.local";
constexpr UINT kDebounceMs = 200;
constexpr size_t kAsyncThresholdBytes = 1024 * 1024;
constexpr size_t kStateHtmlLimit = 4096;

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& ch : out)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return out;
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
            const int hi = hexVal(s[i + 1]);
            const int lo = hexVal(s[i + 2]);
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

std::string percentEncodeSegment(std::string_view seg) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(seg.size());
    for (const unsigned char c : seg) {
        const bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                          c == '-' || c == '_' || c == '.' || c == '~';
        if (safe) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

struct ParsedHttp {
    std::string host;
    std::string path;  // 先頭 '/' を含む (? # の手前まで)
};

std::optional<ParsedHttp> parseHttpUrl(std::string_view url) {
    size_t pos = 0;
    if (url.starts_with("https://")) pos = 8;
    else if (url.starts_with("http://")) pos = 7;
    else return std::nullopt;

    const size_t slash = url.find('/', pos);
    std::string_view authority = slash == std::string_view::npos ? url.substr(pos) : url.substr(pos, slash - pos);
    if (const size_t user = authority.rfind('@'); user != std::string_view::npos) authority.remove_prefix(user + 1);
    if (const size_t colon = authority.find(':'); colon != std::string_view::npos) authority = authority.substr(0, colon);
    if (authority.empty()) return std::nullopt;

    std::string_view rest = slash == std::string_view::npos ? std::string_view("/") : url.substr(slash);
    if (const size_t cut = rest.find_first_of("?#"); cut != std::string_view::npos) rest = rest.substr(0, cut);
    return ParsedHttp{toLowerAscii(authority), std::string(rest)};
}

std::optional<fs::path> resolveInsideRoot(const fs::path& root, std::string_view rawPath) {
    const auto decoded = percentDecode(rawPath);
    if (!decoded) return std::nullopt;
    return core::resolveUnder(root, *decoded, true);
}

std::optional<int> parseJsonInt(std::string_view s) {
    int val = 0;
    const char* begin = s.data();
    const char* end = s.data() + s.size();
    const auto r = std::from_chars(begin, end, val);
    if (r.ec != std::errc{} || r.ptr != end) return std::nullopt;
    return val;
}

constexpr float kBarHeight = 34.0f;

// 右側パネルに載せるコンテナ (WebView と 200ms デバウンスタイマー、外の画像の帯を持つ)。
// 帯はアプリが描くので、Markdown の中身からは押せず、まねた表示を押しても何も起きない
class MarkdownSide : public ui::Widget {
public:
    MarkdownSide(HWND parent, core::Post post) : Widget(parent, {.focusable = true}) {
        WebViewOptions opts;
        opts.scriptEnabled = false;
        opts.devToolsEnabled = false;
        opts.background = theme::editorBg;
        web_ = std::make_unique<WebView>(hwnd(), std::move(post), opts);
        layout();
    }
    ~MarkdownSide() override = default;

    WebView& web() { return *web_; }
    const WebView& web() const { return *web_; }

    void scheduleUpdate(UINT ms) { startTimer(kUpdateTimer, ms); }
    void cancelUpdate() { stopTimer(kUpdateTimer); }

    bool barShown() const { return bar_; }
    void showBar(bool on) {
        if (bar_ == on) return;
        bar_ = on;
        hover_ = false;
        layout();
    }

    std::function<void()> onDue;
    std::function<void()> onLoadImages;

protected:
    void layout() override {
        if (!web_) return;
        RECT rc{};
        GetClientRect(hwnd(), &rc);
        if (bar_) rc.top = std::min<LONG>(px(kBarHeight), rc.bottom);
        web_->setBounds(rc);
        invalidate();
    }

    void paint(ui::Canvas& c) override {
        c.fill(client(), theme::editorBg);
        if (!bar_) return;
        const ui::Rect r = client();
        c.fill({0, 0, r.w, kBarHeight}, theme::panelBg);
        c.line(0, kBarHeight - 0.5f, r.w, kBarHeight - 0.5f, theme::warning);
        const char* label = core::tr("画像を読み込む");
        const float w = std::ceil(ui::measureText(label, ui::Font::UiSmall)) + 20;
        button_ = {std::max(0.0f, r.w - w - 8), 5, w, kBarHeight - 10};
        c.fill(button_, hover_ ? theme::hover : theme::editorBg, 4);
        c.frame(button_, theme::border, 4);
        c.text(label, button_, theme::text, ui::Font::UiSmall, ui::Align::Center);
        c.text(core::tr("外部の画像は読み込んでいません"), {10, 0, std::max(0.0f, button_.x - 16), kBarHeight}, theme::textDim,
               ui::Font::UiSmall);
    }

    void mouse(const ui::MouseEvent& e) override {
        using Kind = ui::MouseEvent::Kind;
        const bool over = bar_ && e.kind != Kind::Leave && button_.contains(e.x, e.y);
        if (over != hover_) {
            hover_ = over;
            invalidate();
        }
        if (e.button != ui::MouseEvent::Button::Left) return;
        if (e.kind == Kind::Down) {
            down_ = over;
        } else if (e.kind == Kind::Up && std::exchange(down_, false) && over && onLoadImages) {
            onLoadImages();
        }
    }

    HCURSOR cursor(float, float) override { return hover_ ? LoadCursorW(nullptr, IDC_HAND) : nullptr; }

    void onTimer(UINT_PTR id) override {
        stopTimer(id);
        if (id == kUpdateTimer && onDue) onDue();
    }

    bool message(UINT m, WPARAM w, LPARAM, LRESULT&) override {
        if (m == WM_SHOWWINDOW && web_) web_->show(w != 0);  // 裏に隠れたら描画も止める
        if ((m == WM_MOVE || m == WM_WINDOWPOSCHANGED) && web_) web_->notifyParentMoved();
        if (m == WM_SETFOCUS && web_) {
            web_->focus();
            return true;
        }
        return false;
    }

private:
    static constexpr UINT_PTR kUpdateTimer = 1;
    std::unique_ptr<WebView> web_;
    ui::Rect button_{};
    bool bar_ = false;
    bool hover_ = false;
    bool down_ = false;
};

class MarkdownFeature final : public Feature {
public:
    explicit MarkdownFeature(Shell& shell) : shell_(shell) {
        openUrl_ = [this](const std::string& url) {  // 組み込みブラウザで開く
            if (shell_.browser) shell_.browser->navigate(url);
        };

        shell_.commands().add({"markdown.preview", core::tr("プレビューを横に表示"), {}, [this] { toggle(); },
                               [this] {
                                   const auto* d = shell_.editor().active();
                                   return open_ || (d && isMarkdownPath(d->path()));
                               },
                               false, Focus::Other, Group::View});

        auto& ed = shell_.editor();
        ed.activated.connect([this](editor::Document* d) { onActivated(d); });
        ed.changed.connect([this](editor::Document* d) { onChanged(d); });
        ed.closing.connect([this](editor::Document* d) { onClosing(d); });
        ed.viewScrolled.connect([this] { onViewScrolled(); });

        shell_.addTestState("markdown", [this] { return testState(); });
        shell_.addTestOp("markdown", [this](const json::Value& v) { return testOp(v); });

        syncTabAction();
    }

    ~MarkdownFeature() override {
        alive_.reset();
        shell_.editor().setTabActions({});
        shell_.setSide(Side::Markdown, nullptr);
        side_.reset();
    }

private:
    void later(std::function<void()> f) {
        shell_.post()([f = std::move(f), weak = std::weak_ptr<bool>(alive_)] {
            if (!weak.expired()) f();
        });
    }

    void syncTabAction() {
        const editor::Document* d = shell_.editor().active();
        if (d && isMarkdownPath(d->path())) {
            shell_.editor().setTabActions({{"markdown.preview", core::tr("プレビューを横に表示"), [this] { toggle(); }, open_}});
        } else {
            shell_.editor().setTabActions({});
        }
    }

    void updateTabTitle() {
        if (!open_) return;
        const std::string title = shownPath_.empty() ? "Markdown" : core::trf("プレビュー {}", core::toUtf8(shownPath_.filename().wstring()));
        shell_.setSideTitle(Side::Markdown, title);
    }

    void toggle() {
        if (open_) {
            if (!shell_.sideVisible(Side::Markdown)) {
                shell_.showSide(Side::Markdown, false);
                return;
            }
            close();
            return;
        }
        open();
    }

    void open() {
        if (open_) return;
        const editor::Document* d = shell_.editor().active();
        if (!d || !isMarkdownPath(d->path())) return;
        open_ = true;
        docLoaded_ = false;
        lastScrollY_ = 0;
        lastSyncedLine_ = -1;
        scriptSeq_ = 0;
        scriptOk_ = false;
        scriptResult_.clear();

        side_ = std::make_unique<MarkdownSide>(shell_.sideParent(), shell_.post());
        side_->onDue = [this] { renderCurrent(false); };
        side_->onLoadImages = [this] { loadRemoteImages(); };
        side_->web().onKey = [this](const ui::KeyChord& k) { return shell_.handleKey(k); };
        side_->web().onNavigate = [this](const std::string& url, bool newWindow) { return onNavigate(url, newWindow); };
        side_->web().onStateChanged = [this] { onWebStateChanged(); };

        shownPath_ = d->path();
        lastSyncedLine_ = shell_.editor().firstVisibleLine();
        shell_.setSide(Side::Markdown, side_.get(), [this] { close(); });
        updateTabTitle();
        syncTabAction();
        renderCurrent(true);
    }

    void close() {
        if (!open_) return;
        open_ = false;
        docLoaded_ = false;
        ++gen_;
        if (side_) side_->cancelUpdate();
        shell_.setSide(Side::Markdown, nullptr);
        shownPath_.clear();
        vhostRoot_.clear();
        baseUrl_.clear();
        lastBodyHtml_.clear();
        lastScrollY_ = 0;
        lastSyncedLine_ = -1;
        syncTabAction();
        // イベント通知の途中で破棄しないよう、破棄は 1 回 Post で遅らせる
        later([dead = std::shared_ptr<MarkdownSide>(std::move(side_))] {});
    }

    void onWebStateChanged() {
        if (!open_ || !side_) return;
        if (side_->web().ready() && side_->web().url().starts_with("about:blank")) {
            docLoaded_ = true;
        }
    }

    void onActivated(editor::Document* d) {
        syncTabAction();
        if (!open_) return;
        if (d && isMarkdownPath(d->path())) {
            if (shownPath_.empty() || !core::samePath(shownPath_, d->path())) {
                shownPath_ = d->path();
                if (side_) side_->cancelUpdate();
                lastSyncedLine_ = shell_.editor().firstVisibleLine();
                updateTabTitle();
                renderCurrent(true);
            }
            return;
        }
        // .md でないファイルに切り替えても最後の文書を保つ。元の文書がすでに無ければ閉じる
        if (!d && !shownPath_.empty() && !shell_.editor().find(shownPath_)) close();
    }

    void onChanged(editor::Document* d) {
        if (!open_ || !side_ || !d || shownPath_.empty()) return;
        if (!core::samePath(d->path(), shownPath_)) return;
        side_->scheduleUpdate(kDebounceMs);
    }

    // 今の文書のタブに限り、外の画像を読み込む。覚えておかない
    void loadRemoteImages() {
        if (!open_ || shownPath_.empty()) return;
        remoteAllowed_.insert(core::pathKey(shownPath_));
        renderCurrent(true);
    }

    bool remoteAllowed() const { return !shownPath_.empty() && remoteAllowed_.contains(core::pathKey(shownPath_)); }

    void onClosing(editor::Document* d) {
        if (d) remoteAllowed_.erase(core::pathKey(d->path()));
        if (!open_ || !d || shownPath_.empty()) return;
        if (!core::samePath(d->path(), shownPath_)) return;
        close();
    }

    void onViewScrolled() {
        if (!open_ || !side_ || !docLoaded_ || shownPath_.empty()) return;
        const editor::Document* d = shell_.editor().active();
        if (!d || !core::samePath(d->path(), shownPath_)) return;
        if (std::exchange(scrollScheduled_, true)) return;
        later([this] {
            scrollScheduled_ = false;
            syncScrollFromEditor();
        });
    }

    void syncScrollFromEditor() {
        if (!open_ || !side_ || !docLoaded_ || shownPath_.empty()) return;
        const editor::Document* d = shell_.editor().active();
        if (!d || !core::samePath(d->path(), shownPath_)) return;
        const int line = shell_.editor().firstVisibleLine();
        if (line == lastSyncedLine_) return;
        lastSyncedLine_ = line;

        const std::string js =
            "(function(target){var nodes=document.querySelectorAll('#md-body [data-line]');"
            "if(!nodes.length)return Math.round(window.scrollY);"
            "var prev=null,next=null;"
            "for(var i=0;i<nodes.length;i++){var l=parseInt(nodes[i].getAttribute('data-line'),10);"
            "if(isNaN(l))continue;if(l<=target)prev={el:nodes[i],line:l};else{next={el:nodes[i],line:l};break;}}"
            "var y=0;if(!prev){y=0;}else if(!next||next.line===prev.line){y=prev.el.getBoundingClientRect().top+window.scrollY;}"
            "else{var y0=prev.el.getBoundingClientRect().top+window.scrollY;"
            "var y1=next.el.getBoundingClientRect().top+window.scrollY;"
            "y=y0+(y1-y0)*((target-prev.line)/(next.line-prev.line));}"
            "window.scrollTo(0,Math.max(0,Math.round(y)));return Math.round(window.scrollY);})(" +
            std::to_string(line) + ")";

        side_->web().script(js, [this, weak = std::weak_ptr<bool>(alive_)](bool ok, std::string res) {
            if (weak.expired() || !open_ || !ok) return;
            if (const auto y = parseJsonInt(res)) lastScrollY_ = *y;
        });
    }

    void configureVirtualHost(const fs::path& docPath) {
        const fs::path docDir = docPath.parent_path();
        fs::path root = docDir;
        fs::path relDir;

        if (!shell_.root().empty()) {
            std::error_code ec;
            const fs::path canonRoot = fs::weakly_canonical(shell_.root(), ec);
            const fs::path canonDocDir = ec ? fs::path() : fs::weakly_canonical(docDir, ec);
            if (!ec && !canonRoot.empty() && !canonDocDir.empty()) {
                const fs::path rel = canonDocDir.lexically_relative(canonRoot);
                const bool inside = !rel.empty() && !rel.is_absolute() && *rel.begin() != L"..";
                if (inside) {
                    root = canonRoot;
                    if (rel != L".") relDir = rel;
                }
            }
        }

        std::string base = std::string("https://") + kVirtualHost + "/";
        for (const auto& part : relDir) {
            if (part.empty() || part == L".") continue;
            base += percentEncodeSegment(core::toUtf8(part.wstring()));
            base.push_back('/');
        }
        baseUrl_ = std::move(base);

        if (vhostRoot_.empty() || !core::samePath(vhostRoot_, root)) {
            vhostRoot_ = root;
            VirtualHost vh;
            vh.host = kVirtualHost;
            vh.root = vhostRoot_;
            vh.allowDotNames = true;  // スクリプトは動かない。.github などの画像を出せるように
            if (side_) side_->web().setVirtualHost(std::move(vh));
        }
    }

    void renderCurrent(bool fullReload) {
        if (!open_ || !side_) return;
        const editor::Document* d = shownPath_.empty() ? nullptr : shell_.editor().find(shownPath_);
        const uint64_t gen = ++gen_;

        if (!d) {
            close();
            return;
        }

        if (fullReload || vhostRoot_.empty()) configureVirtualHost(d->path());
        std::string text = d->text();

        if (text.size() > kAsyncThresholdBytes) {
            std::thread([this, weak = std::weak_ptr<bool>(alive_), post = shell_.post(), gen, fullReload, text = std::move(text)] {
                std::string html = markdownToHtml(text);
                post([this, weak, gen, fullReload, html = std::move(html)]() mutable {
                    if (weak.expired() || !open_ || gen != gen_) return;
                    applyHtml(std::move(html), fullReload);
                });
            }).detach();
            return;
        }

        applyHtml(markdownToHtml(text), fullReload);
    }

    void applyHtml(std::string bodyHtml, bool fullReload) {
        if (!open_ || !side_) return;
        lastBodyHtml_ = std::move(bodyHtml);
        const bool remote = remoteAllowed();
        side_->showBar(!remote && hasRemoteImages(lastBodyHtml_));

        if (fullReload || !docLoaded_ || !side_->web().ready()) {
            docLoaded_ = false;
            lastScrollY_ = 0;
            side_->web().html(markdownDocument(lastBodyHtml_, baseUrl_, remote));
            ++renderSeq_;
            return;
        }

        const uint64_t gen = gen_;
        const std::string js =
            "(function(){var el=document.getElementById('md-body');if(!el||el.hasAttribute('data-remote')!==" +
            std::string(remote ? "true" : "false") +
            ")return -1;"
            "var y=window.scrollY;el.innerHTML=" +
            jsonEscapeForScript(lastBodyHtml_) +
            ";window.scrollTo(0,y);return Math.round(window.scrollY);})()";

        side_->web().script(js, [this, weak = std::weak_ptr<bool>(alive_), gen](bool ok, std::string res) {
            if (weak.expired() || !open_ || !side_ || gen != gen_) return;
            const auto y = ok ? parseJsonInt(res) : std::nullopt;
            if (!y || *y < 0) {
                docLoaded_ = false;
                side_->web().html(markdownDocument(lastBodyHtml_, baseUrl_, remoteAllowed()));
            } else {
                lastScrollY_ = *y;
            }
            ++renderSeq_;
        });
    }

    void scrollToFragment(std::string_view rawFragment) {
        if (!open_ || !side_) return;
        const auto decoded = percentDecode(rawFragment);
        const std::string id = decoded.value_or(std::string(rawFragment));
        if (id.empty()) return;

        const std::string js =
            "(function(id){var el=document.getElementById(id);if(!el)return -1;"
            "el.scrollIntoView({block:'start'});return Math.round(window.scrollY);})(" +
            jsonEscapeForScript(id) + ")";
        side_->web().script(js, [this, weak = std::weak_ptr<bool>(alive_)](bool ok, std::string res) {
            if (weak.expired() || !open_ || !ok) return;
            if (const auto y = parseJsonInt(res); y && *y >= 0) lastScrollY_ = *y;
        });
    }

    bool onNavigate(const std::string& url, bool /*newWindow*/) {
        if (url == "about:blank") return false;

        // 文書内の #見出し リンク (about:blank#... または <base href="...">#...)
        if (url.starts_with("about:blank#")) {
            scrollToFragment(std::string_view(url).substr(12));
            return true;
        }
        if (!baseUrl_.empty()) {
            const std::string withHash = baseUrl_ + "#";
            if (url.starts_with(withHash)) {
                scrollToFragment(std::string_view(url).substr(withHash.size()));
                return true;
            }
            if (baseUrl_.back() == '/') {
                const std::string trimmed = baseUrl_.substr(0, baseUrl_.size() - 1) + "#";
                if (url.starts_with(trimmed)) {
                    scrollToFragment(std::string_view(url).substr(trimmed.size()));
                    return true;
                }
            }
        }

        // http(s) のリンク
        if (const auto parsed = parseHttpUrl(url)) {
            if (parsed->host == kVirtualHost) {
                // 相対パスのファイルはエディタの中だけで開く (実行ファイルなどを起動しない)
                const auto target = resolveInsideRoot(vhostRoot_, parsed->path);
                std::error_code ec;
                if (target && fs::is_regular_file(*target, ec)) {
                    shell_.editor().open(*target);
                } else {
                    const std::string shown = percentDecode(parsed->path).value_or(parsed->path);
                    shell_.editor().showNotice({"markdown.link", core::trf("ファイルが見つかりません: {}", shown), theme::warning, {}, nullptr});
                }
                return true;
            }
            if (openUrl_) openUrl_(url);
            return true;
        }

        // それ以外の scheme (file:, javascript:, mailto: など) は無視する
        return true;
    }

    json::Value testState() const {
        auto o = json::Value::makeObject();
        const std::string htmlPart =
            lastBodyHtml_.size() > kStateHtmlLimit ? lastBodyHtml_.substr(0, kStateHtmlLimit) : lastBodyHtml_;
        o.set("open", open_)
            .set("ready", open_ && side_ && side_->web().ready())
            .set("failed", open_ && side_ && side_->web().failed())
            .set("path", shownPath_.empty() ? std::string() : core::pathUtf8(shownPath_))
            .set("scrollY", lastScrollY_)
            .set("html", htmlPart)
            .set("renderSeq", renderSeq_)
            .set("remoteBar", open_ && side_ && side_->barShown())
            .set("remoteAllowed", open_ && remoteAllowed())
            .set("scriptSeq", scriptSeq_)
            .set("scriptOk", scriptOk_)
            .set("scriptResult", scriptResult_);
        return o;
    }

    json::Value testOp(const json::Value& v) {
        if (!open_ || !side_) return json::Value::makeObject().set("error", "Markdown プレビューが開いていない");
        const std::string action = v["action"].str();
        if (action == "loadImages") {  // 帯のボタンと同じ
            if (!side_->barShown()) return json::Value::makeObject().set("error", "no remote image bar");
            loadRemoteImages();
            return json::Value::makeObject();
        }
        if (action == "script") {
            const int nextSeq = scriptSeq_ + 1;
            side_->web().script(v["code"].str(), [this, weak = std::weak_ptr<bool>(alive_), nextSeq](bool ok, std::string res) {
                if (weak.expired()) return;
                scriptOk_ = ok;
                scriptResult_ = std::move(res);
                scriptSeq_ = nextSeq;
            });
            return json::Value::makeObject().set("seq", nextSeq);
        }
        if (action == "scroll") {
            const int y = v["y"].integer();
            const int nextSeq = scriptSeq_ + 1;
            const std::string js = "(function(){window.scrollTo(0," + std::to_string(y) + ");return Math.round(window.scrollY);})()";
            side_->web().script(js, [this, weak = std::weak_ptr<bool>(alive_), nextSeq](bool ok, std::string res) {
                if (weak.expired()) return;
                scriptOk_ = ok;
                scriptResult_ = res;
                if (ok) {
                    if (const auto actual = parseJsonInt(res)) lastScrollY_ = *actual;
                }
                scriptSeq_ = nextSeq;
            });
            return json::Value::makeObject().set("seq", nextSeq);
        }
        return json::Value::makeObject().set("error", "知らない markdown action: " + action);
    }

    Shell& shell_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::function<void(const std::string&)> openUrl_;
    std::unique_ptr<MarkdownSide> side_;

    bool open_ = false;
    bool docLoaded_ = false;
    bool scrollScheduled_ = false;
    uint64_t gen_ = 0;

    std::set<std::wstring> remoteAllowed_;  // 外の画像を許した、開いている文書
    fs::path shownPath_;
    fs::path vhostRoot_;
    std::string baseUrl_;
    std::string lastBodyHtml_;

    int lastScrollY_ = 0;
    int lastSyncedLine_ = -1;
    int renderSeq_ = 0;
    int scriptSeq_ = 0;
    bool scriptOk_ = false;
    std::string scriptResult_;
};

}  // namespace

std::unique_ptr<Feature> makeMarkdownFeature(Shell& shell) { return std::make_unique<MarkdownFeature>(shell); }

}  // namespace app
