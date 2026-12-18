#include "ui/list_view.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace ui {
namespace {

constexpr float indentStep = 16, markWidth = 16;

// 1 行の中の横の位置。描画とクリックの判定で同じものを使う
struct RowParts {
    Rect expand, check;
    float contentX = 0;
};

RowParts rowParts(const Row& row, bool tree, float y) {
    RowParts p;
    float x = theme::pad + static_cast<float>(row.depth) * indentStep;
    if (tree) {
        p.expand = {x, y, markWidth, theme::rowHeight};
        x += markWidth + 2;
    }
    if (row.check != Row::Check::None) {
        p.check = {x, y + (theme::rowHeight - 14) / 2, 14, 14};
        x += 20;
    }
    p.contentX = x;
    return p;
}

}  // namespace

struct ListView::Impl {
    bool focusable = true;
    int count = 0, selected = -1, hover = -1, dropHighlight = -1;
    int pressIndex = -1;
    float pressX = 0, pressY = 0;
    ULONGLONG lastAutoScroll = 0;
    std::function<Row(int)> row;
    std::string emptyText;
    bool tree = false;           // 開閉する行を一度でも見たら、無い行も三角の幅だけ空けて揃える
    bool revealPending = false;  // 大きさが決まる前に select された

    Row rowAt(int i) const { return row && i >= 0 && i < count ? row(i) : Row{}; }
};

ListView::ListView(HWND parent, WidgetStyle style) : Widget(parent, style), impl_(std::make_unique<Impl>()) { impl_->focusable = style.focusable; }
ListView::~ListView() = default;

void ListView::setRows(int count, std::function<Row(int)> row) {
    impl_->count = std::max(count, 0);
    impl_->row = std::move(row);
    impl_->selected = std::min(impl_->selected, impl_->count - 1);
    if (impl_->hover >= impl_->count) impl_->hover = -1;
    if (impl_->dropHighlight >= impl_->count) impl_->dropHighlight = -1;
    impl_->pressIndex = -1;
    ListView::layout();
    invalidate();
}

int ListView::count() const { return impl_->count; }
Row ListView::rowAt(int index) const { return impl_->rowAt(index); }
int ListView::selected() const { return impl_->selected; }

void ListView::select(int index, bool reveal) {
    impl_->selected = index < 0 ? -1 : std::min(index, impl_->count - 1);
    invalidate();
    if (!reveal || impl_->selected < 0) return;
    const float view = client().h;
    if (view <= 0) {
        impl_->revealPending = true;
        return;
    }
    const float top = static_cast<float>(impl_->selected) * theme::rowHeight;
    float pos = scrollPos();
    if (top < pos) {
        pos = top;
    } else if (top + theme::rowHeight > pos + view) {
        pos = top + theme::rowHeight - view;
    }
    setScroll(static_cast<float>(impl_->count) * theme::rowHeight, view, pos);
}

void ListView::setEmptyText(std::string text) {
    impl_->emptyText = std::move(text);
    invalidate();
}

int ListView::indexAt(float y) const {
    if (y < 0 || y >= client().h) return -1;
    const int i = static_cast<int>(std::floor((y + scrollPos()) / theme::rowHeight));
    return i >= 0 && i < impl_->count ? i : -1;
}

void ListView::setDropHighlight(int index) {
    const int next = index >= 0 && index < impl_->count ? index : -1;
    if (next == impl_->dropHighlight) return;
    impl_->dropHighlight = next;
    invalidate();
}

int ListView::dropHighlight() const { return impl_->dropHighlight; }

void ListView::dragAutoScroll(float y) {
    const float view = client().h;
    if (view <= 0 || impl_->count == 0) return;
    const float edge = std::min(theme::rowHeight, view * 0.25f);
    float delta = 0;
    if (y >= 0 && y < edge) delta = -theme::rowHeight;
    else if (y > view - edge && y <= view) delta = theme::rowHeight;
    if (delta == 0) return;
    const ULONGLONG now = GetTickCount64();
    if (now - impl_->lastAutoScroll < 50) return;
    impl_->lastAutoScroll = now;
    setScroll(static_cast<float>(impl_->count) * theme::rowHeight, view, scrollPos() + delta);
}

void ListView::layout() {
    const float view = client().h;
    setScroll(static_cast<float>(impl_->count) * theme::rowHeight, view, scrollPos());
    if (impl_->revealPending && view > 0) {
        impl_->revealPending = false;
        select(impl_->selected);
    }
}

