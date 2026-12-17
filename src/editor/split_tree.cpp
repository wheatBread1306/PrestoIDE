#include "editor/split_tree.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace editor {

namespace {

constexpr int kMaxDepth = 32;

SplitDir dirFor(Direction d) {
    return (d == Direction::Left || d == Direction::Right) ? SplitDir::Horizontal : SplitDir::Vertical;
}

bool isBefore(Direction d) { return d == Direction::Left || d == Direction::Up; }

bool finitePositive(double v) { return std::isfinite(v) && v > 0.0; }

}  // namespace

SplitTree::SplitTree(int initialLeaf) {
    root_.leaf = initialLeaf > 0 ? initialLeaf : 1;
}

int SplitTree::count() const {
    return static_cast<int>(leaves().size());
}

bool SplitTree::contains(int leaf) const {
    if (leaf <= 0) return false;
    const auto list = leaves();
    return std::ranges::find(list, leaf) != list.end();
}

std::vector<int> SplitTree::leaves() const {
    std::vector<int> out;
    collectLeaves(root_, out);
    return out;
}

void SplitTree::collectLeaves(const Node& n, std::vector<int>& out) {
    if (n.isLeaf()) {
        out.push_back(n.leaf);
        return;
    }
    for (const auto& c : n.children) collectLeaves(c, out);
}

void SplitTree::normalizeRatios(std::vector<float>& ratios) {
    if (ratios.empty()) return;
    float sum = 0.0f;
    for (float& r : ratios) {
        if (!std::isfinite(r) || r <= 0.0f) r = 0.0f;
        sum += r;
    }
    if (sum <= 0.0f) {
        const float each = 1.0f / static_cast<float>(ratios.size());
        for (float& r : ratios) r = each;
        return;
    }
    for (float& r : ratios) r /= sum;
}

std::vector<std::pair<int, SplitRect>> SplitTree::layout(const SplitRect& bounds, float sashSize) const {
    std::vector<std::pair<int, SplitRect>> out;
    computeLayout(root_, bounds, std::max(sashSize, 0.0f), out);
    return out;
}

void SplitTree::computeLayout(const Node& n, const SplitRect& r, float sashSize,
                              std::vector<std::pair<int, SplitRect>>& out) {
    if (n.isLeaf()) {
        out.emplace_back(n.leaf, r);
        return;
    }
    const size_t k = n.children.size();
    if (k == 0) return;
    const bool horiz = n.dir == SplitDir::Horizontal;
    const float totalSash = sashSize * static_cast<float>(k - 1);
    const float avail = std::max((horiz ? r.w : r.h) - totalSash, 0.0f);
    float pos = horiz ? r.x : r.y;
    for (size_t i = 0; i < k; ++i) {
        const bool last = (i + 1 == k);
        const float size = last ? std::max((horiz ? r.x + r.w : r.y + r.h) - pos, 0.0f) : avail * n.ratios[i];
        const SplitRect child = horiz ? SplitRect{pos, r.y, size, r.h} : SplitRect{r.x, pos, r.w, size};
        computeLayout(n.children[i], child, sashSize, out);
        pos += size + sashSize;
    }
}

std::vector<Sash> SplitTree::sashes(const SplitRect& bounds, float sashSize) const {
    std::vector<Sash> out;
    std::vector<size_t> path;
    computeSashes(root_, bounds, std::max(sashSize, 0.0f), path, out);
    return out;
}

void SplitTree::computeSashes(const Node& n, const SplitRect& r, float sashSize,
                              std::vector<size_t>& path, std::vector<Sash>& out) {
    if (n.isLeaf()) return;
    const size_t k = n.children.size();
    if (k < 2) return;
    const bool horiz = n.dir == SplitDir::Horizontal;
    const float totalSash = sashSize * static_cast<float>(k - 1);
    const float avail = std::max((horiz ? r.w : r.h) - totalSash, 0.0f);
    float pos = horiz ? r.x : r.y;
    for (size_t i = 0; i < k; ++i) {
        const bool last = (i + 1 == k);
        const float size = last ? std::max((horiz ? r.x + r.w : r.y + r.h) - pos, 0.0f) : avail * n.ratios[i];
        const SplitRect child = horiz ? SplitRect{pos, r.y, size, r.h} : SplitRect{r.x, pos, r.w, size};
        path.push_back(i);
        computeSashes(n.children[i], child, sashSize, path, out);
        path.pop_back();
        if (!last) {
            const SplitRect sr = horiz ? SplitRect{pos + size, r.y, sashSize, r.h} : SplitRect{r.x, pos + size, r.w, sashSize};
            out.push_back({path, i, n.dir, sr});
        }
        pos += size + sashSize;
    }
}

