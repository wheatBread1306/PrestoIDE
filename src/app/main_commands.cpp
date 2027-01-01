// U1 が持つコマンド (area-U.md の 4) と、それが出す候補のウィンドウ
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <charconv>

#include "app/browser_service.h"
#include "app/command_menu.h"
#include "app/main_window.h"
#include "app/markdown.h"
#include "app/new_project.h"
#include "core/i18n.h"
#include "core/text.h"
#include "ui/fuzzy.h"

namespace app {

namespace fs = std::filesystem;
using editor::EditCommand;

namespace {

// 点数の高い順 (同じなら元の順) に並べる。負の点数は外す
template <class Score>
std::vector<int> ranked(size_t count, size_t limit, Score score) {
    std::vector<std::pair<int, int>> hits;
    for (size_t i = 0; i < count; ++i)
        if (const int s = score(i); s >= 0) hits.emplace_back(-s, static_cast<int>(i));
    const auto end = hits.begin() + static_cast<std::ptrdiff_t>(std::min(hits.size(), limit));
    std::partial_sort(hits.begin(), end, hits.end());
    std::vector<int> r;
    for (auto it = hits.begin(); it != end; ++it) r.push_back(it->second);
    return r;
}

std::string nameText(const fs::path& p) { return core::toUtf8(p.has_filename() ? p.filename().wstring() : p.wstring()); }

bool isUnderFolder(const fs::path& file, const fs::path& root) {
    if (root.empty()) return false;
    const std::wstring f = core::pathKey(file);
    std::wstring r = core::pathKey(root);
    if (!r.empty() && r.back() != L'\\' && r.back() != L'/') r.push_back(L'\\');
    return f.starts_with(r);
}

}  // namespace

void MainWindow::addCommands() {
    const auto add = [this](const char* id, const char* title, std::vector<std::string> keys, std::function<void()> run, Group group,
                            std::function<bool()> enabled = {}, bool inTerminal = false, Focus only = Focus::Other, bool hidden = false) {
        commands_.add({id, title, std::move(keys), std::move(run), std::move(enabled), inTerminal, only, group, hidden});
    };
    const auto folder = [this] { return !target_.root.empty(); };
    const auto document = [this] { return editor_->active() != nullptr; };
    const auto fileTab = [this] { return editor_->activeFileTab() != nullptr; };
    const auto edit = [&](const char* id, const char* title, std::vector<std::string> keys, EditCommand c, Focus only = Focus::Editor) {
        add(id, title, std::move(keys), [this, c] { editor_->run(c); }, Group::Edit, document, false, only);
    };

    add("go.file", core::tr("ファイルに移動"), {"Ctrl+Shift+N", "Ctrl+N"}, [this] { pickFile(); }, Group::Go, folder);
    // Ctrl+N はシェルでも使うので、ターミナルでは Ctrl+Shift+N だけを奪う
    add("go.fileInTerminal", core::tr("ファイルに移動"), {"Ctrl+Shift+N"}, [this] { pickFile(); }, Group::Go,
        [this] { return !target_.root.empty() && focusPlace() == Focus::Terminal; }, true, Focus::Other, true);
    add("app.commands", core::tr("コマンド パレット"), {"Ctrl+Shift+A"}, [this] { pickCommand(); }, Group::Go, {}, true);
    add("go.recent", core::tr("最近使用したファイル"), {"Ctrl+E"}, [this] { pickRecentFile(); }, Group::Go, folder);
    add("go.line", core::tr("行/列に移動"), {"Ctrl+G"}, [this] { goToLine(); }, Group::Go, document);
    add("file.new", core::tr("新しいファイル…"), {"Alt+Insert"}, [this] { tree_->newItem(false); }, Group::File, folder);
    add("file.newFolder", core::tr("新しいフォルダー…"), {}, [this] { tree_->newItem(true); }, Group::File, folder);
    add("app.newWindow", core::tr("新しいウィンドウ"), {}, [this] { launchWindow({}); }, Group::File);
    add("project.new", core::tr("新しいプロジェクト…"), {}, [this] { newProject(); }, Group::File);
    add("project.saveTemplate", core::tr("今のフォルダーをテンプレートとして保存…"), {}, [this] { saveTemplate(); }, Group::File, folder);
    add("app.openFileDialog", core::tr("ファイルを開く…"), {}, [this] { openFileDialog(); }, Group::File);
    add("app.open", core::tr("フォルダーを開く…"), {"Ctrl+O"}, [this] { openFolderDialog(); }, Group::File);
    add("app.openRecent", core::tr("最近使用した項目を開く…"), {}, [this] { pickRecentFolder(); }, Group::File);
    add("app.openFile", core::tr("このファイルを単独で開く"), {}, [this] { relaunch(fs::path(editor_->active()->path())); }, Group::File, [this] {
        const auto t = editor_->active() ? resolveTarget(editor_->active()->path()) : std::nullopt;
        std::error_code ec;
        return t && !fs::is_directory(t->project, ec);  // CMake のプロジェクトの中のファイルには使えない
    });
    add("file.save", core::tr("保存"), {}, [this] { if (auto* d = editor_->activeFileTab()) editor_->save(d); }, Group::File, fileTab);
    add("file.saveAs", core::tr("名前を付けて保存…"), {}, [this] { saveFileAs(); }, Group::File, fileTab);
    add("file.saveAll", core::tr("すべて保存"), {"Ctrl+S"}, [this] { editor_->saveAll(); }, Group::File, document);
    add("file.revert", core::tr("ファイルを元に戻す"), {}, [this] { if (auto* d = editor_->activeFileTab()) editor_->revert(d); }, Group::File, fileTab);
    add("file.close", core::tr("エディターを閉じる"), {"Ctrl+F4"}, [this] { editor_->closeTab(); }, Group::File, [this] { return editor_->tabCount() > 0; });
    add("app.closeFolder", core::tr("フォルダーを閉じる"), {}, [this] { relaunch({}); }, Group::File, folder);
    const auto tabs = [this] { return editor_->tabCount() > 1; };
    const auto moveTab = [this](int delta) {
        if (panel_->focused()) panel_->step(delta);
        else editor_->moveTab(delta);
    };
    const auto canMove = [this] { return editor_->tabCount() > 1 || panel_->focused(); };
    add("tab.next", core::tr("次のエディターを開く"), {"Alt+Right"}, [moveTab] { moveTab(1); }, Group::Go, canMove);
    add("tab.prev", core::tr("前のエディターを開く"), {"Alt+Left"}, [moveTab] { moveTab(-1); }, Group::Go, canMove);
    add("tab.last", core::tr("最近使用したエディターのうち前のエディターを開く"), {"Ctrl+Tab"}, [this] { editor_->lastTab(); }, Group::Go, tabs);
    add("go.back", core::tr("前に戻る"), {"Ctrl+Alt+Left"}, [this] { editor_->go(-1); }, Group::Go, [this] { return editor_->canGo(-1); });
    add("go.forward", core::tr("次に進む"), {"Ctrl+Alt+Right"}, [this] { editor_->go(1); }, Group::Go, [this] { return editor_->canGo(1); });

    add("edit.undo", core::tr("元に戻す"), {"Ctrl+Z"}, [this] {
            editor_->run(EditCommand::Undo);
            focusEditor();
        }, Group::Edit, [this] { return editor_->canUndo(); }, false, Focus::Editor);
    add("edit.redo", core::tr("やり直す"), {"Ctrl+Shift+Z"}, [this] {
            editor_->run(EditCommand::Redo);
            focusEditor();
        }, Group::Edit, [this] { return editor_->canRedo(); }, false, Focus::Editor);
    add("edit.find", core::tr("ファイル内を検索"), {"Ctrl+F"}, [this] { editor_->showFind(false); }, Group::Edit, document);
    add("edit.replace", core::tr("置換"), {"Ctrl+R"}, [this] { editor_->showFind(true); }, Group::Edit, document);
    edit("edit.findNext", core::tr("次の一致項目"), {"F3"}, EditCommand::FindNext, Focus::Other);
    edit("edit.findPrev", core::tr("前の一致項目"), {"Shift+F3"}, EditCommand::FindPrev, Focus::Other);
    edit("edit.duplicate", core::tr("選択範囲を複製"), {"Ctrl+D"}, EditCommand::Duplicate);
    edit("edit.deleteLine", core::tr("行の削除"), {"Ctrl+Y"}, EditCommand::DeleteLine);
    edit("edit.comment", core::tr("行コメントの切り替え"), {"Ctrl+Slash"}, EditCommand::Comment);
    edit("edit.lineUp", core::tr("行を上へ移動"), {"Alt+Shift+Up", "Ctrl+Shift+Up"}, EditCommand::LineUp);
    edit("edit.lineDown", core::tr("行を下へ移動"), {"Alt+Shift+Down", "Ctrl+Shift+Down"}, EditCommand::LineDown);
    edit("edit.expand", core::tr("選択範囲を拡張"), {"Ctrl+W"}, EditCommand::Expand);
    edit("edit.nextOccurrence", core::tr("選択範囲を次の一致項目に追加"), {"Alt+J"}, EditCommand::NextOccurrence);

    const auto showTree = [this] {
        if (activeLeft() == "files" && tree_->list().focused()) return focusEditor();
        showLeft("files", true);
    };
    const auto toggleTree = [this] {
        if (!activeLeft().empty()) hideLeft();
        else showLeft(!left_->current().empty() && left_->has(left_->current()) ? left_->current() : "files", false);
    };
    const auto togglePanel = [this] {
        if (panelOpen_ && !maximized_) {
            hidePanel();
        } else {
            const std::string id = !panel_->current().empty() && panel_->has(panel_->current()) ? panel_->current() : "problems";
            showPanel(id, true);
        }
    };
    const auto maximize = [this] {
        maximized_ = !maximized_;
        if (maximized_) panelMaximized_ = false;
        layout();
        if (maximized_) focusEditor();
    };
    const auto maximizePanel = [this] {
        if (!panelOpen_ || maximized_) {
            const std::string id = !panel_->current().empty() && panel_->has(panel_->current()) ? panel_->current() : "problems";
            panelOpen_ = true;
            maximized_ = false;
            panelMaximized_ = true;
            layout();
            panel_->select(id, true);
            syncBar();
            return;
        }
        panelMaximized_ = !panelMaximized_;
        layout();
    };
    const auto awayFromEditor = [this] {
        if (browser && browser->addressFocused()) return false;
        const std::string f = focusName();
        return !target_.root.empty() && (f == "tree" || f == "side" || f == "panel" || f == "terminal");
    };
    add("view.tree", core::tr("エクスプローラー"), {"Alt+1"}, showTree, Group::View, folder, true);
    add("view.toggleTree", core::tr("プライマリ サイド バーの表示/非表示を切り替える"), {}, toggleTree, Group::View, folder);
    add("view.editor", core::tr("エディターにフォーカス"), {"Esc"}, [this] { focusEditor(); }, Group::View, awayFromEditor);
    add("panel.toggle", core::tr("パネルの切り替え"), {"Ctrl+J"}, togglePanel, Group::View, folder, true);
    add("panel.maximize", core::tr("パネルの最大化の切り替え"), {}, maximizePanel, Group::View, folder, true);
    add("panel.hide", core::tr("パネルを非表示にする"), {"Shift+Esc"}, [this] { hidePanel(); }, Group::View, [this] { return panelOpen_; }, true);
    add("view.maximize", core::tr("エディターの最大化の切り替え"), {"Ctrl+Shift+F12"}, maximize, Group::View, folder);
    add("view.nextArea", core::tr("次の部分にフォーカス"), {"F6"}, [this] { nextArea(); }, Group::View, folder);
    add("view.typeHints", core::tr("インレイ ヒントの切り替え"), {}, [this] {
        const bool next = !editor_->hintsVisible();
        editor_->setHintsVisible(next);
        state_.set("typeHints", next);
        auto latest = loadState();
        latest.set("typeHints", next);
        saveState(latest);
    }, Group::View);
    add("view.language", core::tr("表示言語を変更…"), {}, [this] { configureLanguage(); }, Group::View);
    add("view.discord", core::tr("Discord に表示…"), {}, [this] { configureDiscord(); }, Group::View);

    const auto hasTabs = [this] { return editor_->tabCount() > 0; };
    const auto multiGroup = [this] { return editor_->groupCount() > 1; };
    using SplitDir = editor::SplitDirection;
    add("editor.splitRight", core::tr("エディターを右に分割"), {"Ctrl+\\"}, [this] { editor_->splitEditor(SplitDir::Right); }, Group::View, hasTabs);
    add("editor.splitDown", core::tr("エディターを下に分割"), {}, [this] { editor_->splitEditor(SplitDir::Down); }, Group::View, hasTabs);
    add("editor.moveRight", core::tr("エディターを右のグループに移動"), {}, [this] { editor_->moveTabToGroup(SplitDir::Right); }, Group::View, hasTabs);
    add("editor.moveLeft", core::tr("エディターを左のグループに移動"), {}, [this] { editor_->moveTabToGroup(SplitDir::Left); }, Group::View, multiGroup);
    add("editor.moveUp", core::tr("エディターを上のグループに移動"), {}, [this] { editor_->moveTabToGroup(SplitDir::Up); }, Group::View, multiGroup);
    add("editor.moveDown", core::tr("エディターを下のグループに移動"), {}, [this] { editor_->moveTabToGroup(SplitDir::Down); }, Group::View, hasTabs);
    add("editor.focusNextGroup", core::tr("次のエディター グループにフォーカスする"), {}, [this] { editor_->focusNextGroup(); }, Group::Go, multiGroup);
    add("editor.closeGroup", core::tr("エディター グループを閉じる"), {}, [this] { editor_->closeGroup(); }, Group::View, hasTabs);
    add("editor.evenGroups", core::tr("エディター グループ サイズのリセット"), {}, [this] { editor_->evenGroups(); }, Group::View, multiGroup);

    add("app.quit", core::tr("ウィンドウを閉じる"), {"Alt+F4"}, [this] { PostMessageW(hwnd_, WM_CLOSE, 0, 0); }, Group::File);
}

void MainWindow::pickFile() {
    struct Text {
        std::string name, path;
    };
    const auto list = std::make_shared<const std::vector<fs::path>>(files_ ? files_->files() : std::vector<fs::path>());
    const auto texts = std::make_shared<std::vector<Text>>();
    std::vector<ui::PickItem> items;
    items.reserve(list->size());
    texts->reserve(list->size());
    for (const auto& p : *list) {
        Text t{nameText(p), core::pathUtf8(p)};
        std::ranges::replace(t.path, '\\', '/');
        items.push_back({t.name, core::pathUtf8(p.parent_path()), {}, ui::Icon::None, ui::fileKindOf(p)});
        texts->push_back(std::move(t));
    }
    ui::PickOptions options;
    options.placeholder = list->empty() ? core::tr("ファイルを数えています…") : core::tr("ファイル名 (フォルダー名も使えます)");
    options.filter = [texts](const std::string& query) {
        std::string q = query;
        std::ranges::replace(q, '\\', '/');
        const bool path = q.find('/') != std::string::npos;
        return ranked(texts->size(), 200, [&](size_t i) {
            const Text& t = (*texts)[i];
            const int name = path ? -1 : ui::fuzzyScore(q, t.name);
            return name >= 0 ? name + 10000000 : ui::fuzzyScore(q, t.path);  // 名前で合うものを先に
        });
    };
    ui::pick(hwnd_, std::move(items), std::move(options), [this, list](int i) { editor_->open(target_.root / (*list)[static_cast<size_t>(i)]); });
}

void MainWindow::pickCommand() {
    std::vector<ui::PickItem> items;
    for (const auto& c : commands_.all()) {
        if (c.id == "app.commands" || c.hidden || (c.enabled && !c.enabled())) continue;
        items.push_back({c.title, c.id, c.keys.empty() ? "" : c.keys.front(), ui::Icon::None});
    }
    ui::PickOptions options;
    options.placeholder = core::tr("コマンド パレット");
    options.filter = [items](const std::string& query) {
        return ranked(items.size(), items.size(),
                      [&](size_t i) { return std::max(ui::fuzzyScore(query, items[i].text), ui::fuzzyScore(query, items[i].detail)); });
    };
    ui::pick(hwnd_, items, std::move(options), [this, items](int i) {
        // 候補のウィンドウが閉じて、フォーカスが元に戻ってから動かす
        post()([this, id = items[static_cast<size_t>(i)].detail] { commands_.run(id); });
    });
}

void MainWindow::pickRecentFile() {
    std::vector<ui::PickItem> items;
    std::vector<fs::path> list;
    for (const auto& p : editor_->recentFiles()) {
        if (editor_->active() && core::samePath(p, editor_->active()->path())) continue;
        const fs::path rel = p.parent_path().lexically_relative(target_.root);
        const bool inside = !rel.empty() && *rel.begin() != L"..";
        items.push_back({nameText(p), rel == L"." ? "" : core::pathUtf8(inside ? rel : p.parent_path()), {}, ui::Icon::None, ui::fileKindOf(p)});
        list.push_back(p);
    }
    ui::PickOptions options;
    options.placeholder = core::tr("最近使用したファイル");
    ui::pick(hwnd_, std::move(items), std::move(options), [this, list](int i) { editor_->open(list[static_cast<size_t>(i)]); });
}

void MainWindow::pickRecentFolder() {
    const auto latest = loadState();
    std::vector<ui::PickItem> items;
    std::vector<fs::path> list;
    std::error_code ec;
    for (const auto& p : recentProjects(latest)) {
        if (!target_.project.empty() && core::samePath(p, target_.project)) continue;
        if (!fs::exists(p, ec)) continue;
        const bool dir = fs::is_directory(p, ec);
        items.push_back({nameText(p), core::pathUtf8(p.parent_path()), {}, dir ? ui::Icon::Folder : ui::Icon::File});
        list.push_back(p);
    }
    ui::PickOptions options;
    options.placeholder = list.empty() ? core::tr("最近使用した項目はありません") : core::tr("最近使用した項目を開く");
    ui::pick(hwnd_, std::move(items), std::move(options), [this, list](int i) {
        post()([this, p = list[static_cast<size_t>(i)]] {
            if (welcome_) relaunch(p);
            else launchWindow(p);
        });
    });
}

void MainWindow::openFolderDialog() {
    const auto picked = pickFolderDialog(target_.root);
    if (!picked) return;
    relaunch(*picked);
}

void MainWindow::openFileDialog() {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM);
    if (!target_.root.empty()) {
        Microsoft::WRL::ComPtr<IShellItem> folderItem;
        if (SUCCEEDED(SHCreateItemFromParsingName(target_.root.c_str(), nullptr, IID_PPV_ARGS(&folderItem)))) {
            dialog->SetFolder(folderItem.Get());
        }
    }
    if (FAILED(dialog->Show(hwnd_))) return;  // 取り消し
    Microsoft::WRL::ComPtr<IShellItem> item;
    wchar_t* name = nullptr;
    if (FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) return;
    const fs::path path = name;
    CoTaskMemFree(name);
    if (target_.root.empty()) {
        relaunch(path);
    } else if (isUnderFolder(path, target_.root)) {
        editor_->open(path);
    } else {
        launchWindow(path);
    }
}

