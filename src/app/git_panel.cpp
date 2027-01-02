#include "app/git_panel.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/i18n.h"

namespace app {

namespace theme = ui::theme;

namespace {

constexpr float kPad = 8, kHeaderH = 26, kUnpushedHeaderH = 22, kMessageH = 64, kButtonH = 26, kNoteH = 18, kAmendH = 20;
constexpr float kStashW = 44, kHistoryW = 50, kHistoryH = 20;
constexpr UINT_PTR kPushTip = 1;

}  // namespace

ui::Color gitMarkColor(char mark) {
    switch (mark) {
        case 'A': return theme::ok;
        case 'D': return theme::textDim;
        case 'U': return theme::error;
        case '?': return theme::warning;
        default: return theme::info;
    }
}

char gitMark(const GitEntry& e) {
    if (e.conflicted) return 'U';
    if (e.index == '?') return '?';
    if (e.work == 'D') return 'D';
    return e.index != '.' ? e.index : e.work;
}

GitPanel::GitPanel(HWND parent) : Widget(parent, {.focusable = true}) {}

void GitPanel::setAmending(bool on) {
    if (std::exchange(amend_, on) != on) invalidate();
}

GitPanel::~GitPanel() {
    if (hoverPush_) ui::hideTip();
}

// ---- 中身 ----

void GitPanel::build() {
    if (list_) return;
    list_ = std::make_unique<ui::ListView>(hwnd());
    list_->selectionChanged.connect([this](int i) { choose(i); });
    list_->activated.connect([this](int i) {
        if (i >= 0 && i < static_cast<int>(entries_.size()) && open) open(GitEntry(entries_[static_cast<size_t>(i)]));
    });
    list_->checked.connect([this](int i, bool on) {
        if (i >= 0 && i < static_cast<int>(entries_.size())) check(std::string(entries_[static_cast<size_t>(i)].path), on);
    });
    list_->contextMenu.connect([this](int i, POINT at) { entryMenu(i, at); });
    unpushedList_ = std::make_unique<ui::ListView>(hwnd());
    unpushedList_->selectionChanged.connect([this](int i) { chooseUnpushed(i); });
    input_ = std::make_unique<ui::TextBox>(hwnd(), core::tr("メッセージ (Ctrl+Enter でコミット)"), true);
    input_->changed.connect([this] { input_->setInvalid(false); });
    input_->onKey = [this](const ui::KeyChord& k) {
        if (k.vk != VK_RETURN || !k.ctrl || k.alt || k.shift) return false;  // ただの Enter は改行
        if (commit) commit();
        return true;
    };
    setMode(mode_);
    refreshRows();
    refreshUnpushedRows();
    layout();
}

void GitPanel::setMode(Mode m) {
    mode_ = m;
    if (m == Mode::None && hoverPush_) {
        hoverPush_ = false;
        stopTimer(kPushTip);
        ui::hideTip();
    }
    if (list_) {
        const bool on = m != Mode::None;
        if (!on && focused()) SetFocus(hwnd());  // 隠れる部品にフォーカスを残さない
        list_->setEmptyText(m == Mode::Loading ? core::tr("調べています…") : core::tr("変更はありません"));
        list_->show(on);
        if (unpushedList_) unpushedList_->show(on && unpushedTotal_ > 0 && !unpushed_.empty());
        input_->show(on);
        layout();
    }
    invalidate();
}

void GitPanel::setEntries(std::vector<GitEntry> list) {
    const auto has = [](const std::vector<GitEntry>& in, const std::string& path) {
        return std::ranges::any_of(in, [&](const GitEntry& e) { return e.path == path; });
    };
    std::erase_if(unchecked_, [&](const std::string& p) { return !has(list, p); });
    std::set<std::string> known;
    for (const auto& e : entries_) known.insert(e.path);
    for (const auto& e : list)  // 中にある別のリポジトリは、気づかずにコミットしないよう外しておく
        if (e.path.ends_with('/') && !known.contains(e.path)) unchecked_.insert(e.path);

    const int before = list_ ? list_->selected() : -1;
    entries_ = std::move(list);
    if (!has(entries_, selected_)) {
        // 選んでいたものが消えたら、同じ位置のもの
        const size_t at = std::min(static_cast<size_t>(std::max(before, 0)), entries_.empty() ? 0 : entries_.size() - 1);
        selected_ = entries_.empty() ? std::string() : entries_[at].path;
    }
    refreshRows();
}

void GitPanel::refreshRows() {
    if (!list_) return;
    list_->setRows(static_cast<int>(entries_.size()), [this](int i) { return row(i); });
    const auto it = std::ranges::find(entries_, selected_, &GitEntry::path);
    list_->select(it == entries_.end() ? -1 : static_cast<int>(it - entries_.begin()), false);
}

ui::Row GitPanel::row(int index) const {
    const GitEntry& e = entries_[static_cast<size_t>(index)];
    const char mark = gitMark(e);
    ui::Row r;
    r.check = isChecked(e.path) ? ui::Row::Check::On : ui::Row::Check::Off;
    const size_t slash = e.path.size() < 2 ? std::string::npos : e.path.rfind('/', e.path.size() - 2);
    const std::string name = slash == std::string::npos ? e.path : e.path.substr(slash + 1);
    if (e.path.ends_with('/')) {
        r.icon = ui::Icon::Folder;
        r.iconColor = theme::textDim;
    } else {
        r.fileIcon = ui::fileKindOf(name);
        r.iconColor = ui::fileKindColor(r.fileIcon);
    }
    r.text = std::string(1, mark) + " " + name;
    r.color = gitMarkColor(mark);
    if (slash != std::string::npos) r.detail = e.path.substr(0, slash);
    if (!e.oldPath.empty()) r.detail += (r.detail.empty() ? "← " : "  ← ") + e.oldPath;
    return r;
}

bool GitPanel::check(const std::string& path, bool on) {
    if (std::ranges::find(entries_, path, &GitEntry::path) == entries_.end()) return false;
    if (busy_) return true;
    if (on) unchecked_.erase(path);
    else unchecked_.insert(path);
    if (list_) list_->invalidate();
    return true;
}

bool GitPanel::select(const std::string& path) {
    const auto it = std::ranges::find(entries_, path, &GitEntry::path);
    if (it == entries_.end()) return false;
    const int index = static_cast<int>(it - entries_.begin());
    if (list_) list_->select(index);
    choose(index);
    return true;
}

const GitEntry* GitPanel::selected() const {
    const auto it = std::ranges::find(entries_, selected_, &GitEntry::path);
    return it == entries_.end() ? nullptr : &*it;
}

void GitPanel::choose(int index) {
    if (index < 0 || index >= static_cast<int>(entries_.size())) return;
    const GitEntry e = entries_[static_cast<size_t>(index)];
    selected_ = e.path;
    if (selectionChanged) selectionChanged(e);
}

void GitPanel::setUnpushed(std::vector<GitCommit> commits, int total) {
    unpushed_ = std::move(commits);
    unpushedTotal_ = std::max(total, static_cast<int>(unpushed_.size()));
    if (!selectedUnpushed_.empty() && std::ranges::find(unpushed_, selectedUnpushed_, &GitCommit::hash) == unpushed_.end())
        selectedUnpushed_.clear();
    refreshUnpushedRows();
    layout();
}

void GitPanel::refreshUnpushedRows() {
    if (!unpushedList_) return;
    unpushedList_->setRows(static_cast<int>(unpushed_.size()), [this](int i) { return unpushedRow(i); });
    const auto it = selectedUnpushed_.empty() ? unpushed_.end() : std::ranges::find(unpushed_, selectedUnpushed_, &GitCommit::hash);
    unpushedList_->select(it == unpushed_.end() ? -1 : static_cast<int>(it - unpushed_.begin()), false);
}

ui::Row GitPanel::unpushedRow(int index) const {
    const GitCommit& c = unpushed_[static_cast<size_t>(index)];
    ui::Row r;
    r.text = c.subject;
    r.color = theme::text;
    return r;
}

void GitPanel::chooseUnpushed(int index) {
    if (index < 0 || index >= static_cast<int>(unpushed_.size())) return;
    const std::string hash = unpushed_[static_cast<size_t>(index)].hash;
    selectedUnpushed_ = hash;
    if (unpushedSelected) unpushedSelected(hash);
}

bool GitPanel::selectUnpushed(const std::string& hashOrSubject) {
    for (size_t i = 0; i < unpushed_.size(); ++i) {
        if (unpushed_[i].hash == hashOrSubject || unpushed_[i].subject == hashOrSubject ||
            (!hashOrSubject.empty() && unpushed_[i].hash.starts_with(hashOrSubject))) {
            const int index = static_cast<int>(i);
            if (unpushedList_) unpushedList_->select(index);
            chooseUnpushed(index);
            return true;
        }
    }
    return false;
}

void GitPanel::setPushState(GitPushState state) {
    const bool hadButton = showPushButton();
    push_ = std::move(state);
    if (push_.behind <= 0 && hoverPush_) {
        stopTimer(kPushTip);
        ui::hideTip();
    }
    if (hadButton != showPushButton()) layout();
    else invalidate();
}

bool GitPanel::canDiscard() const { return !busy_ && !push_.pushing && !push_.syncing && !push_.blocked; }

bool GitPanel::canStash() const { return !busy_ && !push_.pushing && !push_.syncing && !push_.blocked; }

void GitPanel::entryMenu(int index, POINT screen) {
    if (mode_ != Mode::Ready || index < 0 || index >= static_cast<int>(entries_.size())) return;
    const GitEntry entry = entries_[static_cast<size_t>(index)];
    if (selected_ != entry.path) {  // 右クリックした行を選ぶ (差分もそれに合わせる)
        list_->select(index, true);
        choose(index);
    }
    const bool isFile = !entry.path.ends_with('/');
    const bool canOpen = isFile && entry.work != 'D' && entry.index != 'D';
    ui::popupMenu(GetAncestor(hwnd(), GA_ROOT), screen,
                  {{core::tr("差分をエディタで開く"), [this, entry] {
                        if (openDiff) openDiff(entry);
                    }, isFile},
                   {core::tr("ファイルを開く"), [this, entry] {
                        if (open) open(entry);
                    }, canOpen},
                   {core::tr("変更を破棄…"), [this, entry] {
                        if (discard) discard(entry);
                    }, canDiscard()}});
}

bool GitPanel::isDetached() const { return push_.branch.empty() || push_.branch == "(detached)"; }

SyncButtons GitPanel::syncButtons() const {
    return app::syncButtons({push_.hasRemote, !push_.upstream.empty() && !push_.upstreamGone, isDetached(),
                             busy_ || push_.pushing || push_.syncing || push_.blocked});
}

std::string GitPanel::pullLabel() const {
    if (push_.behind > 0) return core::trf("プル {}↓", push_.behind);
    return core::tr("プル");
}

bool GitPanel::showPushButton() const {
    return mode_ == Mode::Ready && (push_.pushing || (push_.hasRemote && !isDetached()));
}

bool GitPanel::canPush() const {
    return mode_ == Mode::Ready && !push_.pushing && push_.hasRemote && !isDetached() && push_.unpushed > 0;
}

std::string GitPanel::pushLabel() const {
    if (push_.pushing)
        return push_.hasUpstream ? core::tr("プッシュしています...") : core::trf("Branch \"{}\" を発行しています...", push_.branch);
    if (!push_.hasUpstream) return core::trf("Branch \"{}\" の発行", push_.branch);
    if (push_.unpushed > 0) return core::trf("プッシュ {}↑", push_.unpushed);
    return core::tr("プッシュ");
}

// ---- メッセージ ----

std::string GitPanel::message() const { return input_ ? input_->text() : std::string(); }

void GitPanel::setMessage(const std::string& text) {
    if (input_) input_->setText(text);
}

void GitPanel::rejectMessage() {
    if (!input_) return;
    input_->setInvalid(true);
    input_->focusInput();
}

void GitPanel::setNote(const std::string& text, ui::Color color) {
    note_ = text;
    noteColor_ = color;
    invalidate();
}

void GitPanel::setBusy(bool busy) {
    busy_ = busy;
    invalidate();
}

void GitPanel::focusList() {
    build();
    if (list_ && mode_ != Mode::None) list_->focus();
    else focus();
}

void GitPanel::focusMessage() {
    build();
    if (input_ && mode_ != Mode::None) input_->focusInput();
    else focus();
}

// ---- ウィンドウ ----

bool GitPanel::message(UINT m, WPARAM w, LPARAM l, LRESULT&) {
    if (m == WM_SHOWWINDOW && w && l == 0) {
        build();
        if (shown) shown();
    }
    return false;
}

void GitPanel::layout() {
    if (!list_) return;
    const ui::Rect r = client();
    const float w = std::max(r.w - kPad * 2, 0.0f);
    historyButton_ = {std::max(r.w - kPad - kHistoryW, kPad), (kHeaderH - kHistoryH) / 2, std::min(kHistoryW, w), kHistoryH};
    if (mode_ == Mode::Ready) {
        const float stashX = std::max(historyButton_.x - 4 - kStashW, kPad);
        stashButton_ = {stashX, (kHeaderH - kHistoryH) / 2, std::max(historyButton_.x - 4 - stashX, 0.0f), kHistoryH};
        branchButton_ = {kPad, (kHeaderH - kHistoryH) / 2, std::max(stashButton_.x - kPad - 6, 0.0f), kHistoryH};
    } else {
        stashButton_ = {};
        branchButton_ = {kPad, (kHeaderH - kHistoryH) / 2, std::max(historyButton_.x - kPad - 6, 0.0f), kHistoryH};
    }
    const float noteY = std::max(r.h - kPad - kNoteH, kHeaderH);
    float bottomY = noteY - 4;
    if (showPushButton()) {
        const float pushY = std::max(bottomY - kButtonH, kHeaderH);
        pushButton_ = {kPad, pushY, w, kButtonH};
        bottomY = pushY - 4;
    } else {
        pushButton_ = {};
    }
    if (mode_ == Mode::Ready && push_.hasRemote) {
        const float syncY = std::max(bottomY - kButtonH, kHeaderH);
        const float half = std::max((w - 4) / 2, 0.0f);
        fetchButton_ = {kPad, syncY, half, kButtonH};
        pullButton_ = {kPad + half + 4, syncY, half, kButtonH};
        bottomY = syncY - 4;
    } else {
        fetchButton_ = pullButton_ = {};
    }
    const float buttonY = std::max(bottomY - kButtonH, kHeaderH);
    const float amendY = std::max(buttonY - 2 - kAmendH, kHeaderH);
    const float inputH = std::clamp((r.h - kHeaderH) * 0.20f, 44.0f, std::max(kMessageH, 44.0f));
    const float inputY = std::max(amendY - 4 - inputH, kHeaderH);
    float listBottom = std::max(inputY - 6, kHeaderH);

    const bool hasUnpushed = mode_ != Mode::None && unpushedTotal_ > 0 && !unpushed_.empty();
    if (hasUnpushed && unpushedList_) {
        const float avail = std::max(listBottom - kHeaderH, 0.0f);
        const float maxSection = std::max(r.h / 3.0f, kUnpushedHeaderH + theme::rowHeight);
        const float desiredList = static_cast<float>(unpushed_.size()) * theme::rowHeight;
        const float listH = std::min(desiredList, std::max(maxSection - kUnpushedHeaderH, theme::rowHeight));
        const float sectionH = std::min(kUnpushedHeaderH + listH, std::max(avail - theme::rowHeight, 0.0f));
        if (sectionH > kUnpushedHeaderH) {
            const float sectionY = listBottom - sectionH;
            unpushedHeader_ = {0, sectionY, r.w, kUnpushedHeaderH};
            unpushedList_->setBounds({0, px(sectionY + kUnpushedHeaderH), px(r.w), px(listBottom)});
            unpushedList_->show(true);
            listBottom = sectionY;
        } else {
            unpushedHeader_ = {};
            unpushedList_->show(false);
        }
    } else {
        unpushedHeader_ = {};
        if (unpushedList_) unpushedList_->show(false);
    }

    noteRect_ = {kPad + 2, noteY, std::max(w - 4, 0.0f), kNoteH};
    commitButton_ = {kPad, buttonY, w, kButtonH};
    amendRect_ = {kPad, amendY, w, kAmendH};
    list_->setBounds({0, px(kHeaderH), px(r.w), px(listBottom)});
    input_->setBounds({px(kPad), px(inputY), px(kPad + w), px(inputY + std::max(amendY - 4 - inputY, 0.0f))});
    invalidate();
}

void GitPanel::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    if (mode_ == Mode::None) {
        c.text(core::tr("Git のリポジトリではありません"), r.inset(kPad, 0), theme::textDim, ui::Font::Ui, ui::Align::Center);
        return;
    }
    if (!list_) return;
    // 上のバー (履歴を開くボタン)
    if (mode_ == Mode::Ready && !push_.branch.empty()) {
        const bool branchOn = !busy_;
        c.fill(branchButton_, hoverBranch_ && branchOn ? theme::hover : theme::panelBg, 4);
        c.text("⎇ " + push_.branch + " ▾", branchButton_.inset(6, 0), branchOn ? theme::text : theme::textDisabled, ui::Font::UiSmall);
    } else {
        const float rightEdge = stashButton_.w > 0 ? stashButton_.x : historyButton_.x;
        c.text(core::tr("変更"), {kPad + 2, 0, std::max(rightEdge - kPad - 6, 0.0f), kHeaderH}, theme::textDim, ui::Font::UiSmall);
    }
    if (mode_ == Mode::Ready && stashButton_.w > 0) {
        const bool stashOn = canStash();
        c.fill(stashButton_, stashOn && hoverStash_ ? theme::hover : theme::panelBg, 4);
        c.frame(stashButton_, stashOn && hoverStash_ ? theme::accent : theme::border, 4);
        c.text(core::tr("退避"), stashButton_, stashOn ? (hoverStash_ ? theme::text : theme::textDim) : theme::textDisabled, ui::Font::UiSmall, ui::Align::Center);
    }
    c.fill(historyButton_, hoverHistory_ ? theme::hover : theme::panelBg, 4);
    c.frame(historyButton_, theme::border, 4);
    c.text(core::tr("グラフ"), historyButton_, hoverHistory_ ? theme::text : theme::textDim, ui::Font::UiSmall, ui::Align::Center);
    c.line(0, kHeaderH - 0.5f, r.w, kHeaderH - 0.5f, theme::border);

