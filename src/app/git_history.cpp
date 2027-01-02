#include "app/git_history.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <utility>

#include "core/i18n.h"
#include "core/text.h"
#include "editor/sci.h"
#include "ui/controls.h"

#pragma warning(push, 0)
#include "Scintilla.h"
#pragma warning(pop)

namespace app {

namespace theme = ui::theme;
using editor::sci;

namespace {

constexpr float kLaneW = 14.0f, kGraphPad = 10.0f, kMaxGraphW = 160.0f;
constexpr float kMinPaneW = 160.0f;
enum Style : char { kPlain = STYLE_LASTPREDEFINED + 1, kAdded, kRemoved, kHunk, kHeader, kError };

constexpr ui::Color tint(ui::Color c, uint32_t percent) {
    uint32_t rgb = 0;
    for (const int shift : {0, 8, 16}) {
        const uint32_t a = (c.rgb >> shift) & 255, b = (theme::editorBg.rgb >> shift) & 255;
        rgb |= ((a * percent + b * (100 - percent)) / 100) << shift;
    }
    return {rgb};
}

ui::Color laneColor(int index) {
    constexpr size_t n = std::size(theme::gitGraph);
    return theme::gitGraph[static_cast<size_t>(std::max(index, 0)) % n];
}

std::string formatTime(int64_t epoch, const std::tm& today) {
    if (epoch <= 0) return {};
    const __time64_t t = static_cast<__time64_t>(epoch);
    std::tm local{};
    if (_localtime64_s(&local, &t) != 0) return {};
    char buf[32]{};
    if (local.tm_year == today.tm_year && local.tm_mon == today.tm_mon && local.tm_mday == today.tm_mday) {
        std::snprintf(buf, sizeof buf, "%02d:%02d", local.tm_hour, local.tm_min);
    } else {
        std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    }
    return buf;
}

void copyToClipboard(HWND owner, const std::string& utf8) {
    const std::wstring w = core::toWide(utf8);
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* dst = GlobalLock(mem)) {
            std::memcpy(dst, w.c_str(), bytes);
            GlobalUnlock(mem);
            if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
}

}  // namespace

// ---- 左側: コミットの一覧とグラフ ----

class GitHistoryPanel::LogList : public ui::Widget {
public:
    explicit LogList(HWND parent) : Widget(parent, {.focusable = true, .vscroll = true}) {}

    void setEmptyText(std::string text) {
        emptyText_ = std::move(text);
        invalidate();
    }

    void setUncommittedCount(int count) {
        count = std::max(count, 0);
        const bool hadRow = uncommitted_ > 0;
        const bool hasRow = count > 0;
        uncommitted_ = count;
        if (hadRow != hasRow) {
            if (selected_ >= 0) {
                if (hasRow) ++selected_;
                else selected_ = selected_ == 0 ? -1 : selected_ - 1;
            }
            updateScroll(scrollPos());
        }
        invalidate();
    }

    void setCommits(std::vector<GitCommit> commits, bool hasMore) {
        const bool keptUncommitted = uncommitted_ > 0 && selected_ == 0;
        const std::string keptHash = selectedHash();
        const float keptScroll = scrollPos();

        commits_ = std::move(commits);
        graph_.clear();
        graph_.append(commits_);
        hasMore_ = hasMore;
        loadingMore_ = false;

        if (keptUncommitted && uncommitted_ > 0) {
            selected_ = 0;
        } else if (!keptHash.empty()) {
            const auto it = std::ranges::find(commits_, keptHash, &GitCommit::hash);
            if (it != commits_.end()) {
                selected_ = static_cast<int>(it - commits_.begin()) + offset();
            } else {
                selected_ = std::min(selected_, rowCount() - 1);
            }
        } else {
            selected_ = std::min(selected_, rowCount() - 1);
        }
        if (hover_ >= rowCount()) hover_ = -1;
        updateScroll(keptScroll);
        invalidate();
    }

    void appendCommits(std::vector<GitCommit> more, bool hasMore) {
        const float keptScroll = scrollPos();
        graph_.append(more);
        commits_.reserve(commits_.size() + more.size());
        for (auto& c : more) commits_.push_back(std::move(c));
        hasMore_ = hasMore;
        loadingMore_ = false;
        updateScroll(keptScroll);
        invalidate();
    }

