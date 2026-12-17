// デバッグ (U5): ブレークポイント、ステップ、スタック、変数、ウォッチ、レジスタ、逆アセンブル
#include <windows.h>

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <format>
#include <optional>
#include <set>

#include "app/build_service.h"
#include "app/code_timer.h"
#include "app/debug_disasm.h"
#include "app/debug_lines.h"
#include "app/debug_model.h"
#include "app/debug_panel.h"
#include "app/debug_text.h"
#include "app/debug_tree.h"
#include "app/features.h"
#include "app/plugin_service.h"
#include "app/plugin_targets.h"
#include "core/i18n.h"
#include "core/text.h"
#include "dap/generic_session.h"
#include "editor/sci.h"
#include "ui/controls.h"

#pragma warning(push, 0)
#include "Scintilla.h"
#pragma warning(pop)

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;
using editor::Mark;

namespace {

constexpr UINT kSlowMs = 150;  // これより早く止まるステップでは、画面を「実行中」にしない (ちらつくため)
constexpr UINT kSyncMs = 300;
constexpr Mark kBreakpointMarks[] = {Mark::Breakpoint, Mark::BreakpointConditional, Mark::BreakpointUnverified};

std::string exitText(int code) {
    const auto u = static_cast<uint32_t>(code);
    if (u < 0x10000) return core::trf("プロセスは終了コード {} で終了しました", code);
    return core::trf("プロセスは終了コード {} ({}) で終了しました", code, std::format("0x{:08X}", u));
}

bool onDisk(const fs::path& file) {
    std::error_code ec;
    return !file.empty() && fs::exists(file, ec);
}

std::string describe(const dap::Frame& f) {
    return f.name + (f.file.empty() ? "" : "\n" + core::pathUtf8(f.file) + ":" + std::to_string(f.line));
}

// "1: tid=14116 \"名前\"" → "1 名前 (14116)"
std::string threadName(const dap::Thread& t) {
    const size_t id = t.name.find(": tid="), quote = t.name.find('"');
    if (id == std::string::npos || quote == std::string::npos || t.name.back() != '"') return t.name.empty() ? std::to_string(t.id) : t.name;
    const std::string name = t.name.substr(quote + 1, t.name.size() - quote - 2);
    return t.name.substr(0, id) + (name.empty() ? "" : " " + name) + " (" + t.name.substr(id + 6, quote - id - 7) + ")";
}

// 自分のコードらしい枠か。例外は RaiseException や CRT の中で止まるので、その呼び出し元を見せる
bool isOwn(const dap::Frame& f) {
    if (!onDisk(f.file)) return false;
    const std::wstring p = f.file.wstring();
    return p.find(L"\\VC\\Tools\\MSVC\\") == std::wstring::npos && p.find(L"\\Windows Kits\\") == std::wstring::npos;
}

class DebugFeature final : public Feature {
public:
    explicit DebugFeature(Shell& shell) : shell_(shell), lines_(shell.editor()), disasm_(shell, lines_) {
        const json::Value saved = shell_.saved()["debug"];
        model_.fromJson(saved["breakpoints"]);
        std::vector<std::string> watches;
        for (const auto& w : saved["watches"].array)
            if (!w.str().empty()) watches.push_back(w.str());
        tree_.setWatches(std::move(watches));
        tree_.openRegisters(saved["registers"].truthy());
        if (const auto& s = saved["split"].array; s.size() == 2)
            split_ = {static_cast<float>(s[0].num(0.25)), static_cast<float>(s[1].num(0.42))};
        tree_.changed = [this] { treeChanged(); };

        addCommands();
        connectEditor();
        if (shell_.build) {
            shell_.build->thenChanged.connect([this, alive = std::weak_ptr<int>(alive_)] {
                if (!alive.expired()) updateBusy();
            });
        }
        if (shell_.plugins) {
            shell_.plugins->manifestsChanged.connect([this, alive = std::weak_ptr<int>(alive_)] {
                if (!alive.expired()) shell_.refreshCommands();
            });
        }
        shell_.addTestState("debug", [this] { return testState(); });
        shell_.addTestOp("debug", [this](const json::Value& v) { return testOp(v); });
    }

    ~DebugFeature() override {
        alive_.reset();
        session_.reset();  // 対象も終わる。これより後に応答は届かない
        disasm_.end();
        if (panel_) shell_.removePanel("debug");
    }

private:
    struct Place {
        fs::path file;
        int line = 0;  // プログラムの行、1 始まり
    };

    std::optional<PluginDebugger> findDebuggerForLanguage(std::string_view langId) const {
        if (!shell_.plugins || langId.empty() || langId == "c" || langId == "cpp") return std::nullopt;
        for (const auto& d : shell_.plugins->debuggers()) {
            if (std::ranges::find(d.def.languages, langId) != d.def.languages.end()) return d;
        }
        return std::nullopt;
    }

    std::optional<PluginDebugger> findDebuggerForType(std::string_view type) const {
        if (!shell_.plugins || type.empty()) return std::nullopt;
        for (const auto& d : shell_.plugins->debuggers()) {
            if (d.def.type == type) return d;
        }
        return std::nullopt;
    }

    bool isDebugSource(const editor::Document* d) const {
        return d && (editor::isCppFile(d->path()) || findDebuggerForLanguage(d->languageId()).has_value());
    }

    // ---- 登録 ----

