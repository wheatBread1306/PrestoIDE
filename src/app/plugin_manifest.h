// プラグイン定義 (plugin.json) の読み込み・検証とコマンド ID の組み立て
#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"
#include "editor/file_text.h"
#include "project/project.h"

namespace app {

struct PluginCommandDef {
    std::string id;     // 例: "show"
    std::string title;  // 例: "Hello を表示"
};

struct PluginTargetsDef {
    std::vector<std::string> when;     // フォルダー直下にあれば起動するファイル名。例 "package.json"
    std::vector<std::string> command;  // 置き換え前のコマンド行。command[0] がプログラム
};

struct PluginLspDef {
    std::vector<std::string> languages;   // 言語 ID。例 "typescript"
    std::vector<std::string> command;     // 置き換え前
    json::Value initializationOptions;    // なければ Null
};

struct PluginDebuggerDef {
    std::string type;                     // 例 "pwa-node"
    std::vector<std::string> languages;   // 言語 ID
    bool tcp = false;                     // "transport": "tcp"（既定 "stdio"）
    std::vector<std::string> command;     // 置き換え前
    json::Value launch;                   // launch / attach の引数の雛形（オブジェクト）。置き換え前
};

// "previews" の 1 項目。page は検証済みの絶対パス (プラグインのフォルダーの中の HTML)
struct PluginPreviewDef {
    std::string id;                      // 例 "diagram"
    std::string title, titleEn;          // コマンドの表示名。titleEn は英語表示のとき (空なら title)
    std::vector<std::string> languages;  // 言語 ID。空なら問わない
    std::vector<std::wstring> extensions;  // 小文字、"." 付き。空なら問わない (languages と両方は空にできない)
    std::vector<std::string> contains;   // 空でなければ、どれか 1 つが文書にあるときだけ
    std::filesystem::path page;
};

struct PluginManifest {
    std::string name;                  // 例: "hello"
    std::string title;                 // 例: "Hello プラグイン"
    std::filesystem::path dir;         // plugin.json があるフォルダー
    std::filesystem::path manifest;    // plugin.json のパス
    std::filesystem::path exe;         // 解決済みの exe 絶対パス
    std::vector<std::wstring> args;    // 起動引数
    std::vector<PluginCommandDef> commands;
    std::vector<editor::LanguageSpec> languages;
    std::optional<PluginTargetsDef> targets;
    std::vector<PluginLspDef> languageServers;
    std::vector<PluginDebuggerDef> debuggers;
    std::vector<PluginPreviewDef> previews;
    std::vector<project::Problem> warnings;  // 無視した項目 (プラグインの残りは使う)
};

struct PluginLoadResult {
    std::vector<PluginManifest> plugins;
    std::vector<project::Problem> problems;
};

// この文書にプレビューを使えるか。text は contains があるときだけ呼ぶ
bool previewApplies(const PluginPreviewDef& def, const std::filesystem::path& path, std::string_view languageId,
                    const std::function<std::string()>& text);

// 利用者のプラグイン置き場: core::dataDir() / "plugins"
std::filesystem::path pluginsDir();

// 同梱プラグインの置き場: core::exeDir() / "plugins"
std::filesystem::path bundledPluginsDir();

// プラグインのコマンド ID ("plugin.<name>.<cmdId>") を組み立てる
std::string pluginCommandId(std::string_view pluginName, std::string_view commandId);

// プラグインのコマンド表示名 ("<title>: <cmdTitle>") を組み立てる
std::string pluginCommandTitle(std::string_view pluginTitle, std::string_view commandTitle);

// 単一の plugin.json を読んで検証する。失敗時は nullopt を返し problem に理由と直し方を入れる
std::optional<PluginManifest> loadPluginManifest(const std::filesystem::path& manifestPath, project::Problem* problem = nullptr);

// pluginsDir 配下の <フォルダー>/plugin.json をすべて読み込む (exe は起動しない)
PluginLoadResult loadPlugins(const std::filesystem::path& pluginsRoot);

// 利用者の置き場と同梱の置き場から読み込む (同じ name は利用者側を優先し、同梱側は黙って捨てる)
PluginLoadResult loadPlugins(const std::filesystem::path& userRoot, const std::filesystem::path& bundledRoot);

// 新しいプラグインのひな形ファイルを生成する (sdk/presto_plugin.h の中身は呼び出し側から渡す)
bool createPluginScaffold(const std::filesystem::path& destDir, std::string_view pluginName, std::string_view sdkHeaderContent,
                          std::string* error = nullptr);

}  // namespace app