    void setLoadingMore(bool loading) { loadingMore_ = loading; }
    void setBusy(bool busy) { busy_ = busy; }

    int rowCount() const { return static_cast<int>(commits_.size()) + offset(); }
    int selectedRow() const { return selected_; }
    int maxColumns() const { return graph_.maxColumns(); }

    std::string selectedHash() const {
        const int idx = selected_ - offset();
        return idx >= 0 && idx < static_cast<int>(commits_.size()) ? commits_[static_cast<size_t>(idx)].hash : std::string();
    }

    std::vector<std::string> topSubjects(int limit) const {
        std::vector<std::string> r;
        const int n = std::min(rowCount(), std::max(limit, 0));
        r.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            if (uncommitted_ > 0 && i == 0) {
                r.push_back(core::trf("未コミットの変更 ({})", uncommitted_));
            } else {
                r.push_back(commits_[static_cast<size_t>(i - offset())].subject);
            }
        }
        return r;
    }

    bool selectRow(int row, bool notify, bool reveal = true) {
        if (row < 0 || row >= rowCount()) return false;
        selected_ = row;
        if (reveal) revealRow(row);
        invalidate();
        if (notify) emitSelection(false);
        checkLoadMore();
        return true;
    }

    bool selectByHashOrSubject(const std::string& key) {
        for (size_t i = 0; i < commits_.size(); ++i) {
            if (commits_[i].hash == key || commits_[i].hash.starts_with(key) || commits_[i].subject == key) {
                return selectRow(static_cast<int>(i) + offset(), true);
            }
        }
        return false;
    }

    std::function<void()> onLoadMore;
    std::function<void(const std::string& hash)> onCommitSelected;
    std::function<void(bool focus)> onUncommittedSelected;
    std::function<void(const std::string& name)> onSwitchBranch;
    std::function<void(const std::string& remoteRef)> onCheckoutRemote;
    std::function<void(const std::string& hash)> onCreateBranchAt;
    std::function<void(const std::string& hash)> onCheckoutCommit;
    std::function<void(const std::string& name)> onDeleteBranch;

protected:
    void layout() override {
        updateScroll(scrollPos());
        checkLoadMore();
    }

    void scrolled() override {
        if (hover_ >= 0) {
            hover_ = -1;
            invalidate();
        }
        checkLoadMore();
    }

    void focusChanged(bool) override { invalidate(); }

    void paint(ui::Canvas& c) override {
        const ui::Rect area = client();
        c.fill(area, theme::panelBg);
        const int total = rowCount();
        if (total == 0) {
            c.text(emptyText_, area.inset(theme::pad, 0), theme::textDim, ui::Font::Ui, ui::Align::Center);
            return;
        }
        const float pos = scrollPos(), h = theme::rowHeight;
        const int first = std::clamp(static_cast<int>(pos / h), 0, total - 1);
        const int last = std::min(static_cast<int>(std::ceil((pos + area.h) / h)), total);
        const bool active = focused();
        const float maxGraph = std::min(kMaxGraphW, area.w * 0.35f);
        const float graphW = std::clamp(kGraphPad * 2 + static_cast<float>(std::max(graph_.maxColumns(), 1)) * kLaneW, 24.0f, std::max(maxGraph, 24.0f));

        __time64_t now = 0;
        _time64(&now);
        std::tm today{};
        _localtime64_s(&today, &now);

        for (int i = first; i < last; ++i) {
            const float y = static_cast<float>(i) * h - pos;
            if (i == selected_) c.fill({0, y, area.w, h}, active ? theme::selection : theme::selectionInactive);
            else if (i == hover_) c.fill({0, y, area.w, h}, theme::hover);

            if (uncommitted_ > 0 && i == 0) {
                paintUncommitted(c, area, y, h, graphW);
                continue;
            }
            const size_t idx = static_cast<size_t>(i - offset());
            paintCommit(c, area, y, h, graphW, commits_[idx], graph_.rows()[idx], today);
        }
    }

