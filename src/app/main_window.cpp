// 骨組みの組み立て、Shell の受け口、開始と終了。ウィンドウの手続きと配置は main_frame.cpp、コマンドは main_commands.cpp
#include "app/main_window.h"

#include <commdlg.h>

#include <algorithm>
#include <thread>

#include "app/test_server.h"
#include "app/tree_drop.h"
#include "app/web_view.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

bool hasCmake(const fs::path& root) {
    std::error_code ec;
    return fs::exists(root / L"CMakeLists.txt", ec) || fs::exists(root / L"CMakePresets.json", ec);
}
bool isFolder(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}
bool loneSource(const fs::path& p) {
    const std::wstring e = p.extension().wstring();
    return std::ranges::any_of(std::initializer_list<const wchar_t*>{L".c", L".cc", L".cpp", L".cxx"},
                               [&](const wchar_t* x) { return _wcsicmp(e.c_str(), x) == 0; });
}
std::string folderName(const fs::path& p) { return core::toUtf8(p.has_filename() ? p.filename().wstring() : p.wstring()); }

const char* sideId(Side s) {
    switch (s) {
        case Side::Asm: return "asm";
        case Side::Debug: return "debug";
        case Side::Markdown: return "markdown";
        case Side::Browser: return "browser";
    }
    return "";
}

const char* sideDefaultTitle(Side s) {
    switch (s) {
        case Side::Asm: return core::tr("アセンブリ");
        case Side::Debug: return core::tr("逆アセンブリ");
        case Side::Markdown: return "Markdown";
        case Side::Browser: return core::tr("ブラウザー");
    }
    return "";
}

ui::Icon sideIcon(Side s) {
    switch (s) {
        case Side::Asm: return ui::Icon::Code;
        case Side::Debug: return ui::Icon::Bug;
        case Side::Markdown: return ui::Icon::File;
        case Side::Browser: return ui::Icon::Globe;
    }
    return ui::Icon::Code;
}

std::optional<Side> sideFromId(const std::string& id) {
    if (id == "asm") return Side::Asm;
    if (id == "debug") return Side::Debug;
    if (id == "markdown") return Side::Markdown;
    if (id == "browser") return Side::Browser;
    return std::nullopt;
}

