// 構成、ビルド、実行、ターミナル、「足りないもの」の画面 (U3)
#include <algorithm>
#include <cstdint>
#include <ctime>
#include <format>
#include <optional>
#include <string_view>
#include <thread>

#include "app/browser_service.h"
#include "app/build_panel.h"
#include "app/build_service.h"
#include "app/code_timer.h"
#include "app/features.h"
#include "app/plugin_service.h"
#include "app/terminals.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "ui/controls.h"

namespace app {

namespace {

namespace theme = ui::theme;
using project::State;
using Style = BuildPanel::Style;

constexpr size_t kConfigureLogMax = 1024 * 1024;
constexpr const wchar_t* kConfigureLogName = L".prestoide-cmake.log";

std::string nowText() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    return std::format("{:02}:{:02}:{:02}", tm.tm_hour, tm.tm_min, tm.tm_sec);
}

// 0xC0000005 のような大きな値は 16 進でも。よく見るものは意味も添える
std::string exitText(int code) {
    const auto u = static_cast<uint32_t>(code);
    if (u < 0x10000) return core::trf("プロセスは終了コード {} で終了しました", code);
    const char* meaning = nullptr;
    switch (u) {
        case 0xC0000005: meaning = core::tr("アクセス違反"); break;
        case 0xC0000094: meaning = core::tr("整数の 0 除算"); break;
        case 0xC00000FD: meaning = core::tr("スタック オーバーフロー"); break;
        case 0xC0000135: meaning = core::tr("DLL が見つからない"); break;
        case 0xC000013A: meaning = "Ctrl+C"; break;
        case 0xC0000409: meaning = core::tr("異常の検出による強制終了"); break;
        case 0x80000003: meaning = core::tr("ブレークポイント"); break;
        default: break;
    }
    const std::string hex = std::format("0x{:08X}", u);
    if (meaning) return core::trf("プロセスは終了コード {} ({}、{}) で終了しました", code, hex, meaning);
    return core::trf("プロセスは終了コード {} ({}) で終了しました", code, hex);
}

// コンソールは既定で CP932 なので、UTF-8 で書く今どきのプログラムの日本語が化ける。cmd を挟んで 65001 にしてから動かす。
// 終了コードはそのまま返り、ウィンドウを出すプログラムも終わるまで待つ。コマンド行は環境変数で渡す (% や & を含むパスのため)。
// 見出しも中で書く。ConPTY は始まるときに画面を消すので、先に書くと見えなくなる。だめなら nullopt
std::optional<project::LaunchSpec> withUtf8Console(const project::LaunchSpec& spec, const std::string& heading) {
    std::error_code ec;
    wchar_t system[MAX_PATH] = L"";
    if (!GetSystemDirectoryW(system, MAX_PATH) || !std::filesystem::exists(spec.exe, ec)) return {};
    // 改行を含む引数は cmd を通せないので、直接起動に回す (バッチならそこで断る)
    const auto line = core::cmdExpandedLine(spec.exe, spec.args);
    if (!line) return {};
    project::LaunchSpec r = spec;
    r.exe = std::filesystem::path(system) / L"cmd.exe";
    r.args = {L"/e:ON", L"/v:OFF", L"/d", L"/s", L"/c", L"chcp 65001>nul & echo %CPP_EDITOR_HEADING%& %CPP_EDITOR_RUN%"};
    if (r.env.empty()) r.env = core::currentEnvironment();
    r.env[L"CPP_EDITOR_RUN"] = *line;
    r.env[L"CPP_EDITOR_HEADING"] = core::cmdEscape(core::toWide(heading));  // ターゲット名に & があってもよいように
    return r;
}

std::string stripAnsi(std::string_view s) {
    if (s.find('\x1b') == std::string_view::npos) return std::string(s);
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\x1b') {
            ++i;
            while (i < s.size() && !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) ++i;
            continue;
        }
        out.push_back(s[i]);
    }
    return out;
}

size_t countLines(std::string_view text) {
    if (text.empty()) return 0;
    size_t count = 1;
    for (char c : text) {
        if (c == '\n') ++count;
    }
    return count;
}

const char* stateName(const project::Project* p) {
    if (!p) return "none";
    switch (p->state()) {
        case State::Detecting: return "detecting";
        case State::Configuring: return "configuring";
        case State::Ready: return "ready";
        case State::Failed: break;
    }
    return "failed";
}

class BuildFeature final : public Feature, public BuildService {
public:
    explicit BuildFeature(Shell& shell)
        : shell_(shell),
          cmakePanel_(shell.panelParent(), [this](const std::filesystem::path& f, int line, int col) { shell_.editor().open(f, line, col); }),
          panel_(shell.panelParent(), [this](const std::filesystem::path& f, int line, int col) { shell_.editor().open(f, line, col); }),
          terminals_(shell),
          outputTimer_([this] {
              outputTimer_.stop();
              outputTimerActive_ = false;
              processPluginOutput(false);
          }) {
        shell_.build = this;
        addPanels();
        addCommands();
        updateCmakeHeader();
        cmakePanel_.retry.connect([this] { reconfigure(); });
        cmakePanel_.headerAction.connect([this](const std::string& id) { shell_.commands().run(id); });
        panel_.retry.connect([this] { reconfigure(); });
        panel_.progressed.connect([this] { updateStatus(); });
        shell_.projectOpened.connect([this] { stateChanged(project()->state()); });
        shell_.projectState.connect([this](State s) { stateChanged(s); });
        shell_.projectOutput.connect([this](project::OutputKind k, std::string s) {
            (k == project::OutputKind::Configure ? cmakePanel_ : panel_).append(s);
        });
        shell_.problemsChanged.connect([this] { problemsChanged(); });
        shell_.chosen.connect([this](Combo c, std::string id) { chosen(c, id); });
        shell_.addTestState("build", [this] { return testState(); });
        shell_.addTestOp("build", [this](const json::Value& r) {
            auto o = json::Value::makeObject();
            BuildPanel& target = r["panel"].str() == "cmake" ? cmakePanel_ : panel_;
            if (!target.openLineWith(r["openLine"].str())) o.set("error", "その文字を含む、場所つきの行がない");
            return o;
        });
        // 前回「実行」を開いたまま閉じていたら、ここで中身を作る
        later([this] {
            if (shell_.activePanel() == "run") ensureRun();
            if (shell_.plugins) shell_.plugins->targetsChanged.connect([this] { updateChoices(); });
            if (!project()) updateChoices();
        });
    }

