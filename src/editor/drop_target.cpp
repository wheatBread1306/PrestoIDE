#include "editor/drop_target.h"

#include <algorithm>
#include <cmath>

namespace editor {

namespace {
constexpr float kEdgeRatio = 0.25f;
constexpr float kInsertLineWidth = 3.0f;
}  // namespace

const char* dropZoneName(DropZone z) {
    switch (z) {
        case DropZone::TabBar: return "tabbar";
        case DropZone::Center: return "center";
        case DropZone::Left: return "left";
        case DropZone::Right: return "right";
        case DropZone::Up: return "up";
        case DropZone::Down: return "down";
        case DropZone::None: break;
    }
    return "";
}

DropResult computeDropTarget(float x, float y, const std::vector<DropGroupInfo>& groups, const DropSource& src) {
    const DropGroupInfo* hit = nullptr;
    for (const auto& g : groups) {
        if (g.rect.contains(x, y)) {
            hit = &g;
            break;
        }
    }
    if (!hit || hit->rect.w <= 0.0f || hit->rect.h <= 0.0f) return {};

    const bool sameGroup = (hit->id == src.groupId);
    const bool copy = src.copy && !src.isTool;

    // 1. タブ列の上
    if (hit->tabBarHeight > 0.0f && y < hit->rect.y + hit->tabBarHeight) {
        int idx = static_cast<int>(hit->tabSpans.size());
        for (size_t i = 0; i < hit->tabSpans.size(); ++i) {
            const float mid = (hit->tabSpans[i].first + hit->tabSpans[i].second) * 0.5f;
            if (x < mid) {
                idx = static_cast<int>(i);
                break;
            }
        }
        // 同じグループ内での同じ位置や、同じグループへのコピーは無意味
        if (sameGroup && (copy || idx == src.tabIndex || idx == src.tabIndex + 1)) return {};

        float lineX = hit->rect.x + 2.0f;
        if (!hit->tabSpans.empty()) {
            if (idx <= 0) lineX = hit->tabSpans.front().first;
            else if (idx < static_cast<int>(hit->tabSpans.size())) lineX = hit->tabSpans[static_cast<size_t>(idx)].first;
            else lineX = hit->tabSpans.back().second;
        }
        const float maxX = std::max(hit->rect.x + 2.0f, hit->tabBarRightLimit - kInsertLineWidth * 0.5f);
        lineX = std::clamp(lineX, hit->rect.x + 1.5f, maxX);

        DropResult r;
        r.zone = DropZone::TabBar;
        r.groupId = hit->id;
        r.insertIndex = idx;
        r.previewRect = {lineX - kInsertLineWidth * 0.5f, hit->rect.y + 2.0f, kInsertLineWidth,
                         std::max(hit->tabBarHeight - 4.0f, 1.0f)};
        return r;
    }

    // 2. 本文の上
    const SplitRect body{hit->rect.x, hit->rect.y + hit->tabBarHeight, hit->rect.w,
                         std::max(hit->rect.h - hit->tabBarHeight, 0.0f)};
    if (body.w <= 0.0f || body.h <= 0.0f) return {};

    const float rx = (x - body.x) / body.w;
    const float ry = (y - body.y) / body.h;
    const float dLeft = rx;
    const float dRight = 1.0f - rx;
    const float dTop = ry;
    const float dBottom = 1.0f - ry;

    DropZone edge = DropZone::None;
    float best = kEdgeRatio + 1e-5f;
    if (dLeft < best) {
        best = dLeft;
        edge = DropZone::Left;
    }
    if (dRight < best) {
        best = dRight;
        edge = DropZone::Right;
    }
    if (dTop < best) {
        best = dTop;
        edge = DropZone::Up;
    }
    if (dBottom < best) {
        best = dBottom;
        edge = DropZone::Down;
    }

    if (edge != DropZone::None && hit->tabCount > 0) {
        // 自分のグループの端へは、他にタブがあるかファイルの Ctrl コピーのときだけ
        if (sameGroup && hit->tabCount <= 1 && !copy) return {};

        DropResult r;
        r.zone = edge;
        r.groupId = hit->id;
        switch (edge) {
            case DropZone::Left: r.previewRect = {body.x, body.y, body.w * 0.5f, body.h}; break;
            case DropZone::Right: r.previewRect = {body.x + body.w * 0.5f, body.y, body.w * 0.5f, body.h}; break;
            case DropZone::Up: r.previewRect = {body.x, body.y, body.w, body.h * 0.5f}; break;
            case DropZone::Down: r.previewRect = {body.x, body.y + body.h * 0.5f, body.w, body.h * 0.5f}; break;
            default: break;
        }
        return r;
    }

    // 中央
    if (sameGroup) return {};
    DropResult r;
    r.zone = DropZone::Center;
    r.groupId = hit->id;
    r.insertIndex = (hit->activeTabIndex >= 0 && hit->activeTabIndex < hit->tabCount) ? hit->activeTabIndex + 1 : hit->tabCount;
    r.previewRect = body;
    return r;
}

}  // namespace editor