void ListView::paint(Canvas& c) {
    const Rect area = client();
    c.fill(area, theme::panelBg);
    if (impl_->count == 0) {
        c.text(impl_->emptyText, area.inset(theme::pad, 0), theme::textDim, Font::Ui, Align::Center);
        return;
    }
    const float pos = scrollPos(), h = theme::rowHeight;
    const int first = std::clamp(static_cast<int>(pos / h), 0, impl_->count - 1);
    const int last = std::min(static_cast<int>(std::ceil((pos + area.h) / h)), impl_->count);
    std::vector<Row> rows;
    for (int i = first; i < last; ++i) {
        rows.push_back(impl_->rowAt(i));
        impl_->tree = impl_->tree || rows.back().expand != Row::Expand::None;
    }
    // フォーカスを持てない一覧 (候補の選択など) は、入力欄の側で動かすので、いつも選択の色で出す
    const bool active = focused() || !impl_->focusable;
    for (int i = first; i < last; ++i) {
        const Row& r = rows[static_cast<size_t>(i - first)];
        const float y = static_cast<float>(i) * h - pos;
        if (i == impl_->selected) {
            c.fill({0, y, area.w, h}, active ? theme::selection : theme::selectionInactive);
        } else if (i == impl_->hover) {
            c.fill({0, y, area.w, h}, theme::hover);
        }
        if (i == impl_->dropHighlight) {
            c.fill({0, y, area.w, h}, theme::dropRowBg);
            c.frame({0.5f, y + 0.5f, std::max(area.w - 1.0f, 0.0f), std::max(h - 1.0f, 0.0f)}, theme::dropRowBorder, 2, 1.5f);
        }
        const auto parts = rowParts(r, impl_->tree, y);
        if (r.expand != Row::Expand::None) {
            c.icon(r.expand == Row::Expand::Open ? Icon::ChevronDown : Icon::ChevronRight, parts.expand, theme::textDim, 10);
        }
        if (r.check != Row::Check::None) {
            const bool on = r.check == Row::Check::On;
            if (on) c.fill(parts.check, theme::accent, 3);
            c.frame(parts.check, on ? theme::accent : theme::textDim, 3);
            if (on) c.icon(Icon::Check, parts.check, theme::text, 10);
        }
        float x = parts.contentX, right = area.w - theme::pad;
        if (r.fileIcon != FileKind::None) {
            c.fileIcon(r.fileIcon, {x, y, 16, h}, r.iconColor, 16);
            x += 22;
        } else if (r.icon != Icon::None) {
            c.icon(r.icon, {x, y, 16, h}, r.iconColor, 14);
            x += 22;
        }
        if (!r.right.empty()) {
            const float w = std::min(measureText(r.right), std::max(right - x, 0.0f) / 2);
            c.text(r.right, {right - w, y, w, h}, theme::textDim, Font::Ui, Align::Right);
            right -= w + 12;
        }
        const Font font = r.code ? Font::Code : r.bold ? Font::UiBold : Font::Ui;
        const float textWidth = std::min(measureText(r.text, font), std::max(right - x, 0.0f));
        c.text(r.text, {x, y, textWidth, h}, r.color, font);
        x += textWidth + 8;
        if (!r.detail.empty() && right - x > 16) c.text(r.detail, {x, y, right - x, h}, theme::textDim, r.code ? Font::Code : Font::Ui);
    }
}

