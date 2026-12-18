#include "app/command_menu.h"

#include <algorithm>
#include <array>
#include <span>

#include "core/i18n.h"

namespace app {

namespace {

std::string formatLabel(const Command& c) {
    return c.keys.empty() ? c.title : c.title + "\t" + c.keys.front();
}

bool isEnabled(const Command& c) { return !c.enabled || c.enabled(); }

// 関連するものを近くに並べ、空文字で区切り線を入れる。ここに無いコマンドは末尾に足す
std::span<const char* const> preferredOrder(Group g) {
    static constexpr const char* kFile[] = {
        "file.new", "file.newFolder", "app.newWindow", "project.new", "project.saveTemplate", "",
        "app.openFileDialog", "app.open", "app.openRecent", "app.openFile", "",
        "file.save", "file.saveAs", "file.saveAll", "",
        "file.revert", "file.close", "app.closeFolder", "app.quit",
    };
    static constexpr const char* kEdit[] = {
        "edit.undo", "edit.redo", "",
        "edit.find", "edit.replace", "edit.findNext", "edit.findPrev", "",
        "search.files", "search.case", "search.word", "search.regex", "",
        "edit.duplicate", "edit.deleteLine", "edit.comment", "edit.lineUp", "edit.lineDown", "",
        "edit.expand", "edit.nextOccurrence",
    };
    static constexpr const char* kGo[] = {
        "go.file", "go.recent", "go.line", "",
        "go.back", "go.forward", "",
        "code.definition", "code.switchHeader", "code.nextProblem", "code.prevProblem", "",
        "tab.prev", "tab.next", "tab.last", "editor.focusNextGroup",
    };
    static constexpr const char* kCode[] = {
        "code.complete", "code.signature", "code.hover", "",
        "code.fix", "code.format", "",
        "code.rename", "code.undoRename", "search.references",
    };
    static constexpr const char* kView[] = {
        "view.tree", "view.toggleTree", "asm.toggle", "markdown.preview", "shader.preview", "browser.toggle", "browser.reload", "",
        "panel.toggle", "panel.problems", "panel.cmake", "panel.build", "panel.run", "panel.debug", "panel.search", "",
        "terminal.focus", "terminal.new", "terminal.close", "",
        "view.typeHints", "view.language", "view.discord", "",
        "editor.splitRight", "editor.splitDown", "editor.moveRight", "editor.moveLeft", "editor.moveUp", "editor.moveDown",
        "editor.evenGroups", "editor.closeGroup", "",
        "view.editor", "view.nextArea", "view.maximize", "panel.maximize", "panel.hide",
    };
    static constexpr const char* kBuild[] = {
        "build.build", "build.run", "build.stop", "",
        "build.target", "build.config", "build.reconfigure", "",
        "build.clearCache", "build.removeFiles", "build.clearAppCache",
    };
    static constexpr const char* kDebug[] = {
        "debug.start", "debug.startFile", "debug.resume", "debug.pause", "",
        "debug.over", "debug.into", "debug.out", "debug.instructionOver", "debug.instructionInto", "",
        "debug.runToCursor", "debug.showExec", "",
        "debug.toggleBreakpoint", "debug.editCondition", "debug.watch",
    };
    static constexpr const char* kGit[] = {
        "panel.git", "git.commit", "git.amend", "git.push", "git.fetch", "git.pull", "git.discard", "git.stash", "git.stashApply", "git.branch", "git.createRemote", "git.history",
    };
    static constexpr const char* kAi[] = {
        "ai.mention", "", "ai.status", "ai.register", "",
        "agents.panel", "agents.new", "agents.history", "agents.diff", "agents.merge", "agents.broadcast", "agents.resume", "agents.openFolder", "agents.discard",
    };
    static constexpr const char* kPlugin[] = {
        "plugin.panel", "", "plugin.new", "plugin.openFolder", "plugin.reload", "plugin.stop", "plugin.output",
    };
    switch (g) {
        case Group::File: return kFile;
        case Group::Edit: return kEdit;
        case Group::Go: return kGo;
        case Group::Code: return kCode;
        case Group::View: return kView;
        case Group::Build: return kBuild;
        case Group::Debug: return kDebug;
        case Group::Git: return kGit;
        case Group::Ai: return kAi;
        case Group::Plugin: return kPlugin;
        case Group::None: break;
    }
    return {};
}

}  // namespace

const char* groupName(Group g) {
    switch (g) {
        case Group::File: return core::tr("ファイル");
        case Group::Edit: return core::tr("編集");
        case Group::Go: return core::tr("移動");
        case Group::Code: return core::tr("コード");
        case Group::View: return core::tr("表示");
        case Group::Build: return core::tr("ビルド");
        case Group::Debug: return core::tr("デバッグ");
        case Group::Git: return core::tr("ソース管理");
        case Group::Ai: return "AI";
        case Group::Plugin: return core::tr("プラグイン");
        case Group::None: break;
    }
    return "";
}

std::vector<CommandMenuItem> buildMenu(const Commands& commands) {
    std::vector<CommandMenuItem> root;
    bool hasTop = false;
    if (const Command* c = commands.find("app.commands"); c && !c->hidden) {
        root.push_back({c->id, formatLabel(*c), isEnabled(*c), {}});
        hasTop = true;
    }

    static constexpr std::array kGroups = {
        Group::File, Group::Edit, Group::Go, Group::Code, Group::View, Group::Build, Group::Debug, Group::Git, Group::Ai, Group::Plugin,
    };
    bool separatedTop = false;
    for (const Group g : kGroups) {
        std::vector<const Command*> pool;
        for (const auto& c : commands.all()) {
            if (c.group == g && !c.hidden && c.id != "app.commands") pool.push_back(&c);
        }
        if (pool.empty()) continue;

        std::vector<bool> used(pool.size(), false);
        std::vector<CommandMenuItem> children;
        bool pendingSep = false;
        for (const char* id : preferredOrder(g)) {
            if (id[0] == '\0') {
                if (!children.empty()) pendingSep = true;
                continue;
            }
            for (size_t i = 0; i < pool.size(); ++i) {
                if (used[i] || pool[i]->id != id) continue;
                used[i] = true;
                if (pendingSep) {
                    children.push_back({"", "", true, {}});
                    pendingSep = false;
                }
                children.push_back({pool[i]->id, formatLabel(*pool[i]), isEnabled(*pool[i]), {}});
                break;
            }
        }
        bool separatedExtra = false;
        for (size_t i = 0; i < pool.size(); ++i) {
            if (used[i]) continue;
            if (!children.empty() && !separatedExtra) {
                children.push_back({"", "", true, {}});
                separatedExtra = true;
            }
            children.push_back({pool[i]->id, formatLabel(*pool[i]), isEnabled(*pool[i]), {}});
        }
        if (hasTop && !separatedTop) {
            root.push_back({"", "", true, {}});
            separatedTop = true;
        }
        root.push_back({"", groupName(g), true, std::move(children)});
    }
    return root;
}

std::vector<ui::MenuItem> toUiMenu(const std::vector<CommandMenuItem>& items, const std::function<void(std::string)>& onRun) {
    std::vector<ui::MenuItem> out;
    out.reserve(items.size());
    for (const auto& item : items) {
        ui::MenuItem m;
        m.text = item.text;
        m.enabled = item.enabled;
        if (!item.children.empty()) {
            m.children = toUiMenu(item.children, onRun);
        } else if (!item.id.empty() && onRun) {
            m.run = [onRun, id = item.id] { onRun(id); };
        }
        out.push_back(std::move(m));
    }
    return out;
}

}  // namespace app
