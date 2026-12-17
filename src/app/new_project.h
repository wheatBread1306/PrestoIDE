// 新しいプロジェクトの作成と、今のフォルダーのテンプレート保存 (UI の流れ)
#pragma once
#include <windows.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "app/project_template.h"
#include "core/json.h"
#include "core/post.h"
#include "core/process.h"

namespace app {

struct NewProjectResult {
    bool ok = false;
    std::filesystem::path path;
    std::string error;    // 作成に失敗した理由
    std::string warning;  // 作成はできたが git init ができなかった等の通知
};

struct NewProjectHost {
    HWND owner = nullptr;
    core::Post post;
    core::Environment gitSearchEnv;
    std::function<std::optional<std::filesystem::path>(const std::filesystem::path& initial)> pickParentFolder;
    std::function<void(NewProjectResult)> done;
};

struct SaveTemplateResult {
    bool ok = false;
    std::string templateName;
    std::filesystem::path templateDir;
    std::string error;
};

struct SaveTemplateHost {
    HWND owner = nullptr;
    core::Post post;
    std::filesystem::path sourceDir;
    core::Environment gitSearchEnv;
    std::function<void(SaveTemplateResult)> done;
};

// 親フォルダーの初期値: state.json の前回の親 -> 最近のプロジェクトの親 -> ドキュメント
std::filesystem::path defaultProjectParent(const json::Value& state);

// エクスプローラーでフォルダーを開く (無ければ作る)
void openFolderInExplorer(HWND owner, const std::filesystem::path& dir);

// プリセット/自前テンプレート選択 -> 親フォルダー選択 -> 名前入力 -> 確認 -> 裏で書き出しと git init
void startNewProject(NewProjectHost host);

// テンプレート名入力 -> (上書き確認) -> 裏で集計 -> 置き換え件数の確認 -> 裏で保存
void startSaveTemplate(SaveTemplateHost host);

}  // namespace app