    ~BuildFeature() override {
        outputTimer_.stop();
        alive_.reset();
        shell_.build = nullptr;
    }

    std::string target() const override { return target_; }
    void buildThen(std::function<void(project::LaunchSpec)> next) override { begin({Action::Then, std::move(next)}); }
    bool busy() const override {
        const auto* p = project();
        return building_ || waiting_ || (p && (p->state() == State::Detecting || p->state() == State::Configuring));
    }
    bool buildingThen() const override {
        return (waiting_ && waiting_->kind == Action::Then) || (building_ && buildingKind_ == Action::Then) || launchingThen_;
    }
    bool runRunning() const override { return running(); }
    bool pasteToRun(std::string_view text) override {
        if (!running()) return false;
        if (!text.empty()) run_->pasteText(text);
        return true;
    }

private:
    struct Action {
        enum Kind { Build, Run, Then } kind = Build;
        std::function<void(project::LaunchSpec)> next;
    };
    struct Last {
        bool ok = false;
        int errors = 0, warnings = 0;
        double seconds = 0;
    };

    project::Project* project() const { return shell_.project(); }

    // メッセージを 1 周させてから動かす。その間に自分が無くなっていたら何もしない
    void later(std::function<void()> f) {
        shell_.post()([alive = std::weak_ptr<int>(alive_), f = std::move(f)] {
            if (!alive.expired()) f();
        });
    }

    // ---- 登録 ----

    void addPanels() {
        Panel cmake;
        cmake.id = "cmake";
        cmake.title = "CMake";
        cmake.order = 15;
        cmake.hwnd = cmakePanel_.hwnd();
        cmake.focus = [this] { cmakePanel_.focusOutput(); };
        shell_.addPanel(std::move(cmake));
        Panel build;
        build.id = "build";
        build.title = core::tr("ビルド");
        build.order = 20;
        build.hwnd = panel_.hwnd();
        build.focus = [this] { panel_.focusOutput(); };
        shell_.addPanel(std::move(build));
        shell_.addPanel(runPanel());
    }

    // ウィンドウは初めて見せるときに作る。それまでは題だけ
    Panel runPanel() {
        Panel p;
        p.id = "run";
        p.title = core::tr("実行");
        p.order = 30;
        p.hwnd = run_ ? run_->hwnd() : nullptr;
        p.focus = [this] {
            if (ensureRun()) SetFocus(run_->hwnd());
        };
        return p;
    }

    bool ensureRun() {
        if (run_) return true;
        terminal::Events e;
        e.onExit = [this](int code) { exited(code); };
        e.onOutput = [this] { onRunOutput(); };
        e.filterKey = terminalKeyFilter(shell_);
        e.onOpenFile = terminalOpenFile(shell_);
        e.onOpenUrl = terminalOpenUrl(shell_);
        run_ = terminal::View::create(shell_.panelParent(), {}, shell_.post(), std::move(e));
        if (run_) shell_.addPanel(runPanel());
        return run_ != nullptr;
    }

    void addCommands() {
        const auto add = [this](const char* id, const char* title, std::vector<std::string> keys, std::function<void()> run, Group group,
                                std::function<bool()> enabled = {}, bool inTerminal = false) {
            shell_.commands().add({id, title, std::move(keys), std::move(run), std::move(enabled), inTerminal, Focus::Other, group});
        };
        const auto folder = [this] { return !shell_.root().empty(); };
        add("build.build", core::tr("ビルド"), {"Ctrl+F9"}, [this] { begin({Action::Build, {}}); }, Group::Build, folder, true);
        add("build.run", core::tr("デバッグなしで実行"), {"Shift+F10"}, [this] { begin({Action::Run, {}}); }, Group::Build, folder, true);
        add("build.stop", core::tr("停止"), {"Ctrl+F2"}, [this] { stop(); }, Group::Build, [this] { return running() || building_ || waiting_; }, true);
        add("build.openUrl", core::tr("ブラウザーで開く"), {},
            [this] {
                if (!activePluginUrl_.empty() && shell_.browser) shell_.browser->navigate(activePluginUrl_);
            },
            Group::Build, [this] { return !activePluginUrl_.empty() && shell_.browser != nullptr; });
        add("build.target", core::tr("ターゲットの選択"), {"Alt+Shift+F10"}, [this] { pick(Combo::Target); }, Group::Build, [this] { return !targets_.empty(); }, true);
        add("build.config", core::tr("構成の選択"), {"Alt+Shift+F11"}, [this] { pick(Combo::Config); }, Group::Build, [this] { return !configs_.empty(); }, true);
        add("build.reconfigure", core::tr("再構成"), {}, [this] { reconfigure(); }, Group::Build, [this] { return project() != nullptr; });
        add("build.clearCache", core::tr("CMake のキャッシュを削除して再構成…"), {}, [this] { startCleanup(project::CleanupKind::Cache); },
            Group::Build, [this] { return project() != nullptr && canClean(); });
        add("build.removeFiles", core::tr("CMake の生成ファイルを削除…"), {}, [this] { startCleanup(project::CleanupKind::BuildFiles); },
            Group::Build, [this] { return project() != nullptr && canClean(); });
        add("build.clearAppCache", core::tr("PrestoIDE のキャッシュを削除…"), {}, [this] { startCleanup(project::CleanupKind::AppCache); },
            Group::Build, [this] { return canClean(); });
        add("panel.cmake", core::tr("CMake パネルの表示"), {}, [this] { togglePanel("cmake", cmakePanel_.focused()); }, Group::View, folder, true);
        add("panel.build", core::tr("ビルド パネルの表示"), {"Alt+0"}, [this] { togglePanel("build", panel_.focused()); }, Group::View, folder, true);
        add("panel.run", core::tr("実行パネルの表示"), {"Alt+4"}, [this] { togglePanel("run", run_ && GetFocus() == run_->hwnd()); }, Group::View, folder, true);
        terminals_.addCommands();
    }

