// エディターグループの分割配置を表す純粋な木 (ウィンドウに依存しない)
#pragma once
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "core/json.h"

namespace editor {

enum class SplitDir { Horizontal, Vertical };  // Horizontal: 横並び (左右)、Vertical: 縦並び (上下)
enum class Direction { Left, Right, Up, Down };

struct SplitRect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct Sash {
    std::vector<size_t> path;  // 根から節までの子の番号の並び
    size_t index = 0;          // children[index] と children[index + 1] の間
    SplitDir dir = SplitDir::Horizontal;
    SplitRect rect;
};

class SplitTree {
public:
    static constexpr float kMinWidth = 160.0f;
    static constexpr float kMinHeight = 100.0f;

    explicit SplitTree(int initialLeaf = 1);

    int count() const;
    bool contains(int leaf) const;
    std::vector<int> leaves() const;  // 左から右、上から下の順

    // 葉の矩形と、しきい (sash) の矩形一覧
    std::vector<std::pair<int, SplitRect>> layout(const SplitRect& bounds, float sashSize) const;
    std::vector<Sash> sashes(const SplitRect& bounds, float sashSize) const;

    // しきいを delta (横並びなら X、縦並びなら Y) だけ動かす。最小幅/高を守る
    bool moveSash(const Sash& sash, float delta, const SplitRect& bounds, float sashSize,
                  float minWidth = kMinWidth, float minHeight = kMinHeight);

    // targetLeaf の dir 側に newLeaf を入れる。親が同じ向きなら兄弟にし、元の葉の場所を半分ずつにする
    bool split(int targetLeaf, Direction dir, int newLeaf);

    // 葉を消す。子が 1 つになった節は潰す。最後の 1 枚は消さない
    bool remove(int leaf);

    // すべての節の比率を均等にする
    void equalize();

    // 画面上の位置から 4 方向の隣の葉を探す
    std::optional<int> neighbor(int leaf, Direction dir, const SplitRect& bounds, float sashSize) const;

    json::Value toJson() const;
    static std::optional<SplitTree> fromJson(const json::Value& v, int* maxIdOut = nullptr);

private:
    struct Node {
        int leaf = 0;  // > 0 なら葉、0 なら節
        SplitDir dir = SplitDir::Horizontal;
        std::vector<Node> children;
        std::vector<float> ratios;
        bool isLeaf() const { return leaf > 0; }
    };

    static void collectLeaves(const Node& n, std::vector<int>& out);
    static void computeLayout(const Node& n, const SplitRect& r, float sashSize,
                              std::vector<std::pair<int, SplitRect>>& out);
    static void computeSashes(const Node& n, const SplitRect& r, float sashSize,
                              std::vector<size_t>& path, std::vector<Sash>& out);
    static float minExtent(const Node& n, SplitDir axis, float sashSize, float minWidth, float minHeight);
    static void normalizeRatios(std::vector<float>& ratios);
    static bool splitNode(Node& n, int targetLeaf, Direction dir, int newLeaf);
    static bool removeNode(Node& n, int leaf);
    static void flattenNode(Node& n);
    static void equalizeNode(Node& n);
    static json::Value nodeToJson(const Node& n);
    static std::optional<Node> nodeFromJson(const json::Value& v, int depth, std::vector<int>& seen);

    Node root_;
};

}  // namespace editor
