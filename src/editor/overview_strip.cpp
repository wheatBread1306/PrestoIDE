#include "editor/overview_strip.h"

#include <algorithm>
#include <cmath>

namespace editor {

namespace theme = ui::theme;

namespace {

constexpr float kMinThumbHeight = 20.0f;

}  // namespace

OverviewStrip::OverviewStrip(HWND parent, HWND wheelTarget, std::function<void(int firstLine)> onScroll)
    : Widget(parent), wheelTarget_(wheelTarget), onScroll_(std::move(onScroll)) {}

void OverviewStrip::setViewport(int totalLines, int firstLine, int visibleLines) {
    const int total = std::max(totalLines, 1);
    const int first = std::clamp(firstLine, 0, total - 1);
    const int vis = std::max(visibleLines, 1);
    if (total == totalLines_ && first == firstLine_ && vis == visibleLines_) return;
    totalLines_ = total;
    firstLine_ = first;
    visibleLines_ = vis;
    invalidate();
}

void OverviewStrip::setChanges(std::vector<LineChange> changes) {
    if (changes_ == changes) return;
    changes_ = std::move(changes);
    invalidate();
}

void OverviewStrip::setDiagnostics(std::vector<int> errors, std::vector<int> warnings) {
    if (errors_ == errors && warnings_ == warnings) return;
    errors_ = std::move(errors);
    warnings_ = std::move(warnings);
    invalidate();
}

void OverviewStrip::setOccurrences(std::vector<int> lines) {
    if (occurrences_ == lines) return;
    occurrences_ = std::move(lines);
    invalidate();
}

void OverviewStrip::setBackgrounds(std::vector<LineTint> list) {
    if (std::ranges::equal(backgrounds_, list, [](const LineTint& a, const LineTint& b) { return a.line == b.line && a.color == b.color; })) return;
    backgrounds_ = std::move(list);
    invalidate();
}

void OverviewStrip::clear() {
    totalLines_ = 1;
    firstLine_ = 0;
    visibleLines_ = 1;
    changes_.clear();
    errors_.clear();
    warnings_.clear();
    occurrences_.clear();
    backgrounds_.clear();
    hovered_ = false;
    dragging_ = false;
    invalidate();
}

int OverviewStrip::maxFirstLine() const { return std::max(totalLines_ - visibleLines_, 0); }

std::optional<OverviewStrip::Thumb> OverviewStrip::thumbRect(float h) const {
    const int maxFirst = maxFirstLine();
    if (maxFirst <= 0 || h <= 0.0f) return std::nullopt;
    const float minH = std::min(kMinThumbHeight, h);
    const float rawH = static_cast<float>(visibleLines_) / static_cast<float>(std::max(totalLines_, 1)) * h;
    const float thumbH = std::clamp(rawH, minH, h);
    const float track = std::max(h - thumbH, 0.0f);
    const float ratio = std::clamp(static_cast<float>(firstLine_) / static_cast<float>(maxFirst), 0.0f, 1.0f);
    return Thumb{ratio * track, thumbH};
}

float OverviewStrip::lineY(int line, float h) const {
    const float clamped = static_cast<float>(std::clamp(line, 0, std::max(totalLines_ - 1, 0)));
    return clamped / static_cast<float>(std::max(totalLines_, 1)) * h;
}

void OverviewStrip::scrollToThumbTop(float top, float h) {
    const auto thumb = thumbRect(h);
    const int maxFirst = maxFirstLine();
    if (!thumb || maxFirst <= 0 || !onScroll_) return;
    const float track = std::max(h - thumb->height, 0.0f);
    const float clampedTop = std::clamp(top, 0.0f, track);
    const int target = track > 0.0f ? static_cast<int>(std::lround(clampedTop / track * static_cast<float>(maxFirst))) : 0;
    onScroll_(std::clamp(target, 0, maxFirst));
}

void OverviewStrip::paint(ui::Canvas& c) {
    const ui::Rect area = client();
    if (area.w <= 0 || area.h <= 0) return;
    c.fill(area, theme::editorBg);
    c.line(0.5f, 0, 0.5f, area.h, theme::border);

    const float total = static_cast<float>(std::max(totalLines_, 1));
    const float lineH = area.h / total;

    // 見えている範囲のつまみ (行数が画面に収まるときは描かない)
    if (const auto thumb = thumbRect(area.h)) {
        const ui::Color color = dragging_ ? theme::overviewViewportDrag : hovered_ ? theme::overviewViewportHover : theme::overviewViewport;
        c.fill({1.0f, thumb->top, std::max(area.w - 1.0f, 0.0f), thumb->height}, color);
    }

    // 優先度: エラー > 警告 > Git > 一致 > 行の背景 (下から順に描き、つまみの上に重ねる)
    // 0. 行の背景色 (プラグインなどが付けたもの。帯の幅いっぱいに、その色で)
    for (const auto& b : backgrounds_) c.fill({1.0f, lineY(b.line, area.h), std::max(area.w - 1.0f, 0.0f), std::max(lineH, 2.0f)}, b.color);

    // 1. 同じ文字列の一致 (帯の中央寄りに薄く)
    const float occX = 2.0f, occW = std::max(area.w - 4.0f, 2.0f);
    for (const int line : occurrences_) {
        const float y = lineY(line, area.h);
        c.fill({occX, y, occW, std::max(lineH, 2.0f)}, theme::overviewOccurrence);
    }

    // 2. Git の差分 (左端側)
    const float gitX = 1.0f, gitW = std::max(std::floor((area.w - 2.0f) * 0.45f), 3.0f);
    for (const auto& ch : changes_) {
        if (ch.kind == ChangeKind::Deleted) {
            const float y = std::clamp(static_cast<float>(ch.line) * lineH - 1.0f, 0.0f, std::max(area.h - 2.0f, 0.0f));
            c.fill({gitX, y, gitW + 1.0f, 2.0f}, theme::gitDeleted);
        } else {
            const float y = lineY(ch.line, area.h);
            const float h = std::max(static_cast<float>(std::max(ch.count, 1)) * lineH, 2.0f);
            const ui::Color color = ch.kind == ChangeKind::Added ? theme::gitAdded : theme::gitModified;
            c.fill({gitX, y, gitW, std::min(h, area.h - y)}, color);
        }
    }

    // 3. 警告・エラー (右端側。エラーを最後に描いて最優先にする)
    const float diagW = std::max(std::floor((area.w - 2.0f) * 0.45f), 3.0f);
    const float diagX = std::max(area.w - diagW - 1.0f, 1.0f);
    for (const int line : warnings_) {
        const float y = lineY(line, area.h);
        c.fill({diagX, y, diagW, std::max(lineH, 2.5f)}, theme::warning);
    }
    for (const int line : errors_) {
        const float y = lineY(line, area.h);
        c.fill({diagX, y, diagW, std::max(lineH, 2.5f)}, theme::error);
    }
}

void OverviewStrip::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    using Button = ui::MouseEvent::Button;
    const float h = client().h;
    const auto thumb = thumbRect(h);
    const auto setHover = [&](bool on) {
        if (hovered_ != on) {
            hovered_ = on;
            invalidate();
        }
    };