    // 未 push コミットの見出し
    if (unpushedHeader_.h > 0) {
        c.line(0, unpushedHeader_.y + 0.5f, r.w, unpushedHeader_.y + 0.5f, theme::border);
        const std::string title = core::trf("プッシュしていないコミット {} 件", unpushedTotal_);
        c.text(title, {kPad + 2, unpushedHeader_.y, std::max(r.w - kPad * 2 - 4, 0.0f), unpushedHeader_.h}, theme::textDim, ui::Font::UiSmall);
    }

    // 下のコミットボタン・push ボタン・1 行の知らせ
    const bool on = !busy_ && mode_ == Mode::Ready;
    c.fill(commitButton_, on ? hoverCommit_ ? theme::link : theme::accent : theme::hover, 4);
    const char* label = busy_ ? (amend_ ? core::tr("コミットを修正しています...") : core::tr("変更点をコミットしています..."))
                              : (amend_ ? core::tr("コミットを修正") : core::tr("コミット"));
    c.text(label, commitButton_.inset(4, 0), on ? theme::text : theme::textDim, ui::Font::Ui, ui::Align::Center);

    // 直前のコミットを直す (amend) チェック
    {
        const ui::Rect box{amendRect_.x + 2, amendRect_.y + (amendRect_.h - 12) / 2, 12, 12};
        const ui::Color fg = on ? theme::text : theme::textDisabled;
        c.fill(box, amend_ ? theme::accent : theme::panelBg, 2);
        c.frame(box, on && hoverAmend_ ? theme::accent : theme::border, 2);
        if (amend_) c.text("✓", box, theme::text, ui::Font::UiSmall, ui::Align::Center);
        c.text(core::tr("直前のコミットを修正 (Amend)"), {amendRect_.x + 20, amendRect_.y, std::max(amendRect_.w - 20, 0.0f), amendRect_.h}, fg, ui::Font::UiSmall);
    }

