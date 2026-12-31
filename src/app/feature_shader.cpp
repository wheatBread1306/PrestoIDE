// シェーダー (GLSL と WGSL) のプレビュー。コンパイルの検査はプラグインの言語サーバーがする。
// プレビュー: 「シェーダーをプレビュー」でエディターのタブに WebView2 (GLSL は WebGL2、WGSL は WebGPU) のページを開く。読み取り専用で、
//   ソースは開いている文書 (打つたびに少し待って反映) か、開いていなければディスクのファイルから読む。
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "app/features.h"
#include "app/shader_view.h"
#include "app/web_view.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr UINT_PTR kSourceTimer = 1;
constexpr UINT kSourceMs = 150;   // ソースの変化を見る周期 (打っている間は、止まってから反映される)
// WGSL のページは、https の仮のホストから出す。NavigateToString のページは出所が null で、安全なコンテキストではないため WebGPU が使えない
constexpr const char* kWgslHost = "shader.prestoide.invalid";

// プレビューが見るソース。stamp が前と同じなら読み直さない
struct SourceSnapshot {
    uint64_t stamp = 0;
    std::function<std::string()> text;
};

class ShaderPane final : public ui::Widget {
public:
    ShaderPane(HWND parent, core::Post post, fs::path path, std::function<SourceSnapshot(const fs::path&)> source)
        : Widget(parent), path_(std::move(path)), lang_(isWgslPreviewable(path_) ? ShaderLang::Wgsl : ShaderLang::Glsl), source_(std::move(source)),
          web_(hwnd(), std::move(post), WebViewOptions{.devToolsEnabled = false}) {
        startTimer(kSourceTimer, kSourceMs);
    }

    ~ShaderPane() override {
        alive_.reset();
        stopTimer(kSourceTimer);
    }

    const fs::path& path() const { return path_; }
    WebView& web() { return web_; }
    bool loaded() const { return loaded_; }
    int pushes() const { return pushes_; }

    // 初めて見えたときに 1 回だけ読む (復元や、見ていないタブで WebView を作らない)
    void ensureLoaded() {
        if (loaded_) return;
        loaded_ = true;
        if (lang_ == ShaderLang::Wgsl) {
            VirtualHost vh;
            vh.host = kWgslHost;
            vh.indexHtml = buildShaderPageHtml(page());
            web_.setVirtualHost(std::move(vh));
            web_.navigate(std::string("https://") + kWgslHost + "/");
        } else {
            web_.html(buildShaderPageHtml(page()));
        }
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
        if (!web_.ready() || inflight_) return;
        const SourceSnapshot snap = source_(path_);
        if (pushedOnce_ && snap.stamp == pushedStamp_) return;
        const std::string text = snap.text();
        inflight_ = true;
        const ShaderSource composed = lang_ == ShaderLang::Wgsl ? composeWgslPreview(text) : composeGlslPreview(text);
        const std::string script = "(window.PrestoShader?(" + shaderSetSourceScript(composed) + ",true):false)";
        web_.script(script, [this, weak = std::weak_ptr<bool>(alive_), stamp = snap.stamp](bool ok, std::string res) {
            if (weak.expired()) return;
            inflight_ = false;
            if (ok && res == "true") {  // ページがまだ読み込み中なら false。次の周期でもう一度
                pushedOnce_ = true;
                pushedStamp_ = stamp;
                ++pushes_;
            }
        });
    }

private:
    ShaderPage page() const {
        ShaderPage p;
        p.fileName = core::toUtf8(path_.filename().wstring());
        p.lang = lang_;
        p.background = theme::editorBg.rgb;
        p.panel = theme::panelBg.rgb;
        p.text = theme::text.rgb;
        p.dim = theme::textDim.rgb;
        p.border = theme::border.rgb;
        p.accent = theme::accent.rgb;
        p.error = theme::error.rgb;
        p.warning = theme::warning.rgb;
        if (lang_ == ShaderLang::Wgsl) {
            p.noticeText = core::tr(
                "WebGPU で動かすプレビューです (頂点 + フラグメントだけで、@compute は動かせません)。"
                "@fragment の関数を書くと、全画面の三角形の頂点シェーダーは補われます。@vertex も書けばそれを使います。"
                "ユニフォーム (iResolution iTime iTimeDelta iFrame iMouse) は group(0) binding(0) です。自分で宣言しなければ presto: PrestoUniforms が補われます。補った分はファイルの末尾に足されます");
            p.unsupportedText = core::tr("この WebView2 では WebGPU を使えないため、プレビューできません");
            p.computeText = core::tr("@compute のシェーダーはプレビューできません。プレビューは @vertex と @fragment だけです");
            p.noFragmentText = core::tr("@fragment の関数がありません。例: @fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f");
        } else {
            p.noticeText = core::tr(
                "WebGL2 (GLSL ES 3.00) で動かすプレビューです。デスクトップ GLSL (#version 450 など) とは違うため、"
                "glslang で通るシェーダーでもここでは動かないことがあります。"
                "void main() のほか、Shadertoy 形式の mainImage(out vec4, in vec2) も書けます (iResolution iTime iTimeDelta iFrame iMouse)");
            p.unsupportedText = core::tr("この環境では WebGL2 を使えないため、プレビューできません");
        }
        p.errorTitle = core::tr("コンパイルエラー");
        p.wrapperLabel = core::tr("(補った部分)");
        p.playLabel = core::tr("再生");
        p.pauseLabel = core::tr("一時停止");
        p.resetLabel = core::tr("時間を戻す");
        if (lang_ == ShaderLang::Glsl)
            p.versionHint = core::tr("WebGL2 は #version 300 es か #version 100 だけを受け付けます。#version 450 などは外すか、300 es に直してください");
        return p;
    }

