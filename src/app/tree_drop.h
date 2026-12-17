// ツリーへのドラッグ＆ドロップの判定と、移動したフォルダー配下のパス付け替え (純粋な関数)
#pragma once
#include <filesystem>
#include <optional>
#include <vector>

namespace app {

enum class TreeDropKind { None, Copy, Move };

// ツリーの行から落とし先のフォルダーを決める。rowPath が空なら根、フォルダーなら自身、ファイルなら親
std::filesystem::path resolveTreeDropDir(const std::filesystem::path& root, const std::filesystem::path& rowPath, bool rowIsDir);

// p が dir 自身か、dir の配下 (子孫) か。大文字小文字と区切りを無視し、区切りの境界を見る
bool isSameOrDescendant(const std::filesystem::path& p, const std::filesystem::path& dir);

// ツリーへ paths を targetDir に落とすときの操作を決める
TreeDropKind decideTreeDrop(const std::vector<std::filesystem::path>& paths, const std::filesystem::path& targetDir, bool fromTree, bool ctrl);

// docPath が from 自身または配下なら、to 側へ付け替えたパスを返す。無関係なら nullopt
std::optional<std::filesystem::path> remapMovedPath(const std::filesystem::path& docPath,
                                                    const std::filesystem::path& from,
                                                    const std::filesystem::path& to);

}  // namespace app