void ListView::mouse(const MouseEvent& e) {
    using Kind = MouseEvent::Kind;
    const int under = static_cast<int>(std::floor((e.y + scrollPos()) / theme::rowHeight));
    const bool inside = e.kind != Kind::Leave && client().contains(e.x, e.y) && under >= 0 && under < impl_->count;
    const int index = inside ? under : -1;
    if (index != impl_->hover && (e.kind == Kind::Move || e.kind == Kind::Leave)) {
        impl_->hover = index;
        invalidate();
    }

    const bool left = e.button == MouseEvent::Button::Left;
    if (e.kind == Kind::Move && impl_->pressIndex >= 0) {
        if (!left) {
            impl_->pressIndex = -1;
        } else if (px(std::abs(e.x - impl_->pressX)) > GetSystemMetrics(SM_CXDRAG) ||
                   px(std::abs(e.y - impl_->pressY)) > GetSystemMetrics(SM_CYDRAG)) {
            const int dragged = impl_->pressIndex;
            impl_->pressIndex = -1;
            // OLE ドラッグにマウス操作を渡す前にキャプチャを解放する
            if (GetCapture() == hwnd()) ReleaseCapture();
            dragStarted(dragged);
            return;
        }
    }
    if (e.kind == Kind::Up && left) {
        impl_->pressIndex = -1;
        return;
    }
    if (index < 0) {
        if (e.kind == Kind::Up && e.button == MouseEvent::Button::Right) {
            POINT p{px(e.x), px(e.y)};
            ClientToScreen(hwnd(), &p);
            blankContextMenu(p);
        }
        return;
    }

    if (e.kind == Kind::Up && e.button == MouseEvent::Button::Right) {
        POINT p{px(e.x), px(e.y)};
        ClientToScreen(hwnd(), &p);
        contextMenu(index, p);
        return;
    }
    if (e.kind != Kind::Down && !(e.kind == Kind::DoubleClick && left)) return;
    if (left) {
        const Row r = impl_->rowAt(index);
        const auto parts = rowParts(r, impl_->tree, static_cast<float>(index) * theme::rowHeight - scrollPos());
        if (r.expand != Row::Expand::None && parts.expand.contains(e.x, e.y)) {
            toggled(index, r.expand == Row::Expand::Closed);
            return;
        }
        if (r.check != Row::Check::None && parts.check.inset(-3, -5).contains(e.x, e.y)) {
            checked(index, r.check == Row::Check::Off);
            return;
        }
        // 押した時点で選ぶ (今までどおり)。動かして閾値を越えたら dragStarted
        if (e.kind == Kind::Down) {
            impl_->pressIndex = index;
            impl_->pressX = e.x;
            impl_->pressY = e.y;
        } else {
            impl_->pressIndex = -1;
        }
    }
    const bool changed = index != impl_->selected;
    select(index);
    if (changed) selectionChanged(index);
    if (e.kind == Kind::DoubleClick) activated(index);
}

bool ListView::key(const KeyChord& k) {
    if (k.ctrl || k.shift || k.alt || impl_->count == 0) return false;
    const int sel = impl_->selected, page = std::max(static_cast<int>(client().h / theme::rowHeight) - 1, 1);
    const auto moveTo = [&](int to) {
        to = std::clamp(to, 0, impl_->count - 1);
        select(to);
        if (to != sel) selectionChanged(to);
        return true;
    };
    switch (k.vk) {
        case VK_UP: return moveTo(sel < 0 ? impl_->count - 1 : sel - 1);
        case VK_DOWN: return moveTo(sel + 1);
        case VK_PRIOR: return moveTo(sel - page);
        case VK_NEXT: return moveTo(sel + page);
        case VK_HOME: return moveTo(0);
        case VK_END: return moveTo(impl_->count - 1);
        default: break;
    }
    if (sel < 0) return false;
    const Row r = impl_->rowAt(sel);
    switch (k.vk) {
        case VK_RETURN: activated(sel); return true;
        case VK_SPACE:
            if (r.check == Row::Check::None) return false;
            checked(sel, r.check == Row::Check::Off);
            return true;
        case VK_RIGHT:
            if (r.expand == Row::Expand::Closed) {
                toggled(sel, true);
                return true;
            }
            return r.expand == Row::Expand::Open && moveTo(sel + 1);
        case VK_LEFT:
            if (r.expand == Row::Expand::Open) {
                toggled(sel, false);
                return true;
            }
            for (int i = sel - 1; i >= 0 && r.depth > 0; --i) {  // 親へ
                if (impl_->rowAt(i).depth < r.depth) return moveTo(i);
            }
            return false;
        case VK_APPS: {
            POINT p{px(theme::pad * 3), px(static_cast<float>(sel + 1) * theme::rowHeight - scrollPos())};
            ClientToScreen(hwnd(), &p);
            contextMenu(sel, p);
            return true;
        }
        default: return false;
    }
}

void ListView::scrolled() {
    if (impl_->hover < 0) return;
    impl_->hover = -1;  // 次にマウスが動いたときに付け直す
    invalidate();
}

void ListView::focusChanged(bool) { invalidate(); }

bool ListView::message(UINT m, WPARAM, LPARAM, LRESULT&) {
    if (m == WM_CAPTURECHANGED && !releasingCapture()) impl_->pressIndex = -1;
    return false;
}

}  // namespace ui
