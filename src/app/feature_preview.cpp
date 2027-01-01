// プラグインの "previews"。「プレビュー」でエディターのタブに、プラグインのページを WebView2 で開く。読み取り専用で、
// ソースは開いている文書 (打つたびに少し待って反映) か、開いていなければディスクのファイルから読む。
//
// ページとのやりとり (docs/plugins.md)。ソースはデータとして渡し、HTML やスクリプトにはしない。
//   本体 → ページ: {"type":"source","opening":bool,"text","fileName","languageId","uiLanguage":"ja"|"en","theme":{...}}
//   ページ → 本体: {"type":"ready"}  /  {"type":"problem","text":"...","close":bool}
// ページは信用しない。形の違うものと大きいものは捨て、パスやコマンドは受け取らない
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "app/features.h"
#include "app/plugin_service.h"
#include "app/web_view.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr UINT_PTR kSourceTimer = 1;
constexpr UINT kSourceMs = 150;  // ソースの変化を見る周期 (打っている間は、止まってから反映される)
constexpr size_t kMaxSource = 4 * 1024 * 1024;
constexpr size_t kMaxMessage = 8 * 1024;
constexpr size_t kMaxProblemText = 2000;
// ページは https の仮のホストから出す (安全なコンテキストでないと使えない API がある)。出すのはページのフォルダーだけ
constexpr const char* kHost = "preview.prestoide.invalid";
constexpr const char* kOrigin = "https://preview.prestoide.invalid/";
// 通信させない。読めるのはページ自身のファイルだけ。応答のヘッダーで付けるので、ページからは緩められない
constexpr const char* kCsp =
    "default-src 'none'; script-src 'self' 'wasm-unsafe-eval'; style-src 'self'; img-src 'self' data: blob:; media-src 'self' blob:; "
    "font-src 'self'; connect-src 'self'; worker-src 'self' blob:; frame-src 'none'; object-src 'none'; base-uri 'none'; "
    "form-action 'none'; frame-ancestors 'none'; sandbox allow-scripts allow-same-origin";

std::string urlSegment(const std::string& s) {
    std::string out;
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_') {
            out.push_back(ch);
        } else {
            char buf[4];
            std::snprintf(buf, sizeof buf, "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

std::string colorText(ui::Color c) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "#%06X", c.rgb & 0xFFFFFF);
    return buf;
}

// プレビューが見るソース。stamp が前と同じなら読み直さない
struct SourceSnapshot {
    uint64_t stamp = 0;
    uint64_t size = 0;  // ディスクのファイルの大きさ (開いている文書は 0)
    std::function<std::string()> text;
    std::string languageId;
};

class PreviewPane final : public ui::Widget {
public:
    PreviewPane(HWND parent, core::Post post, fs::path path, std::string languageId, PluginPreview preview,
                std::function<SourceSnapshot(const fs::path&)> source)
        : Widget(parent), path_(std::move(path)), languageId_(std::move(languageId)), preview_(std::move(preview)), source_(std::move(source)),
          url_(kOrigin + urlSegment(core::toUtf8(preview_.def.page.filename().wstring()))),
          web_(hwnd(), std::move(post), WebViewOptions{.devToolsEnabled = false, .offline = true}) {
        web_.onNavigate = [this](const std::string& url, bool newWindow) {
            if (newWindow || !url.starts_with(kOrigin)) return true;  // ほかの場所へは行かせない
            pageReady_ = false;  // 読み直し。ready が来たら送り直す
            return false;
        };
        web_.onMessage = [this](const std::string& source, const std::string& json) { onPageMessage(source, json); };
        startTimer(kSourceTimer, kSourceMs);
    }

    ~PreviewPane() override {
        stopTimer(kSourceTimer);
    }

    const fs::path& path() const { return path_; }
    const PluginPreview& preview() const { return preview_; }
    WebView& web() { return web_; }
    bool loaded() const { return loaded_; }
    bool pageReady() const { return pageReady_; }
    int pushes() const { return pushes_; }
    int rejected() const { return rejected_; }

    std::function<void(const std::string& text)> onProblem;
    std::function<void()> onCloseRequest;