    void mouse(const ui::MouseEvent& e) override {
        using Kind = ui::MouseEvent::Kind;
        const int total = rowCount();
        const int under = static_cast<int>(std::floor((e.y + scrollPos()) / theme::rowHeight));
        const bool inside = e.kind != Kind::Leave && client().contains(e.x, e.y) && under >= 0 && under < total;
        const int index = inside ? under : -1;
        if (index != hover_ && (e.kind == Kind::Move || e.kind == Kind::Leave)) {
            hover_ = index;
            invalidate();
        }
        if (index < 0) return;

        if (e.kind == Kind::Up && e.button == ui::MouseEvent::Button::Right) {
            openContextMenu(index, e.x, e.y);
            return;
        }
        const bool left = e.button == ui::MouseEvent::Button::Left;
        if (e.kind != Kind::Down && !(e.kind == Kind::DoubleClick && left)) return;
        selected_ = index;
        revealRow(index);
        invalidate();
        emitSelection(e.kind == Kind::DoubleClick);
        checkLoadMore();
    }

    bool key(const ui::KeyChord& k) override {
        const int total = rowCount();
        if (k.ctrl || k.shift || k.alt || total == 0) return false;
        const int page = std::max(static_cast<int>(client().h / theme::rowHeight) - 1, 1);
        const auto moveTo = [&](int to) {
            to = std::clamp(to, 0, total - 1);
            const bool changed = to != selected_;
            selected_ = to;
            revealRow(to);
            invalidate();
            if (changed) emitSelection(false);
            checkLoadMore();
            return true;
        };
        switch (k.vk) {
            case VK_UP: return moveTo(selected_ < 0 ? total - 1 : selected_ - 1);
            case VK_DOWN: return moveTo(selected_ + 1);
            case VK_PRIOR: return moveTo(selected_ - page);
            case VK_NEXT: return moveTo(selected_ + page);
            case VK_HOME: return moveTo(0);
            case VK_END: return moveTo(total - 1);
            case VK_RETURN:
                if (uncommitted_ > 0 && selected_ == 0 && onUncommittedSelected) {
                    onUncommittedSelected(true);
                    return true;
                }
                return false;
            case VK_APPS:
                if (selected_ >= 0) {
                    openContextMenu(selected_, theme::pad * 3, static_cast<float>(selected_ + 1) * theme::rowHeight - scrollPos());
                    return true;
                }
                return false;
            default: return false;
        }
    }

private:
    int offset() const { return uncommitted_ > 0 ? 1 : 0; }
    static float laneX(int col) { return kGraphPad + (static_cast<float>(col) + 0.5f) * kLaneW; }

    void updateScroll(float pos) {
        const float view = client().h;
        setScroll(static_cast<float>(rowCount()) * theme::rowHeight, view, pos);
    }

    void revealRow(int row) {
        const float view = client().h;
        if (view <= 0 || row < 0) return;
        const float top = static_cast<float>(row) * theme::rowHeight;
        float pos = scrollPos();
        if (top < pos) pos = top;
        else if (top + theme::rowHeight > pos + view) pos = top + theme::rowHeight - view;
        updateScroll(pos);
    }

    void checkLoadMore() {
        if (!hasMore_ || loadingMore_ || !onLoadMore) return;
        const int total = rowCount();
        if (total == 0) return;
        const float view = client().h;
        const int lastVisible = static_cast<int>(std::ceil((scrollPos() + view) / theme::rowHeight));
        if (lastVisible >= total - 50) {
            loadingMore_ = true;
            onLoadMore();
        }
    }

    void emitSelection(bool focusUncommitted) {
        if (uncommitted_ > 0 && selected_ == 0) {
            if (onUncommittedSelected) onUncommittedSelected(focusUncommitted);
            return;
        }
        const std::string hash = selectedHash();
        if (!hash.empty() && onCommitSelected) onCommitSelected(hash);
    }