    void togglePanel(const std::string& id, bool focused) {
        if (focused) shell_.commands().run("view.editor");
        else shell_.showPanel(id, true);
    }

    // 利用者の操作でなく開く。編集にいる人のフォーカスは動かさない
    void reveal(const std::string& id) {
        const HWND f = GetFocus();
        shell_.showPanel(id, f && IsChild(shell_.panelParent(), f));
    }

    // ---- 構成とターゲット ----

    void updateCmakeHeader() {
        const auto* p = project();
        const auto* c = p ? p->activeConfig() : nullptr;
        std::string name = c ? c->name : "CMake";
        std::string status = core::tr("プロジェクトなし");
        ui::Color color = theme::textDim;
        if (p) {
            switch (p->state()) {
                case State::Detecting: status = core::tr("道具を探しています…"); break;
                case State::Configuring: status = core::tr("構成中…"); break;
                case State::Ready:
                    if (p->compileCommandsDir().empty()) {
                        status = core::tr("未構成");
                    } else {
                        status = core::tr("準備完了");
                        color = theme::ok;
                    }
                    break;
                case State::Failed:
                    status = core::tr("構成に失敗しました");
                    color = theme::error;
                    break;
            }
        }
        std::vector<BuildPanel::HeaderButton> buttons = {
            {"build.clearCache", core::tr("キャッシュ削除"), ui::Icon::None, p != nullptr && canClean()},
            {"build.reconfigure", core::tr("再構成"), ui::Icon::Refresh, p != nullptr},
        };
        cmakePanel_.setHeader(std::move(name), std::move(status), color, std::move(buttons));
    }

    static void saveCmakeLog(std::filesystem::path dir, std::string text) {
        if (dir.empty() || text.empty()) return;
        std::thread([dir = std::move(dir), text = std::move(text)] {
            std::error_code ec;
            if (std::filesystem::is_directory(dir, ec)) core::writeFileAtomic(dir / kConfigureLogName, text);
        }).detach();
    }

    void loadCmakeLog(const std::filesystem::path& dir) {
        cmakePanel_.clear();
        cmakePanel_.addLine(core::tr("前回の結果を使っています。CMake は動かしていません"), Style::Note);
        if (dir.empty()) return;
        const int gen = ++cmakeLogLoadGen_;
        std::thread([this, post = shell_.post(), alive = std::weak_ptr<int>(alive_), gen, file = dir / kConfigureLogName] {
            auto text = core::readFile(file);
            if (!text || text->empty()) return;
            if (text->size() > kConfigureLogMax) {
                size_t from = text->size() - kConfigureLogMax;
                while (from < text->size() && (static_cast<unsigned char>((*text)[from]) & 0xC0) == 0x80) ++from;
                text->erase(0, from);
            }
            post([this, alive, gen, text = std::move(*text)]() mutable {
                if (alive.expired() || gen != cmakeLogLoadGen_) return;
                std::string_view view = text;
                const size_t eol = view.find('\n');
                std::string_view first = view.substr(0, eol);
                if (first.ends_with('\r')) first.remove_suffix(1);
                if (first.starts_with("── ") && first.ends_with(" ──")) {
                    cmakePanel_.addLine(std::string(first), Style::Title);
                    if (eol == std::string_view::npos) return;
                    view.remove_prefix(eol + 1);
                }
                if (!view.empty()) cmakePanel_.append(view);
            });
        }).detach();
    }

    void stateChanged(State s) {
        const State before = std::exchange(state_, s);
        const project::Project& p = *project();
        if (const auto* c = p.activeConfig()) {
            panel_.setBases(p.root(), c->buildDir);
            cmakePanel_.setBases(p.root(), c->buildDir);
        }
        const std::filesystem::path dir = p.activeConfig() ? p.activeConfig()->buildDir : std::filesystem::path{};
        if (s == State::Configuring && (before != s || !core::samePath(configuringDir_, dir))) {
            ++cmakeLogLoadGen_;
            configuringDir_ = dir;
            cmakePanel_.clear();
            cmakePanel_.addLine(p.activeConfig() ? core::trf("── 構成 {} ({}) ──", p.activeConfig()->name, nowText())
                                                 : core::trf("── 構成 ({}) ──", nowText()),
                                Style::Title);
        } else if (before == State::Configuring && (s == State::Ready || s == State::Failed) && !p.configureReused()) {
            saveCmakeLog(std::exchange(configuringDir_, {}), cmakePanel_.tail(kConfigureLogMax));
        }
        if (s == State::Ready && p.configureReused()) {
            configuringDir_.clear();
            loadCmakeLog(p.activeConfig() ? p.activeConfig()->buildDir : std::filesystem::path{});
        }
        updateChoices();
        if (s == State::Failed) {
            const auto& list = p.problems();
            const std::string title = list.empty() ? core::tr("構成に失敗しました") : list.front().title;
            shell_.setProblems("project", list);
            const bool hasPrefix = title.find(core::tr("構成に失敗しました")) != std::string::npos ||
                                   title.find("configure failed") != std::string::npos;
            shell_.editor().showNotice({"project", hasPrefix ? title : core::trf("構成に失敗しました: {}", title),
                                        theme::error,
                                        {{core::tr("くわしく"), [this] { shell_.showPanel("cmake", true); }},
                                         {core::tr("もう一度試す"), [this] { reconfigure(); }}},
                                        nullptr});
            const bool wanted = waiting_ || asked_;
            waiting_.reset();
            asked_ = false;
            if (wanted) reveal("cmake");
        } else if (s == State::Ready) {
            asked_ = false;
            shell_.setProblems("project", {});
            shell_.editor().clearNotice("project");
            // 「前の結果で先に使える」の知らせの直後に、構成が始まることがある。1 周待ってから決める
            if (waiting_) later([this] {
                if (waiting_ && project() && project()->state() == State::Ready) startBuild(*std::exchange(waiting_, std::nullopt));
            });
        }
        updateCmakeHeader();
        updateStatus();
        shell_.refreshCommands();
    }

