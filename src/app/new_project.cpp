#include "app/new_project.h"

#include <shellapi.h>
#include <shlobj.h>

#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "app/session_store.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "ui/controls.h"

namespace app {

namespace fs = std::filesystem;

namespace {

bool isExistingDir(const fs::path& p) {
    std::error_code ec;
    return !p.empty() && fs::is_directory(p, ec);
}

fs::path documentsDir() {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &raw)) || !raw) return {};
    fs::path p = raw;
    CoTaskMemFree(raw);
    return p;
}

ui::Icon presetIcon(std::string_view id) {
    if (id == "console") return ui::Icon::Terminal;
    if (id == "wasm") return ui::Icon::Globe;
    return ui::Icon::Code;
}

std::optional<std::string> checkDestDir(const fs::path& dest) {
    std::error_code ec;
    if (!fs::exists(dest, ec)) return std::nullopt;
    if (!fs::is_directory(dest, ec)) return core::tr("同じ名前のファイルが既にあります");
    if (!fs::is_empty(dest, ec)) return core::tr("同じ名前の空でないフォルダーが既にあります");
    return std::nullopt;
}

std::string folderDisplayName(const fs::path& p) {
    return core::toUtf8(p.has_filename() ? p.filename().wstring() : p.wstring());
}

using TemplateSource = std::variant<ProjectPreset, UserTemplate>;

std::string sourceLabel(const TemplateSource& src) {
    if (const auto* preset = std::get_if<ProjectPreset>(&src)) return preset->name;
    return std::get<UserTemplate>(src).name;
}

void runCreateInBackground(TemplateSource source, fs::path dest, std::string name, bool withGit, core::Environment gitSearchEnv, core::Post post,
                           std::function<void(NewProjectResult)> done) {
    std::thread([source = std::move(source), dest = std::move(dest), name = std::move(name), withGit, gitSearchEnv = std::move(gitSearchEnv),
                 post = std::move(post), done = std::move(done)]() mutable {
        NewProjectResult res;
        res.path = dest;
        bool written = false;
        if (const auto* preset = std::get_if<ProjectPreset>(&source)) {
            const auto files = renderPreset(*preset, name);
            written = writeProjectFiles(dest, files, &res.error);
        } else {
            const auto& tmpl = std::get<UserTemplate>(source);
            written = instantiateUserTemplate(tmpl.dir, dest, name, &res.error);
        }
        if (!written) {
            res.ok = false;
            post([done = std::move(done), res = std::move(res)]() mutable {
                if (done) done(std::move(res));
            });
            return;
        }
        res.ok = true;
        if (withGit) {
            const fs::path gitExe = core::findOnPath(gitSearchEnv, L"git.exe");
            if (gitExe.empty()) {
                res.warning = core::tr("git が見つからないため、Git リポジトリの初期化を飛ばしました");
            } else {
                core::Environment env = core::currentEnvironment();
                for (const wchar_t* var : {L"GIT_DIR", L"GIT_WORK_TREE", L"GIT_INDEX_FILE", L"GIT_PREFIX"}) env.erase(var);
                env[L"GIT_TERMINAL_PROMPT"] = L"0";
                core::ProcessOptions opts;
                opts.exe = gitExe;
                opts.cwd = dest;
                opts.env = &env;
                opts.args = {L"init"};
                const core::RunResult r = core::run(opts, 30000);
                if (!r.started || r.timedOut || r.exitCode != 0) {
                    res.warning = core::tr("git init に失敗しました");
                }
            }
        }
        post([done = std::move(done), res = std::move(res)]() mutable {
            if (done) done(std::move(res));
        });
    }).detach();
}

}  // namespace

fs::path defaultProjectParent(const json::Value& state) {
    if (const std::string saved = state["newProjectParent"].str(); !saved.empty()) {
        const fs::path p = core::pathFromUtf8(saved);
        if (isExistingDir(p)) return p;
    }
    for (const auto& recent : recentProjects(state)) {
        const fs::path parent = recent.parent_path();
        if (isExistingDir(parent)) return parent;
    }
    if (const fs::path docs = documentsDir(); isExistingDir(docs)) return docs;
    return {};
}