float SplitTree::minExtent(const Node& n, SplitDir axis, float sashSize, float minWidth, float minHeight) {
    if (n.isLeaf()) return axis == SplitDir::Horizontal ? minWidth : minHeight;
    if (n.children.empty()) return 0.0f;
    if (n.dir == axis) {
        float sum = sashSize * static_cast<float>(n.children.size() - 1);
        for (const auto& c : n.children) sum += minExtent(c, axis, sashSize, minWidth, minHeight);
        return sum;
    }
    float best = 0.0f;
    for (const auto& c : n.children) best = std::max(best, minExtent(c, axis, sashSize, minWidth, minHeight));
    return best;
}

bool SplitTree::moveSash(const Sash& sash, float delta, const SplitRect& bounds, float sashSize,
                         float minWidth, float minHeight) {
    if (!std::isfinite(delta) || delta == 0.0f) return false;
    const float gap = std::max(sashSize, 0.0f);
    Node* cur = &root_;
    SplitRect r = bounds;
    for (const size_t step : sash.path) {
        if (cur->isLeaf() || step >= cur->children.size()) return false;
        const bool horiz = cur->dir == SplitDir::Horizontal;
        const float totalSash = gap * static_cast<float>(cur->children.size() - 1);
        const float avail = std::max((horiz ? r.w : r.h) - totalSash, 0.0f);
        float pos = horiz ? r.x : r.y;
        for (size_t i = 0; i < step; ++i) pos += avail * cur->ratios[i] + gap;
        const bool last = (step + 1 == cur->children.size());
        const float size = last ? std::max((horiz ? r.x + r.w : r.y + r.h) - pos, 0.0f) : avail * cur->ratios[step];
        r = horiz ? SplitRect{pos, r.y, size, r.h} : SplitRect{r.x, pos, r.w, size};
        cur = &cur->children[step];
    }
    if (cur->isLeaf() || sash.index + 1 >= cur->children.size()) return false;
    const bool horiz = cur->dir == SplitDir::Horizontal;
    const float totalSash = gap * static_cast<float>(cur->children.size() - 1);
    const float avail = std::max((horiz ? r.w : r.h) - totalSash, 0.0f);
    if (avail <= 0.0f) return false;

    const size_t a = sash.index, b = sash.index + 1;
    const float pairRatio = cur->ratios[a] + cur->ratios[b];
    const float pairSize = avail * pairRatio;
    const float minA = minExtent(cur->children[a], cur->dir, gap, minWidth, minHeight);
    const float minB = minExtent(cur->children[b], cur->dir, gap, minWidth, minHeight);

    float lo = minA;
    float hi = pairSize - minB;
    if (lo > hi) {
        // 画面が最小合計より狭いときは、比率を崩さず等比で収める
        const float ratioMin = (minA + minB > 0.0f) ? (minA / (minA + minB)) : 0.5f;
        lo = hi = pairSize * ratioMin;
    }
    const float curA = avail * cur->ratios[a];
    const float nextA = std::clamp(curA + delta, lo, hi);
    if (std::abs(nextA - curA) < 1e-4f) return false;
    cur->ratios[a] = nextA / avail;
    cur->ratios[b] = pairRatio - cur->ratios[a];
    normalizeRatios(cur->ratios);
    return true;
}

bool SplitTree::split(int targetLeaf, Direction dir, int newLeaf) {
    if (targetLeaf <= 0 || newLeaf <= 0 || targetLeaf == newLeaf || contains(newLeaf)) return false;
    return splitNode(root_, targetLeaf, dir, newLeaf);
}