    if ((e.kind == Kind::Down || e.kind == Kind::DoubleClick) && e.button == Button::Left) {
        if (!thumb || h <= 0.0f) return;
        const bool onThumb = e.y >= thumb->top && e.y <= thumb->top + thumb->height;
        dragging_ = true;
        if (onThumb) {
            dragOffset_ = e.y - thumb->top;
        } else {
            dragOffset_ = thumb->height * 0.5f;
            const int maxFirst = maxFirstLine();
            const float clickedLine = std::clamp(e.y / h, 0.0f, 1.0f) * static_cast<float>(totalLines_);
            const int target = std::clamp(static_cast<int>(std::lround(clickedLine - static_cast<float>(visibleLines_) * 0.5f)), 0, maxFirst);
            if (onScroll_) onScroll_(target);
        }
        invalidate();
    } else if (e.kind == Kind::Move) {
        if (dragging_) {
            scrollToThumbTop(e.y - dragOffset_, h);
        } else {
            setHover(thumb && e.y >= thumb->top && e.y <= thumb->top + thumb->height);
        }
    } else if (e.kind == Kind::Up) {
        if (dragging_) {
            dragging_ = false;
            setHover(thumb && e.y >= thumb->top && e.y <= thumb->top + thumb->height);
            invalidate();
        }
    } else if (e.kind == Kind::Leave) {
        setHover(false);
    }
}

bool OverviewStrip::message(UINT m, WPARAM w, LPARAM l, LRESULT& result) {
    if (m == WM_MOUSEWHEEL && wheelTarget_ && IsWindow(wheelTarget_)) {
        result = SendMessageW(wheelTarget_, m, w, l);
        return true;
    }
    if (m == WM_CAPTURECHANGED && dragging_ && !releasingCapture()) {
        dragging_ = false;
        invalidate();
    }
    return false;
}

json::Value OverviewStrip::testState() const {
    int added = 0, modified = 0, deleted = 0;
    for (const auto& ch : changes_) {
        if (ch.kind == ChangeKind::Added) added += ch.count;
        else if (ch.kind == ChangeKind::Modified) modified += ch.count;
        else ++deleted;
    }
    const ui::Rect area = client();
    const auto thumb = thumbRect(area.h);
    auto thumbObj = json::Value::makeObject();
    thumbObj.set("visible", thumb.has_value())
        .set("top", thumb ? thumb->top : 0.0f)
        .set("height", thumb ? thumb->height : 0.0f)
        .set("topPx", thumb ? px(thumb->top) : 0)
        .set("heightPx", thumb ? px(thumb->height) : 0);

    auto r = json::Value::makeObject();
    r.set("hwnd", static_cast<long long>(reinterpret_cast<uintptr_t>(hwnd())));
    r.set("widthPx", px(area.w)).set("heightPx", px(area.h));
    r.set("thumb", std::move(thumbObj));
    r.set("added", added).set("modified", modified).set("deleted", deleted);
    r.set("errors", static_cast<int>(errors_.size())).set("warnings", static_cast<int>(warnings_.size()));
    r.set("occurrences", static_cast<int>(occurrences_.size()));
    r.set("backgrounds", static_cast<int>(backgrounds_.size()));
    return r;
}

}  // namespace editor