    void openContextMenu(int row, float x, float y) {
        const int idx = row - offset();
        if (idx < 0 || idx >= static_cast<int>(commits_.size())) return;
        if (selected_ != row) {
            selected_ = row;
            invalidate();
            emitSelection(false);
        }
        if (idx >= static_cast<int>(commits_.size())) return;
        const GitCommit& commit = commits_[static_cast<size_t>(idx)];
        const bool canAct = !busy_;
        const std::string hash = commit.hash;

        std::vector<ui::MenuItem> items;
        for (const GitRef& ref : commit.refs) {
            if (ref.kind == GitRef::Kind::Local) {
                items.push_back({core::trf("ブランチ {} に切り替え", ref.name),
                                 [cb = onSwitchBranch, name = ref.name] {
                                     if (cb) cb(name);
                                 },
                                 canAct});
            }
        }
        for (const GitRef& ref : commit.refs) {
            if (ref.kind == GitRef::Kind::Remote) {
                items.push_back({core::trf("リモート {} をチェックアウト", ref.name),
                                 [cb = onCheckoutRemote, name = ref.name] {
                                     if (cb) cb(name);
                                 },
                                 canAct});
            }
        }
        if (!items.empty()) items.push_back({});

        items.push_back({core::tr("このコミットから新しいブランチを作成…"),
                         [cb = onCreateBranchAt, hash] {
                             if (cb) cb(hash);
                         },
                         canAct});
        items.push_back({core::tr("このコミットをチェックアウト (detached HEAD)…"),
                         [cb = onCheckoutCommit, hash] {
                             if (cb) cb(hash);
                         },
                         canAct});

        bool hasLocalDelete = false;
        for (const GitRef& ref : commit.refs) {
            if (ref.kind == GitRef::Kind::Local) {
                if (!hasLocalDelete) {
                    items.push_back({});
                    hasLocalDelete = true;
                }
                items.push_back({core::trf("ブランチ {} を削除…", ref.name),
                                 [cb = onDeleteBranch, name = ref.name] {
                                     if (cb) cb(name);
                                 },
                                 canAct});
            }
        }

        items.push_back({});
        items.push_back({core::tr("ハッシュをコピー"), [h = hwnd(), hash] { copyToClipboard(h, hash); }});

        POINT p{px(x), px(y)};
        ClientToScreen(hwnd(), &p);
        ui::popupMenu(hwnd(), p, items);
    }

    void paintUncommitted(ui::Canvas& c, const ui::Rect& area, float y, float h, float graphW) const {
        const float cx = laneX(0), cy = y + h / 2;
        c.pushClip({0, y, graphW, h});
        if (!commits_.empty()) c.line(cx, cy + 4.0f, cx, y + h, theme::textDim, 1.5f);
        c.ring(cx, cy, 3.8f, theme::warning, 1.6f);
        c.popClip();
        const std::string label = core::trf("未コミットの変更 ({})", uncommitted_);
        c.text(label, {graphW + 4, y, std::max(area.w - graphW - theme::pad - 4, 0.0f), h}, theme::warning, ui::Font::UiBold);
    }

