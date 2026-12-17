// feature_ai が他の機能 (プラグイン・エージェント等) に見せる窓口
#pragma once
#include <filesystem>
#include <vector>

namespace mcp {
class Server;
}

namespace app {

class AiService {
public:
    virtual ~AiService() = default;
    // IDE 連携の MCP ツール一式を server に登録する
    virtual void registerIdeTools(mcp::Server& server) = 0;
    // lock ファイルと getWorkspaceFolders に含める追加フォルダー (worktree 等) を設定する
    virtual void setExtraWorkspaceFolders(std::vector<std::filesystem::path> folders) = 0;
};

}  // namespace app