bool SplitTree::splitNode(Node& n, int targetLeaf, Direction dir, int newLeaf) {
    const SplitDir need = dirFor(dir);
    if (n.isLeaf()) {
        if (n.leaf != targetLeaf) return false;
        Node oldLeaf;
        oldLeaf.leaf = targetLeaf;
        Node added;
        added.leaf = newLeaf;
        n.leaf = 0;
        n.dir = need;
        n.children.clear();
        if (isBefore(dir)) {
            n.children.push_back(std::move(added));
            n.children.push_back(std::move(oldLeaf));
        } else {
            n.children.push_back(std::move(oldLeaf));
            n.children.push_back(std::move(added));
        }
        n.ratios = {0.5f, 0.5f};
        return true;
    }
    for (size_t i = 0; i < n.children.size(); ++i) {
        if (n.children[i].isLeaf() && n.children[i].leaf == targetLeaf) {
            if (n.dir == need) {
                const bool even = std::ranges::all_of(n.ratios, [&](float r) { return std::abs(r - n.ratios[0]) < 0.01f; });
                const float half = n.ratios[i] * 0.5f;
                n.ratios[i] = half;
                Node added;
                added.leaf = newLeaf;
                const size_t at = isBefore(dir) ? i : i + 1;
                n.children.insert(n.children.begin() + static_cast<std::ptrdiff_t>(at), std::move(added));
                n.ratios.insert(n.ratios.begin() + static_cast<std::ptrdiff_t>(at), half);
                if (even) n.ratios.assign(n.ratios.size(), 1.0f);  // VS Code と同じく、均等に並んでいたら均等のままにする
                normalizeRatios(n.ratios);
                return true;
            }
            return splitNode(n.children[i], targetLeaf, dir, newLeaf);
        }
        if (!n.children[i].isLeaf() && splitNode(n.children[i], targetLeaf, dir, newLeaf)) return true;
    }
    return false;
}

bool SplitTree::remove(int leaf) {
    if (leaf <= 0 || root_.isLeaf()) return false;
    if (!removeNode(root_, leaf)) return false;
    flattenNode(root_);
    return true;
}

bool SplitTree::removeNode(Node& n, int leaf) {
    if (n.isLeaf()) return false;
    for (size_t i = 0; i < n.children.size(); ++i) {
        if (n.children[i].isLeaf() && n.children[i].leaf == leaf) {
            n.children.erase(n.children.begin() + static_cast<std::ptrdiff_t>(i));
            n.ratios.erase(n.ratios.begin() + static_cast<std::ptrdiff_t>(i));
            normalizeRatios(n.ratios);
            return true;
        }
        if (!n.children[i].isLeaf() && removeNode(n.children[i], leaf)) return true;
    }
    return false;
}

void SplitTree::flattenNode(Node& n) {
    if (n.isLeaf()) return;
    for (auto& c : n.children) flattenNode(c);
    // 同じ向きの子の節を親へ吸収する
    for (size_t i = 0; i < n.children.size();) {
        if (!n.children[i].isLeaf() && n.children[i].dir == n.dir) {
            const float parentRatio = n.ratios[i];
            auto subChildren = std::move(n.children[i].children);
            auto subRatios = std::move(n.children[i].ratios);
            n.children.erase(n.children.begin() + static_cast<std::ptrdiff_t>(i));
            n.ratios.erase(n.ratios.begin() + static_cast<std::ptrdiff_t>(i));
            for (float& r : subRatios) r *= parentRatio;
            n.children.insert(n.children.begin() + static_cast<std::ptrdiff_t>(i),
                              std::make_move_iterator(subChildren.begin()), std::make_move_iterator(subChildren.end()));
            n.ratios.insert(n.ratios.begin() + static_cast<std::ptrdiff_t>(i), subRatios.begin(), subRatios.end());
            continue;
        }
        ++i;
    }
    if (n.children.size() == 1) {
        Node only = std::move(n.children.front());
        n = std::move(only);
        return;
    }
    normalizeRatios(n.ratios);
}

void SplitTree::equalize() { equalizeNode(root_); }

void SplitTree::equalizeNode(Node& n) {
    if (n.isLeaf()) return;
    const float each = n.children.empty() ? 0.0f : 1.0f / static_cast<float>(n.children.size());
    n.ratios.assign(n.children.size(), each);
    for (auto& c : n.children) equalizeNode(c);
}