    void paintCommit(ui::Canvas& c, const ui::Rect& area, float y, float h, float graphW, const GitCommit& commit, const GraphRow& gr,
                     const std::tm& today) const {
        const float yMid = y + h / 2;
        const float yBot = y + h;
        const float yTopMid = (y + yMid) * 0.5f;
        const float yBotMid = (yMid + yBot) * 0.5f;

        c.pushClip({0, y, graphW, h});
        for (const GraphEdge& e : gr.pass) {
            const float x = laneX(e.from);
            c.line(x, y, x, yBot, laneColor(e.color), 1.8f);
        }
        for (const GraphEdge& e : gr.in) {
            const float x1 = laneX(e.from), x2 = laneX(e.to);
            if (e.from == e.to) c.line(x1, y, x2, yMid, laneColor(e.color), 1.8f);
            else c.curve(x1, y, x1, yTopMid, x2, yTopMid, x2, yMid, laneColor(e.color), 1.8f);
        }
        for (const GraphEdge& e : gr.out) {
            const float x1 = laneX(e.from), x2 = laneX(e.to);
            if (e.from == e.to) c.line(x1, yMid, x2, yBot, laneColor(e.color), 1.8f);
            else c.curve(x1, yMid, x1, yBotMid, x2, yBotMid, x2, yBot, laneColor(e.color), 1.8f);
        }
        const float dotX = laneX(gr.column);
        const ui::Color dotColor = laneColor(gr.color);
        if (commit.head) {
            c.circle(dotX, yMid, 4.0f, dotColor);
            c.ring(dotX, yMid, 5.8f, theme::text, 1.2f);
        } else if (commit.parents.size() >= 2) {
            c.circle(dotX, yMid, 3.8f, theme::panelBg);
            c.ring(dotX, yMid, 3.6f, dotColor, 1.8f);
        } else {
            c.circle(dotX, yMid, 3.4f, dotColor);
        }
        c.popClip();

        float right = area.w - theme::pad;
        const std::string dateStr = formatTime(commit.time, today);
        if (!dateStr.empty() && right - graphW > 120) {
            const float dateW = 68.0f;
            c.text(dateStr, {right - dateW, y, dateW, h}, theme::textDim, ui::Font::UiSmall, ui::Align::Right);
            right -= dateW + 8;
        }
        if (!commit.author.empty() && right - graphW > 200) {
            const float authorW = std::min(88.0f, (right - graphW) * 0.25f);
            c.text(commit.author, {right - authorW, y, authorW, h}, theme::textDim, ui::Font::UiSmall, ui::Align::Right);
            right -= authorW + 10;
        }

        float x = graphW + 4;
        for (const GitRef& ref : commit.refs) {
            const float remain = right - x;
            if (remain < 80) break;  // 件名の幅を残す
            ui::Color bg = theme::hover, fg = theme::textDim;
            switch (ref.kind) {
                case GitRef::Kind::Head:
                    bg = theme::gitRefHead;
                    fg = theme::text;
                    break;
                case GitRef::Kind::Local:
                    bg = theme::gitRefLocal;
                    fg = theme::gitRefLocalText;
                    break;
                case GitRef::Kind::Remote:
                    bg = theme::gitRefRemote;
                    fg = theme::gitRefRemoteText;
                    break;
                case GitRef::Kind::Tag:
                    bg = theme::gitRefTag;
                    fg = theme::gitRefTagText;
                    break;
                default: break;
            }
            const float pillW = std::min(std::ceil(ui::measureText(ref.name, ui::Font::UiSmall)) + 10.0f, std::min(120.0f, remain - 60.0f));
            if (pillW < 20.0f) break;
            const ui::Rect pill{x, y + (h - 16.0f) / 2, pillW, 16.0f};
            c.fill(pill, bg, 3.0f);
            c.text(ref.name, pill.inset(4, 0), fg, ui::Font::UiSmall, ui::Align::Center);
            x += pillW + 4.0f;
        }

        if (right > x) {
            c.text(commit.subject, {x, y, right - x, h}, theme::text, commit.head ? ui::Font::UiBold : ui::Font::Ui);
        }
    }

    std::vector<GitCommit> commits_;
    GitGraph graph_;
    std::string emptyText_;
    int uncommitted_ = 0;
    int selected_ = -1, hover_ = -1;
    bool hasMore_ = false, loadingMore_ = false, busy_ = false;
};

// ---- GitHistoryPanel ----

GitHistoryPanel::GitHistoryPanel(HWND parent) : Widget(parent, {.focusable = true}) {}

GitHistoryPanel::~GitHistoryPanel() = default;

void GitHistoryPanel::build() {
    if (list_) return;
    list_ = std::make_unique<LogList>(hwnd());
    list_->onLoadMore = [this] {
        if (loadMore) loadMore();
    };
    list_->onCommitSelected = [this](const std::string& hash) {
        output_.clear();
        if (commitSelected) commitSelected(hash);
    };
    list_->onUncommittedSelected = [this](bool focus) {
        if (uncommittedSelected) uncommittedSelected(focus);
    };
    list_->onSwitchBranch = [this](const std::string& name) {
        if (switchBranch) switchBranch(name);
    };
    list_->onCheckoutRemote = [this](const std::string& remoteRef) {
        if (checkoutRemote) checkoutRemote(remoteRef);
    };
    list_->onCreateBranchAt = [this](const std::string& hash) {
        if (createBranchAt) createBranchAt(hash);
    };
    list_->onCheckoutCommit = [this](const std::string& hash) {
        if (checkoutCommit) checkoutCommit(hash);
    };
    list_->onDeleteBranch = [this](const std::string& name) {
        if (deleteBranch) deleteBranch(name);
    };
    list_->setBusy(busy_);
    sci_ = editor::createSci(hwnd());
    if (sci_) {
        sci(sci_, SCI_SETUNDOCOLLECTION, 0);
        sci(sci_, SCI_SETREADONLY, 1);
        sci(sci_, SCI_SETENDATLASTLINE, 1);
        const auto style = [this](Style s, ui::Color fore, ui::Color back) {
            sci(sci_, SCI_STYLESETFORE, static_cast<WPARAM>(s), static_cast<LPARAM>(fore.ref()));
            sci(sci_, SCI_STYLESETBACK, static_cast<WPARAM>(s), static_cast<LPARAM>(back.ref()));
            sci(sci_, SCI_STYLESETEOLFILLED, static_cast<WPARAM>(s), 1);
        };
        style(kPlain, theme::code, theme::editorBg);
        style(kAdded, theme::text, tint(theme::ok, 25));
        style(kRemoved, theme::text, tint(theme::error, 25));
        style(kHunk, theme::info, theme::editorBg);
        style(kHeader, theme::textDim, theme::editorBg);
        style(kError, theme::error, theme::editorBg);
    }
    setMode(mode_);
    list_->setUncommittedCount(uncommittedCount_);
    showText();
    layout();
}

