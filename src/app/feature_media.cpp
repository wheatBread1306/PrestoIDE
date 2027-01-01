// 画像などのビューア (エディターのタブに WebView2 で表示)。読み取り専用で、保存の確認も「変更あり」の印もない。
// どの open() も EditorArea::openOverride を通るので、エクスプローラー、クイックオープン、検索結果のどこから開いても同じ。
// 画像・音声・動画 (media_view.h の hasMediaViewer)。
// 音声と動画は開いても再生せず、タブを閉じると WebView ごと破棄されて止まる
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "app/features.h"
#include "app/media_view.h"
#include "app/web_view.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr const char* kVirtualHost = "media.prestoide.invalid";
constexpr UINT_PTR kWatchTimer = 1;
constexpr UINT kWatchMs = 700;

// タブ 1 枚 = 1 ファイル。ファイルが外で変わったら、拡大率と位置 (音声・動画は再生位置) を保ったまま読み直す
class MediaPane final : public ui::Widget {
public:
    MediaPane(HWND parent, core::Post post, fs::path path, MediaKind kind)
        : Widget(parent), path_(std::move(path)), kind_(kind), web_(hwnd(), std::move(post), WebViewOptions{.devToolsEnabled = false}) {
        stamp_ = stampOf();
        startTimer(kWatchTimer, kWatchMs);
    }

    ~MediaPane() override { stopTimer(kWatchTimer); }

    const fs::path& path() const { return path_; }
    MediaKind kind() const { return kind_; }
    WebView& web() { return web_; }
    bool loaded() const { return loaded_; }
    int reloads() const { return reloads_; }

    // 初めて見えたときに 1 回だけ読む (復元した大量のタブで、見ていないものの WebView を作らない)
    void ensureLoaded() {
        if (loaded_) return;
        loaded_ = true;
        stamp_ = stampOf();
        web_.setVirtualHost(virtualHost());
        web_.html(kind_ == MediaKind::Audio   ? buildAudioPageHtml(audioPage())
                  : kind_ == MediaKind::Video ? buildVideoPageHtml(videoPage())
                                              : buildImagePageHtml(page()));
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
        if (id != kWatchTimer) return;
        if (!visible()) return;
        ensureLoaded();
        const auto now = stampOf();
        if (now == stamp_ || !web_.ready()) return;  // ページがまだなら、次の周期でもう一度
        stamp_ = now;
        ++reloads_;
        std::error_code ec;
        const uint64_t bytes = fs::is_regular_file(path_, ec) ? static_cast<uint64_t>(fs::file_size(path_, ec)) : 0;
        web_.script("PrestoMedia.reload('" + urlFor(stampVersion(now)) + "','" + formatFileSize(bytes) + "')");
    }

private:
    struct Stamp {
        bool exists = false;
        long long time = 0;
        uint64_t size = 0;
        bool operator==(const Stamp&) const = default;
    };

    Stamp stampOf() const {
        std::error_code ec;
        Stamp s;
        if (!fs::is_regular_file(path_, ec)) return s;
        s.exists = true;
        s.time = fs::last_write_time(path_, ec).time_since_epoch().count();
        s.size = static_cast<uint64_t>(fs::file_size(path_, ec));
        return s;
    }

    static uint64_t stampVersion(const Stamp& s) { return static_cast<uint64_t>(s.time) ^ (s.size * 0x9E3779B97F4A7C15ull); }

    std::string urlFor(uint64_t version) const {
        return mediaUrl(kVirtualHost, core::toUtf8(path_.filename().wstring()), version);
    }

    VirtualHost virtualHost() const {
        VirtualHost vh;
        vh.host = kVirtualHost;
        vh.root = path_.parent_path();
        vh.noStore = true;
        vh.allowDotNames = true;  // 開いたファイル自身が "." で始まることもある。ページはアプリが作ったもの
        vh.contentSecurityPolicy = "sandbox";  // SVG を直接開かれても、中のスクリプトは動かさない
        return vh;
    }

    AudioPage audioPage() const {
        AudioPage p;
        p.fileName = core::toUtf8(path_.filename().wstring());
        p.url = urlFor(stampVersion(stamp_));
        p.fileBytes = stamp_.size;
        p.background = theme::editorBg.rgb;
        p.panel = theme::panelBg.rgb;
        p.text = theme::text.rgb;
        p.dim = theme::textDim.rgb;
        p.border = theme::border.rgb;
        p.accent = theme::accent.rgb;
        p.failedText = core::tr("この音声を再生できません。ファイルが壊れているか、対応していない形式です");
        p.playLabel = core::tr("再生");
        p.pauseLabel = core::tr("一時停止");
        p.muteLabel = core::tr("ミュート");
        p.unmuteLabel = core::tr("ミュートを解除");
        p.seekLabel = core::tr("再生位置");
        p.volumeLabel = core::tr("音量");
        return p;
    }

