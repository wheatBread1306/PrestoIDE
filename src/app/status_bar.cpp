#include <algorithm>
#include <cmath>

#include "app/chrome.h"

namespace app {

namespace theme = ui::theme;

void StatusBar::set(StatusSlot slot, const std::string& text, ui::Color color, std::string command) {
    Slot& s = slots_[static_cast<size_t>(slot)];
    if (s.text == text && s.color == color && s.command == command) return;
    s.text = text;
    s.color = color;
    s.command = std::move(command);
    invalidate();
}

void StatusBar::setProblems(int errors, int warnings) {
    if (errors_ == errors && warnings_ == warnings) return;
    errors_ = errors;
    warnings_ = warnings;
    invalidate();
}

void StatusBar::setDocument(const std::string& position, const std::string& encoding, const std::string& eol) {
    if (position == position_ && encoding == encoding_ && eol == eol_) return;
    position_ = position;
    encoding_ = encoding;
    eol_ = eol;
    invalidate();
}

json::Value StatusBar::testState() const {
    const auto text = [&](StatusSlot s) { return slots_[static_cast<size_t>(s)].text; };
    auto r = json::Value::makeObject();
    r.set("project", text(StatusSlot::Project)).set("clangd", text(StatusSlot::Clangd));
    r.set("debug", text(StatusSlot::Debug)).set("git", text(StatusSlot::Git)).set("ai", text(StatusSlot::Ai));
    r.set("position", position_).set("encoding", encoding_).set("eol", eol_);
    r.set("errors", errors_).set("warnings", warnings_);
    r.set("problemsX", px(problemsRect_.x + problemsRect_.w / 2)).set("problemsY", px(problemsRect_.y + problemsRect_.h / 2));
    return r;
}

void StatusBar::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    c.line(0, 0.5f, r.w, 0.5f, theme::border);
    const auto wide = [](const std::string& s) { return std::ceil(ui::measureText(s, ui::Font::UiSmall)) + 1; };
    float right = r.w - 12;
    const auto fromRight = [&](const std::string& s, ui::Color color) {
        if (s.empty()) return ui::Rect{};
        const float w = wide(s);
        const ui::Rect box{right - w, 0, w, r.h};
        c.text(s, box, color, ui::Font::UiSmall);
        right -= w + 18;
        return box;
    };
    const Slot& git = slots_[static_cast<size_t>(StatusSlot::Git)];
    gitRect_ = fromRight(git.text, git.color);
    fromRight(eol_, theme::textDim);
    fromRight(encoding_, theme::textDim);
    positionRect_ = fromRight(position_, theme::textDim);
    float x = 12;
    const std::string errText = std::to_string(errors_), warnText = std::to_string(warnings_);
    const float errW = wide(errText), warnW = wide(warnText);
    constexpr float iconW = 14.0f, iconGap = 3.0f, pairGap = 8.0f;
    const float probW = iconW + iconGap + errW + pairGap + iconW + iconGap + warnW;
    if (x + probW < right) {
        problemsRect_ = {x - 4, 0, probW + 8, r.h};
        const ui::Color errColor = errors_ > 0 ? theme::error : theme::textDim;
        const ui::Color warnColor = warnings_ > 0 ? theme::warning : theme::textDim;
        c.icon(ui::Icon::Error, {x, 0, iconW, r.h}, errColor, 12);
        c.text(errText, {x + iconW + iconGap, 0, errW, r.h}, errColor, ui::Font::UiSmall);
        const float wx = x + iconW + iconGap + errW + pairGap;
        c.icon(ui::Icon::Warning, {wx, 0, iconW, r.h}, warnColor, 12);
        c.text(warnText, {wx + iconW + iconGap, 0, warnW, r.h}, warnColor, ui::Font::UiSmall);
        x += probW + 18;
    } else {
        problemsRect_ = {};
    }
    for (const StatusSlot slot : {StatusSlot::Project, StatusSlot::Clangd, StatusSlot::Debug, StatusSlot::Ai}) {
        Slot& s = slots_[static_cast<size_t>(slot)];
        const float w = std::min(wide(s.text), right - x);
        if (s.text.empty() || w < 10) {
            s.rect = {};
            continue;
        }
        s.rect = {x, 0, w, r.h};
        c.text(s.text, s.rect, s.color, ui::Font::UiSmall);
        x += w + 18;
    }
}

std::string StatusBar::commandAt(float x, float y) const {
    if (problemsRect_.contains(x, y)) return "panel.problems";
    if (positionRect_.contains(x, y)) return "go.line";
    if (gitRect_.contains(x, y)) return "git.history";
    for (const StatusSlot slot : {StatusSlot::Project, StatusSlot::Clangd, StatusSlot::Debug, StatusSlot::Ai}) {
        const Slot& s = slots_[static_cast<size_t>(slot)];
        if (!s.command.empty() && s.rect.contains(x, y)) return s.command;
    }
    return {};
}

void StatusBar::mouse(const ui::MouseEvent& e) {
    if (e.kind != ui::MouseEvent::Kind::Up || e.button != ui::MouseEvent::Button::Left) return;
    if (const std::string cmd = commandAt(e.x, e.y); !cmd.empty()) commands_.run(cmd);
}

HCURSOR StatusBar::cursor(float x, float y) {
    return commandAt(x, y).empty() ? nullptr : LoadCursorW(nullptr, IDC_HAND);
}

}  // namespace app
