// AI 連携 (feature_ai.cpp) のうち、ウィンドウに依存しない純粋な処理 (tests/ui_ai_test.cpp で単体テストする)
#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/json.h"
#include "core/process.h"

namespace app {

// UTF-8 の行テキスト内で、バイト列位置と UTF-16 の code unit 位置 (LSP / MCP の character) を相互変換する
int byteColToUtf16(std::string_view line, int byteCol);
int utf16ColToByte(std::string_view line, int utf16Col);

// 拡張子から LSP / VS Code 互換の languageId を返す
std::string languageIdForPath(const std::filesystem::path& path);

// 区切り 2 つで始まる (UNC、\\?\、\\.\) か \??\ で始まるパス。触るだけで資格情報が相手のサーバーに送られることがある
bool isNetworkOrDevicePath(std::wstring_view path);

// file がいずれかのフォルダー (そのものを含む) の中か。文字列だけで比べる (大文字小文字は無視、区切りの単位で一致)
bool isInsideFolders(const std::filesystem::path& file, const std::vector<std::filesystem::path>& folders);

// パスの 1 要素を、リンクをたどらずに調べた結果
struct PathProbe {
    enum class Kind { Plain, Link, Missing, Unknown };
    Kind kind = Kind::Plain;
    std::wstring target;    // Link: 行き先 (置き換え名)
    bool relative = false;  // Link: 行き先が相対
};

struct LinkProbe {
    std::function<PathProbe(const std::wstring& path)> read;
    std::function<std::wstring(const std::wstring& drive)> dosDevice;  // "X:" の割り当て先 (subst は \??\ で始まる)
};
const LinkProbe& systemLinkProbe();

// full (フルパス) の途中のリンクを、行き先を読んで順に調べる。folders の外のネットワークやデバイスを指すもの、
// 調べられないもの、たどりきれないものがあれば false。ネットワークのパスは folders の中でなければ触らない
bool linksStayInside(const std::filesystem::path& full, const std::vector<std::filesystem::path>& folders,
                     const LinkProbe& probe = systemLinkProbe());

// MCP ツールの引数のパスを絶対パスにする。raw が空なら空のパス。
// fromAi のときは、folders の外を指すネットワークやデバイスのパスを nullopt で断る。canonicalize を呼ぶ前に調べ、
// リンクは canonicalize (たどってしまう) の前に linksStayInside で調べ、解決した結果 (ネットワークドライブ) も調べ直す
std::optional<std::filesystem::path> resolveToolPath(
    std::string_view raw, const std::filesystem::path& root, const std::vector<std::filesystem::path>& folders,
    bool fromAi, const std::function<std::filesystem::path(const std::filesystem::path&)>& canonicalize,
    const LinkProbe& probe = systemLinkProbe());

// MCP 通知の params を組み立てる (位置はすべて 0 始まり、character は UTF-16)
json::Value makeSelectionChangedParams(const std::filesystem::path& filePath, std::string_view text, int startLine,
                                       int startChar, int endLine, int endChar, bool isEmpty);
json::Value makeAtMentionedParams(const std::filesystem::path& filePath, std::optional<int> lineStart,
                                  std::optional<int> lineEnd);

// CLI ツールへの MCP 登録コマンドの組み立て結果
struct AiRegisterCommand {
    std::string toolId;       // "claude", "codex", "agy"
    std::string displayName;  // "Claude Code", "Codex CLI", "Gemini CLI", "Antigravity CLI"
    std::filesystem::path exe;
    std::filesystem::path toolDir;  // 道具のあるフォルダー。ここをカレントディレクトリにして実行する
    std::vector<std::wstring> args;
    std::wstring rawArgs;        // .cmd / .bat を cmd /c で実行するときに使用
    std::string displayCommand;  // 確認画面に見せるコマンド行 (UTF-8)
};

// PATH 上から登録対象の AI CLI ツール (.exe / .cmd) を探す
struct DetectedAiTool {
    std::string id;
    std::string displayName;
    std::filesystem::path path;
};

std::vector<DetectedAiTool> detectAiTools(const core::Environment& env);

// 指定ツールの MCP 登録コマンド行を組み立てる。未知の toolId なら nullopt
std::optional<AiRegisterCommand> buildAiRegisterCommand(std::string_view toolId, const std::filesystem::path& toolPath,
                                                        const std::filesystem::path& prestoExe,
                                                        const std::filesystem::path& cmdExe = {});

// 登録コマンドの失敗出力が「既に登録済み」かどうかを判定する
bool isAlreadyRegisteredOutput(std::string_view output);

}  // namespace app