    void appendPluginTargets() {
        if (!shell_.plugins) return;
        for (const auto& t : shell_.plugins->targets()) {
            const char* kindLabel = t.kind == "build" ? core::tr("ビルド") : t.kind == "serve" ? core::tr("開発サーバー") : core::tr("実行");
            targets_.push_back({t.id(), t.name, shell_.plugins->pluginTitle(t.plugin) + " · " + kindLabel});
        }
    }

    void updateChoices() {
        const project::Project* p = project();
        configs_.clear();
        if (!p) {
            configs_.push_back({"", core::tr("CMake なし"), ""});
            configId_.clear();
            targets_.clear();
            appendPluginTargets();
            if (targets_.empty()) targets_.push_back({"", core::tr("なし"), ""});
            target_ = defaultTarget();
            shell_.setChoices(Combo::Config, configs_, configId_);
            shell_.setChoices(Combo::Target, targets_, target_);
            return;
        }
        for (const auto& c : p->configs()) {
            const char* detail = c.fromPreset
                                     ? (c.toolchain == project::Toolchain::Emscripten ? core::tr("プリセット、Emscripten") : core::tr("プリセット"))
                                     : (c.toolchain == project::Toolchain::Emscripten ? core::tr("自動、Emscripten") : core::tr("自動"));
            configs_.push_back({c.id, c.name, detail});
        }
        if (!p->configs().empty() && !p->configs().front().fromPreset &&
            std::ranges::none_of(p->configs(), [](const auto& c) { return c.toolchain == project::Toolchain::ClangCl; })) {
            configs_.push_back({"", core::tr("LLVM を使うには Visual Studio Installer で C++ Clang ツールを追加"), "", false});
        }
        configId_ = p->activeConfig() ? p->activeConfig()->id : "";
        if (p->state() == State::Ready && p->compileCommandsDir().empty() && !targets_.empty()) {
            // 生成ファイルを消した直後。次のビルドで構成するまで、前の一覧を見せておく
            shell_.setChoices(Combo::Config, configs_, configId_);
            shell_.setChoices(Combo::Target, targets_, target_);
            return;
        }
        targets_.clear();
        for (const auto& t : p->targets())
            if (t.runnable) targets_.push_back({t.name, t.name, t.type == "UTILITY" ? core::tr("コマンド") : core::tr("実行ファイル")});
        const bool hasCmakeTargets = !targets_.empty() || (p->state() == State::Ready && !p->compileCommandsDir().empty()) || p->state() == State::Failed;
        if (hasCmakeTargets) targets_.push_back({"", core::tr("すべて"), core::tr("ビルドだけ")});
        appendPluginTargets();
        const bool known = hasCmakeTargets || !targets_.empty();
        // 構成の途中で一覧が空になっても、選んでいたものは忘れない
        if (known && p->state() != State::Failed) target_ = defaultTarget();
        shell_.setChoices(Combo::Config, configs_, configId_);
        shell_.setChoices(Combo::Target, targets_, target_);
    }

    std::string defaultTarget() const {
        if (targets_.empty()) return {};
        const auto has = [&](const std::string& id) { return std::ranges::find(targets_, id, &Choice::id) != targets_.end(); };
        const json::Value* kept = shell_.saved()["build"].find("target");
        if (kept && kept->isString() && has(kept->str())) return kept->str();
        if (const auto* p = project()) {
            if (const std::string name = core::toUtf8(p->root().filename().wstring()); has(name)) return name;
            for (const auto& t : p->targets())
                if (t.runnable && t.type == "EXECUTABLE" && has(t.name)) return t.name;
        }
        if (shell_.plugins) {
            for (const auto& t : shell_.plugins->targets())
                if (t.kind == "serve" && has(t.id())) return t.id();
        }
        return targets_.front().id;
    }

    void pick(Combo combo) {
        const auto& items = combo == Combo::Config ? configs_ : targets_;
        const std::string& now = combo == Combo::Config ? configId_ : target_;
        std::vector<ui::PickItem> list;
        ui::PickOptions options;
        options.placeholder = combo == Combo::Config ? core::tr("構成の選択") : core::tr("ターゲットの選択");
        for (size_t i = 0; i < items.size(); ++i) {
            list.push_back({items[i].text, items[i].detail, {}, ui::Icon::None});
            if (items[i].selectable && items[i].id == now) options.selected = static_cast<int>(i);
        }
        ui::pick(shell_.hwnd(), std::move(list), std::move(options), [this, combo, items](int i) {
            if (!items[static_cast<size_t>(i)].selectable) return;
            const std::string id = items[static_cast<size_t>(i)].id;
            shell_.setChoices(combo, combo == Combo::Config ? configs_ : targets_, id);
            shell_.chosen(combo, id);
        });
    }

    void chosen(Combo combo, const std::string& id) {
        if (combo == Combo::Config) {
            if (!project() || id == configId_) return;
            configId_ = id;
            project()->setActiveConfig(id);
            return;
        }
        target_ = id;
        json::Value kept = shell_.saved()["build"];
        kept.set("target", id);
        shell_.saved().set("build", std::move(kept));
    }

    void reconfigure() {
        if (!project()) return;
        asked_ = true;  // また失敗したら、同じ内容でもパネルを見せる
        project()->reconfigure();
    }

    // ---- キャッシュと生成ファイルの削除 ----

    bool canClean() const {
        if (cleaning_ || running() || building_ || waiting_) return false;
        // build.stop は DebugFeature がラップしているため、デバッグ中かもこれで分かる
        const Command* stopCmd = shell_.commands().find("build.stop");
        if (stopCmd && stopCmd->enabled && stopCmd->enabled()) return false;
        return true;
    }

    static std::string cleanupDetail(const char* lead, const project::CleanupPlan& plan, const char* tail) {
        std::string s = lead;
        s += "\n";
        if (plan.targets.empty()) {
            s += core::tr("  (削除するファイルはありません)\n");
        } else {
            constexpr size_t kLimit = 12;
            const size_t shown = std::min(plan.targets.size(), kLimit);
            for (size_t i = 0; i < shown; ++i) s += "  " + core::pathUtf8(plan.targets[i]) + "\n";
            if (plan.targets.size() > kLimit) {
                s += core::trf("  … 他 {} 件\n", plan.targets.size() - kLimit);
            }
        }
        s += core::trf("合計: {}\n\n", project::formatBytes(plan.bytes));
        s += tail;
        return s;
    }