void GitHistoryPanel::setMode(Mode m) {
    mode_ = m;
    if (list_) {
        const bool on = m != Mode::None;
        if (!on && focused()) SetFocus(hwnd());
        list_->setEmptyText(m == Mode::Loading ? core::tr("履歴を読んでいます…") : core::tr("コミットはありません"));
        list_->show(on);
        if (sci_) ShowWindow(sci_, on ? SW_SHOWNA : SW_HIDE);
    }
    invalidate();
}

void GitHistoryPanel::setUncommittedCount(int count) {
    uncommittedCount_ = std::max(count, 0);
    if (list_) list_->setUncommittedCount(uncommittedCount_);
}

void GitHistoryPanel::setCommits(std::vector<GitCommit> commits, bool hasMore) {
    build();
    list_->setCommits(std::move(commits), hasMore);
}

void GitHistoryPanel::appendCommits(std::vector<GitCommit> commits, bool hasMore) {
    if (!list_) return;
    list_->appendCommits(std::move(commits), hasMore);
}

void GitHistoryPanel::setLoadingMore(bool loading) {
    if (list_) list_->setLoadingMore(loading);
}

void GitHistoryPanel::setBusy(bool busy) {
    busy_ = busy;
    if (list_) list_->setBusy(busy_);
}

void GitHistoryPanel::setDiff(const std::string& text) {
    diff_ = text;
    showText();
}

void GitHistoryPanel::showOutput(const std::string& text) {
    output_ = text;
    showText();
}

void GitHistoryPanel::clearOutput() {
    if (output_.empty()) return;
    output_.clear();
    showText();
}

void GitHistoryPanel::focusList() {
    build();
    if (list_ && mode_ != Mode::None) list_->focus();
    else focus();
}

int GitHistoryPanel::rowCount() const { return list_ ? list_->rowCount() : 0; }
int GitHistoryPanel::selectedRow() const { return list_ ? list_->selectedRow() : -1; }
std::string GitHistoryPanel::selectedHash() const { return list_ ? list_->selectedHash() : std::string(); }
int GitHistoryPanel::maxColumns() const { return list_ ? list_->maxColumns() : 0; }
std::vector<std::string> GitHistoryPanel::topSubjects(int limit) const { return list_ ? list_->topSubjects(limit) : std::vector<std::string>{}; }
bool GitHistoryPanel::selectRow(int row) { return list_ && list_->selectRow(row, true); }
bool GitHistoryPanel::selectByHashOrSubject(const std::string& key) { return list_ && list_->selectByHashOrSubject(key); }