    void addCommands() {
        const auto add = [this](const char* id, const char* title, std::vector<std::string> keys, std::function<void()> run, Group group,
                                std::function<bool()> enabled, bool inTerminal = false) {
            shell_.commands().add({id, title, std::move(keys), std::move(run), std::move(enabled), inTerminal, Focus::Other, group});
        };
        const auto folder = [this] { return !shell_.root().empty(); };
        const auto stopped = [this] { return stoppedNow(); };
        const auto source = [this] { return isDebugSource(shell_.editor().active()); };
        using dap::Step;
        add("debug.start", core::tr("デバッグの開始"), {"Shift+F9"}, [this] { start(); }, Group::Debug, folder, true);
        // 実行の対象 (npm のスクリプトなど) を選んでいても、前面のファイルだけをプラグインのデバッガーで動かす
        add("debug.startFile", core::tr("現在のファイルをデバッグ"), {}, [this] { startFile(); }, Group::Debug, [this] {
            const auto* d = shell_.editor().active();
            return !session_ && d && !editor::isCppFile(d->path()) && findDebuggerForLanguage(d->languageId()).has_value();
        });
        add("debug.resume", core::tr("続行"), {"F9"}, [this] { resume(); }, Group::Debug, stopped, true);
        add("debug.pause", core::tr("一時停止"), {}, [this] { session_->pause(); }, Group::Debug, [this] { return session_ && running_; });
        // 右の逆アセンブルを見ているときは、命令単位で進む
        add("debug.over", core::tr("ステップ オーバー"), {"F8"}, [this] { step(disasm_.focused() ? Step::InstructionOver : Step::Over); }, Group::Debug, stopped, true);
        add("debug.into", core::tr("ステップ インする"), {"F7"}, [this] { step(disasm_.focused() ? Step::InstructionInto : Step::Into); }, Group::Debug, stopped, true);
        add("debug.out", core::tr("ステップ アウト"), {"Shift+F8"}, [this] { step(Step::Out); }, Group::Debug, stopped, true);
        add("debug.instructionOver", core::tr("命令単位でステップ オーバー"), {"Alt+Shift+F8"}, [this] { step(Step::InstructionOver); }, Group::Debug,
            [this] { return stoppedNow() && session_->supportsDisassembly(); }, true);
        add("debug.instructionInto", core::tr("命令単位でステップ インする"), {"Alt+Shift+F7"}, [this] { step(Step::InstructionInto); }, Group::Debug,
            [this] { return stoppedNow() && session_->supportsDisassembly(); }, true);
        add("debug.runToCursor", core::tr("カーソル行の前まで実行"), {"Alt+F9"}, [this] { runToCursor(); }, Group::Debug,
            [this, source] { return source() && (!session_ || stoppedNow()); });
        add("debug.showExec", core::tr("次のステートメントの表示"), {"Alt+F10"}, [this] { showExec(); }, Group::Debug, stopped);
        add("debug.toggleBreakpoint", core::tr("ブレークポイントの切り替え"), {"Ctrl+F8"}, [this] { toggleAt(shell_.editor().caret().line); }, Group::Debug, source);
        add("debug.editCondition", core::tr("条件付きブレークポイントの追加..."), {"Ctrl+Shift+F8"}, [this] { editCondition(shell_.editor().caret().line); }, Group::Debug, source);
        add("debug.watch", core::tr("ウォッチに追加"), {"Alt+F8"}, [this] { addWatch(); }, Group::Debug, folder);
        add("panel.debug", core::tr("デバッグ パネルの表示"), {"Alt+5"}, [this] { togglePanel(); }, Group::View, folder, true);
        // 停止のボタンと Ctrl+F2 は U3 のもの。デバッグ中はこちらを先に止める
        wrap("build.stop", [this] { return session_ != nullptr; }, [this] { stop(); });
        // デバッグ中の Alt+2 は、アセンブリの代わりに出ている逆アセンブルとの行き来 (閉じていれば開き直す)
        wrap("asm.toggle", [this] { return disasm_.shown() || (session_ != nullptr && session_->supportsDisassembly() && disasm_.closedByUser()); }, [this] {
            if (!disasm_.shown()) disasm_.reopen();
            else if (disasm_.focused()) shell_.commands().run("view.editor");
            else disasm_.focus();
        });
        // 変数の一覧では、F2 は「次の問題」でなく値の変更
        wrap("code.nextProblem", [this] { return panel_ && panel_->variables().focused(); }, [this] { edit(panel_->variables().selected()); });
    }

    void wrap(const char* id, std::function<bool()> mine, std::function<void()> run) {
        const Command* found = shell_.commands().find(id);
        if (!found) return;
        Command c = *found;
        c.enabled = [mine, old = found->enabled] { return mine() || !old || old(); };
        c.run = [mine, run = std::move(run), old = found->run] {
            if (mine()) run();
            else old();
        };
        shell_.commands().add(std::move(c));
    }

    void connectEditor() {
        auto& e = shell_.editor();
        for (auto* d : e.documents()) opened(*d);
        e.opened.connect([this](editor::Document* d) { opened(*d); });
        e.closing.connect([this](editor::Document* d) {
            known_.erase(d);
            disasm_.closing(d);
        });
        e.changed.connect([this](editor::Document* d) { edited(*d); });
        e.marginClicked.connect([this](editor::Document* d, int line) {
            if (d == shell_.editor().active() && isDebugSource(d)) toggleAt(line);
        });
        e.marginRightClicked.connect([this](editor::Document* d, int line, POINT p) {
            if (isDebugSource(d)) showMarginMenu(d->path(), line, p);
        });
        e.dwell.connect([this](lsp::Pos pos, POINT) { hover(pos); });
        e.dwellEnd.connect([this] { hideTip(); });
        e.caretMoved.connect([this] { caretMoved(); });
    }

    void later(std::function<void()> f) {
        shell_.post()([alive = std::weak_ptr<int>(alive_), f = std::move(f)] {
            if (!alive.expired()) f();
        });
    }