    void startCleanup(project::CleanupKind kind) {
        if (!canClean()) return;
        if (kind != project::CleanupKind::AppCache && !project()) return;
        cleaning_ = true;
        updateCmakeHeader();
        shell_.refreshCommands();

        const auto weak = std::weak_ptr<int>(alive_);
        auto onInspected = [this, weak, kind](project::CleanupPlan plan) {
            if (weak.expired()) return;
            const char* title = kind == project::CleanupKind::Cache        ? core::tr("CMake のキャッシュを削除して再構成")
                                : kind == project::CleanupKind::BuildFiles ? core::tr("CMake の生成ファイルを削除")
                                                                           : core::tr("PrestoIDE のキャッシュを削除");
            const char* lead = kind == project::CleanupKind::Cache        ? core::tr("次のファイルとフォルダーを削除してから構成をやり直します。")
                               : kind == project::CleanupKind::BuildFiles ? core::tr("次のビルド先フォルダーを削除します。")
                                                                          : core::tr("次のキャッシュを削除します (設定やセッションは残ります)。");
            const char* tail = kind == project::CleanupKind::BuildFiles
                                   ? core::tr("自動では作り直しません。次のビルドは時間がかかります。")
                               : kind == project::CleanupKind::AppCache
                                   ? core::tr("次に開くプロジェクトは、構成をやり直します。")
                                   : core::tr("次のビルドは時間がかかります。");
            const int choice = ui::confirm(shell_.hwnd(), title, cleanupDetail(lead, plan, tail), {core::tr("やめる"), core::tr("削除")});
            if (weak.expired()) return;
            if (choice != 1 || running() || building_ || waiting_ || (kind != project::CleanupKind::AppCache && !project())) {
                cleaning_ = false;
                updateCmakeHeader();
                shell_.refreshCommands();
                return;
            }
            executeCleanup(kind);
        };

        if (project()) {
            project()->inspectCleanup(kind, std::move(onInspected));
        } else {
            // フォルダやプロジェクトを開いていないときも、UI スレッドを止めずに数える
            std::thread([post = shell_.post(), weak, cb = std::move(onInspected), dir = core::dataDir()]() mutable {
                project::CleanupPlan plan = project::planAppCacheCleanup(dir);
                post([weak, cb = std::move(cb), plan = std::move(plan)]() mutable {
                    if (!weak.expired()) cb(std::move(plan));
                });
            }).detach();
        }
    }

    void executeCleanup(project::CleanupKind kind) {
        const auto weak = std::weak_ptr<int>(alive_);
        const char* what = kind == project::CleanupKind::Cache        ? core::tr("CMake のキャッシュ")
                           : kind == project::CleanupKind::BuildFiles ? core::tr("CMake の生成ファイル")
                                                                      : core::tr("PrestoIDE のキャッシュ");
        if (kind == project::CleanupKind::Cache) {
            if (!project()) {
                cleaning_ = false;
                updateCmakeHeader();
                shell_.refreshCommands();
                return;
            }
            project()->clearCache([this, weak, what](project::CleanupResult r) {
                if (!weak.expired()) finishCleanup(what, r);
            });
            return;
        }

        // removeBuildFiles と clearAppCache (プロジェクトあり) は clangd を完全に止めてから消す
        auto runAfterStop = [this, weak, kind, what] {
            if (weak.expired()) return;
            if (kind == project::CleanupKind::BuildFiles) {
                if (!project()) {
                    shell_.afterCleanup();
                    cleaning_ = false;
                    updateCmakeHeader();
                    shell_.refreshCommands();
                    return;
                }
                project()->removeBuildFiles([this, weak, what](project::CleanupResult r) {
                    if (weak.expired()) return;
                    shell_.afterCleanup();
                    finishCleanup(what, r);
                });
                return;
            }
            if (project()) {
                project()->clearAppCache([this, weak, what](project::CleanupResult r) {
                    if (weak.expired()) return;
                    shell_.afterCleanup();
                    finishCleanup(what, r);
                });
                return;
            }
            std::thread([this, post = shell_.post(), weak, what, dir = core::dataDir()] {
                project::CleanupResult r = project::cleanAppCache(dir);
                post([this, weak, what, r = std::move(r)]() mutable {
                    if (weak.expired()) return;
                    shell_.afterCleanup();
                    finishCleanup(what, r);
                });
            }).detach();
        };

        auto sharedRun = std::make_shared<std::function<void()>>(std::move(runAfterStop));
        std::shared_ptr<void> hold(nullptr, [post = shell_.post(), weak, sharedRun](void*) {
            post([weak, sharedRun] {
                if (!weak.expired() && *sharedRun) (*sharedRun)();
            });
        });
        shell_.beforeCleanup(hold);
        hold.reset();
    }

    void finishCleanup(const char* what, const project::CleanupResult& r) {
        cleaning_ = false;
        const std::string freed = project::formatBytes(r.freedBytes);
        const std::string summary =
            r.failures.empty()
                ? core::trf("{}を削除しました ({} 空きました)", what, freed)
                : core::trf("{}を削除しました ({} 空きました、失敗 {} 件)", what, freed, r.failures.size());
        cmakePanel_.addLine("── " + summary + " ──", r.failures.empty() ? Style::Ok : Style::Warning);
        for (const auto& f : r.failures) {
            cmakePanel_.addLine(core::trf("削除できません: {} ({})", core::pathUtf8(f.path), f.reason), Style::Error);
        }
        if (!r.failures.empty()) reveal("cmake");
        if (project()) {
            say(summary, r.failures.empty() ? theme::ok : theme::warning, "panel.cmake");
        } else {
            shell_.setStatus(StatusSlot::Project, summary, r.failures.empty() ? theme::ok : theme::warning);
            shell_.refreshCommands();
        }
        updateCmakeHeader();
    }

