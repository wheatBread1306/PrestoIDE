#include "app/completion_popup.h"

#include <algorithm>
#include <cmath>

namespace app {

namespace theme = ui::theme;

namespace {

struct Mark {
    const char* letter;
    ui::Color color;
};

// LSP の CompletionItemKind
Mark markOf(int kind) {
    switch (kind) {
        case 2:
        case 3:
        case 4: return {"f", theme::function};  // メソッド、関数、コンストラクタ
        case 5:
        case 10: return {"m", theme::member};
        case 6: return {"v", theme::link};
        case 7:
        case 8:
        case 22: return {"C", theme::type};
        case 13: return {"E", theme::type};
        case 25: return {"T", theme::type};
        case 20:
        case 21: return {"e", theme::member};
        case 9: return {"n", theme::nameSpace};
        case 14: return {"k", theme::keyword};
        case 1: return {"#", theme::macro};  // clangd はマクロを Text で返す
        case 17: return {"h", theme::string};
        case 19: return {"/", theme::string};
        default: return {"·", theme::textDim};
    }
}

}  // namespace

void CompletionPopup::setItems(const std::vector<lsp::CompletionItem>& items) {
    items_ = &items;
    widths_.assign(items.size(), {});
    shown_.clear();
}

const CompletionPopup::Widths& CompletionPopup::widthsOf(int index) {
    const auto n = static_cast<size_t>(index);
    Widths& w = widths_[n];
    if (w.name < 0) {
        const lsp::CompletionItem& i = (*items_)[n];
        w = {ui::measureText(i.label, ui::Font::Code), i.detail.empty() ? 0 : ui::measureText(i.detail, ui::Font::UiSmall)};
    }
    return w;
}

void CompletionPopup::setShown(std::vector<int> shown) {
    shown_ = std::move(shown);
    selected_ = 0;
    hover_ = -1;
    invalidate();
}

bool CompletionPopup::place(POINT anchor, int lineHeight) {
    MONITORINFO mi{sizeof mi, {}, {}, 0};
    GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& work = mi.rcWork;
    if (!visible()) {
        width_ = 0;
        setBounds({anchor.x, anchor.y, anchor.x + 1, anchor.y + 1});  // 先に移して、その画面の DPI にする
    }
    float wanted = 260;
    for (size_t i = 0; i < std::min<size_t>(shown_.size(), 20); ++i) {
        const Widths& w = widthsOf(shown_[i]);
        wanted = std::max(wanted, kMark + w.name + std::min(w.type, 200.0f) + 30);
    }
    width_ = std::max(width_, std::min(wanted, 640.0f));
    const float total = static_cast<float>(shown_.size()) * kRow, view = std::min(total, kRows * kRow);
    const int bar = total > view ? GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(hwnd())) : 0;
    const LONG w = px(width_) + bar, h = px(view);
    const LONG x = std::max(std::min(anchor.x - px(kMark), work.right - w), work.left);
    const bool above = anchor.y + h > work.bottom && anchor.y - lineHeight - h >= work.top;
    const LONG y = above ? anchor.y - lineHeight - h : anchor.y;
    setBounds({x, y, x + w, y + h});
    setScroll(total, view, scrollPos());
    reveal();
    if (!visible()) show(true);
    invalidate();
    return above;
}

void CompletionPopup::hide() {
    if (visible()) show(false);
}

void CompletionPopup::reveal() {
    const float top = static_cast<float>(selected_) * kRow, total = static_cast<float>(shown_.size()) * kRow;
    const float view = std::min(total, kRows * kRow);
    float pos = scrollPos();
    if (top < pos) pos = top;
    else if (top + kRow > pos + view) pos = top + kRow - view;
    setScroll(total, view, pos);
}

void CompletionPopup::move(int delta, bool page) {
    const int n = static_cast<int>(shown_.size());
    if (!n) return;
    const int to = selected_ + delta * (page ? static_cast<int>(kRows) - 1 : 1);
    selected_ = page ? std::clamp(to, 0, n - 1) : (to + n) % n;
    reveal();
    invalidate();
}

int CompletionPopup::rowAt(float y) const {
    const int row = static_cast<int>(std::floor((y + scrollPos()) / kRow));
    return row >= 0 && row < static_cast<int>(shown_.size()) ? row : -1;
}

void CompletionPopup::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    const int row = e.kind == Kind::Leave || !client().contains(e.x, e.y) ? -1 : rowAt(e.y);
    if (row != hover_) {
        hover_ = row;
        invalidate();
    }
    if (row < 0 || e.button != ui::MouseEvent::Button::Left) return;
    if (e.kind == Kind::Down) {
        selected_ = row;
        invalidate();
    } else if (e.kind == Kind::Up && row == selected_ && clicked) {
        clicked();
    }
}

void CompletionPopup::paint(ui::Canvas& c) {
    const ui::Rect area = client();
    c.fill(area, theme::popupBg);
    if (!items_) return;
    const float pos = scrollPos();
    const int first = std::max(static_cast<int>(pos / kRow), 0);
    const int last = std::min(static_cast<int>(std::ceil((pos + area.h) / kRow)), static_cast<int>(shown_.size()));
    for (int i = first; i < last; ++i) {
        const int n = shown_[static_cast<size_t>(i)];
        const lsp::CompletionItem& item = (*items_)[static_cast<size_t>(n)];
        const Widths& w = widthsOf(n);
        const float y = static_cast<float>(i) * kRow - pos;
        if (i == selected_) c.fill({0, y, area.w, kRow}, theme::selection);
        else if (i == hover_) c.fill({0, y, area.w, kRow}, theme::hover);
        const Mark mark = markOf(item.kind);
        ui::Color back = mark.color;
        back.alpha = 0.22f;
        const ui::Rect box{7, y + 4, 16, 16};
        c.fill(box, back, 3);
        c.text(mark.letter, box, mark.color, ui::Font::UiSmall, ui::Align::Center);
        const float space = std::max(area.w - kMark - 10, 0.0f);
        const float type = std::min(w.type + 1, std::max(space - w.name - 14, std::min(space * 0.3f, 120.0f)));
        const float name = w.type > 0 ? space - type - 12 : space;
        c.text(item.label, {kMark, y, name, kRow}, theme::text, ui::Font::Code);
        if (w.type > 0) c.text(item.detail, {kMark + space - type, y, type, kRow}, theme::textDim, ui::Font::UiSmall, ui::Align::Right);
    }
}

}  // namespace app
