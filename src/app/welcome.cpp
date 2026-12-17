#include <algorithm>
#include <array>

#include "app/chrome.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace theme = ui::theme;

namespace {

struct StartItem {
    ui::Icon icon;
    const char* label;
    const char* shortcut;
};

std::array<StartItem, 3> startItems() {
    return {{
        {ui::Icon::Add, core::tr("新しいプロジェクト…"), ""},
        {ui::Icon::FolderOpen, core::tr("フォルダーを開く…"), "(Ctrl+O)"},
        {ui::Icon::File, core::tr("ファイルを開く…"), ""},
    }};
}

constexpr size_t kStartItemCount = 3;

constexpr float kStartRowH = 34.0f;
constexpr float kStartGap = 2.0f;
constexpr float kRecentRowH = 28.0f;
constexpr float kRecentGap = 2.0f;
constexpr size_t kMaxRecentShown = 10;

}  // namespace

Welcome::Welcome(HWND parent, std::vector<std::filesystem::path> recent) : Widget(parent), recent_(std::move(recent)) {
    std::erase_if(recent_, [](const std::filesystem::path& p) {
        std::error_code ec;
        return !std::filesystem::exists(p, ec);
    });
    if (recent_.size() > kMaxRecentShown) recent_.resize(kMaxRecentShown);
}

int Welcome::moreIndex() const {
    return recent_.empty() ? -1 : static_cast<int>(kStartItemCount + recent_.size());
}

Welcome::Layout Welcome::metrics() const {
    const ui::Rect r = client();
    Layout m;
    m.w = std::min(560.0f, std::max(240.0f, r.w - 64.0f));
    m.x = std::max(32.0f, (r.w - m.w) / 2.0f);

    const float startH = static_cast<float>(kStartItemCount) * (kStartRowH + kStartGap) - kStartGap;
    const size_t recentRows = recent_.empty() ? 0 : recent_.size() + 1;  // 「その他…」を含む
    const float recentH = recentRows == 0 ? 24.0f : static_cast<float>(recentRows) * (kRecentRowH + kRecentGap) - kRecentGap;
    const float totalH = 34.0f + 4.0f + 22.0f + 32.0f + 24.0f + 8.0f + startH + 30.0f + 24.0f + 8.0f + recentH;
    const float top = std::clamp((r.h - totalH) * 0.35f, 36.0f, 120.0f);

    m.titleY = top;
    m.subtitleY = m.titleY + 34.0f;
    m.startHeadingY = m.subtitleY + 22.0f + 32.0f;
    m.startFirstY = m.startHeadingY + 24.0f + 8.0f;
    m.recentHeadingY = m.startFirstY + startH + 30.0f;
    m.recentFirstY = m.recentHeadingY + 24.0f + 8.0f;
    return m;
}

ui::Rect Welcome::rowRect(int index) const {
    const Layout m = metrics();
    const int startCount = static_cast<int>(kStartItemCount);
    if (index < startCount) {
        return {m.x - 8.0f, m.startFirstY + static_cast<float>(index) * (kStartRowH + kStartGap), m.w + 16.0f, kStartRowH};
    }
    return {m.x - 8.0f, m.recentFirstY + static_cast<float>(index - startCount) * (kRecentRowH + kRecentGap), m.w + 16.0f, kRecentRowH};
}

int Welcome::hit(float x, float y) const {
    const int total = static_cast<int>(kStartItemCount + recent_.size() + (recent_.empty() ? 0 : 1));
    for (int i = 0; i < total; ++i)
        if (rowRect(i).contains(x, y)) return i;
    return -1;
}

json::Value Welcome::testState() const {
    const auto items = startItems();
    auto actions = json::Value::makeArray();
    for (size_t i = 0; i < items.size(); ++i) {
        const ui::Rect r = rowRect(static_cast<int>(i));
        actions.push(json::Value::makeObject()
                         .set("label", items[i].label)
                         .set("shortcut", items[i].shortcut)
                         .set("x", px(r.x))
                         .set("y", px(r.y))
                         .set("w", px(r.w))
                         .set("h", px(r.h)));
    }
    auto recent = json::Value::makeArray();
    for (size_t i = 0; i < recent_.size(); ++i) {
        const ui::Rect r = rowRect(static_cast<int>(items.size() + i));
        recent.push(json::Value::makeObject()
                        .set("name", core::toUtf8(recent_[i].filename().wstring()))
                        .set("path", core::pathUtf8(recent_[i]))
                        .set("x", px(r.x))
                        .set("y", px(r.y))
                        .set("w", px(r.w))
                        .set("h", px(r.h)));
    }
    auto out = json::Value::makeObject()
                   .set("subtitle", core::tr("C++20 / Win32 ネイティブ エディター"))
                   .set("startHeading", core::tr("開始"))
                   .set("recentHeading", core::tr("最近"))
                   .set("emptyHint", core::tr("フォルダーをここに落としても開けます"))
                   .set("actions", std::move(actions))
                   .set("recent", std::move(recent));
    if (const int mi = moreIndex(); mi >= 0) {
        const ui::Rect r = rowRect(mi);
        out.set("more", json::Value::makeObject()
                            .set("label", core::tr("その他…"))
                            .set("x", px(r.x))
                            .set("y", px(r.y))
                            .set("w", px(r.w))
                            .set("h", px(r.h)));
    }
    return out;
}