    // ウィンドウは初めて使うときに作る。それまではタブも出ない
    void ensurePanel() {
        if (panel_) return;
        panel_ = std::make_unique<DebugPanel>(shell_.panelParent());
        panel_->setSplit(split_);
        panel_->splitChanged = [this] {
            split_ = panel_->split();
            save();
        };
        panel_->chooseThread = [this](POINT p) { chooseThread(p); };
        auto& stack = panel_->stack();
        stack.selectionChanged.connect([this](int i) { selectFrame(i, true); });
        stack.activated.connect([this](int i) {
            selectFrame(i, true);
            if (frame_ < frames_.size() && onDisk(frames_[frame_].file)) shell_.commands().run("view.editor");
            else if (session_ && session_->supportsDisassembly()) disasm_.focus();
        });
        stack.tip = [this](int i) { return i < static_cast<int>(frames_.size()) ? describe(frames_[static_cast<size_t>(i)]) : std::string(); };
        auto& v = panel_->variables();
        v.setEmptyText(core::tr("止まると、ここに変数が出ます"));
        v.toggled.connect([this](int i, bool open) { toggle(i, open); });
        v.activated.connect([this](int i) { activate(i); });
        v.contextMenu.connect([this](int i, POINT p) { variableMenu(i, p); });
        v.tip = [this](int i) { return tree_.fullText(i); };
        v.onKey = [this](const ui::KeyChord& k) {
            if (k == ui::KeyChord{VK_F2}) edit(panel_->variables().selected());
            else if (k == ui::KeyChord{VK_DELETE}) removeWatch(panel_->variables().selected());
            else return false;
            return true;
        };
        Panel p;
        p.id = "debug";
        p.title = core::tr("デバッグ");
        p.order = 50;
        p.hwnd = panel_->hwnd();
        shell_.addPanel(std::move(p));
        treeChanged();
    }

    void togglePanel() {
        if (panel_ && panel_->focused()) {
            shell_.commands().run("view.editor");
            return;
        }
        ensurePanel();
        shell_.showPanel("debug", true);
    }

    void save() {
        auto o = json::Value::makeObject(), watches = json::Value::makeArray(), split = json::Value::makeArray();
        for (const auto& w : tree_.watches()) watches.push(w);
        split.push(split_[0]).push(split_[1]);
        o.set("breakpoints", model_.toJson()).set("watches", std::move(watches)).set("split", std::move(split));
        o.set("registers", tree_.registersOpen());
        shell_.saved().set("debug", std::move(o));
    }

    using Actions = std::vector<std::pair<std::string, std::function<void()>>>;
    void notice(const char* id, std::string text, ui::Color color = theme::warning, Actions actions = {}) {
        shell_.editor().showNotice({id, std::move(text), color, std::move(actions), nullptr});
    }

    // ---- ブレークポイント ----

    void opened(editor::Document& d) {
        known_.insert(&d);
        if (session_) lines_.opened(d);
        applyBreakpoints(d);
        applyPlaces(d);
    }

    void edited(editor::Document& d) {
        if (!known_.contains(&d)) return;  // 読み込みの途中。印を付ける前に取り込むと、全部消えてしまう
        if (session_) {
            lines_.changed(d);
            if (editor::isCppFile(d.path())) newer_ = true;
            syncing_.insert(d.path());
            sync_.start(kSyncMs);
        }
        std::vector<int> lines;
        for (const Mark m : kBreakpointMarks)
            for (const int line : d.marks(m)) lines.push_back(line + 1);
        const auto before = model_.of(d.path());
        if (lines.empty() && before.empty()) return;
        std::ranges::sort(lines);
        if (std::ranges::equal(lines, before, {}, {}, &dap::Breakpoint::line)) return;
        model_.syncLines(d.path(), lines);
        if (model_.of(d.path()).size() != lines.size()) applyBreakpoints(d);
        save();
    }

    // 編集が落ち着いた後 (デバッグ中だけ)
    void synced() {
        for (const auto& file : std::exchange(syncing_, {})) {
            send(file);
            if (session_ && session_->supportsDisassembly())
                if (const auto* d = shell_.editor().find(file)) disasm_.edited(*d);
        }
        if (newer_ && session_ && !std::exchange(newerShown_, true))
            notice("debug.newer", core::tr("実行中のプログラムより新しい内容です"), theme::warning, {{core::tr("始め直す"), [this] { start(); }}});
    }

    void applyBreakpoints(editor::Document& d) {
        std::vector<int> lines[3];
        for (const auto& b : model_.of(d.path())) {
            const auto* s = statusOf(d.path(), lines_.program(d.path(), b.line));
            const bool waiting = session_ && !(s && s->verified);
            lines[waiting ? 2 : b.condition.empty() ? 0 : 1].push_back(b.line - 1);
        }
        for (size_t i = 0; i < 3; ++i) d.setMarks(kBreakpointMarks[i], lines[i]);
    }

    const dap::BreakpointStatus* statusOf(const fs::path& file, int line) const {
        const auto it = status_.find(core::pathKey(file));
        if (it == status_.end()) return nullptr;
        const auto at = std::ranges::find(it->second, line, &dap::BreakpointStatus::requestedLine);
        return at == it->second.end() ? nullptr : &*at;
    }

    void breakpointsChanged(const fs::path& file) {
        if (auto* d = shell_.editor().find(file)) applyBreakpoints(*d);
        send(file);
        save();
    }

    // そのファイルの、プログラムの行で数えた停止点
    std::vector<dap::Breakpoint> programList(const fs::path& file) {
        auto list = model_.of(file);
        for (auto& b : list) b.line = lines_.program(file, b.line);
        if (temporary_ && core::samePath(temporary_->file, file)) {
            std::erase_if(list, [&](const auto& b) { return b.line == temporary_->line; });
            list.push_back({temporary_->line, {}});
        }
        return list;
    }

    void send(const fs::path& file) {
        if (!session_) return;
        auto list = programList(file);
        auto& last = sent_[core::pathKey(file)];
        const auto same = [](const dap::Breakpoint& a, const dap::Breakpoint& b) { return a.line == b.line && a.condition == b.condition; };
        if (std::ranges::equal(last, list, same)) return;
        last = list;
        session_->setBreakpoints(file, std::move(list));
    }