std::optional<fs::path> MainWindow::pickSaveFileDialog(const fs::path& initial) {
    if (nextTestSaveFile_) {
        auto picked = std::move(*nextTestSaveFile_);
        nextTestSaveFile_.reset();
        return picked;
    }
    Microsoft::WRL::ComPtr<IFileSaveDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return std::nullopt;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST);
    if (!initial.empty()) {
        if (!initial.parent_path().empty()) {
            Microsoft::WRL::ComPtr<IShellItem> folderItem;
            if (SUCCEEDED(SHCreateItemFromParsingName(initial.parent_path().c_str(), nullptr, IID_PPV_ARGS(&folderItem)))) {
                dialog->SetFolder(folderItem.Get());
            }
        }
        if (initial.has_filename()) dialog->SetFileName(initial.filename().c_str());
    }
    if (FAILED(dialog->Show(hwnd_))) return std::nullopt;
    Microsoft::WRL::ComPtr<IShellItem> item;
    wchar_t* name = nullptr;
    if (FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) return std::nullopt;
    const fs::path path = name;
    CoTaskMemFree(name);
    return path;
}

void MainWindow::saveFileAs() {
    editor::Document* d = editor_->activeFileTab();
    if (!d) return;
    const auto dst = pickSaveFileDialog(d->path());
    if (!dst) return;
    editor_->saveAs(d, *dst);
}