    // 初めて見えたときに 1 回だけ読む (見ていないタブで WebView を作らない)
    void ensureLoaded() {
        if (loaded_) return;
        loaded_ = true;
        VirtualHost vh;
        vh.host = kHost;
        vh.root = preview_.def.page.parent_path();
        vh.contentSecurityPolicy = kCsp;
        web_.setVirtualHost(std::move(vh));
        web_.navigate(url_);
    }

protected:
    void paint(ui::Canvas& c) override { c.fill(client(), theme::editorBg); }

    void layout() override {
        RECT rc{};
        GetClientRect(hwnd(), &rc);
        web_.setBounds({0, 0, rc.right, rc.bottom});
        if (visible()) ensureLoaded();
    }

    bool message(UINT m, WPARAM w, LPARAM, LRESULT&) override {
        if (m == WM_SHOWWINDOW) {
            const bool vis = w != 0;
            if (vis) ensureLoaded();
            web_.show(vis);
        } else if (m == WM_MOVE || m == WM_WINDOWPOSCHANGED) {
            web_.notifyParentMoved();
        } else if (m == WM_SETFOCUS) {
            web_.focus();
        }
        return false;
    }

    void onTimer(UINT_PTR id) override {
        if (id != kSourceTimer || !visible()) return;
        ensureLoaded();
        if (!web_.ready() || !pageReady_) return;
        const SourceSnapshot snap = source_(path_);
        if (sent_ && snap.stamp == sentStamp_) return;
        sent_ = true;
        sentStamp_ = snap.stamp;
        const std::string text = snap.size > kMaxSource ? std::string() : snap.text();
        if (snap.size > kMaxSource || text.size() > kMaxSource) {
            if (onProblem) onProblem(core::tr("ファイルが大きすぎるため、プレビューできません"));
            return;
        }
        opening_ = pushes_ == 0;
        problemAllowed_ = true;
        auto colors = json::Value::makeObject();
        colors.set("bg", colorText(theme::editorBg))
            .set("panel", colorText(theme::panelBg))
            .set("text", colorText(theme::text))
            .set("dim", colorText(theme::textDim))
            .set("border", colorText(theme::border))
            .set("accent", colorText(theme::accent))
            .set("error", colorText(theme::error))
            .set("warning", colorText(theme::warning));
        web_.postJson(json::dump(json::Value::makeObject()
                                     .set("type", "source")
                                     .set("opening", opening_)
                                     .set("text", text)
                                     .set("fileName", core::toUtf8(path_.filename().wstring()))
                                     .set("languageId", snap.languageId.empty() ? languageId_ : snap.languageId)  // 閉じた文書は、開いたときの言語
                                     .set("uiLanguage", core::languageCode(core::language()))
                                     .set("theme", std::move(colors))));
        ++pushes_;
    }

private:
    void onPageMessage(const std::string& source, const std::string& text) {
        if (!source.starts_with(kOrigin) || text.size() > kMaxMessage) {
            ++rejected_;
            return;
        }
        json::Value m;
        try {
            m = json::parse(text);
        } catch (const std::exception&) {
            ++rejected_;
            return;
        }
        const std::string type = m["type"].str();
        if (type == "ready") {
            pageReady_ = true;
            sent_ = false;
            return;
        }
        std::string problem = m["text"].str();
        // 知らせは、ソースを 1 回送るごとに 1 回まで
        if (type != "problem" || problem.empty() || problem.size() > kMaxProblemText || !problemAllowed_) {
            ++rejected_;
            return;
        }
        problemAllowed_ = false;
        for (char& c : problem)
            if (static_cast<unsigned char>(c) < 0x20) c = ' ';
        const bool close = m["close"].truthy() && opening_;  // 閉じてほしいのは、開いてすぐだけ
        if (onProblem) onProblem(problem);
        if (close && onCloseRequest) onCloseRequest();
    }

    fs::path path_;
    std::string languageId_;
    PluginPreview preview_;
    std::function<SourceSnapshot(const fs::path&)> source_;
    std::string url_;
    WebView web_;
    bool loaded_ = false;
    bool pageReady_ = false;
    bool sent_ = false;
    bool opening_ = false;
    bool problemAllowed_ = false;
    uint64_t sentStamp_ = 0;
    int pushes_ = 0;
    int rejected_ = 0;
};