    void statusChanged(const fs::path& file, std::vector<dap::BreakpointStatus> list) {
        status_[core::pathKey(file)] = list;
        for (const auto& s : list) {
            if (!s.verified || s.actualLine <= 0 || s.actualLine == s.requestedLine) continue;
            const int to = lines_.source(file, s.actualLine);
            const auto now = model_.of(file);
            const auto moved = std::ranges::find_if(now, [&](const auto& b) { return lines_.program(file, b.line) == s.requestedLine; });
            if (moved == now.end() || to <= 0 || to == moved->line) continue;
            // 命令のある行へ移す
            const bool taken = std::ranges::find(now, to, &dap::Breakpoint::line) != now.end();
            model_.toggle(file, moved->line);
            if (!taken) model_.setCondition(file, to, moved->condition);
            return breakpointsChanged(file);  // 送り直した答えで、残りも直る
        }
        if (auto* d = shell_.editor().find(file)) applyBreakpoints(*d);
    }

    void toggleAt(int line) {
        const auto* d = shell_.editor().active();
        if (d) toggleAt(d->path(), line);
    }

    void toggleAt(const fs::path& file, int line) {
        model_.toggle(file, line + 1);
        breakpointsChanged(file);
    }

    void editCondition(int line) {
        const auto* d = shell_.editor().active();
        if (d) editCondition(d->path(), line);
    }

    void editCondition(const fs::path& file, int line) {
        std::string now;
        for (const auto& b : model_.of(file))
            if (b.line == line + 1) now = b.condition;
        const auto text = ui::prompt(shell_.hwnd(), core::tr("止まる条件（例: i > 3）。空ならいつも止まります"), now);
        if (!text) return;
        shell_.editor().clearNotice("debug.condition");
        model_.setCondition(file, line + 1, *text);
        breakpointsChanged(file);
    }

    void showMarginMenu(const fs::path& file, int line, POINT p) {
        const auto list = model_.of(file);
        const bool here = std::ranges::find(list, line + 1, &dap::Breakpoint::line) != list.end();
        ui::popupMenu(shell_.hwnd(), p,
                      {{here ? core::tr("ブレークポイントの削除") : core::tr("ブレークポイントの追加"), [this, file, line] { toggleAt(file, line); }},
                       {here ? core::tr("ブレークポイントの編集...") : core::tr("条件付きブレークポイントの追加..."), [this, file, line] { editCondition(file, line); }}});
    }

    // ---- 開始と終了 ----

    void start(std::optional<Place> until = {}) {
        if (session_) {  // 止めてから始め直す。exe が空いてからでないとリンクできない
            restart_ = true;
            return stop();
        }
        if (shell_.build && shell_.build->target().starts_with("plugin:")) {
            const std::string targetId = shell_.build->target();
            const PluginTarget* found = nullptr;
            if (shell_.plugins) {
                for (const auto& t : shell_.plugins->targets()) {
                    if (t.id() == targetId) {
                        found = &t;
                        break;
                    }
                }
            }
            if (found && found->debug.isObject()) {
                if (const auto dbg = findDebuggerForType(found->debug["type"].str())) {
                    return launchPlugin(*dbg, found->debug, found->cwd, until);
                }
            }
            return notice("debug", core::tr("このターゲットはデバッグできません"));
        }
        if (const auto* active = shell_.editor().active(); active && !editor::isCppFile(active->path())) {
            if (const auto dbg = findDebuggerForLanguage(active->languageId())) {
                return launchPlugin(*dbg, dbg->def.launch, shell_.root(), until);
            }
        }
        auto* project = shell_.project();
        if (!shell_.build || !project) return notice("debug", core::tr("プロジェクトを読み込んでいます。少し待ってからもう一度始めてください"));
        if (const auto* c = project->activeConfig(); c && c->toolchain == project::Toolchain::Emscripten)
            return notice("debug", core::tr("WebAssembly のデバッグは Chrome の DevTools を使ってください"));
        for (const auto& t : project->targets())
            if (t.name == shell_.build->target() && t.type == "UTILITY")
                return notice("debug", core::trf("{} は実行ファイルではないのでデバッグできません。別のターゲットを選んでください (Alt+Shift+F10)", t.name));
        shell_.editor().clearNotice("debug");
        shell_.setProblems("debugger", {});
        shell_.build->buildThen([this, until](project::LaunchSpec spec) {
            if (!session_) launch(std::move(spec), until);
        });
    }

    void startFile() {
        const auto* d = shell_.editor().active();
        if (!d || session_) return;
        if (const auto dbg = findDebuggerForLanguage(d->languageId())) launchPlugin(*dbg, dbg->def.launch, shell_.root());
    }

    void launchPlugin(const PluginDebugger& d, const json::Value& launchTemplate, fs::path cwd, std::optional<Place> until = {}) {
        (void)cwd;
        if (!shell_.trusted()) return notice("debug", core::tr("制限モードでは使えません"));
        if (!shell_.editor().saveAll()) return;
        const core::Environment env = core::currentEnvironment();
        const int port = d.def.tcp ? dap::freeTcpPort() : 0;
        if (d.def.tcp && port <= 0) return notice("debug", core::tr("デバッガー用のポートを用意できません"));

        Expand ex;
        ex.plugin = d.dir;
        ex.folder = shell_.root();
        if (const auto* active = shell_.editor().active()) ex.file = active->path();
        ex.port = port;

        std::vector<std::wstring> cmd;
        cmd.reserve(d.def.command.size());
        for (const auto& arg : d.def.command) cmd.push_back(expandArg(arg, ex));
        const fs::path exe = cmd.empty() ? fs::path{} : resolveProgram(cmd[0], env);
        if (exe.empty()) {
            return notice("debug", core::trf("{} が見つかりません", cmd.empty() ? std::string() : core::toUtf8(cmd[0])));
        }

        json::Value launchCfg = expandJson(launchTemplate, ex);
        if (!launchCfg.isObject()) launchCfg = json::Value::makeObject();
        if (!launchCfg.find("type") || launchCfg["type"].str().empty()) launchCfg.set("type", d.def.type);
        if (!launchCfg.find("name") || launchCfg["name"].str().empty()) launchCfg.set("name", d.title);

        dap::GenericOptions opts;
        opts.exe = exe;
        opts.args.assign(cmd.begin() + 1, cmd.end());
        opts.cwd = exe.parent_path();
        opts.env = env;
        opts.tcp = d.def.tcp;
        opts.port = port;
        opts.adapterId = d.def.type;
        opts.launch = std::move(launchCfg);
        opts.name = d.title;

        shell_.editor().clearNotice("debug");
        shell_.setProblems("debugger", {});
        launchWith(std::move(until), [opts = std::move(opts), post = shell_.post()](auto bps, auto e) {
            return std::make_unique<dap::GenericSession>(opts, std::move(bps), post, std::move(e));
        });
    }

