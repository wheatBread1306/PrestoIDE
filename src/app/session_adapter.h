// CLI エージェントの会話履歴を読み書き・分岐するためのアダプター (画面に依存しない)
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace app {

struct SessionSummary {
    std::string id;
    std::string title;
    int64_t updatedAt = 0;  // Unix epoch 秒
    std::string updatedText;
    int promptCount = 0;
};

struct SessionPrompt {
    std::string uuid;
    std::string text;       // 先頭 200 文字
    std::string timestamp;  // ISO 8601 など元の時刻文字列
};

struct SessionListResult {
    bool ok = false;
    std::vector<SessionSummary> sessions;  // 新しい順
    std::string error;
};

struct SessionPromptsResult {
    bool ok = false;
    std::vector<SessionPrompt> prompts;  // 時系列順 (根 -> 葉)
    std::string error;
};

struct SessionForkResult {
    bool ok = false;
    std::string newSessionId;
    std::filesystem::path newFilePath;
    std::string error;
};

class SessionAdapter {
public:
    virtual ~SessionAdapter() = default;

    virtual std::string toolId() const = 0;
    virtual SessionListResult listSessions(const std::filesystem::path& cwd) = 0;
    virtual SessionPromptsResult prompts(const std::string& sessionId) = 0;
    virtual SessionForkResult fork(const std::string& sessionId,
                                   const std::string& beforePromptUuid,
                                   const std::filesystem::path& newCwd) = 0;
    virtual std::string resumeCommand(const std::string& sessionId) const = 0;
};

// 作業フォルダーの絶対パスを Claude Code の projects 配下のフォルダー名へ変換する
// (ASCII 英数字以外を '-' に置換。大文字・小文字は保持)
std::string claudeProjectFolderName(const std::filesystem::path& cwd);

// Claude Code の projects ディレクトリ (%CLAUDE_CONFIG_DIR%\projects または %USERPROFILE%\.claude\projects)
std::filesystem::path claudeProjectsDir();

// UTF-8 文字列を最大 maxChars 文字 (コードポイント) で切り詰め、改行や連続空白を整える
std::string truncateSessionText(std::string_view utf8, size_t maxChars = 200);

// 会話 ID として使ってよい文字列か (英数字と '-' '_'、先頭は '-' でない、128 文字まで)。
// ID はファイル名になり、再開のコマンド行にも入る
inline bool isSafeSessionId(std::string_view id) {
    if (id.empty() || id.size() > 128 || id.front() == '-') return false;
    for (const char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    }
    return true;
}

// RFC 4122 UUID v4 を生成する (小文字ハイフン区切り)
std::string generateUuidV4();

class ClaudeSessionAdapter final : public SessionAdapter {
public:
    // projectsDirOverride が空でなければそれを使い、空なら毎回環境変数から解決する
    explicit ClaudeSessionAdapter(std::filesystem::path projectsDirOverride = {});

    std::string toolId() const override { return "claude"; }
    SessionListResult listSessions(const std::filesystem::path& cwd) override;
    SessionPromptsResult prompts(const std::string& sessionId) override;
    SessionForkResult fork(const std::string& sessionId,
                           const std::string& beforePromptUuid,
                           const std::filesystem::path& newCwd) override;
    std::string resumeCommand(const std::string& sessionId) const override;

private:
    std::filesystem::path resolveProjectsDir() const;
    std::filesystem::path findProjectDir(const std::filesystem::path& projectsRoot,
                                         const std::filesystem::path& cwd) const;
    std::filesystem::path locateSessionFile(const std::string& sessionId);

    std::filesystem::path projectsDirOverride_;
    std::mutex cacheMutex_;
    std::unordered_map<std::string, std::filesystem::path> sessionFileCache_;
};

// 道具 ID に対応するアダプターを作る。未対応なら nullptr
std::unique_ptr<SessionAdapter> createSessionAdapter(std::string_view toolId);
bool hasSessionAdapter(std::string_view toolId);

}  // namespace app
