#include "app/tree_drop.h"

#include "core/text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

fs::path stripTrailingSep(const fs::path& p) {
    fs::path n = p.lexically_normal();
    if (!n.has_filename() && n.has_relative_path()) n = n.parent_path();
    return n;
}

}  // namespace

fs::path resolveTreeDropDir(const fs::path& root, const fs::path& rowPath, bool rowIsDir) {
    if (root.empty()) return {};
    if (rowPath.empty()) return root;
    if (rowIsDir) return rowPath;
    const fs::path parent = stripTrailingSep(rowPath).parent_path();
    return parent.empty() ? root : parent;
}

bool isSameOrDescendant(const fs::path& p, const fs::path& dir) {
    const std::wstring pk = core::pathKey(p);
    const std::wstring dk = core::pathKey(dir);
    if (pk.empty() || dk.empty()) return false;
    if (pk == dk) return true;
    if (pk.size() <= dk.size()) return false;
    if (pk.compare(0, dk.size(), dk) != 0) return false;
    // ドライブの根 (例 "C:\") は末尾が '\' なので、そのまま境界になる
    return dk.back() == L'\\' || pk[dk.size()] == L'\\';
}

TreeDropKind decideTreeDrop(const std::vector<fs::path>& paths, const fs::path& targetDir, bool fromTree, bool ctrl) {
    if (paths.empty() || targetDir.empty()) return TreeDropKind::None;
    const bool move = fromTree && !ctrl;
    for (const fs::path& src : paths) {
        if (src.empty()) return TreeDropKind::None;
        // 自分自身や子孫の中へは移動もコピーもできない
        if (isSameOrDescendant(targetDir, src)) return TreeDropKind::None;
        // 元の親と同じ場所への移動は意味がないので不可
        if (move && core::samePath(stripTrailingSep(src).parent_path(), targetDir)) return TreeDropKind::None;
    }
    return move ? TreeDropKind::Move : TreeDropKind::Copy;
}

std::optional<fs::path> remapMovedPath(const fs::path& docPath, const fs::path& from, const fs::path& to) {
    if (!isSameOrDescendant(docPath, from)) return std::nullopt;
    if (core::samePath(docPath, from)) return to;
    const std::wstring fromKey = core::pathKey(from);
    std::vector<fs::path> tail;
    fs::path cur = stripTrailingSep(docPath);
    while (!cur.empty()) {
        if (core::pathKey(cur) == fromKey) {
            fs::path result = to;
            for (auto it = tail.rbegin(); it != tail.rend(); ++it) result /= *it;
            return result;
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        tail.push_back(cur.filename());
        cur = parent;
    }
    return std::nullopt;
}

}  // namespace app