class PreviewFeature final : public Feature {
public:
    explicit PreviewFeature(Shell& shell) : shell_(shell) {
        reload();
        if (shell_.plugins) {
            shell_.plugins->manifestsChanged.connect([this, alive = std::weak_ptr<bool>(alive_)] {
                if (!alive.expired()) reload();
            });
        }
        shell_.editor().activated.connect([this, alive = std::weak_ptr<bool>(alive_)](editor::Document*) {
            if (!alive.expired()) updateCommand();
        });
        shell_.addTestState("preview", [this] { return testState(); });
        shell_.addTestOp("preview", [this](const json::Value& v) { return testOp(v); });
    }

    ~PreviewFeature() override {
        alive_.reset();
        for (auto& p : panes_) {
            shell_.removeTab(tabId(p->path()));
            p.reset();  // flushCleanup の前に WebView を確実に破棄する
        }
    }

private:
    static std::string tabId(const fs::path& p) { return "preview:" + core::pathUtf8(p); }

    static std::string titleOf(const PluginPreviewDef& d) {
        return core::language() == core::Lang::En && !d.titleEn.empty() ? d.titleEn : d.title;
    }

    PreviewPane* find(const fs::path& p) const {
        const auto it = std::ranges::find_if(panes_, [&](const auto& x) { return core::samePath(x->path(), p); });
        return it == panes_.end() ? nullptr : it->get();
    }

    void later(std::function<void()> f) {
        shell_.post()([alive = std::weak_ptr<bool>(alive_), f = std::move(f)] {
            if (!alive.expired()) f();
        });
    }

    // プラグインの定義を読み直す。無くなったプレビューのタブは閉じる
    void reload() {
        previews_ = shell_.plugins ? shell_.plugins->previews() : std::vector<PluginPreview>();
        std::vector<fs::path> gone;
        for (const auto& p : panes_) {
            const bool kept = std::ranges::any_of(previews_, [&](const PluginPreview& x) {
                return x.plugin == p->preview().plugin && x.def.id == p->preview().def.id && x.def.page == p->preview().def.page;
            });
            if (!kept) gone.push_back(p->path());
        }
        for (const auto& path : gone) close(path);
        updateCommand();
    }

    const PluginPreview* previewFor(const editor::Document& d) const {
        for (const auto& p : previews_) {
            if (previewApplies(p.def, d.path(), d.languageId(), [&d] { return d.text(); })) return &p;
        }
        return nullptr;
    }

    // コマンドは 1 つ。題は、今の文書に使うプラグインのもの。どのプラグインも出さなければメニューから消す
    void updateCommand() {
        const auto* d = shell_.editor().active();
        const PluginPreview* use = d ? previewFor(*d) : nullptr;
        std::string title = use ? titleOf(use->def) : std::string();
        if (title.empty()) {
            const bool same = !previews_.empty() && std::ranges::all_of(previews_, [&](const PluginPreview& p) {
                return titleOf(p.def) == titleOf(previews_.front().def);
            });
            title = same ? titleOf(previews_.front().def) : core::tr("プレビュー");
        }
        const bool hidden = previews_.empty();
        const Command* old = shell_.commands().find("preview.open");
        if (old && old->title == title && old->hidden == hidden) return;
        Command c;
        c.id = "preview.open";
        c.title = std::move(title);
        c.run = [this] { previewActive(); };
        c.enabled = [this] {
            const auto* doc = shell_.editor().active();
            return doc && previewFor(*doc);
        };
        c.only = Focus::Other;
        c.group = Group::View;
        c.hidden = hidden;
        shell_.commands().add(std::move(c));
        shell_.refreshCommands();
    }

    void previewActive() {
        auto* d = shell_.editor().active();
        if (!d) return;
        const PluginPreview* use = previewFor(*d);
        if (use) open(d->path(), d->languageId(), *use);
    }

    void open(const fs::path& path, const std::string& languageId, const PluginPreview& preview) {
        if (PreviewPane* old = find(path)) {
            if (old->preview().plugin == preview.plugin && old->preview().def.id == preview.def.id) {
                shell_.showTab(tabId(path), true);
                return;
            }
            close(path);
        }
        auto pane = std::make_unique<PreviewPane>(shell_.sideParent(), shell_.post(), path, languageId, preview,
                                                  [this](const fs::path& p) { return snapshot(p); });
        pane->web().onKey = [this](const ui::KeyChord& k) { return shell_.handleKey(k); };
        pane->onProblem = [this](const std::string& text) { shell_.editor().showNotice({"preview", text, theme::warning, {}, nullptr}); };
        // WebView の通知の途中なので、閉じるのは 1 周後
        pane->onCloseRequest = [this, path] { later([this, path] { close(path); }); };
        PreviewPane* raw = pane.get();
        panes_.push_back(std::move(pane));
        shell_.addDocumentTab(tabId(path), core::trf("プレビュー {}", core::toUtf8(path.filename().wstring())), ui::Icon::File, raw,
                              [this, path] { close(path); });
        shell_.showTab(tabId(path), true);
    }

