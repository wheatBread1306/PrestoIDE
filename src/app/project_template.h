// プロジェクト テンプレートのコア処理 (UI なし):
// 同梱プリセット、{{name}} 展開・逆変換、自前テンプレートの読み込み・展開・保存
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/process.h"

namespace app {

inline constexpr size_t kMaxTemplateFiles = 20000;
inline constexpr uint64_t kMaxTemplateBytes = 200ULL * 1024 * 1024;
inline constexpr size_t kTextCheckBytes = 8192;

struct ProjectFile {
    std::string path;     // 相対パス (区切りは '/')。{{name}} をプロジェクト名に置き換える
    std::string content;  // 本文。{{name}} をプロジェクト名に置き換える
};

struct ProjectPreset {
    std::string id;
    std::string name;
    std::string description;
    std::vector<ProjectFile> files;
};

struct UserTemplate {
    std::string name;
    std::string description;
    std::filesystem::path dir;
};

struct SaveTemplateEntry {
    std::filesystem::path sourcePath;  // 元の絶対パス
    std::string templateRelPath;       // 保存先の相対パス (区切りは '/'、{{name}} 変換済み)
    bool isText = false;
    bool pathReplaced = false;
    bool contentReplaced = false;
};

struct SaveTemplatePlan {
    bool ok = false;
    std::string error;
    std::filesystem::path sourceDir;
    std::string sourceName;
    std::vector<SaveTemplateEntry> files;
    size_t replaceFileCount = 0;  // パスか本文のどちらかで {{name}} に置き換わるファイル数
    uint64_t totalBytes = 0;
};

// 同梱プリセット (コンソール、Win32 GUI、WebAssembly)
const std::vector<ProjectPreset>& builtinPresets();

// CMake プロジェクト名として有効か。先頭は英字、残りは英数字と _ -。無効なら理由を返す
std::optional<std::string> validateProjectName(std::string_view name);

// テンプレート名 (Windows フォルダー名) として有効か。無効なら理由を返す
std::optional<std::string> validateTemplateName(std::string_view name);

// text 中の {{name}} をすべて projectName に置き換える
std::string expandTemplate(std::string_view text, std::string_view projectName);

// text 中の projectName を単語一致 (前後が ASCII 英数字と _ でない箇所) で {{name}} に置き換える
std::string templatizeWord(std::string_view text, std::string_view projectName, bool* replaced = nullptr);

// 先頭 8KB に NUL がなければ文字のファイルとみなす
bool isTextBytes(std::string_view bytes);

// プリセットの全ファイル (パスと本文の両方) の {{name}} を展開する
std::vector<ProjectFile> renderPreset(const ProjectPreset& preset, std::string_view projectName);

// 展開済みのファイルを destDir に書き出す。失敗したら false で error に理由
bool writeProjectFiles(const std::filesystem::path& destDir, const std::vector<ProjectFile>& files, std::string* error = nullptr);

// 自前テンプレートの置き場所: core::dataDir() / "templates"
std::filesystem::path userTemplatesDir();

// テンプレート フォルダー内の README.md から説明を読む (見出しを除いた最初の空でない行)。無ければ「自分のテンプレート」
std::string readTemplateDescription(const std::filesystem::path& templateDir);

// 自前テンプレートの一覧を返す
std::vector<UserTemplate> listUserTemplates(const std::filesystem::path& templatesRoot);
std::vector<UserTemplate> listUserTemplates();

// 自前テンプレートを destDir に展開する (.git は写さない、文字ファイルだけ本文の {{name}} を展開)
bool instantiateUserTemplate(const std::filesystem::path& templateDir, const std::filesystem::path& destDir, std::string_view projectName,
                             std::string* error = nullptr);

// 今のフォルダーをテンプレートとして保存する計画を作る (対象ファイル列挙、上限確認、置き換え件数の集計)
SaveTemplatePlan planSaveTemplate(const std::filesystem::path& sourceDir, const std::string& sourceName, const core::Environment& gitSearchEnv);

// 計画に従ってテンプレートを destTemplateDir に書き出す (既存があれば一時フォルダー経由で置き換える)
bool executeSaveTemplate(const SaveTemplatePlan& plan, const std::filesystem::path& destTemplateDir, std::string* error = nullptr);

}  // namespace app