void GitHistoryPanel::showText() {
    const std::string& text = output_.empty() ? diff_ : output_;
    if (!sci_ || text == shownText_) return;
    const LRESULT first = text.empty() || shownText_.empty() ? 0 : sci(sci_, SCI_GETFIRSTVISIBLELINE);
    shownText_ = text;
    std::string styles(text.size(), kPlain);
    const bool isCommit = text.starts_with("commit ");
    const bool patch = text.starts_with("diff ");
    bool inPatch = patch;
    bool inHunk = false;
    for (size_t at = 0; at < text.size();) {
        const size_t eol = text.find('\n', at), end = eol == std::string::npos ? text.size() : eol + 1;
        const char c = text[at];
        Style s = kPlain;
        if (!output_.empty()) {
            s = kError;
        } else if (text.compare(at, 5, "diff ") == 0) {
            s = kHeader;
            inPatch = true;
            inHunk = false;
        } else if (text.compare(at, 2, "@@") == 0) {
            s = kHunk;
            inPatch = true;
            inHunk = true;
        } else if (inPatch && !inHunk) {
            s = kHeader;
        } else if (isCommit && !inPatch) {
            if (text.compare(at, 7, "commit ") == 0) s = kHunk;
            else if (text.compare(at, 7, "Author:") == 0 || text.compare(at, 5, "Date:") == 0) s = kHeader;
            else s = kPlain;
        } else if (c == '+') {
            s = kAdded;
        } else if (c == '-') {
            s = kRemoved;
        } else if (c != ' ') {
            s = kHeader;
        }
        std::fill(styles.begin() + static_cast<std::ptrdiff_t>(at), styles.begin() + static_cast<std::ptrdiff_t>(end), static_cast<char>(s));
        at = end;
    }
    sci(sci_, SCI_SETREADONLY, 0);
    sci(sci_, SCI_CLEARALL);
    sci(sci_, SCI_SETSCROLLWIDTH, 1);
    sci(sci_, SCI_APPENDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
    sci(sci_, SCI_STARTSTYLING, 0);
    sci(sci_, SCI_SETSTYLINGEX, styles.size(), reinterpret_cast<LPARAM>(styles.data()));
    sci(sci_, SCI_SETREADONLY, 1);
    sci(sci_, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(first));
}

float GitHistoryPanel::splitX() const {
    const float w = client().w;
    if (w <= theme::splitter) return 0;
    const float avail = w - theme::splitter;
    const float minW = std::min(kMinPaneW, avail * 0.4f);
    return std::clamp(avail * splitRatio_, minW, std::max(avail - minW, minW));
}

ui::Rect GitHistoryPanel::splitterRect() const {
    return {splitX(), 0, theme::splitter, client().h};
}

bool GitHistoryPanel::message(UINT m, WPARAM w, LPARAM l, LRESULT&) {
    if (m == WM_SHOWWINDOW && w && l == 0) {
        build();
        if (shown) shown();
    }
    return false;
}

void GitHistoryPanel::layout() {
    if (!list_) return;
    RECT rc{};
    GetClientRect(hwnd(), &rc);
    const int left = px(splitX());
    const int gap = px(theme::splitter);
    list_->setBounds({0, 0, left, rc.bottom});
    if (sci_) SetWindowPos(sci_, nullptr, left + gap, 0, std::max<int>(rc.right - left - gap, 0), rc.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
    invalidate();
}

void GitHistoryPanel::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::panelBg);
    if (mode_ == Mode::None) {
        c.text(core::tr("Git のリポジトリではありません"), r, theme::textDim, ui::Font::Ui, ui::Align::Center);
        return;
    }
    if (!list_) return;
    const ui::Rect s = splitterRect();
    c.line(s.x + s.w / 2, 0, s.x + s.w / 2, r.h, theme::border);
}

HCURSOR GitHistoryPanel::cursor(float x, float y) {
    if (list_ && mode_ != Mode::None && (dragging_ || splitterRect().contains(x, y))) {
        return LoadCursorW(nullptr, IDC_SIZEWE);
    }
    return nullptr;
}

void GitHistoryPanel::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    if (!list_ || mode_ == Mode::None) return;
    if (e.kind == Kind::Down && e.button == ui::MouseEvent::Button::Left && splitterRect().contains(e.x, e.y)) {
        dragging_ = true;
        return;
    }
    if (e.kind == Kind::Move && dragging_) {
        const float avail = client().w - theme::splitter;
        if (avail > 1.0f) {
            splitRatio_ = std::clamp((e.x - theme::splitter / 2) / avail, 0.15f, 0.85f);
            layout();
        }
        return;
    }
    if (e.kind == Kind::Up && e.button == ui::MouseEvent::Button::Left) dragging_ = false;
}

}  // namespace app
