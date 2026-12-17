#include "app/search_panel.h"

#include <algorithm>

#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr float kRow1 = 34, kRow2 = 22, kHeader = kRow1 + kRow2, kButton = 22, kGap = 2, kPad = 6;
constexpr size_t kLead = 60;  // 一致がこれより右なら、行の前を省く

float boxWidth(float w) { return std::max(w - kPad * 2 - 4 - (3 * kButton + 2 * kGap), 40.0f); }

// 行の前の空白を落とす。一致が右の方にあるときは、その少し手前から出す
std::string shownText(const Match& m) {
    const std::string& line = m.lineText;
    size_t from = std::min(line.find_first_not_of(" \t"), line.size());
    const auto at = static_cast<size_t>(m.col);
    const bool cut = at < line.size() && at > from + kLead;
    if (cut) {
        from = at - kLead / 2;
        while (from < at && (static_cast<unsigned char>(line[from]) & 0xC0) == 0x80) ++from;  // 文字の途中から始めない
    }
    std::string r = (cut ? "…" : "") + line.substr(from);
    std::ranges::replace(r, '\t', ' ');
    return r;
}

}  // namespace

SearchPanel::SearchPanel(Shell& shell) : Widget(shell.leftParent()), shell_(shell), box_(hwnd(), core::tr("プロジェクト全体から検索")), list_(hwnd()) {
    const json::Value saved = shell_.saved()["search"];
    options_.matchCase = saved["case"].truthy();
    options_.wholeWord = saved["word"].truthy();
    options_.regex = saved["regex"].truthy();
    box_.changed.connect([this] { queryChanged(); });
    box_.onKey = [this](const ui::KeyChord& k) { return inputKey(k); };
    list_.activated.connect([this](int i) { open(i); });
    LeftPanel p;
    p.id = "search";
    p.title = core::tr("検索");
    p.icon = ui::Icon::Search;
    p.hwnd = hwnd();
    p.focus = [this] { box_.focusInput(); };
    shell_.addLeft(std::move(p));
}

void SearchPanel::reveal(bool toList) {
    shell_.showLeft("search", true);
    if (toList) list_.focus();
}

void SearchPanel::toggle() {
    if (hasFocus()) shell_.hideLeft();
    else reveal(false);
}

Query SearchPanel::query() const {
    Query q = options_;
    q.text = box_.text();
    return q;
}

void SearchPanel::flip(bool Query::*option) {
    options_.*option = !(options_.*option);
    auto saved = json::Value::makeObject();
    saved.set("case", options_.matchCase).set("word", options_.wholeWord).set("regex", options_.regex);
    shell_.saved().set("search", std::move(saved));
    invalidate();
    queryChanged();
}

// ---- 一覧 ----

void SearchPanel::clear() {
    groups_.clear();
    rows_.clear();
    matches_ = 0;
    list_.setRows(0, nullptr);
    list_.select(-1);
}

void SearchPanel::append(std::vector<FileMatches> part) {
    for (auto& f : part) {
        if (f.matches.empty()) continue;
        Group g;
        g.name = core::toUtf8(f.file.filename().wstring());
        const fs::path folder = f.file.parent_path(), relative = folder.lexically_relative(shell_.root());
        if (relative.empty() || *relative.begin() == L"..") g.folder = core::pathUtf8(folder);
        else if (relative != L".") g.folder = core::pathUtf8(relative);
        g.digits = std::to_string(f.matches.back().line + 1).size();
        const int group = static_cast<int>(groups_.size()), count = static_cast<int>(f.matches.size());
        rows_.push_back({group, -1});
        for (int i = 0; i < count; ++i) rows_.push_back({group, i});
        matches_ += count;
        g.found = std::move(f);
        groups_.push_back(std::move(g));
    }
    list_.setRows(static_cast<int>(rows_.size()), [this](int i) { return row(i); });
    if (list_.selected() < 0 && rows_.size() > 1) list_.select(1);
}

std::optional<lsp::Location> SearchPanel::selection() const {
    const int i = list_.selected();
    if (i < 0 || rows_[static_cast<size_t>(i)].match < 0) return std::nullopt;
    const FileMatches& f = groups_[static_cast<size_t>(rows_[static_cast<size_t>(i)].group)].found;
    const Match& m = f.matches[static_cast<size_t>(rows_[static_cast<size_t>(i)].match)];
    return lsp::Location{f.file, {{m.line, m.col}, {m.line, m.col + m.length}}};
}

void SearchPanel::select(const lsp::Location& place) {
    const auto it = std::ranges::find_if(rows_, [&](const RowRef& r) {
        const FileMatches& f = groups_[static_cast<size_t>(r.group)].found;
        if (r.match < 0 || f.file != place.file) return false;
        const Match& m = f.matches[static_cast<size_t>(r.match)];
        return m.line == place.range.start.line && m.col == place.range.start.col;
    });
    if (it != rows_.end()) list_.select(static_cast<int>(it - rows_.begin()));
}

void SearchPanel::setTitle(const std::string& text, bool running, bool error) {
    title_ = text;
    running_ = running;
    error_ = error;
    box_.setInvalid(error);
    list_.setEmptyText(running ? core::tr("探しています…") : error ? text : box_.text().empty() ? "" : core::tr("見つかりません"));
    shell_.setLeftBadge("search", matches_ ? std::to_string(matches_) : "");
    invalidate();
}