void Welcome::paint(ui::Canvas& c) {
    c.fill(client(), theme::editorBg);
    const Layout m = metrics();
    const auto items = startItems();

    // 左上寄りに題と副題
    c.text("PrestoIDE", {m.x, m.titleY, m.w, 34.0f}, theme::text, ui::Font::Title);
    c.text(core::tr("C++20 / Win32 ネイティブ エディター"), {m.x, m.subtitleY, m.w, 22.0f}, theme::textDim, ui::Font::Ui);

    // 開始
    c.text(core::tr("開始"), {m.x, m.startHeadingY, m.w, 24.0f}, theme::text, ui::Font::UiBold);
    for (size_t i = 0; i < items.size(); ++i) {
        const int idx = static_cast<int>(i);
        const ui::Rect r = rowRect(idx);
        if (hover_ == idx) c.fill(r, theme::hover, 6.0f);
        const auto& item = items[i];
        c.icon(item.icon, {r.x + 8.0f, r.y, 20.0f, r.h}, theme::link, 15.0f);
        const float textX = r.x + 34.0f;
        const float labelW = ui::measureText(item.label, ui::Font::Ui);
        c.text(item.label, {textX, r.y, std::min(labelW + 4.0f, r.x + r.w - textX - 8.0f), r.h}, theme::link, ui::Font::Ui);
        if (item.shortcut[0] != '\0') {
            const float keyX = textX + labelW + 10.0f;
            if (keyX < r.x + r.w - 8.0f) {
                c.text(item.shortcut, {keyX, r.y, r.x + r.w - keyX - 8.0f, r.h}, theme::textDim, ui::Font::UiSmall);
            }
        }
    }

    // 最近
    c.text(core::tr("最近"), {m.x, m.recentHeadingY, m.w, 24.0f}, theme::text, ui::Font::UiBold);
    if (recent_.empty()) {
        c.text(core::tr("フォルダーをここに落としても開けます"), {m.x, m.recentFirstY, m.w, 24.0f}, theme::textDim, ui::Font::UiSmall);
        return;
    }
    std::error_code ec;
    for (size_t i = 0; i < recent_.size(); ++i) {
        const int idx = static_cast<int>(kStartItemCount + i);
        const ui::Rect r = rowRect(idx);
        if (hover_ == idx) c.fill(r, theme::hover, 6.0f);
        const bool isDir = std::filesystem::is_directory(recent_[i], ec);
        c.icon(isDir ? ui::Icon::Folder : ui::Icon::File, {r.x + 8.0f, r.y, 18.0f, r.h}, theme::textDim, 14.0f);
        const std::string name = core::toUtf8(recent_[i].filename().wstring());
        const float nameX = r.x + 32.0f;
        const float maxNameW = std::min(ui::measureText(name, ui::Font::Ui) + 4.0f, r.w * 0.48f);
        c.text(name, {nameX, r.y, maxNameW, r.h}, theme::link, ui::Font::Ui);
        const float pathX = nameX + maxNameW + 10.0f;
        if (pathX < r.x + r.w - 8.0f) {
            c.text(core::pathUtf8(recent_[i].parent_path()), {pathX, r.y, r.x + r.w - pathX - 8.0f, r.h}, theme::textDim, ui::Font::UiSmall);
        }
    }
    const int mi = moreIndex();
    const ui::Rect mr = rowRect(mi);
    if (hover_ == mi) c.fill(mr, theme::hover, 6.0f);
    c.text(core::tr("その他…"), {mr.x + 8.0f, mr.y, mr.w - 16.0f, mr.h}, theme::link, ui::Font::Ui);
}

void Welcome::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    const int h = e.kind == Kind::Leave ? -1 : hit(e.x, e.y);
    if (h != hover_) {
        hover_ = h;
        invalidate();
    }
    if (e.kind != Kind::Up || e.button != ui::MouseEvent::Button::Left || h < 0) return;
    if (h == 0) {
        if (newProject) newProject();
    } else if (h == 1) {
        if (openFolder) openFolder();
    } else if (h == 2) {
        if (openFile) openFile();
    } else if (h == moreIndex()) {
        if (openRecent) openRecent();
    } else if (open) {
        open(std::filesystem::path(recent_[static_cast<size_t>(h) - kStartItemCount]));
    }
}

HCURSOR Welcome::cursor(float x, float y) { return hit(x, y) >= 0 ? LoadCursorW(nullptr, IDC_HAND) : nullptr; }

}  // namespace app