std::optional<fs::path> MainWindow::pickFolderDialog(const fs::path& initial) {
    if (nextTestFolder_) {
        auto picked = std::move(*nextTestFolder_);
        nextTestFolder_.reset();
        return picked;
    }
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return std::nullopt;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PICKFOLDERS);
    if (!initial.empty()) {
        Microsoft::WRL::ComPtr<IShellItem> folderItem;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr, IID_PPV_ARGS(&folderItem)))) {
            dialog->SetFolder(folderItem.Get());
        }
    }
    if (FAILED(dialog->Show(hwnd_))) return std::nullopt;
    Microsoft::WRL::ComPtr<IShellItem> item;
    wchar_t* name = nullptr;
    if (FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) return std::nullopt;
    const fs::path path = name;
    CoTaskMemFree(name);
    return path;
}

void MainWindow::newProject() {
    NewProjectHost host;
    host.owner = hwnd_;
    host.post = post();
    host.gitSearchEnv = project_ ? project_->environment() : core::currentEnvironment();
    host.pickParentFolder = [this](const fs::path& initial) { return pickFolderDialog(initial); };
    host.done = [this](NewProjectResult res) {
        if (quitting_) return;
        if (!res.ok) {
            if (welcome_) ui::confirm(hwnd_, core::tr("プロジェクトを作成できません"), res.error, {"OK"});
            else editor_->showNotice({"new-project", res.error, ui::theme::error, {}, nullptr});
            return;
        }
        if (!res.warning.empty()) {
            editor_->showNotice({"new-project", res.warning, ui::theme::warning, {}, nullptr});
        }
        auto latest = loadState();  // 自分で作ったフォルダーは聞かない
        addTrusted(latest, res.path);
        saveState(latest);
        if (welcome_) relaunch(res.path);
        else launchWindow(res.path);
    };
    startNewProject(std::move(host));
}