    void close(const fs::path& path) {
        const auto it = std::ranges::find_if(panes_, [&](const auto& x) { return core::samePath(x->path(), path); });
        if (it == panes_.end()) return;
        std::shared_ptr<PreviewPane> dead(std::move(*it));
        panes_.erase(it);
        shell_.removeTab(tabId(path));
        // クリックやキーの通知の途中かもしれないので、ウィンドウと WebView の破棄は 1 周後に回す
        later([dead = std::move(dead)] {});
    }

    // 開いている文書があればその内容 (版が変わるたび)、なければファイルの内容 (更新時刻と大きさが変わるたび)
    SourceSnapshot snapshot(const fs::path& path) {
        if (editor::Document* d = shell_.editor().find(path)) {
            return {(1ull << 62) | static_cast<uint64_t>(d->version()), 0, [d] { return d->text(); }, d->languageId()};
        }
        std::error_code ec;
        const uint64_t time = static_cast<uint64_t>(fs::last_write_time(path, ec).time_since_epoch().count());
        const uint64_t size = fs::is_regular_file(path, ec) ? static_cast<uint64_t>(fs::file_size(path, ec)) : 0;
        return {(time ^ (size * 0x9E3779B97F4A7C15ull)) & ~(1ull << 62), size,
                [path] {
                    std::ifstream in(path, std::ios::binary);
                    std::stringstream ss;
                    ss << in.rdbuf();
                    return core::ensureUtf8(ss.str());
                },
                {}};
    }

    // ---- テスト ----

    json::Value testState() const {
        auto tabs = json::Value::makeArray();
        for (const auto& p : panes_) {
            tabs.push(json::Value::makeObject()
                          .set("path", core::pathUtf8(p->path()))
                          .set("plugin", p->preview().plugin)
                          .set("visible", p->visible())
                          .set("loaded", p->loaded())
                          .set("ready", p->pageReady())
                          .set("failed", p->web().failed())
                          .set("url", p->web().url())
                          .set("pushes", p->pushes())
                          .set("rejected", p->rejected()));
        }
        const Command* c = shell_.commands().find("preview.open");
        return json::Value::makeObject()
            .set("tabs", std::move(tabs))
            .set("title", c ? c->title : std::string())
            .set("inMenu", c && !c->hidden)
            .set("enabled", c && (!c->enabled || c->enabled()))
            .set("scriptSeq", scriptSeq_)
            .set("scriptOk", scriptOk_)
            .set("scriptResult", scriptResult_);
    }

    json::Value testOp(const json::Value& v) {
        const std::string action = v["action"].str();
        PreviewPane* pane = v["path"].str().empty() ? (panes_.empty() ? nullptr : panes_.back().get()) : find(core::pathFromUtf8(v["path"].str()));
        if (action == "close") {
            if (!pane) return json::Value::makeObject().set("error", "no preview tab");
            close(pane->path());
            return json::Value::makeObject();
        }
        if (action == "script") {
            if (!pane) return json::Value::makeObject().set("error", "no preview tab");
            const int seq = ++scriptIssued_;
            pane->web().script(v["code"].str(), [this, weak = std::weak_ptr<bool>(alive_), seq](bool ok, std::string res) {
                if (weak.expired()) return;
                scriptOk_ = ok;
                scriptResult_ = std::move(res);
                scriptSeq_ = seq;
            });
            return json::Value::makeObject().set("seq", seq);
        }
        return json::Value::makeObject().set("error", "unknown preview action: " + action);
    }

    Shell& shell_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::vector<PluginPreview> previews_;
    std::vector<std::unique_ptr<PreviewPane>> panes_;
    int scriptIssued_ = 0;
    int scriptSeq_ = 0;
    bool scriptOk_ = false;
    std::string scriptResult_;
};

}  // namespace

std::unique_ptr<Feature> makePreviewFeature(Shell& shell) { return std::make_unique<PreviewFeature>(shell); }

}  // namespace app