    void launch(project::LaunchSpec spec, std::optional<Place> until) {
        launchWith(
            std::move(until),
            [spec = std::move(spec), post = shell_.post()](auto bps, auto e) {
                return std::make_unique<dap::Session>(fs::path(), spec, std::move(bps), post, std::move(e));
            },
            true);
    }

    void launchWith(std::optional<Place> until,
                    std::function<std::unique_ptr<dap::Debugger>(std::map<fs::path, std::vector<dap::Breakpoint>>, dap::Events)> make,
                    bool codeLldb = false) {
        status_.clear();
        sent_.clear();
        lines_.begin();
        temporary_ = std::move(until);
        restart_ = newer_ = newerShown_ = began_ = stopping_ = false;
        generation_ = 0;
        reason_.clear();
        stackPending_ = false;
        ensurePanel();
        panel_->clearOutput();
        panel_->setOutputHint(codeLldb);
        if (codeLldb) {
            if (const auto* c = shell_.project() ? shell_.project()->activeConfig() : nullptr; c && c->release)
                panel_->appendLine(core::tr("Release の構成です。最適化のため、変数が見えなかったり、行が前後したりします"), DebugPanel::Tone::Console);
        }

        std::map<fs::path, std::vector<dap::Breakpoint>> all;
        for (const auto& [file, list] : model_.all()) all[file] = programList(file);
        if (temporary_ && model_.of(temporary_->file).empty()) all[temporary_->file] = programList(temporary_->file);
        for (const auto& [file, list] : all) sent_[core::pathKey(file)] = list;

        dap::Events e;
        e.onStopped = [this](const dap::Stopped& s) { stopped(s); };
        e.onContinued = [this] {
            began_ = true;
            updateBusy();
            if (!running_) setRunning();
        };
        e.onOutput = [this](const std::string& category, const std::string& text) { output(category, text); };
        e.onBreakpoints = [this](const fs::path& file, std::vector<dap::BreakpointStatus> list) { statusChanged(file, std::move(list)); };
        e.onEnded = [this](int code, const std::string& error) { ended(code, error); };
        e.onLaunched = [this] {
            began_ = true;
            updateBusy();
        };
        session_ = make(std::move(all), std::move(e));
        running_ = true;
        for (auto* d : shell_.editor().documents()) applyBreakpoints(*d);
        showStack();
        shell_.showPanel("debug", false);
        shell_.setStatus(StatusSlot::Debug, core::tr("デバッグ: 起動中…"));
        updateBusy();
        shell_.refreshCommands();
    }

    void updateBusy() {
        const bool building = shell_.build && shell_.build->buildingThen();
        const bool launching = session_ != nullptr && !began_;
        shell_.setBusyCommand("debug.start", building || launching);
    }

    void stop() {
        if (!session_ || std::exchange(stopping_, true)) return;
        shell_.setStatus(StatusSlot::Debug, core::tr("デバッグ: 終了中…"));
        session_->stop();
    }

    void output(const std::string& category, const std::string& text) {
        using Tone = DebugPanel::Tone;
        if (category != "console") {
            if (!std::exchange(began_, true)) updateBusy();
            return category == "stderr" ? panel_->append(noise_.feed(text), Tone::Error) : panel_->append(text, Tone::Program);
        }
        constexpr std::string_view bad = "Could not evaluate breakpoint condition";
        if (const size_t at = text.find(bad); at != std::string::npos) {
            std::string why = text.substr(at + bad.size());
            why.erase(0, why.find_first_not_of(": "));
            notice("debug.condition", core::trf("ブレークポイントの条件を評価できないので、毎回止まります: {}", oneLine(why, 300)));
        }
        panel_->appendLine(text, Tone::Console);
    }

    void ended(int code, const std::string& error) {
        using Tone = DebugPanel::Tone;
        const bool again = std::exchange(restart_, false), asked = std::exchange(stopping_, false);
        panel_->append(noise_.flush(), Tone::Error);
        if (!error.empty()) panel_->appendLine(error, Tone::Error);
        if (code == -1 && !error.empty()) {
            const bool missing = error.find(core::tr("見つかりません")) != std::string::npos || error.find("not found") != std::string::npos;
            shell_.setProblems("debugger", {{began_ ? core::tr("デバッガーが止まりました") : core::tr("デバッグを始められません"), error,
                                             missing ? core::tr("PrestoIDE のインストーラーをもう一度実行すると、デバッガーが入ります")
                                                     : core::tr("Shift+F9 でもう一度始めてください。続くときは、Shift+F10 の「実行」で動くか確かめてください")}});
            shell_.showPanel("build", false);
        } else {
            panel_->appendLine(asked ? core::tr("デバッグを終了しました") : exitText(code), Tone::Console);
        }
        slow_.stop();
        sync_.stop();
        syncing_.clear();
        hideTip();
        ++epoch_;
        // 応答の中から呼ばれているので、破棄は後で
        later([dead = std::shared_ptr<dap::Debugger>(std::move(session_))] {});
        running_ = false;
        temporary_.reset();
        status_.clear();
        sent_.clear();
        exec_.reset();
        framePlace_.reset();
        frames_.clear();
        frame_ = 0;
        threads_.clear();
        tree_.end();
        disasm_.end();
        lines_.end();
        showStack();
        showThread();
        for (auto* d : shell_.editor().documents()) {
            applyBreakpoints(*d);
            applyPlaces(*d);
        }
        for (const char* id : {"debug.exception", "debug.newer", "debug.condition", "debug.set"}) shell_.editor().clearNotice(id);
        shell_.setStatus(StatusSlot::Debug, "");
        updateBusy();
        shell_.refreshCommands();
        if (again) start();
    }