std::optional<int> SplitTree::neighbor(int leaf, Direction dir, const SplitRect& bounds, float sashSize) const {
    const auto rects = layout(bounds, sashSize);
    const auto selfIt = std::ranges::find_if(rects, [&](const auto& p) { return p.first == leaf; });
    if (selfIt == rects.end()) return std::nullopt;
    const SplitRect& me = selfIt->second;
    const float myCx = me.x + me.w * 0.5f;
    const float myCy = me.y + me.h * 0.5f;

    int bestId = -1;
    float bestPrimary = std::numeric_limits<float>::infinity();
    float bestOverlap = -1.0f;
    float bestSecondary = std::numeric_limits<float>::infinity();

    for (const auto& [id, r] : rects) {
        if (id == leaf) continue;
        float gap = 0.0f;
        float overlap = 0.0f;
        float secondary = 0.0f;
        const float cx = r.x + r.w * 0.5f;
        const float cy = r.y + r.h * 0.5f;
        switch (dir) {
            case Direction::Right:
                if (cx <= myCx || r.x < me.x + me.w - 1.0f) continue;
                gap = std::max(r.x - (me.x + me.w), 0.0f);
                overlap = std::max(0.0f, std::min(me.y + me.h, r.y + r.h) - std::max(me.y, r.y));
                secondary = std::abs(cy - myCy);
                break;
            case Direction::Left:
                if (cx >= myCx || r.x + r.w > me.x + 1.0f) continue;
                gap = std::max(me.x - (r.x + r.w), 0.0f);
                overlap = std::max(0.0f, std::min(me.y + me.h, r.y + r.h) - std::max(me.y, r.y));
                secondary = std::abs(cy - myCy);
                break;
            case Direction::Down:
                if (cy <= myCy || r.y < me.y + me.h - 1.0f) continue;
                gap = std::max(r.y - (me.y + me.h), 0.0f);
                overlap = std::max(0.0f, std::min(me.x + me.w, r.x + r.w) - std::max(me.x, r.x));
                secondary = std::abs(cx - myCx);
                break;
            case Direction::Up:
                if (cy >= myCy || r.y + r.h > me.y + 1.0f) continue;
                gap = std::max(me.y - (r.y + r.h), 0.0f);
                overlap = std::max(0.0f, std::min(me.x + me.w, r.x + r.w) - std::max(me.x, r.x));
                secondary = std::abs(cx - myCx);
                break;
        }
        // 直交方向に重なる相手を優先し、次に距離の近さで選ぶ
        const bool betterOverlap = (overlap > 0.0f) != (bestOverlap > 0.0f);
        if (betterOverlap ? (overlap > 0.0f)
                          : (gap < bestPrimary - 0.5f || (std::abs(gap - bestPrimary) <= 0.5f && secondary < bestSecondary))) {
            bestId = id;
            bestPrimary = gap;
            bestOverlap = overlap;
            bestSecondary = secondary;
        }
    }
    return bestId > 0 ? std::optional<int>(bestId) : std::nullopt;
}

json::Value SplitTree::toJson() const { return nodeToJson(root_); }

json::Value SplitTree::nodeToJson(const Node& n) {
    auto o = json::Value::makeObject();
    if (n.isLeaf()) {
        o.set("leaf", n.leaf);
        return o;
    }
    o.set("dir", n.dir == SplitDir::Horizontal ? "h" : "v");
    auto children = json::Value::makeArray();
    for (const auto& c : n.children) children.push(nodeToJson(c));
    auto ratios = json::Value::makeArray();
    for (const float r : n.ratios) ratios.push(static_cast<double>(r));
    o.set("children", std::move(children)).set("ratios", std::move(ratios));
    return o;
}

std::optional<SplitTree> SplitTree::fromJson(const json::Value& v, int* maxIdOut) {
    std::vector<int> seen;
    auto node = nodeFromJson(v, 0, seen);
    if (!node || seen.empty()) return std::nullopt;
    SplitTree t;
    t.root_ = std::move(*node);
    flattenNode(t.root_);
    if (maxIdOut) *maxIdOut = *std::ranges::max_element(seen);
    return t;
}

std::optional<SplitTree::Node> SplitTree::nodeFromJson(const json::Value& v, int depth, std::vector<int>& seen) {
    if (depth > kMaxDepth || !v.isObject()) return std::nullopt;
    if (const json::Value* leaf = v.find("leaf")) {
        if (!leaf->isNumber()) return std::nullopt;
        const int id = leaf->integer(0);
        if (id <= 0 || std::ranges::find(seen, id) != seen.end()) return std::nullopt;
        seen.push_back(id);
        Node n;
        n.leaf = id;
        return n;
    }
    const std::string dirStr = v["dir"].str();
    if (dirStr != "h" && dirStr != "v") return std::nullopt;
    const json::Value* children = v.find("children");
    if (!children || !children->isArray() || children->array.empty()) return std::nullopt;
    const json::Value* ratios = v.find("ratios");

    Node n;
    n.dir = (dirStr == "h") ? SplitDir::Horizontal : SplitDir::Vertical;
    for (size_t i = 0; i < children->array.size(); ++i) {
        auto child = nodeFromJson(children->array[i], depth + 1, seen);
        if (!child) continue;
        float r = 1.0f;
        if (ratios && ratios->isArray() && i < ratios->array.size() && ratios->array[i].isNumber() &&
            finitePositive(ratios->array[i].num())) {
            r = static_cast<float>(ratios->array[i].num());
        }
        n.children.push_back(std::move(*child));
        n.ratios.push_back(r);
    }
    if (n.children.empty()) return std::nullopt;
    normalizeRatios(n.ratios);
    return n;
}

}  // namespace editor