void MainWindow::saveTemplate() {
    if (target_.root.empty()) return;
    SaveTemplateHost host;
    host.owner = hwnd_;
    host.post = post();
    host.sourceDir = target_.root;
    host.gitSearchEnv = project_ ? project_->environment() : core::currentEnvironment();
    host.done = [this](SaveTemplateResult res) {
        if (quitting_) return;
        if (!res.ok) {
            editor_->showNotice({"save-template", res.error, ui::theme::error, {}, nullptr});
            return;
        }
        editor_->showNotice({"save-template", core::trf("テンプレート「{}」を保存しました", res.templateName), ui::theme::ok,
                             {{core::tr("フォルダーを開く"), [this, dir = res.templateDir] { openFolderInExplorer(hwnd_, dir); }}}, nullptr});
    };
    startSaveTemplate(std::move(host));
}

void MainWindow::goToLine() {
    const auto answer = ui::prompt(hwnd_, core::tr("行へ移動 (行 または 行:列)"), "");
    if (!answer || !editor_->active()) return;
    int line = 0, column = 1;
    const char* end = answer->data() + answer->size();
    const auto r = std::from_chars(answer->data(), end, line);
    if (r.ec != std::errc{} || line < 1) return;
    if (r.ptr != end && *r.ptr == ':') std::from_chars(r.ptr + 1, end, column);
    // 列は文字数で数える
    const std::string text = editor_->active()->lineText(line - 1);
    size_t at = 0;
    for (int i = 1; i < column && at < text.size(); ++i) {
        ++at;
        while (at < text.size() && (text[at] & 0xC0) == 0x80) ++at;
    }
    editor_->open(fs::path(editor_->active()->path()), line - 1, static_cast<int>(at));
}