ui::Row SearchPanel::row(int index) const {
    const RowRef at = rows_[static_cast<size_t>(index)];
    const Group& g = groups_[static_cast<size_t>(at.group)];
    ui::Row r;
    if (at.match < 0) {
        r.fileIcon = ui::fileKindOf(g.found.file);
        r.iconColor = ui::fileKindColor(r.fileIcon);
        r.text = g.name;
        r.bold = true;
        r.detail = g.folder;
        r.right = std::to_string(g.found.matches.size());
        return r;
    }
    const Match& m = g.found.matches[static_cast<size_t>(at.match)];
    const std::string line = std::to_string(m.line + 1);
    r.depth = 1;
    r.code = true;
    r.text = std::string(g.digits - std::min(g.digits, line.size()), ' ') + line + "  " + shownText(m);
    r.color = theme::code;
    return r;
}

void SearchPanel::open(int index) {
    if (index < 0 || index >= static_cast<int>(rows_.size())) return;
    const RowRef at = rows_[static_cast<size_t>(index)];
    const FileMatches& f = groups_[static_cast<size_t>(at.group)].found;
    const Match& m = f.matches[static_cast<size_t>(std::max(at.match, 0))];  // 見出しなら最初の一致へ
    const fs::path file = f.file;
    shell_.editor().open(file, m.line, m.col);
}

// ---- 入力 ----

bool SearchPanel::inputKey(const ui::KeyChord& k) {
    if (k.ctrl || k.shift || k.alt) return false;
    switch (k.vk) {
        case VK_UP: move(-1); return true;
        case VK_DOWN: move(1); return true;
        case VK_PRIOR: move(-8); return true;
        case VK_NEXT: move(8); return true;
        case VK_RETURN: open(list_.selected()); return true;
        default: return false;
    }
}

void SearchPanel::move(int step) {
    const int n = static_cast<int>(rows_.size()), direction = step < 0 ? -1 : 1;
    int at = list_.selected();
    for (int left = std::abs(step); left > 0; --left) {
        int next = at + direction;
        while (next >= 0 && next < n && rows_[static_cast<size_t>(next)].match < 0) next += direction;
        if (next < 0 || next >= n) break;
        at = next;
    }
    if (at >= 0) list_.select(at);
}

std::vector<SearchPanel::Button> SearchPanel::buttons() const {
    const float x = kPad + boxWidth(client().w) + 4, y = (kRow1 - kButton) / 2, step = kButton + kGap;
    return {{{x, y, kButton, kButton}, &Query::matchCase, "Aa", core::tr("大文字と小文字を区別する (Alt+C)")},
            {{x + step, y, kButton, kButton}, &Query::wholeWord, "W", core::tr("単語単位で検索する (Alt+W)")},
            {{x + 2 * step, y, kButton, kButton}, &Query::regex, ".*", core::tr("正規表現を使用する (Alt+X)")}};
}

void SearchPanel::layout() {
    const ui::Rect r = client();
    box_.setBounds({px(kPad), px(4), px(kPad + boxWidth(r.w)), px(4 + 26)});
    list_.setBounds({0, px(kHeader), px(r.w), std::max(px(r.h), px(kHeader))});
    invalidate();
}

void SearchPanel::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    const auto all = buttons();
    for (size_t i = 0; i < all.size(); ++i) {
        const bool on = options_.*all[i].option;
        if (on) c.fill(all[i].rect, theme::selection, 4);
        else if (hover_ == static_cast<int>(i)) c.fill(all[i].rect, theme::hover, 4);
        c.text(all[i].text, all[i].rect, on ? theme::text : theme::textDim, ui::Font::UiSmall, ui::Align::Center);
    }
    if (r.w > kPad * 2) c.text(title_, {kPad + 2, kRow1, r.w - kPad * 2 - 4, kRow2}, error_ ? theme::error : theme::textDim, ui::Font::UiSmall);
    c.line(0, kHeader - 0.5f, r.w, kHeader - 0.5f, theme::border);
}

void SearchPanel::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    const auto all = buttons();
    int under = -1;
    for (size_t i = 0; i < all.size(); ++i)
        if (e.kind != Kind::Leave && all[i].rect.contains(e.x, e.y)) under = static_cast<int>(i);
    if (std::exchange(hover_, under) != under) {
        invalidate();
        ui::hideTip();
        if (under >= 0) {
            const Button& b = all[static_cast<size_t>(under)];
            POINT p{px(b.rect.x), px(b.rect.y + b.rect.h + 4)};
            ClientToScreen(hwnd(), &p);
            ui::showTip(hwnd(), p, b.tip, {.above = false});
        }
    }
    if ((e.kind == Kind::Down || e.kind == Kind::DoubleClick) && e.button == ui::MouseEvent::Button::Left && under >= 0) {
        ui::hideTip();
        flip(all[static_cast<size_t>(under)].option);
    }
}

// ---- テスト ----

json::Value SearchPanel::testState(bool ready) const {
    auto rows = json::Value::makeArray();
    for (int i = 0; i < std::min(static_cast<int>(rows_.size()), 100); ++i) rows.push(row(i).text);
    auto r = json::Value::makeObject();
    r.set("ready", ready).set("title", title_).set("running", running_).set("files", static_cast<int>(groups_.size()));
    r.set("matches", matches_).set("rows", std::move(rows)).set("selected", list_.selected());
    return r;
}

}  // namespace app