    VideoPage videoPage() const {
        VideoPage p;
        p.fileName = core::toUtf8(path_.filename().wstring());
        p.url = urlFor(stampVersion(stamp_));
        p.fileBytes = stamp_.size;
        p.background = theme::editorBg.rgb;
        p.panel = theme::panelBg.rgb;
        p.text = theme::text.rgb;
        p.dim = theme::textDim.rgb;
        p.border = theme::border.rgb;
        p.accent = theme::accent.rgb;
        p.failedText = core::tr("この動画を再生できません。ファイルが壊れているか、読み込めませんでした");
        p.unsupportedText = core::tr("この動画の形式には対応していません (mkv や、コーデックが無い mov・H.265 など)");
        p.noVideoText = core::tr("映像を表示できません。この動画の映像の形式には対応していません (音声のみ再生できます)");
        p.playLabel = core::tr("再生");
        p.pauseLabel = core::tr("一時停止");
        p.muteLabel = core::tr("ミュート");
        p.unmuteLabel = core::tr("ミュートを解除");
        p.seekLabel = core::tr("再生位置");
        p.volumeLabel = core::tr("音量");
        p.fullscreenLabel = core::tr("全画面 (F)");
        p.speedLabel = core::tr("再生速度");
        return p;
    }

    ImagePage page() const {
        ImagePage p;
        p.fileName = core::toUtf8(path_.filename().wstring());
        p.url = urlFor(stampVersion(stamp_));
        p.fileBytes = stamp_.size;
        p.background = theme::editorBg.rgb;
        p.panel = theme::panelBg.rgb;
        p.text = theme::text.rgb;
        p.dim = theme::textDim.rgb;
        p.border = theme::border.rgb;
        p.accent = theme::accent.rgb;
        p.failedText = core::tr("この画像を表示できません。ファイルが壊れているか、対応していない形式です");
        p.fitLabel = core::tr("全体");
        p.actualLabel = "100%";
        p.zoomInLabel = "+";
        p.zoomOutLabel = "\xE2\x88\x92";  // −
        return p;
    }

    fs::path path_;
    MediaKind kind_;
    WebView web_;
    Stamp stamp_;
    bool loaded_ = false;
    int reloads_ = 0;
};

class MediaFeature final : public Feature {
public:
    explicit MediaFeature(Shell& shell) : shell_(shell) {
        shell_.editor().openOverride = [this](const fs::path& p) { return openMedia(p, true); };
        shell_.savingSession.connect([this] { collect(); });
        shell_.addTestState("media", [this] { return testState(); });
        shell_.addTestOp("media", [this](const json::Value& v) { return testOp(v); });
        restore();
    }

    ~MediaFeature() override {
        alive_.reset();
        shell_.editor().openOverride = nullptr;
        for (auto& p : panes_) {
            shell_.removeTab(tabId(p->path()));
            p.reset();  // flushCleanup の前に WebView を確実に破棄する
        }
    }

private:
    static std::string tabId(const fs::path& p) { return "media:" + core::pathUtf8(p); }

    MediaPane* find(const fs::path& p) const {
        const auto it = std::ranges::find_if(panes_, [&](const auto& x) { return core::samePath(x->path(), p); });
        return it == panes_.end() ? nullptr : it->get();
    }

    void later(std::function<void()> f) {
        shell_.post()([alive = std::weak_ptr<bool>(alive_), f = std::move(f)] {
            if (!alive.expired()) f();
        });
    }

    // true: ビューアで開いた (または開いているタブを前に出した)。false: 普通のエディターで開く
    bool openMedia(const fs::path& path, bool focus) {
        if (!hasMediaViewer(mediaKindOf(path))) return false;
        std::error_code ec;
        if (!fs::is_regular_file(path, ec)) return false;  // 無いファイルは、エディター側の通知に任せる
        if (find(path)) {
            shell_.showTab(tabId(path), focus);
            return true;
        }
        auto pane = std::make_unique<MediaPane>(shell_.sideParent(), shell_.post(), path, mediaKindOf(path));
        pane->web().onKey = [this](const ui::KeyChord& k) { return shell_.handleKey(k); };
        pane->web().onNavigate = [](const std::string& url, bool) { return url != "about:blank" && !url.starts_with("data:"); };
        MediaPane* raw = pane.get();
        panes_.push_back(std::move(pane));
        shell_.addDocumentTab(tabId(path), core::toUtf8(path.filename().wstring()), ui::Icon::File, raw, [this, path] { close(path); });
        shell_.showTab(tabId(path), focus);
        return true;
    }