    fs::path path_;
    ShaderLang lang_;
    std::function<SourceSnapshot(const fs::path&)> source_;
    WebView web_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    bool loaded_ = false;
    bool inflight_ = false;
    bool pushedOnce_ = false;
    uint64_t pushedStamp_ = 0;
    int pushes_ = 0;
};

class ShaderFeature final : public Feature {
public:
    explicit ShaderFeature(Shell& shell) : shell_(shell) {
        Command c;
        c.id = "shader.preview";
        c.title = core::tr("シェーダーをプレビュー");
        c.run = [this] { previewActive(); };
        c.enabled = [this] {
            const auto* d = shell_.editor().active();
            return d && previewable(*d);
        };
        c.only = Focus::Other;
        c.group = Group::View;
        shell_.commands().add(std::move(c));

        shell_.addTestState("shader", [this] { return testState(); });
        shell_.addTestOp("shader", [this](const json::Value& v) { return testOp(v); });
    }

    ~ShaderFeature() override {
        alive_.reset();
        for (auto& p : panes_) {
            shell_.removeTab(tabId(p->path()));
            p.reset();  // flushCleanup の前に WebView を確実に破棄する
        }
    }

private:
    static std::string tabId(const fs::path& p) { return "shader:" + core::pathUtf8(p); }

    ShaderPane* find(const fs::path& p) const {
        const auto it = std::ranges::find_if(panes_, [&](const auto& x) { return core::samePath(x->path(), p); });
        return it == panes_.end() ? nullptr : it->get();
    }

    void later(std::function<void()> f) {
        shell_.post()([alive = std::weak_ptr<bool>(alive_), f = std::move(f)] {
            if (!alive.expired()) f();
        });
    }

    // ---- プレビュー ----

    void previewActive() {
        auto* d = shell_.editor().active();
        if (!d || !previewable(*d)) return;
        if (d->languageId() == "wgsl") {  // 描けないシェーダーは、タブを開かずに理由を言う
            const ShaderProblem problem = composeWgslPreview(d->text()).problem;
            if (problem != ShaderProblem::None) {
                shell_.editor().showNotice({"shader.preview",
                                            problem == ShaderProblem::ComputeOnly
                                                ? core::tr("@compute のシェーダーはプレビューできません。プレビューは @vertex と @fragment だけです")
                                                : core::tr("@fragment の関数がありません。例: @fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f"),
                                            theme::warning, {}, nullptr});
                return;
            }
        }
        open(d->path());
    }

    static bool previewable(const editor::Document& d) {
        if (d.languageId() == "wgsl") return isWgslPreviewable(d.path());
        return d.languageId() == "glsl" && isGlslPreviewable(d.path(), d.text());
    }

