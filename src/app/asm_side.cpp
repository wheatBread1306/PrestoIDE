#include "app/asm_side.h"

#include <algorithm>
#include <cmath>

namespace app {

namespace theme = ui::theme;

namespace {
constexpr float kRow = 44;
constexpr UINT_PTR kDue = 1;
}  // namespace

class AsmSide::MessageView : public ui::Widget {
public:
    explicit MessageView(HWND parent) : Widget(parent, {.focusable = true}) {}
    const AsmMessage& get() const { return m_; }
    void set(AsmMessage m) {
        m_ = std::move(m);
        selected_ = 0;
        hover_ = -1;
        invalidate();
    }

protected:
    void paint(ui::Canvas& c) override {
        const ui::Rect r = client();
        c.fill(r, theme::editorBg);
        const ui::Rect t = textRect();
        if (ui::measureText(m_.text) <= t.w && m_.text.find('\n') == std::string::npos)
            c.text(m_.text, t, theme::textDim, ui::Font::Ui, ui::Align::Center);
        else c.paragraph(m_.text, t, theme::textDim);
        for (int i = 0; i < count(); ++i) {
            const auto& item = m_.items[static_cast<size_t>(i)];
            const ui::Rect row = rowRect(i);
            if (i == hover_) c.fill(row, theme::hover, 4);
            if (focused() && i == selected_) c.frame(row, theme::accent, 4);
            c.fill({row.x + 10, row.y + 8, 3, row.h - 16}, theme::error, 1.5f);
            c.text(item.text, {row.x + 22, row.y + 4, row.w - 32, 20}, theme::text);
            c.text(item.detail, {row.x + 22, row.y + 22, row.w - 32, 18}, theme::link, ui::Font::UiSmall);
        }
    }
    void mouse(const ui::MouseEvent& e) override {
        using Kind = ui::MouseEvent::Kind;
        int hit = -1;
        for (int i = 0; i < count(); ++i)
            if (e.kind != Kind::Leave && rowRect(i).contains(e.x, e.y)) hit = i;
        if (hit != hover_) {
            hover_ = hit;
            invalidate();
        }
        if (e.kind == Kind::Up && e.button == ui::MouseEvent::Button::Left && hit >= 0) run(hit);
    }
    bool key(const ui::KeyChord& k) override {
        if (k.ctrl || k.alt || k.shift || m_.items.empty()) return false;
        if (k.vk == VK_RETURN) run(selected_);
        else if (k.vk == VK_UP || k.vk == VK_DOWN) selected_ = std::clamp(selected_ + (k.vk == VK_UP ? -1 : 1), 0, count() - 1);
        else return false;
        invalidate();
        return true;
    }
    HCURSOR cursor(float, float) override { return hover_ >= 0 ? LoadCursorW(nullptr, IDC_HAND) : nullptr; }

private:
    int count() const { return static_cast<int>(m_.items.size()); }
    void run(int i) const {
        if (const auto f = m_.items[static_cast<size_t>(i)].run) f();
    }
    ui::Rect textRect() const {
        const ui::Rect r = client();
        const float w = std::clamp(r.w - 40, 0.0f, 520.0f);
        const float h = std::max(ui::measureParagraph(m_.text, w), 20.0f), total = h + (count() ? 16 + kRow * static_cast<float>(count()) : 0);
        return {(r.w - w) / 2, std::max((r.h - total) / 2, 12.0f), w, h};
    }
    ui::Rect rowRect(int i) const {
        const ui::Rect t = textRect();
        return {t.x, t.y + t.h + 16 + kRow * static_cast<float>(i), t.w, kRow};
    }

    AsmMessage m_;
    int hover_ = -1, selected_ = 0;
};

AsmSide::AsmSide(HWND parent) : Widget(parent), pane_(AsmPane::create(hwnd())), view_(std::make_unique<MessageView>(hwnd())) {
    view_->show(false);
    layout();
}
AsmSide::~AsmSide() = default;

void AsmSide::setMessage(AsmMessage m) {
    const bool on = !m.text.empty(), had = focused();
    view_->set(std::move(m));
    if (view_->visible() == on) return;
    if (on) SetWindowPos(view_->hwnd(), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (had && !on) pane_->focusText();  // 隠す前に移す
    view_->show(on);
    if (had && on) view_->focus();
}

const std::string& AsmSide::message() const { return view_->get().text; }

void AsmSide::focusText() {
    if (view_->visible()) view_->focus();
    else pane_->focusText();
}

void AsmSide::schedule(UINT ms) { startTimer(kDue, ms); }

void AsmSide::layout() {
    if (!view_) return;
    RECT rc{};
    GetClientRect(hwnd(), &rc);
    pane_->setBounds(rc);
    rc.top = std::min<LONG>(px(theme::tabHeight), rc.bottom);
    view_->setBounds(rc);
}

void AsmSide::onTimer(UINT_PTR id) {
    stopTimer(id);
    if (id == kDue && due) due();
}

bool AsmSide::message(UINT m, WPARAM w, LPARAM, LRESULT&) {
    if (m == WM_SETFOCUS && view_) {
        focusText();
        return true;
    }
    if (m == WM_SHOWWINDOW && shown) shown(w != 0);
    return false;
}

}  // namespace app