    void close(const fs::path& path) {
        const auto it = std::ranges::find_if(panes_, [&](const auto& x) { return core::samePath(x->path(), path); });
        if (it == panes_.end()) return;
        std::shared_ptr<MediaPane> dead(std::move(*it));
        panes_.erase(it);
        shell_.removeTab(tabId(path));
        // クリックやキーの通知の途中かもしれないので、ウィンドウと WebView の破棄は 1 周後に回す
        later([dead = std::move(dead)] {});
    }

    // ---- セッション ----

    void collect() {
        auto list = json::Value::makeArray();
        for (const auto& p : panes_)
            list.push(json::Value::makeObject().set("path", core::pathUtf8(p->path())).set("front", p->visible()));
        shell_.saved().set("media", std::move(list));
    }

    // エディターのセッション復元より後 (起動の 1 周後) に、前回のタブを並べ直す。前面だった 1 枚だけを前に出す
    void restore() {
        const json::Value saved = shell_.saved()["media"];
        if (!saved.isArray() || saved.array.empty()) return;
        std::vector<std::pair<fs::path, bool>> items;
        for (const auto& item : saved.array) {
            const fs::path p = core::pathFromUtf8(item["path"].str());
            if (!p.empty()) items.emplace_back(p, item["front"].truthy());
        }
        later([this, items = std::move(items)] {
            editor::Document* before = shell_.editor().active();
            fs::path front;
            for (const auto& [p, isFront] : items) {
                if (openMedia(p, false) && isFront) front = p;
            }
            // 並べるたびに最後に足したタブが前に出るので、全部足してから前面を戻す
            if (!front.empty()) shell_.showTab(tabId(front), false);
            else if (before) shell_.editor().activate(before);
        });
    }

    // ---- テスト ----

    json::Value testState() const {
        auto tabs = json::Value::makeArray();
        for (const auto& p : panes_) {
            tabs.push(json::Value::makeObject()
                          .set("path", core::pathUtf8(p->path()))
                          .set("kind", p->kind() == MediaKind::Image ? "image" : p->kind() == MediaKind::Audio ? "audio" : "video")
                          .set("visible", p->visible())
                          .set("loaded", p->loaded())
                          .set("ready", p->web().ready())
                          .set("failed", p->web().failed())
                          .set("reloads", p->reloads()));
        }
        return json::Value::makeObject()
            .set("tabs", std::move(tabs))
            .set("scriptSeq", scriptSeq_)
            .set("scriptOk", scriptOk_)
            .set("scriptResult", scriptResult_);
    }

    json::Value testOp(const json::Value& v) {
        const std::string action = v["action"].str();
        MediaPane* pane = v["path"].str().empty() ? (panes_.empty() ? nullptr : panes_.back().get()) : find(core::pathFromUtf8(v["path"].str()));
        if (action == "close") {
            if (!pane) return json::Value::makeObject().set("error", "no media tab");
            close(pane->path());
            return json::Value::makeObject();
        }
        if (action == "script") {
            if (!pane) return json::Value::makeObject().set("error", "no media tab");
            const int seq = ++scriptIssued_;
            pane->web().script(v["code"].str(), [this, weak = std::weak_ptr<bool>(alive_), seq](bool ok, std::string res) {
                if (weak.expired()) return;
                scriptOk_ = ok;
                scriptResult_ = std::move(res);
                scriptSeq_ = seq;
            });
            return json::Value::makeObject().set("seq", seq);
        }
        return json::Value::makeObject().set("error", "unknown media action: " + action);
    }

    Shell& shell_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::vector<std::unique_ptr<MediaPane>> panes_;
    int scriptIssued_ = 0;
    int scriptSeq_ = 0;
    bool scriptOk_ = false;
    std::string scriptResult_;
};

}  // namespace

std::unique_ptr<Feature> makeMediaFeature(Shell& shell) { return std::make_unique<MediaFeature>(shell); }

}  // namespace app