    void open(const fs::path& path) {
        if (find(path)) {
            shell_.showTab(tabId(path), true);
            return;
        }
        auto pane = std::make_unique<ShaderPane>(shell_.sideParent(), shell_.post(), path, [this](const fs::path& p) { return snapshot(p); });
        pane->web().onKey = [this](const ui::KeyChord& k) { return shell_.handleKey(k); };
        pane->web().onNavigate = [](const std::string& url, bool) {
            return url != "about:blank" && !url.starts_with("data:") && !url.starts_with(std::string("https://") + kWgslHost + "/");
        };
        ShaderPane* raw = pane.get();
        panes_.push_back(std::move(pane));
        shell_.addDocumentTab(tabId(path), core::trf("プレビュー {}", core::toUtf8(path.filename().wstring())), ui::Icon::File, raw,
                              [this, path] { close(path); });
        shell_.showTab(tabId(path), true);
    }

    void close(const fs::path& path) {
        const auto it = std::ranges::find_if(panes_, [&](const auto& x) { return core::samePath(x->path(), path); });
        if (it == panes_.end()) return;
        std::shared_ptr<ShaderPane> dead(std::move(*it));
        panes_.erase(it);
        shell_.removeTab(tabId(path));
        // クリックやキーの通知の途中かもしれないので、ウィンドウと WebView の破棄は 1 周後に回す
        later([dead = std::move(dead)] {});
    }

    // 開いている文書があればその内容 (版が変わるたび)、なければファイルの内容 (更新時刻と大きさが変わるたび)
    SourceSnapshot snapshot(const fs::path& path) {
        if (editor::Document* d = shell_.editor().find(path)) {
            return {(1ull << 62) | static_cast<uint64_t>(d->version()), [d] { return d->text(); }};
        }
        std::error_code ec;
        const uint64_t time = static_cast<uint64_t>(fs::last_write_time(path, ec).time_since_epoch().count());
        const uint64_t size = fs::is_regular_file(path, ec) ? static_cast<uint64_t>(fs::file_size(path, ec)) : 0;
        return {(time ^ (size * 0x9E3779B97F4A7C15ull)) & ~(1ull << 62), [path] {
                    std::ifstream in(path, std::ios::binary);
                    std::stringstream ss;
                    ss << in.rdbuf();
                    return core::ensureUtf8(ss.str());
                }};
    }

    // ---- テスト ----

    json::Value testState() const {
        auto tabs = json::Value::makeArray();
        for (const auto& p : panes_) {
            tabs.push(json::Value::makeObject()
                          .set("path", core::pathUtf8(p->path()))
                          .set("visible", p->visible())
                          .set("loaded", p->loaded())
                          .set("ready", p->web().ready())
                          .set("failed", p->web().failed())
                          .set("pushes", p->pushes()));
        }
        return json::Value::makeObject()
            .set("tabs", std::move(tabs))
            .set("scriptSeq", scriptSeq_)
            .set("scriptOk", scriptOk_)
            .set("scriptResult", scriptResult_);
    }

    json::Value testOp(const json::Value& v) {
        const std::string action = v["action"].str();
        ShaderPane* pane = v["path"].str().empty() ? (panes_.empty() ? nullptr : panes_.back().get()) : find(core::pathFromUtf8(v["path"].str()));
        if (action == "close") {
            if (!pane) return json::Value::makeObject().set("error", "no shader tab");
            close(pane->path());
            return json::Value::makeObject();
        }
        if (action == "script") {
            if (!pane) return json::Value::makeObject().set("error", "no shader tab");
            const int seq = ++scriptIssued_;
            pane->web().script(v["code"].str(), [this, weak = std::weak_ptr<bool>(alive_), seq](bool ok, std::string res) {
                if (weak.expired()) return;
                scriptOk_ = ok;
                scriptResult_ = std::move(res);
                scriptSeq_ = seq;
            });
            return json::Value::makeObject().set("seq", seq);
        }
        return json::Value::makeObject().set("error", "unknown shader action: " + action);
    }

    Shell& shell_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::vector<std::unique_ptr<ShaderPane>> panes_;
    int scriptIssued_ = 0;
    int scriptSeq_ = 0;
    bool scriptOk_ = false;
    std::string scriptResult_;
};

}  // namespace

std::unique_ptr<Feature> makeShaderFeature(Shell& shell) { return std::make_unique<ShaderFeature>(shell); }

}  // namespace app