int sinceProcessStartMs() {
    FILETIME created, exited, kernel, user, now;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    GetSystemTimePreciseAsFileTime(&now);
    const auto value = [](const FILETIME& t) { return static_cast<long long>(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
    return static_cast<int>((value(now) - value(created)) / 10000);
}

}  // namespace

// ---- 作る ----

MainWindow::MainWindow(std::optional<OpenTarget> target, json::Value state, HANDLE instance)
    : target_(target.value_or(OpenTarget{})), state_(std::move(state)), instance_(instance) {
    discordMode_ = parseDiscordMode(state_["discord"].str("app"));
    loadFileColors(state_);
    saved_ = target_.root.empty() ? json::Value::makeObject() : loadSession(target_.root);
    if (!target_.project.empty()) addRecent(state_, target_.project);
    createFrame();
    if (TestServer::enabled()) test_ = std::make_unique<TestServer>(*this);
    addCommands();

    toolbar_ = std::make_unique<Toolbar>(hwnd_, commands_);
    toolbar_->setFolder(target_.root.empty() ? core::tr("フォルダーを開く") : folderName(target_.root), !target_.root.empty());
    toolbar_->chosen.connect([this](Combo c, std::string id) { chosen(c, id); });
    toolbar_->menuRequested.connect([this](POINT p) { showAppMenu(p); });
    editor_.reset(static_cast<editor::EditorAreaEx*>(editor::EditorArea::create(hwnd_, post()).release()));
    TreeView::Host host;
    host.post = post();
    host.open = [this](const fs::path& p) { editor_->open(p); };
    host.fail = [this](const std::string& why) { editor_->showNotice({"tree", why, theme::error, {}, nullptr}); };
    host.beforeMove = [this](const fs::path& p) {
        for (editor::Document* d : editor_->documents()) {
            if (isSameOrDescendant(d->path(), p) && d->dirty() && !editor_->save(d)) return false;
        }
        return true;
    };
    host.moved = [this](const fs::path& from, const fs::path& to) {
        editor::Document* activeDoc = editor_->active();
        fs::path reopenActive;
        std::vector<std::pair<editor::Document*, fs::path>> affected;
        for (editor::Document* d : editor_->documents()) {
            if (auto next = remapMovedPath(d->path(), from, to)) {
                if (d == activeDoc) reopenActive = *next;
                affected.emplace_back(d, std::move(*next));
            }
        }
        if (affected.empty()) return;
        for (const auto& [d, next] : affected) {
            editor_->close(d);
            if (!core::samePath(next, reopenActive)) editor_->open(next, -1, 0, false);
        }
        if (!reopenActive.empty()) editor_->open(reopenActive, -1, 0, false);
        else if (activeDoc) editor_->activate(activeDoc);
    };
    host.fileColorMenu = [this](ui::FileKind k, bool reset) { changeFileColor(k, reset); };
    bar_ = std::make_unique<ActivityBar>(hwnd_, commands_);
    bar_->pressed.connect([this](std::string id) { onBarPress(id); });
    left_ = std::make_unique<LeftHost>(hwnd_);
    tree_ = std::make_unique<TreeView>(left_->hwnd(), target_.root, std::move(host));
    addLeft({"files", core::tr("エクスプローラー"), ui::Icon::Folder, tree_->list().hwnd(), [this] { tree_->list().focus(); }});
    panel_ = std::make_unique<PanelHost>(hwnd_, commands_);
    panel_->closeRequested.connect([this] { hidePanel(); });
    panel_->emptied.connect([this] { hidePanel(); });
    panel_->selected.connect([this](std::string id) {
        syncBar();
        if (started_ && panelOpen_) panelShown(id);
    });
    status_ = std::make_unique<StatusBar>(hwnd_, commands_);
    if (target_.root.empty()) {
        welcome_ = std::make_unique<Welcome>(hwnd_, recentProjects(state_));
        welcome_->newProject = [this] { newProject(); };
        welcome_->openFolder = [this] { openFolderDialog(); };
        welcome_->openFile = [this] { openFileDialog(); };
        welcome_->openRecent = [this] { pickRecentFolder(); };
        welcome_->open = [this](const fs::path& p) { relaunch(p); };
    }

    editor_->setZoom(state_["zoom"].integer());
    editor_->setHintsVisible(state_["typeHints"].truthy(true));
    editor_->zoomChanged.connect([this] { state_.set("zoom", editor_->zoom()); });
    editor_->titleChanged.connect([this] { updateTitle(); });
    editor_->commandStateChanged.connect([this] { toolbar_->refresh(); });
    editor_->caretMoved.connect([this] { updatePosition(); });
    editor_->contextMenu.connect([this](POINT p) { editorMenu(p); });
    editor_->fileColorMenu.connect([this](ui::FileKind k, bool reset) { changeFileColor(k, reset); });
    editor_->activated.connect([this](editor::Document* d) {
        if (panelMaximized_) {
            panelMaximized_ = false;
            layout();
        }
        if (d) tree_->reveal(d->path());
        toolbar_->refresh();
        watchForLoneSource(d);
        updateDiscord();
    });

    features_.push_back(makeBuildFeature(*this));
    features_.push_back(makeCodeFeature(*this));
    features_.push_back(makeAsmFeature(*this));
    features_.push_back(makeDebugFeature(*this));
    features_.push_back(makeSearchFeature(*this));
    features_.push_back(makeGitFeature(*this));
    features_.push_back(makeBrowserFeature(*this));
    features_.push_back(makeMarkdownFeature(*this));
    features_.push_back(makeMediaFeature(*this));
    features_.push_back(makeAiFeature(*this));
    features_.push_back(makePluginFeature(*this));
    features_.push_back(makePreviewFeature(*this));  // プラグインの定義を読むので、その後
    features_.push_back(makeAgentsFeature(*this));

    const json::Value view = saved_["layout"];
    treeWidth_ = static_cast<float>(view["tree"].num(240));
    panelHeight_ = static_cast<float>(view["panel"].num(280));
    if (const json::Value* savedLeft = view.find("left")) {
        const std::string id = savedLeft->str();
        leftOpen_ = left_->has(id);
        if (leftOpen_) left_->select(id, false);
    } else {
        leftOpen_ = view["treeOpen"].truthy(true);
    }
    tree_->restore(saved_["tree"]);
    layout();  // 編集の大きさが決まってから戻さないと、スクロールの位置が合わない
    std::string panel = view["open"].str();
    if (panel.starts_with("terminal:")) panel = "terminal";  // 古い state.json の "terminal:N" も互換で開く
    if (panel_->has(panel)) showPanel(panel, false);
    editor_->restoreSession(saved_["editor"]);
    if (!target_.file.empty()) editor_->open(target_.file);
    updateTitle();

    addTestState("fileColors", [] {
        auto custom = json::Value::makeObject();
        auto all = json::Value::makeObject();
        for (size_t i = 1; i < static_cast<size_t>(ui::FileKind::Count); ++i) {
            const auto k = static_cast<ui::FileKind>(i);
            const char* id = ui::fileKindInfo(k).id;
            const std::string hex = ui::formatHexColor(ui::fileKindColor(k));
            all.set(id, hex);
            if (ui::hasCustomFileKindColor(k)) custom.set(id, hex);
        }
        return json::Value::makeObject().set("custom", std::move(custom)).set("all", std::move(all));
    });
    addTestOp("fileColor", [this](const json::Value& v) {
        const auto kind = ui::fileKindFromId(v["kind"].str());
        if (!kind) return json::Value::makeObject().set("error", "知らない種類: " + v["kind"].str());
        if (v["reset"].truthy()) {
            applyFileColor(*kind, std::nullopt);
        } else {
            const auto color = ui::parseHexColor(v["color"].str());
            if (!color) return json::Value::makeObject().set("error", "色の形式が違う: " + v["color"].str());
            applyFileColor(*kind, *color);
        }
        return json::Value::makeObject()
            .set("kind", ui::fileKindInfo(*kind).id)
            .set("color", ui::formatHexColor(ui::fileKindColor(*kind)))
            .set("custom", ui::hasCustomFileKindColor(*kind));
    });
}

MainWindow::~MainWindow() {
    revokeDropTarget();
    if (instance_) CloseHandle(instance_);
}

int MainWindow::run() {
    const bool max = state_["window"]["max"].truthy();
    ShowWindow(hwnd_, test_ ? SW_SHOWNOACTIVATE : max ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
    // 画面テストでは、使っている人のウィンドウの前に出ないよう、いちばん後ろへ置く (撮影は PrintWindow なので隠れていてよい)
    if (test_) SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    // フォーカスは描いてから。最初の SetFocus は IME の用意で数十 ms かかり、その間は白紙に見えるため
    if (welcome_) SetFocus(welcome_->hwnd());
    else if (editor_->active()) focusEditor();
    else if (left_->visible()) left_->focusCurrent();
    else focusEditor();
    post()([this] {
        startupMs_ = sinceProcessStartMs();
        startServices();
        startDiscord();
        // OLE の初期化と落とし先の登録は、起動を約 20ms 遅らせるので描いた後に回す
        post()([this] {
            if (!quitting_) initDropTarget();
        });
    });
    return queue_.run([this](const MSG& m) { process(m); });
}

// ---- パネルと表示 ----

void MainWindow::addLeft(LeftPanel p) { left_->add(std::move(p)); }

void MainWindow::showLeft(const std::string& id, bool focus) {
    if (!left_->has(id)) return;
    const bool changed = !leftOpen_ || maximized_ || left_->current() != id;
    leftOpen_ = true;
    maximized_ = false;
    left_->select(id, false);
    if (changed) layout();
    if (focus) left_->focusCurrent();
    syncBar();
}

void MainWindow::hideLeft() {
    if (!leftOpen_) return;
    const bool had = left_->focused();
    leftOpen_ = false;
    layout();
    syncBar();
    if (had) focusEditor();
}

std::string MainWindow::activeLeft() const { return !welcome_ && leftOpen_ && !maximized_ ? left_->current() : std::string(); }

void MainWindow::setLeftBadge(const std::string& id, const std::string& badge) {
    left_->setBadge(id, badge);
    bar_->setBadge(id, badge);
}

void MainWindow::syncBar() {
    const std::string left = activeLeft();
    const std::string panel = activePanel();
    if (bar_) bar_->setActive(left, panel);
    if (toolbar_) toolbar_->setLayoutState(!left.empty(), !panel.empty());
    if (panel_) panel_->setMaximized(!panel.empty() && panelMaximized_);
}

void MainWindow::focusEditor() {
    if (panelMaximized_) {
        panelMaximized_ = false;
        layout();
    }
    editor_->focusText();
}

void MainWindow::onBarPress(const std::string& id) {
    // 左パネルに登録されているものは開閉する (名前を並べると、パネルを足したときに漏れる)
    if (left_->has(id)) {
        if (activeLeft() == id) hideLeft();
        else showLeft(id, true);
        return;
    }
    if (id == "git") {
        if (activePanel() == "git") hidePanel();
        else commands_.run("panel.git");
        return;
    }
    if (id == "problems") {
        if (activePanel() == "problems") hidePanel();
        else commands_.run("panel.problems");
    } else if (id == "debug") {
        if (activePanel() == "debug") hidePanel();
        else commands_.run("panel.debug");
    } else if (id == "terminal") {
        if (activePanel() == "terminal") hidePanel();
        else commands_.run("terminal.focus");
    }
}

void MainWindow::addPanel(Panel p) { panel_->add(std::move(p)); }

void MainWindow::showPanel(const std::string& id, bool focus) {
    if (!panel_->has(id)) return;
    if (!panelOpen_ || maximized_) {
        panelOpen_ = true;
        maximized_ = false;
        layout();
    }
    panel_->select(id, focus);
    syncBar();
}

void MainWindow::hidePanel() {
    if (!panelOpen_) return;
    const bool had = panel_->focused();
    panelOpen_ = false;
    panelMaximized_ = false;
    layout();
    syncBar();
    if (had) focusEditor();
}

void MainWindow::setPanelTitle(const std::string& id, const std::string& title, const std::string& badge) { panel_->setTitle(id, title, badge); }

void MainWindow::setSide(Side side, ui::Widget* w, std::function<void()> onClose) {
    const bool had = editor_->toolTabFocused();
    const std::string id = sideId(side);
    if (w) {
        editor_->addToolTab({id, sideDefaultTitle(side), sideIcon(side), w, std::move(onClose)});
    } else {
        editor_->removeToolTab(id);
        if (had && !editor_->toolTabFocused()) focusEditor();
    }
}

void MainWindow::showSide(Side side, bool focus) {
    editor_->showToolTab(sideId(side), focus);
}

std::optional<Side> MainWindow::activeSide() const {
    return welcome_ ? std::nullopt : sideFromId(editor_->activeToolTab());
}

bool MainWindow::sideVisible(Side side) const {
    return !welcome_ && editor_->isToolTabVisible(sideId(side));
}

void MainWindow::setSideTitle(Side side, const std::string& title) {
    editor_->setToolTabTitle(sideId(side), title);
}

void MainWindow::addTab(std::string id, std::string title, ui::Icon icon, ui::Widget* w, std::function<void()> onClose) {
    if (!w || id.empty()) return;
    editor_->addToolTab({std::move(id), std::move(title), icon, w, std::move(onClose)});
}

void MainWindow::addDocumentTab(std::string id, std::string title, ui::Icon icon, ui::Widget* w, std::function<void()> onClose) {
    if (!w || id.empty()) return;
    editor_->addToolTab({std::move(id), std::move(title), icon, w, std::move(onClose), true});
}

void MainWindow::removeTab(const std::string& id) {
    const bool had = editor_->toolTabFocused();
    editor_->removeToolTab(id);
    if (had && !editor_->toolTabFocused()) focusEditor();
}

void MainWindow::showTab(const std::string& id, bool focus) {
    editor_->showToolTab(id, focus);
}

void MainWindow::setTabTitle(const std::string& id, const std::string& title) {
    editor_->setToolTabTitle(id, title);
}

void MainWindow::addTerminalEnv(std::function<std::vector<std::pair<std::string, std::string>>()> provider) {
    if (provider) terminalEnvProviders_.push_back(std::move(provider));
}

std::vector<std::pair<std::string, std::string>> MainWindow::extraTerminalEnv() const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& f : terminalEnvProviders_) {
        auto items = f();
        out.insert(out.end(), std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
    }
    return out;
}

void MainWindow::setChoices(Combo combo, std::vector<Choice> items, const std::string& selected) {
    toolbar_->setChoices(combo, std::move(items), selected);
}

void MainWindow::setProblems(const std::string& source, std::vector<project::Problem> list) {
    if (list.empty() && !problems_.contains(source)) return;
    if (list.empty()) problems_.erase(source);
    else problems_[source] = std::move(list);
    problemsChanged();
}

std::vector<project::Problem> MainWindow::problems() const {
    std::vector<project::Problem> r;
    for (const auto& [source, list] : problems_) r.insert(r.end(), list.begin(), list.end());
    return r;
}

void MainWindow::updateTitle() {
    // VS Code と同じく「ファイル — フォルダー — PrestoIDE」。Discord などがウィンドウの題で名前を付けても PrestoIDE と分かる
    std::string title = target_.root.empty() ? "PrestoIDE" : folderName(target_.root) + " — PrestoIDE";
    if (const auto* d = editor_->active()) title = folderName(d->path()) + (d->dirty() ? " ●" : "") + " — " + title;
    SetWindowTextW(hwnd_, core::toWide(title).c_str());
    updatePosition();
    updateDiscord();
}

void MainWindow::updatePosition() {
    const auto* d = editor_->active();
    if (!d) return status_->setDocument({}, {}, {});
    const lsp::Pos p = editor_->caret();
    // 列は文字数で出す (内部の位置はバイト)
    const std::string before = d->lineText(p.line).substr(0, static_cast<size_t>(p.col));
    const auto chars = std::ranges::count_if(before, [](char c) { return (c & 0xC0) != 0x80; });
    status_->setDocument(std::to_string(p.line + 1) + ":" + std::to_string(chars + 1), editor::encodingName(d->encoding()),
                         d->eol() == editor::Eol::Lf ? "LF" : "CRLF");
}

void MainWindow::loadFileColors(const json::Value& state) {
    ui::clearCustomFileKindColors();
    const json::Value* fc = state.find("fileColors");
    if (!fc || !fc->isObject()) return;
    for (const auto& m : fc->object) {
        if (!m.value.isString()) continue;
        const auto kind = ui::fileKindFromId(m.key);
        const auto color = ui::parseHexColor(m.value.string);
        if (kind && color) ui::setCustomFileKindColor(*kind, *color);
    }
}

void MainWindow::changeFileColor(ui::FileKind kind, bool reset) {
    if (reset) {
        applyFileColor(kind, std::nullopt);
        return;
    }
    static COLORREF customPalette[16]{};
    CHOOSECOLORW cc{};
    cc.lStructSize = sizeof cc;
    cc.hwndOwner = hwnd_;
    cc.lpCustColors = customPalette;
    cc.rgbResult = ui::fileKindColor(kind).ref();
    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (!ChooseColorW(&cc)) return;
    const uint32_t rgb = (static_cast<uint32_t>(GetRValue(cc.rgbResult)) << 16) | (static_cast<uint32_t>(GetGValue(cc.rgbResult)) << 8) |
                         static_cast<uint32_t>(GetBValue(cc.rgbResult));
    applyFileColor(kind, ui::Color{rgb, 1.0f});
}

void MainWindow::applyFileColor(ui::FileKind kind, std::optional<ui::Color> color) {
    if (color) ui::setCustomFileKindColor(kind, *color);
    else ui::resetCustomFileKindColor(kind);

    auto latest = loadState();  // 別のウィンドウとぶつからないよう読み直して重ねる
    json::Value colors = latest["fileColors"].isObject() ? latest["fileColors"] : json::Value::makeObject();
    const std::string id = ui::fileKindInfo(kind).id;
    if (color) colors.set(id, ui::formatHexColor(*color));
    else std::erase_if(colors.object, [&](const json::Member& m) { return m.key == id; });
    latest.set("fileColors", std::move(colors));
    saveState(latest);

    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

// ---- 開始 ----

void MainWindow::startServices() {
    started_ = true;
    SetTimer(hwnd_, kSaveTimer, 2000, nullptr);
    if (target_.root.empty()) return;
    if (panelOpen_) panelShown(panel_->current());
    auto latest = loadState();  // 開いただけでも「最近」に残す
    addRecent(latest, target_.project);
    saveState(latest);
    const bool known = isTrusted(latest, target_.root);
    files_ = std::make_unique<FileIndex>(target_.root, post());
    watcher_ = std::make_unique<core::DirWatcher>(target_.root, post(), [this](std::vector<fs::path> paths) { onFilesChanged(paths); });
    trusted_ = known || askTrust();
    if (quitting_) return;  // 確認の間に閉じられた
    if (!trusted_) {
        editor_->showNotice({"trust", core::tr("制限モードです。ビルド、デバッグ、補完、git などは止めています。"), theme::warning,
                             {{core::tr("信頼する"), [this] { trustAndReopen(); }}}, nullptr});
        return;
    }
    trustGranted();
    if (!isFolder(target_.project) || hasCmake(target_.root)) openProject(target_.project);
    else watchForLoneSource(editor_->active());
}

bool MainWindow::askTrust() {
    const std::string detail = core::trf(
        "{}\n\n信頼すると、このフォルダーの中のファイルを使って CMake、ビルド、デバッグ、clangd、git、プラグインなどが動きます。"
        "信頼しない場合は、閲覧と編集だけができます。",
        core::pathUtf8(target_.root));
    // 左端が既定 (Enter)。Esc は -1
    if (ui::confirm(hwnd_, core::tr("このフォルダーの作成者を信頼しますか？"), detail, {core::tr("信頼しない"), core::tr("信頼して開く")}) != 1)
        return false;
    auto latest = loadState();
    addTrusted(latest, target_.root);
    saveState(latest);
    return true;
}

void MainWindow::trustAndReopen() {
    auto latest = loadState();
    addTrusted(latest, target_.root);
    saveState(latest);
    relaunch(target_.project);
}

void MainWindow::startDiscord() {
    discord_ = std::make_unique<DiscordPresence>();
    const std::string project = target_.root.empty() ? std::string() : folderName(target_.root);
    const auto* d = editor_->active();
    const std::string file = d ? folderName(d->path()) : std::string();
    discord_->start(discordMode_, project, file);
}

void MainWindow::updateDiscord() {
    if (!discord_) return;
    const std::string project = target_.root.empty() ? std::string() : folderName(target_.root);
    const auto* d = editor_->active();
    const std::string file = d ? folderName(d->path()) : std::string();
    discord_->update(discordMode_, project, file);
}

void MainWindow::openProject(const fs::path& path) {
    if (!trusted_) return;
    project::Events e;
    e.onState = [this](project::State s) {
        projectState(s);
        toolbar_->refresh();
    };
    e.onOutput = [this](project::OutputKind k, std::string s) { projectOutput(k, std::move(s)); };
    project_ = project::Project::open(path, post(), std::move(e));
    if (!project_) return;
    loneProject_ = !isFolder(path);
    projectOpened();
    toolbar_->refresh();
}

// CMake のないフォルダでは、最初に前面になったソースを単独ファイルとして開く (area-U.md の 2)
void MainWindow::watchForLoneSource(editor::Document* d) {
    if (startupMs_ < 0 || project_ || !d || target_.root.empty() || !loneSource(d->path())) return;
    openProject(fs::path(d->path()));
}

void MainWindow::onFilesChanged(const std::vector<fs::path>& paths) {
    editor_->checkDisk(paths);
    tree_->filesChanged(paths);
    const auto inIgnored = [&](const fs::path& p) {
        const fs::path rel = p.lexically_relative(target_.root).parent_path();
        return std::ranges::any_of(rel, [](const fs::path& part) { return ignoredDir(part.native()); });
    };
    if (files_ && (paths.empty() || !std::ranges::all_of(paths, inIgnored))) files_->refresh();
    const fs::path cmake = target_.root / L"CMakeLists.txt";
    if (trusted_ && (!project_ || loneProject_) && std::ranges::any_of(paths, [&](const fs::path& p) { return core::samePath(p, cmake); }) && hasCmake(target_.root))
        editor_->showNotice({"cmake", core::tr("CMakeLists.txt ができました。CMake のプロジェクトとして開き直せます"), theme::info,
                             {{core::tr("開き直す"), [this] { relaunch(target_.root); }}}, nullptr});
    filesChanged(paths);
}

// ---- 保存と終了 ----

void MainWindow::collectSession() {
    savingSession();
    auto view = json::Value::makeObject();
    view.set("tree", treeWidth_).set("panel", panelHeight_)
        .set("treeOpen", leftOpen_).set("left", leftOpen_ ? left_->current() : std::string()).set("open", activePanel());
    saved_.set("layout", std::move(view)).set("editor", editor_->saveSession()).set("tree", tree_->save());
}

void MainWindow::saveAll(bool quitting) {
    if (!target_.root.empty()) {
        collectSession();
        std::string text = json::dump(saved_);
        if (text != writtenSession_) saveSession(target_.root, saved_);
        writtenSession_ = std::move(text);
    }
    if (!quitting) return;
    auto latest = loadState();  // 別のウィンドウが「最近」を足しているかもしれないので、読み直して重ねる
    if (!target_.project.empty()) addRecent(latest, target_.project);
    latest.set("lastClosed", target_.project.empty() ? std::string() : core::pathUtf8(target_.project));
    latest.set("window", placement()).set("zoom", state_["zoom"]).set("typeHints", editor_->hintsVisible());
    saveState(latest);
}

bool MainWindow::readyToQuit() {
    for (const auto& f : features_)
        if (!f->canQuit()) return false;
    return editor_->confirmCloseAll();
}

void MainWindow::quit() {
    if (std::exchange(quitting_, true)) return;
    saveAll(true);
    if (instance_) {
        CloseHandle(instance_);
        instance_ = nullptr;
    }
    KillTimer(hwnd_, kSaveTimer);
    // 状態は書き終えた。後始末が固まっても、見えないプロセスを残さない。ウィンドウを隠すところでも、WebView の応答待ちで固まることがある (子は Job Object で一緒に終わる)
    std::thread([] {
        Sleep(3000);
        TerminateProcess(GetCurrentProcess(), 0);
    }).detach();
    ShowWindow(hwnd_, SW_HIDE);
    if (discord_) {
        discord_->stop();
        discord_.reset();
    }
    queue_.close();
    ui::closePick();
    ui::hideTip();
    while (!features_.empty()) features_.pop_back();
    if (test_) test_.reset();
    watcher_.reset();
    files_.reset();
    project_.reset();
    revokeDropTarget();
    DestroyWindow(hwnd_);
    WebView::flushCleanup();  // 中でメッセージを回すので、機能もウィンドウもなくなってから (ここでは this を使わない)
}

bool MainWindow::launchWindow(const fs::path& target) {
    std::wstring exe(32768, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
    const std::wstring arg = target.empty() ? std::wstring(kNewWindowArg) : target.wstring();
    std::wstring line = core::buildCommandLine(exe, {arg});
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    // core::Process だと Job Object に入り、自分と一緒に終わってしまう
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        editor_->showNotice({"relaunch", core::tr("新しいウィンドウを開けません。もう一度試してください"), theme::error, {}, nullptr});
        return false;
    }
    if (test_) {
        auto info = json::Value::makeObject().set("pid", static_cast<int>(pi.dwProcessId)).set("target", core::pathUtf8(target));
        core::writeFileAtomic(core::dataDir() / L"test-launched.json", json::dump(info));
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void MainWindow::relaunch(const fs::path& target) {
    if (quitting_ || !readyToQuit()) return;
    saveAll(true);
    if (!launchWindow(target)) return;
    post()([this] { quit(); });  // メニューや候補のウィンドウの中から呼ばれていても、戻ってから片付ける
}

}  // namespace app
