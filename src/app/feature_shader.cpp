// シェーダー (GLSL と WGSL) のプレビューと、GLSL の検査。
// プレビュー: 「シェーダーをプレビュー」でエディターのタブに WebView2 (GLSL は WebGL2、WGSL は WebGPU) のページを開く。読み取り専用で、
//   ソースは開いている文書 (打つたびに少し待って反映) か、開いていなければディスクのファイルから読む。
// 検査: 保存と編集の少し後に glslang を stdin で動かし、結果を言語サーバーの診断と並べて波線と「問題」に出す (WGSL の診断は言語サーバーの wgsl-analyzer が naga の検査まで出す)。
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "app/code_timer.h"
#include "app/features.h"
#include "app/lang_service.h"
#include "app/plugin_service.h"
#include "app/shader_view.h"
#include "app/web_view.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/process.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr UINT_PTR kSourceTimer = 1;
constexpr UINT kSourceMs = 150;   // ソースの変化を見る周期 (打っている間は、止まってから反映される)
constexpr UINT kCheckDelay = 700; // 編集から検査までの待ち
constexpr size_t kMaxCheckBytes = 1024 * 1024;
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
    explicit ShaderFeature(Shell& shell) : shell_(shell), checkTimer_([this] { runPending(); }) {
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

        auto& e = shell_.editor();
        e.opened.connect([this](editor::Document* d) { schedule(d, 100); });
        e.saved.connect([this](editor::Document* d) { schedule(d, 50); });
        e.changed.connect([this](editor::Document* d) { schedule(d, kCheckDelay); });
        e.closing.connect([this](editor::Document* d) {
            pending_.erase(core::pathKey(d->path()));
            runs_.erase(core::pathKey(d->path()));
        });
        // PluginFeature は後に作られる。メッセージを 1 周させてからつなぐ
        shell_.post()([this, weak = std::weak_ptr<bool>(alive_)] {
            if (weak.expired() || !shell_.plugins) return;
            shell_.plugins->manifestsChanged.connect([this] {
                glslang_.clear();
                for (auto* d : shell_.editor().documents()) schedule(d, 100);
            });
            for (auto* d : shell_.editor().documents()) schedule(d, 100);
        });

        shell_.addTestState("shader", [this] { return testState(); });
        shell_.addTestOp("shader", [this](const json::Value& v) { return testOp(v); });
    }

    ~ShaderFeature() override {
        alive_.reset();
        checkTimer_.stop();
        runs_.clear();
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

    // ---- 検査 ----

    struct Run {
        int seq = 0;
        std::unique_ptr<core::Process> process;
    };

    fs::path glslangPath() const {
        if (!glslang_.empty() && fs::exists(glslang_)) return glslang_;
        glslang_.clear();
        if (!shell_.plugins) return {};
        for (const auto& s : shell_.plugins->languageServers()) {
            if (s.plugin != "glsl") continue;
            const fs::path exe = s.dir / L"bin" / L"glslang.exe";
            std::error_code ec;
            if (fs::is_regular_file(exe, ec)) return glslang_ = exe;
        }
        return {};
    }

    void schedule(editor::Document* d, UINT delay) {
        if (!d || d->languageId() != "glsl") return;
        pending_[core::pathKey(d->path())] = d->path();
        checkTimer_.start(delay);
    }

    void runPending() {
        const auto list = std::move(pending_);
        pending_.clear();
        for (const auto& [_, path] : list) {
            if (editor::Document* d = shell_.editor().find(path)) check(d);
        }
    }

    void check(editor::Document* d) {
        const fs::path path = d->path();
        const std::wstring key = core::pathKey(path);
        const std::string text = d->text();
        const std::string stage = glslStageOf(path, text);
        const fs::path exe = glslangPath();
        if (exe.empty() || stage.empty() || !isGlslCheckable(text) || text.size() > kMaxCheckBytes) {
            runs_.erase(key);
            if (shell_.lang) shell_.lang->setCheckDiagnostics(path, "glslang", {});
            return;
        }
        // mainImage だけの Shadertoy 形式は、プレビューと同じ補い方で検査する。それ以外は書いたままを渡す
        const ShaderSource composed = composeGlslPreview(text);
        const std::string& input = composed.mode == ShaderMode::MainImage ? composed.text : text;

        core::ProcessOptions o;
        o.exe = exe;
        o.args = {L"--stdin", L"-S", core::toWide(stage), L"-d"};
        o.mergeStderr = true;
        auto out = std::make_shared<std::string>();
        const int seq = ++checkSeq_;
        std::string error;
        auto process = core::Process::start(
            o, [out](std::string_view s) { out->append(s); }, [out](std::string_view s) { out->append(s); },
            [this, post = shell_.post(), weak = std::weak_ptr<bool>(alive_), out, seq, key](int) {
                post([this, weak, out, seq, key] {
                    if (weak.expired()) return;
                    finish(key, seq, *out);
                });
            },
            &error);
        if (!process) return;
        process->write(input);
        process->closeStdin();
        runs_[key] = Run{seq, std::move(process)};  // 前の実行は、ここで終了させる
    }

    void finish(const std::wstring& key, int seq, const std::string& log) {
        const auto it = runs_.find(key);
        if (it == runs_.end() || it->second.seq != seq) return;  // 新しい検査に置き換わった
        runs_.erase(it);
        editor::Document* found = nullptr;
        for (auto* d : shell_.editor().documents()) {
            if (core::pathKey(d->path()) == key) found = d;
        }
        if (!found || !shell_.lang) return;
        const std::string text = found->text();
        std::vector<size_t> lengths;
        for (size_t at = 0;;) {
            const size_t eol = text.find('\n', at);
            size_t len = (eol == std::string::npos ? text.size() : eol) - at;
            if (len && text[at + len - 1] == '\r') --len;
            lengths.push_back(len);
            if (eol == std::string::npos) break;
            at = eol + 1;
        }
        std::vector<lsp::Diagnostic> list;
        for (const auto& m : parseShaderLog(log)) {
            lsp::Diagnostic x;
            const int line = std::clamp(m.line - 1, 0, static_cast<int>(lengths.size()) - 1);
            x.range = {{line, 0}, {line, static_cast<int>(lengths[static_cast<size_t>(line)])}};
            x.severity = m.error ? lsp::Severity::Error : lsp::Severity::Warning;
            x.source = "glslang";
            x.message = m.text;
            list.push_back(std::move(x));
        }
        shell_.lang->setCheckDiagnostics(found->path(), "glslang", std::move(list));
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
            .set("checks", checkSeq_)
            .set("glslang", core::pathUtf8(glslangPath()))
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
    Timer checkTimer_;
    std::map<std::wstring, fs::path> pending_;
    std::map<std::wstring, Run> runs_;
    mutable fs::path glslang_;
    int checkSeq_ = 0;
    int scriptIssued_ = 0;
    int scriptSeq_ = 0;
    bool scriptOk_ = false;
    std::string scriptResult_;
};

}  // namespace

std::unique_ptr<Feature> makeShaderFeature(Shell& shell) { return std::make_unique<ShaderFeature>(shell); }

}  // namespace app
