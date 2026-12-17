// コミットの親子関係だけから履歴グラフの列・線・色番号を計算する (500 件ずつの継ぎ足しに対応)
#pragma once
#include <string>
#include <vector>

#include "app/git_core.h"

namespace app {

// グラフの 1 本の線
struct GraphEdge {
    int from = 0;   // 上側の列 (out では点の列、in では上端の列)
    int to = 0;     // 下側の列 (in では点の列、out では下端の列)
    int color = 0;  // 色番号 (描画側で theme::gitGraph の剰余を取る)
};

struct GraphRow {
    int column = 0;               // コミットの点の列
    int color = 0;                // 点の色番号
    int columns = 1;              // この行で使う列の数
    std::vector<GraphEdge> pass;  // 上端から下端まで通り抜ける線
    std::vector<GraphEdge> in;    // 上端から中央 (点や合流) へ入る線
    std::vector<GraphEdge> out;   // 中央 (点や合流) から下端へ出る線
};

class GitGraph {
public:
    void clear();
    void append(const std::vector<GitCommit>& commits);
    void appendOne(const std::string& hash, const std::vector<std::string>& parents);

    const std::vector<GraphRow>& rows() const { return rows_; }
    int maxColumns() const { return maxColumns_; }

private:
    struct Lane {
        std::string hash;
        int color = 0;
    };
    int allocLane(int avoid = -1);
    void trimLanes();

    std::vector<Lane> lanes_;
    std::vector<GraphRow> rows_;
    int nextColor_ = 0;
    int maxColumns_ = 0;
};

}  // namespace app