    if (pushButton_.h > 0) {
        const bool pushOn = canPush();
        c.fill(pushButton_, pushOn && hoverPush_ ? theme::hover : theme::panelBg, 4);
        c.frame(pushButton_, pushOn && hoverPush_ ? theme::accent : theme::border, 4);
        const ui::Color fg = pushOn ? theme::text : theme::textDisabled;
        const std::string pLabel = pushLabel();
        if (push_.behind > 0 && !push_.pushing) {
            const std::string behindText = "↓" + std::to_string(push_.behind);
            const float behindW = std::ceil(ui::measureText(behindText, ui::Font::UiSmall)) + 8.0f;
            if (pushButton_.w >= behindW + 48.0f) {
                const ui::Rect mainRect{pushButton_.x + 6, pushButton_.y, std::max(pushButton_.w - 12 - behindW, 0.0f), pushButton_.h};
                const ui::Rect behindRect{pushButton_.x + pushButton_.w - behindW - 4, pushButton_.y, behindW, pushButton_.h};
                c.text(pLabel, mainRect, fg, ui::Font::Ui, ui::Align::Center);
                c.text(behindText, behindRect, pushOn ? theme::warning : theme::textDim, ui::Font::UiSmall, ui::Align::Right);
            } else {
                c.text(pLabel + " " + behindText, pushButton_.inset(4, 0), fg, ui::Font::Ui, ui::Align::Center);
            }
        } else {
            c.text(pLabel, pushButton_.inset(6, 0), fg, ui::Font::Ui, ui::Align::Center);
        }
    }