    // ---- 進める、止まる ----

    bool stoppedNow() const { return session_ && !running_ && !stopping_; }

    void setRunning() {
        running_ = true;
        ++epoch_;
        hideTip();
        tree_.running();
        slow_.start(kSlowMs);
    }
    void showRunning() {
        if (!session_ || !running_) return;
        exec_.reset();
        framePlace_.reset();
        for (auto* d : shell_.editor().documents()) applyPlaces(*d);
        disasm_.running();
        treeChanged();
        showStack();
        shell_.editor().clearNotice("debug.exception");
        shell_.setStatus(StatusSlot::Debug, core::tr("デバッグ: 実行中"));
        shell_.refreshCommands();
    }

    void resume() {
        if (!stoppedNow()) return;
        session_->resume();
        setRunning();
    }
    void step(dap::Step kind) {
        if (!stoppedNow()) return;
        session_->step(kind);
        setRunning();
    }

    void runToCursor() {
        const auto* d = shell_.editor().active();
        if (!d) return;
        const Place to{d->path(), shell_.editor().caret().line + 1};
        if (!session_) return start(to);
        if (!stoppedNow()) return;
        temporary_ = Place{to.file, lines_.program(to.file, to.line)};
        send(to.file);
        resume();
    }

    void stopped(const dap::Stopped& s) {
        began_ = true;
        running_ = false;
        updateBusy();
        slow_.stop();
        ++generation_;
        const unsigned epoch = ++epoch_;
        reason_ = s.reason;
        if (temporary_) {
            const fs::path file = temporary_->file;
            temporary_.reset();
            send(file);
        }
        tree_.nextStop();
        shell_.editor().clearNotice("debug.exception");
        const bool exception = s.reason == "exception";
        if (exception) {
            // __debugbreak は例外として届くが、続けられる
            const bool trap = s.description.find("0x80000003") != std::string::npos || s.description.find("0x80000004") != std::string::npos;
            if (trap) notice("debug.exception", core::tr("プログラムの中のブレーク命令で止まりました"));
            else notice("debug.exception", core::trf("例外: {}。続行すると、プログラムは終了します", oneLine(s.description, 300)), theme::error);
        }
        const char* status = s.reason == "breakpoint" ? core::tr("停止中: ブレークポイント")
                             : exception              ? core::tr("停止中: 例外")
                             : s.reason == "pause"    ? core::tr("停止中: 一時停止")
                                                      : core::tr("停止中");
        shell_.setStatus(StatusSlot::Debug, status, exception ? theme::error : theme::warning);
        shell_.refreshCommands();
        loadStack(s.threadId, exception || s.reason == "pause");
        session_->threads([this, epoch](std::vector<dap::Thread> list) {
            if (epoch != epoch_) return;
            threads_ = std::move(list);
            showThread();
        });
    }

    // own なら、先頭でなく自分のコードの枠を選ぶ
    void loadStack(int thread, bool own) {
        thread_ = thread;
        stackPending_ = true;
        session_->stack(thread, [this, own, thread, epoch = epoch_](std::vector<dap::Frame> list) {
            if (epoch != epoch_ || thread != thread_) return;
            stackPending_ = false;
            frames_ = std::move(list);
            exec_.reset();
            if (!frames_.empty() && onDisk(frames_[0].file)) exec_ = Place{frames_[0].file, frames_[0].line};
            int first = 0;
            if (const auto it = std::ranges::find_if(frames_, isOwn); own && it != frames_.end()) first = static_cast<int>(it - frames_.begin());
            showStack();
            selectFrame(first, false);
        });
    }

    // ---- スタック ----

    void showStack() {
        if (!panel_) return;
        auto& list = panel_->stack();
        list.setEmptyText(session_ ? core::tr("実行中です") : core::tr("止まると、ここに呼び出し元が出ます"));
        list.setRows(static_cast<int>(frames_.size()), [this](int i) {
            ui::Row r;
            if (i < 0 || i >= static_cast<int>(frames_.size())) return r;
            const auto& f = frames_[static_cast<size_t>(i)];
            r.text = f.name.empty() ? std::format("0x{:X}", f.address) : shortName(f.name);
            r.color = running_ ? theme::textDisabled : f.file.empty() ? theme::textDim : theme::text;
            if (!f.file.empty()) r.right = core::toUtf8(f.file.filename().wstring()) + ":" + std::to_string(f.line);
            return r;
        });
    }

    void showThread() {
        if (!panel_) return;
        std::string name;
        if (threads_.size() > 1)
            for (const auto& t : threads_)
                if (t.id == thread_) name = core::trf("スレッド {}", threadName(t));
        panel_->setThread(name);
    }

    void chooseThread(POINT at) {
        std::vector<ui::MenuItem> items;
        for (const auto& t : threads_)
            items.push_back({threadName(t), [this, id = t.id] {
                                 if (!stoppedNow() || id == thread_) return;
                                 loadStack(id, true);
                                 showThread();
                             }});
        ui::popupMenu(shell_.hwnd(), at, items);
    }

