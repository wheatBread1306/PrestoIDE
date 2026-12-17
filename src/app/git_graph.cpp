#include "app/git_graph.h"

#include <algorithm>

namespace app {

void GitGraph::clear() {
    lanes_.clear();
    rows_.clear();
    nextColor_ = 0;
    maxColumns_ = 0;
}

int GitGraph::allocLane(int avoid) {
    for (size_t i = 0; i < lanes_.size(); ++i) {
        if (static_cast<int>(i) == avoid) continue;
        if (lanes_[i].hash.empty()) return static_cast<int>(i);
    }
    lanes_.push_back({});
    return static_cast<int>(lanes_.size() - 1);
}

void GitGraph::trimLanes() {
    while (!lanes_.empty() && lanes_.back().hash.empty()) lanes_.pop_back();
}

void GitGraph::append(const std::vector<GitCommit>& commits) {
    rows_.reserve(rows_.size() + commits.size());
    for (const GitCommit& c : commits) appendOne(c.hash, c.parents);
}

void GitGraph::appendOne(const std::string& hash, const std::vector<std::string>& parents) {
    GraphRow row;
    std::vector<int> matching;
    for (size_t i = 0; i < lanes_.size(); ++i) {
        if (!lanes_[i].hash.empty() && lanes_[i].hash == hash) matching.push_back(static_cast<int>(i));
    }

    int col = 0;
    int color = 0;
    if (!matching.empty()) {
        col = matching.front();
        color = lanes_[static_cast<size_t>(col)].color;
        for (const int m : matching) {
            row.in.push_back({m, col, lanes_[static_cast<size_t>(m)].color});
            lanes_[static_cast<size_t>(m)].hash.clear();
        }
    } else {
        col = allocLane();
        color = nextColor_++;
    }
    row.column = col;
    row.color = color;

    // この時点で残っているレーンは、このコミット以外の通り抜け候補
    std::vector<bool> activeOther(lanes_.size(), false);
    for (size_t i = 0; i < lanes_.size(); ++i) activeOther[i] = !lanes_[i].hash.empty();

    int shiftedFrom = -1;
    int shiftedColor = 0;
    std::vector<std::string> seenParents;
    seenParents.reserve(parents.size());
    for (size_t pIdx = 0; pIdx < parents.size(); ++pIdx) {
        const std::string& p = parents[pIdx];
        if (p.empty() || std::ranges::find(seenParents, p) != seenParents.end()) continue;
        seenParents.push_back(p);

        int existing = -1;
        for (size_t i = 0; i < lanes_.size(); ++i) {
            if (!lanes_[i].hash.empty() && lanes_[i].hash == p) {
                existing = static_cast<int>(i);
                break;
            }
        }

        if (seenParents.size() == 1) {  // 最初の親
            if (existing < 0) {
                lanes_[static_cast<size_t>(col)] = {p, color};
                row.out.push_back({col, col, color});
            } else if (existing > col) {
                // 本線を左のまま真っ直ぐ保つため、右の待機レーンを合流させて左へ移す
                shiftedFrom = existing;
                shiftedColor = lanes_[static_cast<size_t>(existing)].color;
                lanes_[static_cast<size_t>(existing)].hash.clear();
                lanes_[static_cast<size_t>(col)] = {p, color};
                row.out.push_back({col, col, color});
                row.out.push_back({shiftedFrom, col, shiftedColor});
            } else {
                row.out.push_back({col, existing, color});
            }
        } else {  // 2 番目以降の親 (マージ / octopus)
            if (existing >= 0) {
                row.out.push_back({col, existing, lanes_[static_cast<size_t>(existing)].color});
            } else {
                const int dst = allocLane(shiftedFrom);
                const int c = nextColor_++;
                lanes_[static_cast<size_t>(dst)] = {p, c};
                row.out.push_back({col, dst, c});
            }
        }
    }

    for (size_t i = 0; i < activeOther.size(); ++i) {
        if (!activeOther[i]) continue;
        const int idx = static_cast<int>(i);
        if (idx == shiftedFrom) {
            row.in.push_back({idx, idx, shiftedColor});
        } else {
            row.pass.push_back({idx, idx, lanes_[i].color});
        }
    }

    trimLanes();

    int cols = col + 1;
    for (const auto& e : row.pass) cols = std::max(cols, std::max(e.from, e.to) + 1);
    for (const auto& e : row.in) cols = std::max(cols, std::max(e.from, e.to) + 1);
    for (const auto& e : row.out) cols = std::max(cols, std::max(e.from, e.to) + 1);
    row.columns = cols;
    maxColumns_ = std::max(maxColumns_, cols);
    rows_.push_back(std::move(row));
}

}  // namespace app