    if (fetchButton_.h > 0) {
        const SyncButtons sb = syncButtons();
        const auto draw = [&](const ui::Rect& r, bool on, bool hover, const std::string& label) {
            c.fill(r, on && hover ? theme::hover : theme::panelBg, 4);
            c.frame(r, on && hover ? theme::accent : theme::border, 4);
            c.text(label, r.inset(4, 0), on ? theme::text : theme::textDisabled, ui::Font::Ui, ui::Align::Center);
        };
        draw(fetchButton_, sb.fetch, hoverFetch_, push_.syncing ? core::tr("取得しています...") : core::tr("フェッチ"));
        draw(pullButton_, sb.pull, hoverPull_, pullLabel());
    }

    if (!note_.empty()) c.text(note_, noteRect_, noteColor_, ui::Font::UiSmall);
}

void GitPanel::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    const bool active = list_ && mode_ != Mode::None && e.kind != Kind::Leave;
    const bool overAmend = active && mode_ == Mode::Ready && amendRect_.contains(e.x, e.y);
    const bool overCommit = active && mode_ == Mode::Ready && commitButton_.contains(e.x, e.y);
    const bool overPush = active && pushButton_.h > 0 && pushButton_.contains(e.x, e.y);
    const bool overFetch = active && fetchButton_.h > 0 && fetchButton_.contains(e.x, e.y);
    const bool overPull = active && pullButton_.h > 0 && pullButton_.contains(e.x, e.y);
    const bool overStash = active && mode_ == Mode::Ready && stashButton_.w > 0 && stashButton_.contains(e.x, e.y);
    const bool overHistory = active && historyButton_.contains(e.x, e.y);
    const bool overBranch = active && mode_ == Mode::Ready && !push_.branch.empty() && branchButton_.contains(e.x, e.y);
    const bool c1 = std::exchange(hoverCommit_, overCommit) != overCommit;
    const bool c2 = std::exchange(hoverHistory_, overHistory) != overHistory;
    const bool c3 = std::exchange(hoverPush_, overPush) != overPush;
    const bool c4 = std::exchange(hoverBranch_, overBranch) != overBranch;
    if (c3) {
        ui::hideTip();
        stopTimer(kPushTip);
        if (overPush && push_.behind > 0) startTimer(kPushTip, 400);
    }
    const bool c5 = std::exchange(hoverFetch_, overFetch) != overFetch;
    const bool c6 = std::exchange(hoverPull_, overPull) != overPull;
    const bool c7 = std::exchange(hoverAmend_, overAmend) != overAmend;
    const bool c8 = std::exchange(hoverStash_, overStash) != overStash;
    if (c1 || c2 || c3 || c4 || c5 || c6 || c7 || c8) invalidate();
    if (e.button != ui::MouseEvent::Button::Left) return;
    if (e.kind == Kind::Down) {
        ui::hideTip();
        stopTimer(kPushTip);
        pressedCommit_ = overCommit;
        pressedAmend_ = overAmend && !busy_;
        pressedPush_ = overPush && canPush();
        pressedFetch_ = overFetch && syncButtons().fetch;
        pressedPull_ = overPull && syncButtons().pull;
        pressedStash_ = overStash && canStash();
        pressedHistory_ = overHistory;
        pressedBranch_ = overBranch && !busy_;
    } else if (e.kind == Kind::Up) {
        if (std::exchange(pressedAmend_, false) && overAmend && !busy_ && amendToggled) {
            amend_ = !amend_;
            invalidate();
            amendToggled();
        }
        if (std::exchange(pressedCommit_, false) && overCommit && !busy_ && commit) commit();
        if (std::exchange(pressedPush_, false) && overPush && canPush() && push) push();
        if (std::exchange(pressedFetch_, false) && overFetch && syncButtons().fetch && fetch) fetch();
        if (std::exchange(pressedPull_, false) && overPull && syncButtons().pull && pull) pull();
        if (std::exchange(pressedStash_, false) && overStash && canStash()) {
            POINT p{px(stashButton_.x), px(stashButton_.y + stashButton_.h)};
            ClientToScreen(hwnd(), &p);
            const bool ok = canStash();
            ui::popupMenu(GetAncestor(hwnd(), GA_ROOT), p,
                          {{core::tr("変更を退避…"), [this] {
                                if (stashSave) stashSave();
                            }, ok},
                           {core::tr("退避した変更を戻す…"), [this] {
                                if (openStashes) openStashes();
                            }, ok}});
        }
        if (std::exchange(pressedHistory_, false) && overHistory && openHistory) openHistory();
        if (std::exchange(pressedBranch_, false) && overBranch && !busy_ && openBranches) openBranches();
    }
}

void GitPanel::onTimer(UINT_PTR id) {
    if (id != kPushTip) return;
    stopTimer(kPushTip);
    if (!hoverPush_ || push_.behind <= 0) return;
    POINT p{px(pushButton_.x), px(pushButton_.y - 4)};
    ClientToScreen(hwnd(), &p);
    ui::showTip(hwnd(), p, core::tr("最後にフェッチした時点の情報"), {.above = true});
}

}  // namespace app