    void selectFrame(int index, bool byUser) {
        if (index < 0 || index >= static_cast<int>(frames_.size()) || !stoppedNow()) return;
        frame_ = static_cast<size_t>(index);
        dap::Frame f = frames_[frame_];
        if (panel_->stack().selected() != index) panel_->stack().select(index);
        const bool source = onDisk(f.file);
        framePlace_.reset();
        if (index > 0 && source) framePlace_ = Place{f.file, f.line};
        if (!source) f.file.clear();
        const bool canDisasm = session_->supportsDisassembly();
        if (canDisasm) disasm_.open();  // 幅が変わるので、ソースの位置を合わせる前に
        // 同じ関数の再帰は別の枠。底から数えるので、呼び出しが増えても変わらない
        tree_.show(*session_, f.id, std::to_string(frames_.size() - frame_) + ":" + f.name);
        if (source) showPlace({f.file, f.line}, false);
        if (canDisasm) disasm_.show(*session_, f);
        for (auto* d : shell_.editor().documents()) applyPlaces(*d);
        if (!source && !byUser && !ui::activeDialog() && canDisasm) disasm_.focus();
    }

    void showPlace(const Place& p, bool focus) {
        auto& e = shell_.editor();
        const int line = std::max(lines_.source(p.file, p.line) - 1, 0);
        auto* d = e.open(p.file, line, 0, focus);
        if (!d) return;
        const size_t indent = d->lineText(line).find_first_not_of(" \t");
        if (indent != std::string::npos && indent > 0) e.setCaret({line, static_cast<int>(indent)});
        quietLine_ = line;
        quietDocument_ = d;
    }

    void showExec() {
        selectFrame(0, true);
        if (exec_) showPlace(*exec_, true);
        else if (session_ && session_->supportsDisassembly()) disasm_.focus();
    }

    // 止まった行と、選んだ枠の行
    void applyPlaces(editor::Document& d) {
        const auto set = [&](Mark m, const std::optional<Place>& p) {
            std::vector<int> now;
            if (p && core::samePath(p->file, d.path()))
                if (const int line = lines_.source(p->file, p->line); line > 0) now.push_back(line - 1);
            if (d.marks(m) != now) d.setMarks(m, now);
        };
        set(Mark::ExecLine, exec_);
        set(Mark::FrameLine, framePlace_);
    }

    void caretMoved() {
        if (!stoppedNow() || std::exchange(caretPosted_, true)) return;
        later([this] {
            caretPosted_ = false;
            if (shell_.editor().caret().line == quietLine_ && shell_.editor().active() == quietDocument_) return;  // 自分が動かした
            quietLine_ = -1;
            if (session_ && session_->supportsDisassembly()) disasm_.caretMoved();
        });
    }

    // ---- 変数とウォッチ ----

    void treeChanged() {
        if (!panel_) return;
        auto& list = panel_->variables();
        list.setRows(tree_.count(), [this](int i) { return tree_.row(i); });
        // 行が増減しても、選んでいたものを選んだままにする
        const int at = selectedPath_.empty() ? -1 : tree_.indexOf(selectedPath_);
        if (at >= 0 && at != list.selected()) list.select(at, false);
    }
    void rememberSelection() {
        const auto* n = tree_.node(panel_->variables().selected());
        selectedPath_ = n ? n->path : std::string();
    }

    void toggle(int i, bool open) {
        rememberSelection();
        const bool registers = tree_.registersOpen();
        tree_.toggle(i, open);
        if (registers != tree_.registersOpen()) save();
    }

    void activate(int i) {
        const auto* n = tree_.node(i);
        if (!n) return;
        if (n->kind == DebugNode::Kind::Scope || n->kind == DebugNode::Kind::Watches)
            toggle(i, tree_.row(i).expand == ui::Row::Expand::Closed);
        else edit(i);
    }

    void edit(int i) {
        const auto* n = tree_.node(i);
        if (!n) return;
        rememberSelection();
        if (const int w = tree_.watchIndex(*n); w >= 0) {
            const auto text = ui::prompt(shell_.hwnd(), core::tr("監視する式"), n->name);
            auto list = tree_.watches();
            if (!text || text->empty() || static_cast<size_t>(w) >= list.size()) return;
            list[static_cast<size_t>(w)] = *text;
            return setWatches(std::move(list));
        }
        if (n->kind != DebugNode::Kind::Variable || !tree_.live(*n)) return;
        const std::string name = n->name;
        const int owner = n->owner;
        const auto text = ui::prompt(shell_.hwnd(), core::trf("{} の新しい値", name), n->value);
        if (!text || !stoppedNow()) return;
        shell_.editor().clearNotice("debug.set");
        session_->setVariable(owner, name, *text, [this, name, epoch = epoch_](const dap::Variable&, const std::string& error) {
            if (!error.empty()) notice("debug.set", core::trf("{} を変更できません: {}", name, oneLine(evaluationError(error), 300)), theme::error);
            else if (epoch == epoch_) tree_.refresh();
        });
    }

    void variableMenu(int i, POINT at) {
        const auto* n = tree_.node(i);
        if (!n || n->kind == DebugNode::Kind::Scope || n->kind == DebugNode::Kind::Watches) return;
        const bool watch = tree_.watchIndex(*n) >= 0;
        const std::string path = n->path;
        std::vector<ui::MenuItem> items{{watch ? core::tr("式の編集\tF2") : core::tr("値の設定\tF2"), [this, path] { edit(tree_.indexOf(path)); }, watch || tree_.live(*n)},
                                        {core::tr("値のコピー"), [this, value = n->value] { copyText(shell_.hwnd(), value); }, !n->value.empty()}};
        if (watch) items.push_back({core::tr("式の削除\tDelete"), [this, path] { removeWatch(tree_.indexOf(path)); }});
        ui::popupMenu(shell_.hwnd(), at, items);
    }

    void setWatches(std::vector<std::string> list) {
        std::vector<std::string> unique;
        for (auto& w : list)
            if (!w.empty() && std::ranges::find(unique, w) == unique.end()) unique.push_back(std::move(w));
        tree_.setWatches(std::move(unique));
        save();
    }