void MainWindow::configureLanguage() {
    std::vector<ui::PickItem> items = {
        {"日本語", "ja", {}, ui::Icon::None},
        {"English", "en", {}, ui::Icon::None},
    };
    ui::PickOptions options;
    options.placeholder = core::tr("表示言語を選択");
    options.selected = core::language() == core::Lang::En ? 1 : 0;
    ui::pick(hwnd_, std::move(items), std::move(options), [this](int i) {
        const core::Lang chosen = i == 1 ? core::Lang::En : core::Lang::Ja;
        const char* code = core::languageCode(chosen);
        state_.set("language", code);
        auto latest = loadState();
        latest.set("language", code);
        saveState(latest);
        if (chosen == core::language()) return;
        post()([this] {
            if (ui::confirm(hwnd_, core::tr("表示言語を変更"), core::tr("再起動して表示言語を切り替えますか？"),
                            {core::tr("再起動"), core::tr("あとで")}) == 0) {
                relaunch(target_.project);
            }
        });
    });
}

void MainWindow::configureDiscord() {
    const auto mark = [this](DiscordMode m) -> std::string { return discordMode_ == m ? core::tr("現在") : ""; };
    std::vector<ui::PickItem> items = {
        {core::tr("オフ"), core::tr("Discord に表示しない"), mark(DiscordMode::Off), ui::Icon::None},
        {core::tr("アプリ名のみ"), core::tr("PrestoIDE を使用中のみ表示"), mark(DiscordMode::App), ui::Icon::None},
        {core::tr("プロジェクトとファイル名"), core::tr("フォルダー名と編集中のファイル名も表示"), mark(DiscordMode::Details), ui::Icon::None},
    };
    ui::PickOptions options;
    options.placeholder = core::tr("Discord に表示する内容を選択");
    options.selected = discordMode_ == DiscordMode::Off ? 0 : discordMode_ == DiscordMode::Details ? 2 : 1;
    ui::pick(hwnd_, std::move(items), std::move(options), [this](int i) {
        const DiscordMode chosen = i == 0 ? DiscordMode::Off : i == 2 ? DiscordMode::Details : DiscordMode::App;
        discordMode_ = chosen;
        const char* name = discordModeName(chosen);
        state_.set("discord", name);
        auto latest = loadState();
        latest.set("discord", name);
        saveState(latest);
        updateDiscord();
    });
}