void openFolderInExplorer(HWND owner, const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    ShellExecuteW(owner, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void startNewProject(NewProjectHost host) {
    const auto& presets = builtinPresets();
    const auto userTemplates = listUserTemplates();

    std::vector<TemplateSource> sources;
    sources.reserve(presets.size() + userTemplates.size());
    std::vector<ui::PickItem> items;
    items.reserve(presets.size() + userTemplates.size() + 1);

    for (const auto& p : presets) {
        sources.emplace_back(p);
        items.push_back({p.name, p.description, {}, presetIcon(p.id)});
    }
    for (const auto& t : userTemplates) {
        sources.emplace_back(t);
        items.push_back({t.name, t.description, {}, ui::Icon::Folder});
    }
    const int openFolderIndex = static_cast<int>(items.size());
    items.push_back({core::tr("テンプレートのフォルダーを開く…"), core::tr("templates フォルダーをエクスプローラーで開く"), {}, ui::Icon::FolderOpen});

    ui::PickOptions opts;
    opts.placeholder = core::tr("新しいプロジェクトの種類を選択");
    ui::pick(host.owner, std::move(items), std::move(opts),
             [host = std::move(host), sources = std::move(sources), openFolderIndex](int index) mutable {
                 if (index == openFolderIndex) {
                     const core::Post post = host.post;
                     const HWND owner = host.owner;
                     post([owner] { openFolderInExplorer(owner, userTemplatesDir()); });
                     return;
                 }
                 if (index < 0 || static_cast<size_t>(index) >= sources.size()) return;
                 TemplateSource source = std::move(sources[static_cast<size_t>(index)]);
                 const core::Post post = host.post;
                 post([host = std::move(host), source = std::move(source)]() mutable {
                     const json::Value state = loadState();
                     const fs::path initial = defaultProjectParent(state);
                     const auto parent = host.pickParentFolder ? host.pickParentFolder(initial) : std::nullopt;
                     if (!parent || parent->empty()) return;

                     // 選んだ親フォルダーを覚える
                     auto latest = loadState();
                     latest.set("newProjectParent", core::pathUtf8(*parent));
                     saveState(latest);

                     // プロジェクト名を入力・検証
                     std::string name;
                     std::string title = core::tr("プロジェクト名 (先頭は英字、英数字と _ -)");
                     fs::path dest;
                     for (;;) {
                         const auto answer = ui::prompt(host.owner, title, name);
                         if (!answer) return;
                         name = *answer;
                         if (const auto err = validateProjectName(name)) {
                             title = core::trf("プロジェクト名 — {}", *err);
                             continue;
                         }
                         dest = (*parent / core::pathFromUtf8(name)).lexically_normal();
                         if (const auto err = checkDestDir(dest)) {
                             title = core::trf("プロジェクト名 — {}", *err);
                             continue;
                         }
                         break;
                     }

                     // 確認
                     const std::string detail = core::trf("{} に「{}」を作ります", core::pathUtf8(dest), sourceLabel(source));
                     const int choice = ui::confirm(host.owner, core::tr("新しいプロジェクトを作成"), detail,
                                                    {core::tr("作成"), core::tr("Git なしで作成"), core::tr("キャンセル")});
                     if (choice != 0 && choice != 1) return;

                     runCreateInBackground(std::move(source), std::move(dest), std::move(name), choice == 0, std::move(host.gitSearchEnv),
                                           host.post, std::move(host.done));
                 });
             });
}

void startSaveTemplate(SaveTemplateHost host) {
    if (host.sourceDir.empty()) return;
    const std::string sourceName = folderDisplayName(host.sourceDir);
    const fs::path templatesRoot = userTemplatesDir();

    std::string templateName = sourceName;
    std::string title = core::tr("テンプレート名");
    for (;;) {
        const auto answer = ui::prompt(host.owner, title, templateName);
        if (!answer) return;
        templateName = *answer;
        if (const auto err = validateTemplateName(templateName)) {
            title = core::trf("テンプレート名 — {}", *err);
            continue;
        }
        break;
    }

    const fs::path destTemplateDir = templatesRoot / core::pathFromUtf8(templateName);
    std::error_code ec;
    if (fs::exists(destTemplateDir, ec)) {
        const int overwrite = ui::confirm(host.owner, core::tr("テンプレートを上書き"),
                                          core::trf("「{}」は既にあります。上書きしますか？", templateName),
                                          {core::tr("上書き"), core::tr("キャンセル")});
        if (overwrite != 0) return;
    }

    // 対象ファイルの収集と置き換え件数の集計を裏で行う
    std::thread([host = std::move(host), sourceName, templateName = std::move(templateName), destTemplateDir = std::move(destTemplateDir)]() mutable {
        SaveTemplatePlan plan = planSaveTemplate(host.sourceDir, sourceName, host.gitSearchEnv);
        const core::Post post = host.post;
        post([host = std::move(host), plan = std::move(plan), sourceName = std::move(sourceName), templateName = std::move(templateName),
              destTemplateDir = std::move(destTemplateDir)]() mutable {
            if (!IsWindow(host.owner)) return;
            if (!plan.ok) {
                if (host.done) host.done({false, templateName, destTemplateDir, plan.error});
                return;
            }
            const std::string detail = core::trf("「{}」として {} 個のファイルを保存します。\n{} 個のファイルで「{}」を {{{{name}}}} に置き換えます",
                                                 templateName, plan.files.size(), plan.replaceFileCount, sourceName);
            const int choice = ui::confirm(host.owner, core::tr("テンプレートとして保存"), detail, {core::tr("保存"), core::tr("キャンセル")});
            if (choice != 0) return;

            std::thread([plan = std::move(plan), templateName = std::move(templateName), destTemplateDir = std::move(destTemplateDir),
                         post = host.post, done = std::move(host.done)]() mutable {
                SaveTemplateResult res;
                res.templateName = templateName;
                res.templateDir = destTemplateDir;
                res.ok = executeSaveTemplate(plan, destTemplateDir, &res.error);
                post([done = std::move(done), res = std::move(res)]() mutable {
                    if (done) done(std::move(res));
                });
            }).detach();
        });
    }).detach();
}

}  // namespace app
