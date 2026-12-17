// タブのドラッグ時の落とし先判定 (ウィンドウに依存しない純粋な計算)
#pragma once
#include <utility>
#include <vector>

#include "editor/split_tree.h"

namespace editor {

enum class DropZone { None, TabBar, Center, Left, Right, Up, Down };

struct DropGroupInfo {
    int id = 0;
    SplitRect rect;                                  // EditorArea クライアント座標 (DIP)
    float tabBarHeight = 0.0f;                       // タブ列の高さ (DIP)
    std::vector<std::pair<float, float>> tabSpans;   // 各タブの [x0, x1] (EditorArea 座標 DIP)
    float tabBarRightLimit = 0.0f;                   // 右端ボタンの左端 (EditorArea 座標 DIP)
    int tabCount = 0;
    int activeTabIndex = -1;
};

struct DropSource {
    int groupId = 0;
    int tabIndex = 0;
    bool isTool = false;
    bool copy = false;  // Ctrl 押下かつファイルタブ
};

struct DropResult {
    DropZone zone = DropZone::None;
    int groupId = 0;
    int insertIndex = 0;    // TabBar / Center のときの挿入位置
    SplitRect previewRect;  // 案内の重ねウィンドウの矩形 (EditorArea 座標 DIP)

    bool valid() const { return zone != DropZone::None; }
    bool operator==(const DropResult&) const = default;
};

const char* dropZoneName(DropZone z);
DropResult computeDropTarget(float x, float y, const std::vector<DropGroupInfo>& groups, const DropSource& src);

}  // namespace editor