    void addWatch() {
        auto& e = shell_.editor();
        std::string text;
        if (const auto* d = e.active(); isDebugSource(d)) {
            const lsp::Range s = e.selection();
            if (s.start.line == s.end.line && s.start.col != s.end.col) {
                const std::string line = d->lineText(s.start.line);
                const auto from = static_cast<size_t>(std::min(s.start.col, s.end.col));
                if (from < line.size()) text = line.substr(from, static_cast<size_t>(std::abs(s.end.col - s.start.col)));
            } else {
                const lsp::Range r = e.wordAt(e.caret());
                text = expressionAt(d->lineText(r.start.line), r.start.col, r.end.col);
            }
        }
        if (text.empty()) {
            const auto typed = ui::prompt(shell_.hwnd(), core::tr("監視する式"), "");
            if (!typed || typed->empty()) return;
            text = *typed;
        }
        ensurePanel();
        auto list = tree_.watches();
        list.push_back(text);
        setWatches(std::move(list));
        shell_.showPanel("debug", false);
    }

    void removeWatch(int i) {
        const auto* n = tree_.node(i);
        const int w = n ? tree_.watchIndex(*n) : -1;
        if (w < 0) return;
        auto list = tree_.watches();
        list.erase(list.begin() + w);
        selectedPath_.clear();
        setWatches(std::move(list));
    }

    // ---- ホバー ----

    void hover(lsp::Pos pos) {
        hideTip();
        if (!stoppedNow() || frame_ >= frames_.size()) return;
        auto& e = shell_.editor();
        const auto* d = e.active();
        if (!isDebugSource(d)) return;
        const lsp::Range r = e.wordAt(pos);
        const std::string text = expressionAt(d->lineText(r.start.line), r.start.col, r.end.col);
        if (text.empty()) return;
        session_->evaluate(text, frames_[frame_].id, [this, text, r, n = hover_, epoch = epoch_](const dap::Variable& v, const std::string& error) {
            if (n != hover_ || epoch != epoch_ || !error.empty() || v.value.empty()) return;
            tip_ = shorten(text + " = " + v.value, 2000) + (v.type.empty() ? "" : "\n" + v.type);
            auto& area = shell_.editor();
            tipAt_ = area.screenPoint(r.start);
            tipAt_.y -= area.lineHeightPx();
            tipTries_ = 12;
            keepTip();
        });
    }
    // clangd の説明が後から届くと上書きされるので、しばらくは出し直す
    void keepTip() {
        if (tip_.empty()) return;
        if (ui::activeTip() != tip_) {
            ui::TipOptions o;
            o.code = true;
            ui::showTip(shell_.editor().sciHwnd(), tipAt_, tip_, o);
        }
        if (--tipTries_ > 0) tipTimer_.start(100);
    }
    void hideTip() {
        ++hover_;
        tipTimer_.stop();
        if (const std::string mine = std::exchange(tip_, {}); !mine.empty() && ui::activeTip() == mine) ui::hideTip();
    }

    // ---- テスト ----

    json::Value testState() const {
        auto o = json::Value::makeObject(), frames = json::Value::makeArray();
        for (const auto& f : frames_) {
            auto x = json::Value::makeObject();
            x.set("name", f.name).set("line", f.line);
            frames.push(std::move(x));
        }
        o.set("active", session_ != nullptr).set("running", running_ || (session_ && stackPending_)).set("generation", generation_).set("reason", reason_);
        o.set("frames", std::move(frames)).set("frame", frame_).set("variables", tree_.variablesState());
        o.set("watches", tree_.watchesState()).set("disasm", disasm_.testState());
        o.set("output", panel_ ? panel_->outputTail(8000) : std::string());
        return o;
    }

    json::Value testOp(const json::Value& v) {
        if (v["frame"].isNumber()) selectFrame(v["frame"].integer(), true);
        if (v["hover"].isObject()) hover({v["hover"]["line"].integer(), v["hover"]["col"].integer()});  // マウスを動かさずに試す
        auto o = json::Value::makeObject();
        if (const std::string name = v["expand"].str(); !name.empty() && !tree_.expand(name)) o.set("error", "その名前の見出しも変数もない: " + name);
        return o;
    }

    Shell& shell_;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
    BreakpointModel model_;
    DebugLines lines_;
    DebugDisasm disasm_;
    DebugTree tree_;
    std::unique_ptr<DebugPanel> panel_;
    std::array<float, 2> split_{0.25f, 0.42f};
    std::set<const editor::Document*> known_;  // 印を付け終えた文書

    std::unique_ptr<dap::Debugger> session_;
    bool running_ = false;
    bool stopping_ = false, restart_ = false;
    bool began_ = false;  // 対象が動いた (起動の失敗と区別する)
    int generation_ = 0;  // 止まった回数
    unsigned epoch_ = 0;  // 止まる、動くたびに増える。前の応答は捨てる
    std::string reason_;
    AdapterNoise noise_;
    bool stackPending_ = false;  // 止まったが、枠がまだ届いていない

    std::map<std::wstring, std::vector<dap::BreakpointStatus>> status_;  // キーは core::pathKey
    std::map<std::wstring, std::vector<dap::Breakpoint>> sent_;
    std::optional<Place> temporary_;  // カーソルまで実行
    std::set<fs::path> syncing_;
    bool newer_ = false, newerShown_ = false;

    std::vector<dap::Thread> threads_;
    int thread_ = 0;
    std::vector<dap::Frame> frames_;
    size_t frame_ = 0;
    std::optional<Place> exec_, framePlace_;

    std::string selectedPath_;
    bool caretPosted_ = false;
    int quietLine_ = -1;  // 自分が動かしたカーソルの場所
    const editor::Document* quietDocument_ = nullptr;

    std::string tip_;
    POINT tipAt_{};
    int tipTries_ = 0, hover_ = 0;
    Timer slow_{[this] { showRunning(); }}, sync_{[this] { synced(); }}, tipTimer_{[this] { keepTip(); }};
};

}  // namespace

std::unique_ptr<Feature> makeDebugFeature(Shell& shell) { return std::make_unique<DebugFeature>(shell); }

}  // namespace app