void MainWindow::showAppMenu(POINT screen) {
    const auto items = toUiMenu(buildMenu(commands_), [this](std::string id) {
        // メニューが閉じてフォーカスが元に戻ってから動かす
        post()([this, id = std::move(id)] { commands_.run(id); });
    });
    ui::popupMenu(hwnd_, screen, items);
}

void MainWindow::editorMenu(POINT screen) {
    const HWND h = editor_->sciHwnd();
    const lsp::Range s = editor_->selection();
    const bool some = s.start.line != s.end.line || s.start.col != s.end.col;
    const auto send = [h](UINT m) { return [h, m] { SendMessageW(h, m, 0, 0); }; };
    std::vector<ui::MenuItem> items;
    const auto addGroup = [&](std::initializer_list<const char*> ids) {
        bool first = true;
        for (const char* id : ids) {
            const Command* c = commands_.find(id);
            if (!c) continue;
            if (std::exchange(first, false) && !items.empty()) items.push_back({"", {}});
            items.push_back({c->title + (c->keys.empty() ? "" : "\t" + c->keys.front()), [this, name = std::string(id)] { commands_.run(name); },
                             !c->enabled || c->enabled()});
        }
    };
    addGroup({"edit.undo", "edit.redo"});
    if (!items.empty()) items.push_back({"", {}});
    items.push_back({core::tr("切り取り"), send(WM_CUT), some});
    items.push_back({core::tr("コピー"), send(WM_COPY), some});
    items.push_back({core::tr("貼り付け"), send(WM_PASTE)});
    addGroup({"edit.find", "edit.comment", "code.format"});
    addGroup({"code.definition", "search.references", "code.rename", "code.fix", "code.switchHeader"});
    addGroup({"debug.toggleBreakpoint", "debug.runToCursor"});
    if (const auto* d = editor_->active(); d && isMarkdownPath(d->path())) addGroup({"markdown.preview"});
    if (const Command* c = commands_.find("preview.open"); c && !c->hidden && (!c->enabled || c->enabled())) addGroup({"preview.open"});
    ui::popupMenu(hwnd_, screen, items);
}

}  // namespace app