    void problemsChanged() {
        const auto same = [](const project::Problem& a, const project::Problem& b) { return a.title == b.title && a.detail == b.detail; };
        const auto in = [&](const std::vector<project::Problem>& list, const project::Problem& p) {
            return std::ranges::any_of(list, [&](const auto& x) { return same(x, p); });
        };
        std::vector<ProblemCards::Card> cmakeCards, buildCards;
        std::vector<project::Problem> nextCmake, nextBuild;
        bool freshCmake = false, freshBuild = false;
        for (const auto& [source, list] : shell_.problemsBySource()) {
            const bool isProject = source == "project";
            auto& cards = isProject ? cmakeCards : buildCards;
            auto& shown = isProject ? shownCmake_ : shownBuild_;
            auto& next = isProject ? nextCmake : nextBuild;
            bool& fresh = isProject ? freshCmake : freshBuild;
            for (const auto& p : list) {
                cards.push_back({p, isProject});  // やり直せるのは構成だけ
                fresh = fresh || !in(shown, p);
                next.push_back(p);
            }
        }
        shownCmake_ = std::move(nextCmake);
        shownBuild_ = std::move(nextBuild);
        cmakePanel_.setProblems(std::move(cmakeCards));
        panel_.setProblems(std::move(buildCards));
        if (freshCmake) reveal("cmake");
        else if (freshBuild) reveal("build");
    }

    // ---- ビルド ----

    const PluginTarget* findPluginTarget(const std::string& id) const {
        if (!shell_.plugins || !id.starts_with("plugin:")) return nullptr;
        for (const auto& t : shell_.plugins->targets()) {
            if (t.id() == id) return &t;
        }
        return nullptr;
    }

    void begin(Action action) {
        if (const PluginTarget* pt = findPluginTarget(target_)) {
            if (action.kind == Action::Then) {
                shell_.editor().showNotice({"build", core::tr("このターゲットはデバッグできません"), theme::info, {}, nullptr});
                return;
            }
            runPluginTarget(*pt);
            return;
        }
        if (!project()) {
            shell_.editor().showNotice({"build", core::tr("CMakeLists.txt がありません。C/C++ のソースを開くと、そのファイルだけで実行できます"), theme::info, {}, nullptr});
            return;
        }
        if (!shell_.editor().saveAll()) return;  // 理由は編集が帯で出す
        if (action.kind != Action::Build) stopRun();  // 動いたままだと exe を書き換えられない
        const State s = project()->state();
        if (!building_ && s != State::Ready) {
            waiting_ = std::move(action);
            if (s == State::Failed) project()->reconfigure();
            updateStatus();
            shell_.refreshCommands();
            return;
        }
        startBuild(std::move(action));
    }

    void startBuild(Action action) {
        waiting_.reset();
        building_ = true;
        buildingKind_ = action.kind;
        note_.clear();
        startedAt_ = GetTickCount64();
        const int number = ++buildNumber_;
        const std::string target = target_;
        panel_.clear();
        const auto* config = project()->activeConfig();
        const std::string targetLabel = target.empty() ? core::tr("すべて") : target;
        panel_.addLine(config ? core::trf("── {} をビルド {} ({}) ──", targetLabel, config->name, nowText())
                              : core::trf("── {} をビルド ({}) ──", targetLabel, nowText()),
                       Style::Title);
        project()->build(target, [this, alive = std::weak_ptr<int>(alive_), number, target, action = std::move(action)](project::BuildResult r) {
            if (!alive.expired() && number == buildNumber_) finished(action, target, r);  // 番号が違えば、次のビルドに替わっている
        });
        updateCmakeHeader();
        updateStatus();
        shell_.refreshCommands();
    }

    void finished(const Action& action, const std::string& target, const project::BuildResult& r) {
        building_ = false;
        if (r.canceled) {
            say(core::tr("ビルドを中止しました"), theme::textDim);
            panel_.addLine(note_, Style::Note);
            return;
        }
        Last last;
        last.ok = r.ok;
        last.errors = static_cast<int>(std::ranges::count(r.diagnostics, project::Severity::Error, &project::Diagnostic::severity));
        last.warnings = static_cast<int>(std::ranges::count(r.diagnostics, project::Severity::Warning, &project::Diagnostic::severity));
        last.seconds = static_cast<double>(GetTickCount64() - startedAt_) / 1000;
        last_ = last;
        for (const auto& d : r.diagnostics)  // 道具の出力には無く、つなぎ役が足した理由
            if (d.severity == project::Severity::Error && d.file.empty() && d.code.empty()) panel_.addLine(d.message, Style::Error);
        const std::string secs = std::format("{:.1f}", last.seconds);
        std::string text = r.ok ? core::trf("ビルド成功 {} 秒", secs) : core::trf("ビルド失敗: エラー {}", last.errors);
        std::string line = !last.warnings ? text
                           : r.ok         ? core::trf("ビルド成功 {} 秒 (警告 {})", secs, last.warnings)
                                          : core::trf("ビルド失敗: エラー {}、警告 {}", last.errors, last.warnings);
        panel_.addLine(line, r.ok ? Style::Ok : Style::Error);
        const auto spec = r.ok && action.kind != Action::Build ? project()->launchSpec(target) : std::nullopt;
        launchingRun_ = spec && action.kind == Action::Run;
        launchingThen_ = spec && action.kind == Action::Then && static_cast<bool>(action.next);
        struct ClearLaunch {
            BuildFeature& self;
            ~ClearLaunch() {
                if (std::exchange(self.launchingRun_, false) || std::exchange(self.launchingThen_, false)) self.updateStatus();
            }
        } clear{*this};
        say(std::move(text), r.ok ? theme::ok : theme::error);
        shell_.buildFinished(r);
        if (!r.ok) return reveal("build");
        if (action.kind == Action::Build) return;

        if (!spec) {
            panel_.addLine(target.empty() ? core::tr("「すべて」はビルドだけです。実行するには、ターゲットを選んでください (Alt+Shift+F10)")
                                          : core::trf("{} の起動方法が分かりません。別のターゲットを選んでください (Alt+Shift+F10)", target),
                           Style::Error);
            return reveal("build");
        }
        if (action.kind == Action::Run) launch(target, *spec);
        else if (action.next) action.next(*spec);
    }

    // ビルドの結果を、次に何かが始まるまで状態表示に残す
    void say(std::string text, ui::Color color, const char* command = "panel.build") {
        note_ = std::move(text);
        noteColor_ = color;
        noteCommand_ = command;
        updateStatus();
        updateCmakeHeader();
        shell_.refreshCommands();
    }

    void updateStatus() {
        const bool runBusy = (waiting_ && waiting_->kind == Action::Run) || (building_ && buildingKind_ == Action::Run) || launchingRun_;
        shell_.setBusyCommand("build.run", runBusy);
        const bool thenBusy = buildingThen();
        if (std::exchange(lastThenBusy_, thenBusy) != thenBusy) thenChanged();
        const auto show = [this](const std::string& s, ui::Color c = theme::textDim, const char* cmd = "") {
            shell_.setStatus(StatusSlot::Project, s, c, cmd);
        };
        if (!project()) return show(note_, noteColor_, note_.empty() ? "" : noteCommand_);
        const State s = project()->state();
        if (building_ && s != State::Configuring && s != State::Detecting)
            return show(panel_.progress().empty() ? core::tr("ビルド中…") : core::trf("ビルド中 {}", panel_.progress()), theme::textDim, "panel.build");
        if (waiting_ && s != State::Ready)
            return show(waiting_->kind == Action::Build ? core::tr("構成が終わりしだいビルドします")
                        : waiting_->kind == Action::Run ? core::tr("構成が終わりしだい実行します")
                                                        : core::tr("構成が終わりしだい開始します"),
                        theme::textDim, "panel.cmake");
        if (s == State::Detecting) return show(core::tr("道具を探しています…"), theme::textDim, "panel.cmake");
        if (s == State::Configuring) return show(core::tr("構成中…"), theme::textDim, "panel.cmake");
        if (s == State::Failed && !building_) return show(core::tr("構成に失敗しました"), theme::error, "panel.cmake");
        show(note_, noteColor_, note_.empty() ? "" : noteCommand_);
    }

    // ---- 実行 ----

    bool running() const { return run_ && run_->running(); }

    void stopRun() {
        if (!running()) return;
        stopped_ = true;
        run_->kill();
        if (activePluginTarget_ && activePluginTarget_->kind == "serve") {
            activePluginUrl_.clear();
            shell_.refreshCommands();
        }
    }

    void runPluginTarget(const PluginTarget& target) {
        if (!shell_.editor().saveAll()) return;
        stopRun();
        outputTimer_.stop();
        outputTimerActive_ = false;
        activePluginTarget_.reset();
        activePluginUrl_.clear();
        activePluginDiagnostics_.clear();
        pluginLineOffset_ = 0;

        const core::Environment env = core::currentEnvironment();

        const std::wstring prog = target.command.empty() ? std::wstring{} : target.command.front();
        const std::filesystem::path exe = resolveProgram(prog, env);
        if (exe.empty()) {
            if (ensureRun()) {
                shell_.showPanel("run", true);
                if (std::exchange(runUsed_, true)) run_->print("\r\n");
                run_->print("\x1b[91m" + core::trf("起動できません: {} が見つかりません", core::toUtf8(prog)) + "\x1b[0m\r\n");
            }
            shell_.refreshCommands();
            return;
        }

        project::LaunchSpec spec;
        spec.exe = exe;
        if (target.command.size() > 1) spec.args.assign(target.command.begin() + 1, target.command.end());
        spec.cwd = target.cwd.empty() ? shell_.root() : target.cwd;
        spec.env = std::move(env);

        if (!ensureRun()) {
            panel_.addLine(core::tr("実行の画面を作れません"), Style::Error);
            return reveal("build");
        }
        activePluginTarget_ = target;
        pluginLineOffset_ = countLines(run_->text());
        launch(target.name, spec);
    }

    void onRunOutput() {
        if (!activePluginTarget_ || outputTimerActive_) return;
        outputTimerActive_ = true;
        outputTimer_.start(250);
    }

    void processPluginOutput(bool finalFlush) {
        if (!activePluginTarget_ || !run_) return;
        const std::string text = run_->text();
        std::vector<std::string> lines;
        if (!text.empty()) {
            size_t pos = 0;
            while (pos <= text.size()) {
                const size_t nl = text.find('\n', pos);
                std::string line = nl == std::string::npos ? text.substr(pos) : text.substr(pos, nl - pos);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                lines.push_back(std::move(line));
                if (nl == std::string::npos) break;
                pos = nl + 1;
            }
        }
        const size_t scanEnd = lines.size();
        const size_t nextOffset = finalFlush ? lines.size() : (lines.empty() ? 0 : lines.size() - 1);
        // 画面が消えたか、スクロールバックの上限で上が捨てられた。重複は下で除くので、先頭から読み直す
        if (pluginLineOffset_ > lines.size()) pluginLineOffset_ = 0;

        const std::filesystem::path baseFolder = activePluginTarget_->cwd.empty() ? shell_.root() : activePluginTarget_->cwd;
        bool diagAdded = false;
        bool urlChanged = false;
        for (size_t i = pluginLineOffset_; i < scanEnd; ++i) {
            const std::string clean = stripAnsi(lines[i]);
            const auto before = [&lines, i](int back) -> std::optional<std::string> {
                if (back <= 0 || static_cast<size_t>(back) > i) return std::nullopt;
                return stripAnsi(lines[i - static_cast<size_t>(back)]);
            };
            if (auto d = matchProblem(clean, activePluginTarget_->problems, baseFolder, before)) {
                const bool dup = std::ranges::any_of(activePluginDiagnostics_, [&](const project::Diagnostic& x) {
                    return x.line == d->line && x.col == d->col && x.message == d->message && core::samePath(x.file, d->file);
                });
                if (!dup) {
                    activePluginDiagnostics_.push_back(*d);
                    diagAdded = true;
                }
            }
            if (const auto u = matchUrl(clean, activePluginTarget_->url); u && *u != activePluginUrl_) {
                activePluginUrl_ = *u;
                urlChanged = true;
            }
        }
        pluginLineOffset_ = nextOffset;
        if (urlChanged) {
            run_->print("\x1b[94m" + core::trf("ブラウザーで開く: {}  (Ctrl+クリック)", activePluginUrl_) + "\x1b[0m\r\n");
            shell_.refreshCommands();
        }
        if (diagAdded) {
            const bool ok = std::ranges::none_of(activePluginDiagnostics_, [](const project::Diagnostic& d) {
                return d.severity == project::Severity::Error;
            });
            shell_.buildFinished(project::BuildResult{ok, false, activePluginDiagnostics_});
        }
    }

    void stop() {
        if (running()) return stopRun();
        if (building_) return project()->cancelBuild();
        waiting_.reset();
        updateCmakeHeader();
        updateStatus();
        shell_.refreshCommands();
    }

    void launch(const std::string& target, const project::LaunchSpec& spec) {
        if (!spec.html.empty()) {
            if (!shell_.browser) {
                panel_.addLine(core::tr("ブラウザーを開けません"), Style::Error);
                return reveal("build");
            }
            shell_.browser->openHtml(spec.html);
            if (ensureRun()) {
                shell_.showPanel("run", false);
                if (std::exchange(runUsed_, true)) run_->print("\r\n");
                run_->print("\x1b[0;90m" + core::trf("── {} をブラウザーで開きました ({}) ──", target, nowText()) + "\x1b[0m\r\n");
            }
            shell_.refreshCommands();
            return;
        }
        if (!ensureRun()) {
            panel_.addLine(core::tr("実行の画面を作れません"), Style::Error);
            return reveal("build");
        }
        shell_.showPanel("run", true);  // 大きさが決まってから始める
        const std::string heading = "\x1b[0;90m" + core::trf("── {} を実行 ({}) ──", target, nowText()) + "\x1b[0m";
        const auto wrapped = withUtf8Console(spec, heading);
        if (std::exchange(runUsed_, true)) run_->print("\r\n");
        if (!wrapped) run_->print(heading + "\r\n");
        stopped_ = false;
        std::string error;
        if (!run_->start(wrapped ? *wrapped : spec, &error)) run_->print("\x1b[91m" + core::trf("起動できません: {}", error) + "\x1b[0m\r\n");
        updateCmakeHeader();
        shell_.refreshCommands();
    }

    void exited(int code) {
        outputTimer_.stop();
        outputTimerActive_ = false;
        if (std::exchange(stopped_, false)) run_->print("\r\n\x1b[0;90m" + std::string(core::tr("停止しました")) + "\x1b[0m\r\n");
        else run_->print(std::format("\r\n\x1b[0;{}m{}\x1b[0m\r\n", code ? 91 : 90, exitText(code)));
        if (activePluginTarget_) {
            processPluginOutput(true);
            const PluginTarget finishedTarget = *activePluginTarget_;
            activePluginTarget_.reset();
            if (finishedTarget.kind == "serve") {
                activePluginUrl_.clear();
            } else {
                const bool hasErrors = std::ranges::any_of(activePluginDiagnostics_, [](const project::Diagnostic& d) {
                    return d.severity == project::Severity::Error;
                });
                const bool ok = (code == 0) && !hasErrors;
                shell_.buildFinished(project::BuildResult{ok, false, activePluginDiagnostics_});
                say(ok ? core::trf("{} 成功", finishedTarget.name) : core::trf("{} 失敗", finishedTarget.name),
                    ok ? theme::ok : theme::error, "panel.run");
            }
        }
        updateCmakeHeader();
        shell_.refreshCommands();
    }

    // ---- テスト ----

    json::Value testState() {
        auto o = json::Value::makeObject();
        json::Value last;
        if (last_) last.set("ok", last_->ok).set("errors", last_->errors).set("warnings", last_->warnings).set("seconds", last_->seconds);
        auto run = json::Value::makeObject();
        run.set("running", running())
            .set("text", run_ ? run_->text() : "")
            .set("target", activePluginTarget_ ? activePluginTarget_->id() : "")
            .set("url", activePluginUrl_);
        o.set("state", stateName(project())).set("building", building_).set("cleaning", cleaning_).set("last", std::move(last))
            .set("output", panel_.tail(8000)).set("cmake", cmakePanel_.tail(8000));
        o.set("run", std::move(run)).set("terminals", terminals_.testState()).set("terminal", terminals_.testUiState());
        return o;
    }

    Shell& shell_;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
    BuildPanel cmakePanel_, panel_;
    std::unique_ptr<terminal::View> run_;
    Terminals terminals_;

    State state_ = State::Detecting;
    std::vector<Choice> configs_, targets_;
    std::string configId_, target_;
    std::vector<project::Problem> shownCmake_, shownBuild_;
    std::filesystem::path configuringDir_;
    int cmakeLogLoadGen_ = 0;
    std::optional<Action> waiting_;  // 構成が終わったら始めるもの
    bool asked_ = false;             // 利用者がやり直しを頼んだ

    bool building_ = false;
    bool cleaning_ = false;
    Action::Kind buildingKind_ = Action::Build;
    bool launchingRun_ = false, launchingThen_ = false, lastThenBusy_ = false;
    int buildNumber_ = 0;
    ULONGLONG startedAt_ = 0;
    std::optional<Last> last_;
    std::string note_;
    ui::Color noteColor_ = theme::textDim;
    const char* noteCommand_ = "panel.build";

    bool stopped_ = false;  // 利用者が止めた。終了コードの代わりに「停止しました」と出す
    bool runUsed_ = false;

    std::optional<PluginTarget> activePluginTarget_;
    std::string activePluginUrl_;
    std::vector<project::Diagnostic> activePluginDiagnostics_;
    size_t pluginLineOffset_ = 0;
    bool outputTimerActive_ = false;
    Timer outputTimer_;
};

}  // namespace

std::unique_ptr<Feature> makeBuildFeature(Shell& shell) { return std::make_unique<BuildFeature>(shell); }

}  // namespace app
