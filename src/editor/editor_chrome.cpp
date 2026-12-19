// 編集画面のうち、グループ分割・しきいのドラッグ・ツールタブ・帯・テスト用の状態
#include <algorithm>
#include <cmath>

#include "core/i18n.h"
#include "core/text.h"
#include "editor/editor_area_impl.h"
#include "editor/sci_impl.h"

namespace editor {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr size_t kMaxNotices = 3;

Direction toDir(SplitDirection d) {
    switch (d) {
        case SplitDirection::Left: return Direction::Left;
        case SplitDirection::Right: return Direction::Right;
        case SplitDirection::Up: return Direction::Up;
        case SplitDirection::Down: return Direction::Down;
    }
    return Direction::Right;
}

std::optional<Direction> parseSideDir(const std::string& side) {
    if (side == "left") return Direction::Left;
    if (side == "right") return Direction::Right;
    if (side == "up") return Direction::Up;
    if (side == "down") return Direction::Down;
    return std::nullopt;
}

std::optional<Direction> dropZoneDir(DropZone z) {
    switch (z) {
        case DropZone::Left: return Direction::Left;
        case DropZone::Right: return Direction::Right;
        case DropZone::Up: return Direction::Up;
        case DropZone::Down: return Direction::Down;
        default: return std::nullopt;
    }
}

void computeTabBarAutoScroll(const DropResult& target, const std::vector<DropGroupInfo>& infos, float areaX, int& groupId, float& delta) {
    groupId = 0;
    delta = 0.0f;
    if (target.zone != DropZone::TabBar) return;
    for (const auto& info : infos) {
        if (info.id != target.groupId) continue;
        constexpr float kEdge = 24.0f;
        if (areaX < info.rect.x + kEdge) {
            groupId = info.id;
            delta = -10.0f;
        } else if (areaX > info.tabBarRightLimit - kEdge && areaX <= info.tabBarRightLimit + 8.0f) {
            groupId = info.id;
            delta = 10.0f;
        }
        break;
    }
}

}  // namespace

// ---- グループ管理 ----

EditorGroup* EditorAreaImpl::createGroup(int id) {
    EditorGroup::Host h;
    h.emptyDoc = emptyDoc_;
    h.findTool = [this](const std::string& toolId) { return findTool(toolId); };
    h.notices = [this](const EditorGroup* g) { return noticesFor(g); };
    h.tabActions = [this](const EditorGroup* g) { return tabActionsFor(g); };
    h.hasDuplicateName = [this](const fs::path& p, const GroupTab* self) { return hasDuplicateName(p, self); };
    h.onSciNotify = [this](EditorGroup* g, const SCNotification& n) { onSciNotify(g, n); };
    h.onSciFocus = [this](EditorGroup* g) { onSciFocus(g); };
    h.onFindHighlight = [this](EditorGroup* g) {
        const DocumentImpl* doc = g ? g->attachedDoc() : nullptr;
        if (!doc) return;
        for (const auto& other : groups_) {
            if (other.get() != g && other->attachedDoc() == doc) other->findBar().clearMatches();
        }
    };
    h.onOccurrencesHighlight = [this](EditorGroup* g) {
        const DocumentImpl* doc = g ? g->attachedDoc() : nullptr;
        if (!doc) return;
        for (const auto& other : groups_) {
            if (other.get() != g && other->attachedDoc() == doc) other->clearOccurrenceStateOnly();
        }
    };
    h.onCtrlClick = [this](EditorGroup* g, lsp::Pos pos) {
        onSciFocus(g);
        if (g == currentGroup_) ctrlClicked(pos);
    };
    h.onContextMenu = [this](EditorGroup* g, POINT p) {
        onSciFocus(g);
        contextMenu(p);
    };
    h.onMarginRightClick = [this](EditorGroup* g, int line, POINT p) {
        onSciFocus(g);
        if (DocumentImpl* d = g->attachedDoc()) marginRightClicked(d, line, p);
    };
    h.onTabSelect = [this](EditorGroup* g, GroupTab* t) {
        if (t->kind == GroupTab::Kind::File && (g != currentGroup_ || t != g->activeTab())) rememberPlace();
        showTab(g, t, true);
    };
    h.onTabClose = [this](EditorGroup* g, GroupTab* t) { closeTabIn(g, t); };
    h.onTabMenu = [this](EditorGroup* g, GroupTab* t, POINT p) { tabMenu(g, t, p); };
    h.onSplitButton = [this](EditorGroup* g, SplitDirection dir) {
        setFocusedGroup(g);
        splitEditor(dir);
    };
    h.onTabDragStart = [this](EditorGroup* g, const std::string& key, bool isTool) { onTabDragStart(g, key, isTool); };
    h.onTabDragMove = [this](EditorGroup* g, float x, float y, bool ctrl) { onTabDragMove(g, x, y, ctrl); };
    h.onTabDragEnd = [this](EditorGroup* g, float x, float y, bool ctrl) { onTabDragEnd(g, x, y, ctrl); };
    h.onTabDragCancel = [this] { cancelTabDrag(); };
    h.isTabDragging = [this] { return tabDrag_.has_value(); };
    h.isTabDragValid = [this] { return tabDrag_.has_value() && tabDrag_->target.valid(); };
    h.onNoticeClose = [this](const std::string& id) { clearNotice(id); };
    h.onNoticeAction = [this](const std::string& id, size_t action) { pressNotice(id, action); };
    h.onLayout = [this](EditorGroup*) { syncToolWidgets(); };

    auto made = std::make_unique<EditorGroup>(hwnd(), id, std::move(h));
    made->setUpView(tints_, zoom_);
    EditorGroup* ptr = made.get();
    groups_.push_back(std::move(made));
    return ptr;
}

EditorGroup* EditorAreaImpl::findGroup(int id) const {
    for (const auto& g : groups_)
        if (g->id() == id) return g.get();
    return nullptr;
}

EditorGroup* EditorAreaImpl::ensureGroup() {
    if (groups_.empty()) {
        const int id = nextGroupId_++;
        splitTree_ = SplitTree(id);
        EditorGroup* g = createGroup(id);
        currentGroup_ = focusedGroup_ = g;
        groupOrder_.push_back(g);
        layout();
    }
    return groups_.front().get();
}

EditorGroup* EditorAreaImpl::splitGroup(EditorGroup* target, Direction dir) {
    if (!target) target = ensureGroup();
    const int newId = nextGroupId_++;
    if (!splitTree_.split(target->id(), dir, newId)) return target;
    EditorGroup* made = createGroup(newId);
    groupOrder_.push_back(made);
    layout();
    return made;
}

void EditorAreaImpl::pruneEmptyGroup(EditorGroup* g) {
    if (!g || !g->tabs().empty() || groups_.size() <= 1) return;
    const int id = g->id();
    if (!splitTree_.remove(id)) return;

    const bool wasCurrent = (g == currentGroup_);
    const bool wasFocused = (g == focusedGroup_);
    std::erase(groupOrder_, g);

    // 通知やクリック処理の途中なので、即座に delete せず隠してから post で破棄する
    g->detachSci();
    g->show(false);
    std::unique_ptr<EditorGroup> dead;
    for (auto it = groups_.begin(); it != groups_.end(); ++it) {
        if (it->get() == g) {
            dead = std::move(*it);
            groups_.erase(it);
            break;
        }
    }
    if (dead) {
        post_([ptr = std::shared_ptr<EditorGroup>(std::move(dead))] {});
    }

    if (wasFocused) {
        focusedGroup_ = !groupOrder_.empty() ? groupOrder_.front() : (groups_.empty() ? nullptr : groups_.front().get());
    }
    if (wasCurrent) {
        currentGroup_ = nullptr;
        fallbackCurrentGroup(true);
    }
    updateGroupFocusVisuals();
    layout();
    if (wasFocused && focusedGroup_) {
        if (focusedGroup_->activeTab() && focusedGroup_->activeTab()->kind == GroupTab::Kind::Tool) {
            if (const ToolTab* tool = findTool(focusedGroup_->activeTab()->toolId); tool && tool->widget) tool->widget->focus();
        } else {
            focusedGroup_->focusText();
        }
    }
    titleChanged();
    updateCommandState();
}

void EditorAreaImpl::setFocusedGroup(EditorGroup* g) {
    if (!g) return;
    focusedGroup_ = g;
    std::erase(groupOrder_, g);
    groupOrder_.insert(groupOrder_.begin(), g);
    updateGroupFocusVisuals();
}

void EditorAreaImpl::setCurrentGroup(EditorGroup* g, bool notifyActivated) {
    if (!g) return;
    const Document* prevDoc = active();
    const EditorGroup* prevGroup = currentGroup_;
    currentGroup_ = g;
    std::erase(groupOrder_, g);
    groupOrder_.insert(groupOrder_.begin(), g);
    updateGroupFocusVisuals();
    if (notifyActivated && (prevGroup != currentGroup_ || prevDoc != active())) {
        activated(active());
        titleChanged();
        updateCommandState();
    }
}

void EditorAreaImpl::fallbackCurrentGroup(bool notifyActivated) {
    EditorGroup* best = nullptr;
    for (EditorGroup* g : groupOrder_) {
        if (g->attachedDoc()) {
            best = g;
            break;
        }
    }
    if (!best) {
        for (const auto& g : groups_) {
            if (g->attachedDoc()) {
                best = g.get();
                break;
            }
        }
    }
    if (!best && !groups_.empty()) best = focusedGroup_ ? focusedGroup_ : groups_.front().get();
    const Document* prev = active();
    currentGroup_ = best;
    updateGroupFocusVisuals();
    if (notifyActivated && prev != active()) {
        activated(active());
    }
}

void EditorAreaImpl::updateGroupFocusVisuals() {
    for (const auto& g : groups_) g->setFocusedGroup(g.get() == focusedGroup_);
}

void EditorAreaImpl::syncToolWidgets() {
    for (const auto& [id, tool] : tools_) {
        if (!tool.widget) continue;
        EditorGroup* owner = nullptr;
        for (const auto& g : groups_) {
            if (g->activeTab() && g->activeTab()->kind == GroupTab::Kind::Tool && g->activeTab()->toolId == id) {
                owner = g.get();
                break;
            }
        }
        if (owner && owner->visible()) {
            RECT body = owner->bodyRectPx();
            MapWindowPoints(owner->hwnd(), hwnd(), reinterpret_cast<LPPOINT>(&body), 2);
            SetWindowPos(tool.widget->hwnd(), HWND_TOP, body.left, body.top, std::max<LONG>(body.right - body.left, 0),
                         std::max<LONG>(body.bottom - body.top, 0), SWP_NOACTIVATE);
            if (!tool.widget->visible()) tool.widget->show(true);
        } else {
            if (tool.widget->visible()) tool.widget->show(false);
        }
    }
}

// ---- 配置としきい ----

SplitRect EditorAreaImpl::treeBounds() const {
    const ui::Rect r = client();
    return {0.0f, 0.0f, r.w, r.h};
}

std::optional<Sash> EditorAreaImpl::sashAt(float x, float y) const {
    for (const Sash& s : splitTree_.sashes(treeBounds(), theme::splitter)) {
        if (s.rect.contains(x, y)) return s;
    }
    return std::nullopt;
}

void EditorAreaImpl::layout() {
    if (groups_.empty()) return;
    const auto rects = splitTree_.layout(treeBounds(), theme::splitter);
    for (const auto& [id, r] : rects) {
        if (EditorGroup* g = findGroup(id)) {
            g->setBounds({px(r.x), px(r.y), px(r.x + r.w), px(r.y + r.h)});
            if (!g->visible()) g->show(true);
        }
    }
    syncToolWidgets();
    invalidate();
}

void EditorAreaImpl::paint(ui::Canvas& c) {
    c.fill(client(), theme::editorBg);
    for (const Sash& s : splitTree_.sashes(treeBounds(), theme::splitter)) {
        c.fill({s.rect.x, s.rect.y, s.rect.w, s.rect.h}, theme::editorBg);
        if (s.dir == SplitDir::Horizontal) {
            const float mx = std::floor(s.rect.x + s.rect.w * 0.5f) + 0.5f;
            c.line(mx, s.rect.y, mx, s.rect.y + s.rect.h, theme::border);
        } else {
            const float my = std::floor(s.rect.y + s.rect.h * 0.5f) + 0.5f;
            c.line(s.rect.x, my, s.rect.x + s.rect.w, my, theme::border);
        }
    }
}

HCURSOR EditorAreaImpl::cursor(float x, float y) {
    const auto s = draggingSash_ ? draggingSash_ : sashAt(x, y);
    if (!s) return nullptr;
    return LoadCursorW(nullptr, s->dir == SplitDir::Horizontal ? IDC_SIZEWE : IDC_SIZENS);
}

void EditorAreaImpl::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    using Button = ui::MouseEvent::Button;
    if (e.kind == Kind::DoubleClick && e.button == Button::Left) {
        if (sashAt(e.x, e.y)) {
            draggingSash_.reset();
            evenGroups();
        }
        return;
    }
    if (e.kind == Kind::Down && e.button == Button::Left) {
        if (const auto s = sashAt(e.x, e.y)) {
            draggingSash_ = *s;
            dragLastPos_ = s->dir == SplitDir::Horizontal ? e.x : e.y;
        }
        return;
    }
    if (e.kind == Kind::Move && draggingSash_) {
        const float pos = draggingSash_->dir == SplitDir::Horizontal ? e.x : e.y;
        const float delta = pos - dragLastPos_;
        if (splitTree_.moveSash(*draggingSash_, delta, treeBounds(), theme::splitter)) {
            dragLastPos_ = pos;
            layout();
        }
        return;
    }
    if (e.kind == Kind::Up && e.button == Button::Left) {
        draggingSash_.reset();
    }
}

// ---- ツールタブ ----

const ToolTab* EditorAreaImpl::findTool(const std::string& id) const {
    const auto it = tools_.find(id);
    return it == tools_.end() ? nullptr : &it->second;
}

void EditorAreaImpl::touchToolOrder(const std::string& id) {
    std::erase(toolOrder_, id);
    toolOrder_.insert(toolOrder_.begin(), id);
}

void EditorAreaImpl::addToolTab(ToolTab tab) {
    const std::string id = tab.id;
    if (id.empty() || !tab.widget) return;
    if (auto it = tools_.find(id); it != tools_.end()) {
        if (it->second.widget && it->second.widget != tab.widget && it->second.widget->visible()) it->second.widget->show(false);
        it->second = std::move(tab);
        if (auto [g, t] = locateToolTab(id); g && t) {
            showTab(g, t, false);
            g->invalidate();
            return;
        }
    } else {
        tools_.emplace(id, std::move(tab));
    }

    // まだどのグループにもなければ、今のグループの右隣のグループに足す (無ければ右に分割)
    EditorGroup* base = currentGroup_ ? currentGroup_ : (focusedGroup_ ? focusedGroup_ : ensureGroup());
    EditorGroup* dst = nullptr;
    if (tools_.find(id)->second.inActiveGroup) {
        // 画像などのファイルの表示は、ファイルを開くときと同じく、フォーカス中のグループの前面のタブの次へ
        dst = focusedGroup_ ? focusedGroup_ : base;
        auto made = std::make_unique<GroupTab>();
        made->kind = GroupTab::Kind::Tool;
        made->toolId = id;
        GroupTab* ptr = made.get();
        auto& tabs = dst->tabs();
        const auto at = std::ranges::find_if(tabs, [&](const auto& x) { return x.get() == dst->activeTab(); });
        tabs.insert(at == tabs.end() ? at : at + 1, std::move(made));
        showTab(dst, ptr, false);
        return;
    }
    if (groups_.size() == 1 && base->tabs().empty()) {
        dst = base;
    } else if (const auto rightId = splitTree_.neighbor(base->id(), Direction::Right, treeBounds(), theme::splitter)) {
        dst = findGroup(*rightId);
    } else {
        dst = splitGroup(base, Direction::Right);
    }
    if (!dst) dst = ensureGroup();

    auto made = std::make_unique<GroupTab>();
    made->kind = GroupTab::Kind::Tool;
    made->toolId = id;
    GroupTab* ptr = made.get();
    dst->tabs().push_back(std::move(made));
    showTab(dst, ptr, false);
}

void EditorAreaImpl::removeToolTab(const std::string& id) {
    if (auto it = tools_.find(id); it != tools_.end()) {
        if (it->second.widget && it->second.widget->visible()) it->second.widget->show(false);
        tools_.erase(it);
    }
    std::erase(toolOrder_, id);
    if (auto [g, t] = locateToolTab(id); g && t) {
        removeTabIn(g, t, true);
    }
    syncToolWidgets();
}

void EditorAreaImpl::showToolTab(const std::string& id, bool focus) {
    if (auto [g, t] = locateToolTab(id); g && t) {
        showTab(g, t, focus);
    }
}

bool EditorAreaImpl::hasToolTab(const std::string& id) const { return tools_.contains(id); }

bool EditorAreaImpl::isToolTabVisible(const std::string& id) const {
    auto [g, t] = locateToolTab(id);
    return g && t && g->activeTab() == t;
}

std::string EditorAreaImpl::activeToolTab() const {
    for (const std::string& id : toolOrder_) {
        if (isToolTabVisible(id)) return id;
    }
    for (const auto& g : groups_) {
        if (g->activeTab() && g->activeTab()->kind == GroupTab::Kind::Tool) return g->activeTab()->toolId;
    }
    return {};
}

void EditorAreaImpl::setToolTabTitle(const std::string& id, const std::string& title) {
    auto it = tools_.find(id);
    if (it == tools_.end() || it->second.title == title) return;
    it->second.title = title;
    if (auto [g, t] = locateToolTab(id); g && t) {
        g->revealActiveTab();
        g->invalidate();
    }
}

bool EditorAreaImpl::toolTabFocused() const {
    for (const auto& [id, tool] : tools_) {
        if (tool.widget && tool.widget->visible() && tool.widget->focused()) return true;
    }
    return false;
}

bool EditorAreaImpl::focusActiveToolTab() {
    const std::string id = activeToolTab();
    if (id.empty()) return false;
    showToolTab(id, true);
    return true;
}

// ---- 分割・グループ移動コマンド ----

int EditorAreaImpl::tabCount() const {
    int n = 0;
    for (const auto& g : groups_) n += static_cast<int>(g->tabs().size());
    return n;
}

void EditorAreaImpl::splitEditor(SplitDirection dir) {
    EditorGroup* src = focusedGroup_ ? focusedGroup_ : currentGroup_;
    if (!src || !src->activeTab()) return;
    GroupTab* cur = src->activeTab();
    if (cur->kind == GroupTab::Kind::File) {
        if (!cur->doc) {
            cur->doc = loadDoc(cur->path);
            if (!cur->doc) return;
        }
        src->storeFileView();
        const fs::path path = cur->path;
        DocumentImpl* doc = cur->doc;
        const long long savedCaret = cur->caret, savedAnchor = cur->anchor;
        const int savedFirst = cur->firstLine, savedX = cur->xOffset;
        EditorGroup* dst = splitGroup(src, toDir(dir));
        auto made = std::make_unique<GroupTab>();
        made->kind = GroupTab::Kind::File;
        made->path = path;
        made->doc = doc;
        made->caret = savedCaret;
        made->anchor = savedAnchor;
        made->firstLine = savedFirst;
        made->xOffset = savedX;
        made->hasSavedView = true;
        GroupTab* ptr = made.get();
        dst->tabs().push_back(std::move(made));
        showTab(dst, ptr, true);
        return;
    }
    // ツールタブは全体で 1 つなので、同じグループに他のタブがあれば新しいグループへ移す
    if (src->tabs().size() > 1) {
        const std::string tid = cur->toolId;
        EditorGroup* dst = splitGroup(src, toDir(dir));
        moveTabTo(tid, dst->id(), std::nullopt, "center");
    }
}

void EditorAreaImpl::moveTabToGroup(SplitDirection dir) {
    EditorGroup* src = focusedGroup_ ? focusedGroup_ : currentGroup_;
    if (!src || !src->activeTab()) return;
    const Direction d = toDir(dir);
    const auto nb = splitTree_.neighbor(src->id(), d, treeBounds(), theme::splitter);
    EditorGroup* dst = nb ? findGroup(*nb) : nullptr;
    if (!dst) {
        if (src->tabs().size() > 1 && (dir == SplitDirection::Right || dir == SplitDirection::Down)) {
            dst = splitGroup(src, d);
        } else {
            return;
        }
    }
    const GroupTab* cur = src->activeTab();
    const std::string key = cur->kind == GroupTab::Kind::File ? core::pathUtf8(cur->path) : cur->toolId;
    moveTabTo(key, dst->id(), std::nullopt, "center");
}

void EditorAreaImpl::focusNextGroup() {
    const auto ids = splitTree_.leaves();
    if (ids.size() < 2) return;
    const int curId = focusedGroup_ ? focusedGroup_->id() : ids.front();
    const auto it = std::ranges::find(ids, curId);
    const size_t nextIdx = it == ids.end() ? 0 : (static_cast<size_t>(it - ids.begin()) + 1) % ids.size();
    EditorGroup* next = findGroup(ids[nextIdx]);
    if (!next) return;
    if (next->activeTab()) showTab(next, next->activeTab(), true);
    else {
        setFocusedGroup(next);
        SetFocus(next->hwnd());
    }
}

bool EditorAreaImpl::closeGroup() {
    EditorGroup* g = focusedGroup_ ? focusedGroup_ : currentGroup_;
    if (!g || g->tabs().empty()) return false;
    closeGroupTabs(g, [](const GroupTab&, size_t) { return true; });
    return true;
}

void EditorAreaImpl::evenGroups() {
    splitTree_.equalize();
    layout();
}

bool EditorAreaImpl::moveTabTo(const std::string& tabKey, int targetGroupId, std::optional<int> index, const std::string& side, bool copy) {
    if (tabKey.empty()) return false;
    EditorGroup* src = nullptr;
    GroupTab* tab = nullptr;
    if (tools_.contains(tabKey)) {
        std::tie(src, tab) = locateToolTab(tabKey);
    } else {
        const fs::path targetPath = core::pathFromUtf8(tabKey);
        if (focusedGroup_) {
            if (GroupTab* t = findFileTab(focusedGroup_, targetPath)) {
                src = focusedGroup_;
                tab = t;
            }
        }
        if (!tab) {
            for (const auto& g : groups_) {
                if (GroupTab* t = findFileTab(g.get(), targetPath)) {
                    src = g.get();
                    tab = t;
                    break;
                }
            }
        }
    }
    if (!src || !tab) return false;

    EditorGroup* dst = findGroup(targetGroupId);
    if (!dst) return false;

    const bool doCopy = copy && tab->kind == GroupTab::Kind::File;
    if (const auto splitD = parseSideDir(side)) {
        if (dst == src && src->tabs().size() <= 1 && !doCopy) return false;
        dst = splitGroup(dst, *splitD);
    }

    // Ctrl+ドラッグによるファイルタブのコピー (元のグループにも残す)
    if (doCopy) {
        if (dst == src) return false;
        if (GroupTab* existing = findFileTab(dst, tab->path)) {
            showTab(dst, existing, true);
            return true;
        }
        if (!tab->doc) {
            tab->doc = loadDoc(tab->path);
            if (!tab->doc) return false;
        }
        if (src->fileTab() == tab) src->storeFileView();
        auto made = std::make_unique<GroupTab>();
        made->kind = GroupTab::Kind::File;
        made->path = tab->path;
        made->doc = tab->doc;
        made->caret = tab->caret;
        made->anchor = tab->anchor;
        made->firstLine = tab->firstLine;
        made->xOffset = tab->xOffset;
        made->hasSavedView = tab->hasSavedView;
        made->pendingCaret = tab->pendingCaret;
        made->pendingFirstLine = tab->pendingFirstLine;
        GroupTab* ptr = made.get();
        auto& dstTabs = dst->tabs();
        const size_t pos = index ? static_cast<size_t>(std::clamp(*index, 0, static_cast<int>(dstTabs.size()))) : dstTabs.size();
        dstTabs.insert(dstTabs.begin() + static_cast<std::ptrdiff_t>(pos), std::move(made));
        showTab(dst, ptr, true);
        layout();
        return true;
    }

    if (dst == src) {
        auto& tabs = src->tabs();
        const auto it = std::ranges::find_if(tabs, [&](const auto& x) { return x.get() == tab; });
        if (it == tabs.end()) return false;
        std::unique_ptr<GroupTab> moved = std::move(*it);
        tabs.erase(it);
        const size_t pos = index ? static_cast<size_t>(std::clamp(*index, 0, static_cast<int>(tabs.size()))) : tabs.size();
        tabs.insert(tabs.begin() + static_cast<std::ptrdiff_t>(pos), std::move(moved));
        showTab(src, tab, true);
        return true;
    }

    // 移動先にすでに同じファイルがあれば、未読込タブへ doc を引き継いでから元のタブを外す
    if (tab->kind == GroupTab::Kind::File) {
        if (GroupTab* existing = findFileTab(dst, tab->path)) {
            if (!existing->doc && tab->doc) existing->doc = tab->doc;
            removeTabIn(src, tab, true);
            showTab(dst, existing, true);
            return true;
        }
    }

    // src から tab を抜き取る (文書は閉じない)
    const bool wasActive = (tab == src->activeTab());
    const bool wasFileTab = (tab == src->fileTab());
    if (wasFileTab) {
        src->storeFileView();
        src->detachSci();
    }
    src->removeFromUsed(tab);
    auto& srcTabs = src->tabs();
    const auto it = std::ranges::find_if(srcTabs, [&](const auto& x) { return x.get() == tab; });
    if (it == srcTabs.end()) return false;
    std::unique_ptr<GroupTab> moved = std::move(*it);
    srcTabs.erase(it);
    src->clearHover();

    // dst へ入れる
    auto& dstTabs = dst->tabs();
    const size_t pos = index ? static_cast<size_t>(std::clamp(*index, 0, static_cast<int>(dstTabs.size()))) : dstTabs.size();
    dstTabs.insert(dstTabs.begin() + static_cast<std::ptrdiff_t>(pos), std::move(moved));

    // src の後始末
    if (srcTabs.empty() && groups_.size() > 1) {
        pruneEmptyGroup(src);
    } else if (wasActive) {
        GroupTab* next = src->mostRecentTab();
        if (!next && !srcTabs.empty()) next = srcTabs.front().get();
        if (next) showTab(src, next, false);
        else src->setActiveTab(nullptr);
    } else if (wasFileTab) {
        for (const auto& x : srcTabs) {
            if (x->kind == GroupTab::Kind::File && x->doc) {
                attachGroupFileTab(src, x.get(), false);
                break;
            }
        }
        src->refreshLayout();
    } else {
        src->refreshLayout();
    }

    showTab(dst, tab, true);
    layout();
    return true;
}

// ---- タブのドラッグと半透明の重ねウィンドウ ----

EditorAreaImpl::DropOverlay::DropOverlay(HWND owner) {
    static const ATOM cls = [] {
        WNDCLASSW wc{};
        wc.lpfnWndProc = &DropOverlay::proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"CppEditorDropOverlay";
        return RegisterClassW(&wc);
    }();
    hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, MAKEINTATOM(cls), L"", WS_POPUP,
                            0, 0, 0, 0, owner, nullptr, GetModuleHandleW(nullptr), this);
}

EditorAreaImpl::DropOverlay::~DropOverlay() {
    if (hwnd_ && IsWindow(hwnd_)) {
        SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
        DestroyWindow(hwnd_);
    }
}

LRESULT CALLBACK EditorAreaImpl::DropOverlay::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) {
        auto* self = static_cast<DropOverlay*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<DropOverlay*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT && self) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc{};
        GetClientRect(h, &rc);
        SetDCBrushColor(dc, self->color_.ref());
        FillRect(dc, &rc, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void EditorAreaImpl::DropOverlay::show(const RECT& screenPx, bool isLine) {
    if (!hwnd_) return;
    color_ = isLine ? theme::dropLine : theme::dropOverlay;
    const BYTE alpha = static_cast<BYTE>(std::clamp<long>(std::lround(color_.alpha * 255.0f), 0l, 255l));
    SetLayeredWindowAttributes(hwnd_, 0, alpha, LWA_ALPHA);
    SetWindowPos(hwnd_, HWND_TOP, screenPx.left, screenPx.top, std::max<LONG>(screenPx.right - screenPx.left, 1),
                 std::max<LONG>(screenPx.bottom - screenPx.top, 1), SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void EditorAreaImpl::DropOverlay::hide() {
    if (hwnd_ && IsWindowVisible(hwnd_)) ShowWindow(hwnd_, SW_HIDE);
}

bool EditorAreaImpl::DropOverlay::visible() const { return hwnd_ && IsWindowVisible(hwnd_) != FALSE; }

int EditorAreaImpl::findTabIndex(const EditorGroup* g, const std::string& tabKey, bool isTool) const {
    if (!g) return -1;
    const fs::path p = isTool ? fs::path() : core::pathFromUtf8(tabKey);
    for (size_t i = 0; i < g->tabs().size(); ++i) {
        const GroupTab& t = *g->tabs()[i];
        if (isTool ? (t.kind == GroupTab::Kind::Tool && t.toolId == tabKey)
                   : (t.kind == GroupTab::Kind::File && core::samePath(t.path, p))) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::vector<DropGroupInfo> EditorAreaImpl::buildDropGroupInfos() const {
    std::vector<DropGroupInfo> infos;
    const float sc = scale();
    for (const int id : splitTree_.leaves()) {
        const EditorGroup* g = findGroup(id);
        if (!g) continue;
        RECT gr{};
        GetWindowRect(g->hwnd(), &gr);
        MapWindowPoints(nullptr, hwnd(), reinterpret_cast<LPPOINT>(&gr), 2);
        DropGroupInfo info;
        info.id = id;
        info.rect = {static_cast<float>(gr.left) / sc, static_cast<float>(gr.top) / sc,
                     static_cast<float>(gr.right - gr.left) / sc, static_cast<float>(gr.bottom - gr.top) / sc};
        info.tabBarHeight = g->tabs().empty() ? 0.0f : theme::tabHeight;
        info.tabCount = static_cast<int>(g->tabs().size());
        info.tabBarRightLimit = info.rect.x + g->tabBarRightLimitDip();
        for (size_t i = 0; i < g->tabs().size(); ++i) {
            if (g->tabs()[i].get() == g->activeTab()) info.activeTabIndex = static_cast<int>(i);
            const ui::Rect tr = g->tabRectDip(i);
            info.tabSpans.emplace_back(info.rect.x + tr.x, info.rect.x + tr.x + tr.w);
        }
        infos.push_back(std::move(info));
    }
    return infos;
}

void EditorAreaImpl::updateDropOverlay(const DropResult& target) {
    if (!dropOverlay_) return;
    if (target.valid()) {
        const SplitRect& pr = target.previewRect;
        RECT rc{px(pr.x), px(pr.y), px(pr.x + pr.w), px(pr.y + pr.h)};
        MapWindowPoints(hwnd(), nullptr, reinterpret_cast<LPPOINT>(&rc), 2);
        dropOverlay_->show(rc, target.zone == DropZone::TabBar);
    } else {
        dropOverlay_->hide();
    }
}

void EditorAreaImpl::onTabDragStart(EditorGroup* g, const std::string& tabKey, bool isTool) {
    if (!g || tabKey.empty()) return;
    fileDragLeave();
    TabDragState st;
    st.sourceGroupId = g->id();
    st.tabKey = tabKey;
    st.isTool = isTool;
    tabDrag_ = std::move(st);
    dropOverlay_ = std::make_unique<DropOverlay>(GetAncestor(hwnd(), GA_ROOT));
}

void EditorAreaImpl::onTabDragMove(EditorGroup* from, float gx, float gy, bool ctrl) {
    if (!tabDrag_ || !from) return;
    POINT pt{from->px(gx), from->px(gy)};
    MapWindowPoints(from->hwnd(), hwnd(), &pt, 1);
    updateTabDrag(static_cast<float>(pt.x) / scale(), static_cast<float>(pt.y) / scale(), ctrl);
}

void EditorAreaImpl::updateTabDrag(float areaX, float areaY, bool ctrl) {
    if (!tabDrag_) return;
    EditorGroup* srcGroup = findGroup(tabDrag_->sourceGroupId);
    const int srcIdx = findTabIndex(srcGroup, tabDrag_->tabKey, tabDrag_->isTool);
    if (!srcGroup || srcIdx < 0) {
        cancelTabDrag();
        return;
    }

    tabDrag_->lastAreaX = areaX;
    tabDrag_->lastAreaY = areaY;
    tabDrag_->copy = ctrl && !tabDrag_->isTool;

    const auto infos = buildDropGroupInfos();
    DropSource src{tabDrag_->sourceGroupId, srcIdx, tabDrag_->isTool, tabDrag_->copy};
    tabDrag_->target = computeDropTarget(areaX, areaY, infos, src);

    // はみ出しているタブ列の端ではゆっくり横へ送る
    computeTabBarAutoScroll(tabDrag_->target, infos, areaX, tabDrag_->autoScrollGroupId, tabDrag_->autoScrollDelta);
    if (tabDrag_->autoScrollGroupId > 0) startTimer(kDragScrollTimer, 30);
    else stopTimer(kDragScrollTimer);

    updateDropOverlay(tabDrag_->target);
}

void EditorAreaImpl::onTabDragEnd(EditorGroup* from, float gx, float gy, bool ctrl) {
    if (!tabDrag_) return;
    if (from) onTabDragMove(from, gx, gy, ctrl);
    if (!tabDrag_) return;

    const TabDragState st = *tabDrag_;
    const EditorGroup* srcGroup = findGroup(st.sourceGroupId);
    const int srcIdx = findTabIndex(srcGroup, st.tabKey, st.isTool);

    stopTimer(kDragScrollTimer);
    dropOverlay_.reset();
    tabDrag_.reset();

    if (!st.target.valid() || srcIdx < 0) return;

    // moveTabTo は focusedGroup_ からファイルを探すので、ドラッグ元のグループに合わせる
    if (EditorGroup* sg = findGroup(st.sourceGroupId)) focusedGroup_ = sg;

    const bool doCopy = st.copy && !st.isTool;
    switch (st.target.zone) {
        case DropZone::TabBar: {
            int idx = st.target.insertIndex;
            if (!doCopy && st.target.groupId == st.sourceGroupId && idx > srcIdx) --idx;
            moveTabTo(st.tabKey, st.target.groupId, idx, "center", doCopy);
            break;
        }
        case DropZone::Center:
            moveTabTo(st.tabKey, st.target.groupId, st.target.insertIndex, "center", doCopy);
            break;
        case DropZone::Left:
        case DropZone::Right:
        case DropZone::Up:
        case DropZone::Down:
            moveTabTo(st.tabKey, st.target.groupId, std::nullopt, dropZoneName(st.target.zone), doCopy);
            break;
        case DropZone::None: break;
    }
}

void EditorAreaImpl::cancelTabDrag() {
    if (tabDrag_) {
        stopTimer(kDragScrollTimer);
        dropOverlay_.reset();
        tabDrag_.reset();
    }
    const HWND cap = GetCapture();
    for (const auto& g : groups_) {
        g->clearDragCandidate();
        if (cap && cap == g->hwnd()) ReleaseCapture();
    }
}

DropResult EditorAreaImpl::previewFileDrop(float areaX, float areaY) const {
    return computeDropTarget(areaX, areaY, buildDropGroupInfos(), DropSource{});
}

bool EditorAreaImpl::fileDragOver(POINT screen) {
    if (tabDrag_) return false;
    POINT pt = screen;
    ScreenToClient(hwnd(), &pt);
    const float sc = scale();
    if (!fileDrag_) {
        fileDrag_.emplace();
        dropOverlay_ = std::make_unique<DropOverlay>(GetAncestor(hwnd(), GA_ROOT));
    }
    return updateFileDrag(static_cast<float>(pt.x) / sc, static_cast<float>(pt.y) / sc);
}

bool EditorAreaImpl::updateFileDrag(float areaX, float areaY) {
    if (!fileDrag_) return false;
    fileDrag_->lastAreaX = areaX;
    fileDrag_->lastAreaY = areaY;

    const auto infos = buildDropGroupInfos();
    fileDrag_->target = computeDropTarget(areaX, areaY, infos, DropSource{});

    computeTabBarAutoScroll(fileDrag_->target, infos, areaX, fileDrag_->autoScrollGroupId, fileDrag_->autoScrollDelta);
    if (fileDrag_->autoScrollGroupId > 0) startTimer(kDragScrollTimer, 30);
    else stopTimer(kDragScrollTimer);

    updateDropOverlay(fileDrag_->target);
    return fileDrag_->target.valid();
}

void EditorAreaImpl::fileDragLeave() {
    if (!fileDrag_) return;
    stopTimer(kDragScrollTimer);
    dropOverlay_.reset();
    fileDrag_.reset();
}

void EditorAreaImpl::fileDrop(const std::vector<fs::path>& files, POINT screen) {
    fileDragLeave();
    if (files.empty()) return;

    POINT pt = screen;
    ScreenToClient(hwnd(), &pt);
    const float sc = scale();
    const DropResult target = computeDropTarget(static_cast<float>(pt.x) / sc, static_cast<float>(pt.y) / sc,
                                                buildDropGroupInfos(), DropSource{});
    if (!target.valid()) return;

    EditorGroup* base = findGroup(target.groupId);
    if (!base) return;
    const int baseId = base->id();

    const auto splitDir = dropZoneDir(target.zone);
    EditorGroup* dst = (splitDir && !base->tabs().empty()) ? splitGroup(base, *splitDir) : base;
    int dstId = dst->id();
    int insertAt = splitDir ? 0 : std::clamp(target.insertIndex, 0, static_cast<int>(dst->tabs().size()));

    rememberPlace();

    bool openedAny = false;
    bool hadFailure = false;
    fs::path lastOpened;
    for (const fs::path& raw : files) {
        std::error_code ec;
        const fs::path path = fs::absolute(raw, ec).lexically_normal();
        if (openOverride && openOverride(path)) continue;  // 画像などはビューアのタブで開く
        dst = findGroup(dstId);
        if (!dst) {
            // 前のファイルの読み込み失敗で新グループが消えていた場合は作り直す
            EditorGroup* retryBase = findGroup(baseId);
            if (!retryBase) retryBase = ensureGroup();
            dst = (splitDir && !retryBase->tabs().empty()) ? splitGroup(retryBase, *splitDir) : retryBase;
            dstId = dst->id();
            insertAt = splitDir ? 0 : std::clamp(insertAt, 0, static_cast<int>(dst->tabs().size()));
        }

        GroupTab* existing = findFileTab(dst, path);
        GroupTab* tab = existing;
        if (!tab) {
            auto made = std::make_unique<GroupTab>();
            made->kind = GroupTab::Kind::File;
            made->path = path;
            made->doc = docOf(path);
            tab = made.get();
            auto& tabs = dst->tabs();
            const int clamped = std::clamp(insertAt, 0, static_cast<int>(tabs.size()));
            tabs.insert(tabs.begin() + static_cast<std::ptrdiff_t>(clamped), std::move(made));
            insertAt = clamped + 1;
        }
        if (showTab(dst, tab, false)) {
            openedAny = true;
            lastOpened = path;
        } else {
            hadFailure = true;
            if (!existing && insertAt > 0) --insertAt;
        }
    }

    if (openedAny) {
        if (!hadFailure) clearNotice("open");
        if (EditorGroup* finalDst = findGroup(dstId)) {
            if (GroupTab* lastTab = findFileTab(finalDst, lastOpened)) {
                showTab(finalDst, lastTab, true);
            }
        }
        layout();
    } else if (EditorGroup* emptyDst = findGroup(dstId); emptyDst && emptyDst->tabs().empty() && groups_.size() > 1) {
        pruneEmptyGroup(emptyDst);
    }
}

void EditorAreaImpl::onTimer(UINT_PTR id) {
    if (id != kDragScrollTimer) return;
    if (tabDrag_) {
        if (tabDrag_->autoScrollGroupId <= 0) {
            stopTimer(kDragScrollTimer);
            return;
        }
        EditorGroup* g = findGroup(tabDrag_->autoScrollGroupId);
        if (!g || !g->scrollTabsBy(tabDrag_->autoScrollDelta)) {
            stopTimer(kDragScrollTimer);
            return;
        }
        updateTabDrag(tabDrag_->lastAreaX, tabDrag_->lastAreaY, tabDrag_->copy);
        return;
    }
    if (fileDrag_) {
        if (fileDrag_->autoScrollGroupId <= 0) {
            stopTimer(kDragScrollTimer);
            return;
        }
        EditorGroup* g = findGroup(fileDrag_->autoScrollGroupId);
        if (!g || !g->scrollTabsBy(fileDrag_->autoScrollDelta)) {
            stopTimer(kDragScrollTimer);
            return;
        }
        updateFileDrag(fileDrag_->lastAreaX, fileDrag_->lastAreaY);
        return;
    }
    stopTimer(kDragScrollTimer);
}

// ---- 帯とタブ操作 ----

std::vector<const Notice*> EditorAreaImpl::noticesFor(const EditorGroup* g) const {
    std::vector<const Notice*> r;
    if (!g) return r;
    const DocumentImpl* shownDoc = (g->activeTab() && g->activeTab()->kind == GroupTab::Kind::File) ? g->activeTab()->doc : nullptr;
    const bool isCurrent = (g == currentGroup_);
    for (const auto& n : notices_) {
        const bool match = n.document ? (n.document == shownDoc) : isCurrent;
        if (match && r.size() < kMaxNotices) r.push_back(&n);
    }
    return r;
}

std::vector<TabAction> EditorAreaImpl::tabActionsFor(const EditorGroup* g) const {
    if (!g || g != currentGroup_ || !g->activeTab() || g->activeTab()->kind != GroupTab::Kind::File) return {};
    return tabActions_;
}

bool EditorAreaImpl::hasDuplicateName(const fs::path& path, const GroupTab* self) const {
    const std::wstring name = path.filename().wstring();
    for (const auto& g : groups_) {
        for (const auto& t : g->tabs()) {
            if (t->kind == GroupTab::Kind::File && t.get() != self && !core::samePath(t->path, path) &&
                _wcsicmp(t->path.filename().c_str(), name.c_str()) == 0) {
                return true;
            }
        }
    }
    return false;
}

void EditorAreaImpl::showNotice(Notice n) {
    const auto it = std::ranges::find(notices_, n.id, &Notice::id);
    if (it != notices_.end()) *it = std::move(n);
    else notices_.push_back(std::move(n));
    for (const auto& g : groups_) g->refreshLayout();
}

void EditorAreaImpl::clearNotice(const std::string& id) {
    if (std::erase_if(notices_, [&](const Notice& n) { return n.id == id; })) {
        for (const auto& g : groups_) g->refreshLayout();
    }
}

void EditorAreaImpl::setTabActions(std::vector<TabAction> actions) {
    tabActions_ = std::move(actions);
    for (const auto& g : groups_) {
        g->revealActiveTab();
        g->invalidate();
    }
}

bool EditorAreaImpl::pressNotice(const std::string& id, size_t action) {
    const auto it = std::ranges::find(notices_, id, &Notice::id);
    if (it == notices_.end() || action >= it->actions.size()) return false;
    const auto run = it->actions[action].second;
    notices_.erase(it);
    for (const auto& g : groups_) g->refreshLayout();
    if (run) run();
    return true;
}

void EditorAreaImpl::tabMenu(EditorGroup* g, GroupTab* t, POINT screen) {
    if (!g || !t) return;
    const int gid = g->id();
    const auto it = std::ranges::find_if(g->tabs(), [&](const auto& x) { return x.get() == t; });
    if (it == g->tabs().end()) return;
    const size_t idx = static_cast<size_t>(it - g->tabs().begin());
    const bool hasOthers = g->tabs().size() > 1;
    const bool hasRight = idx + 1 < g->tabs().size();
    const bool isFile = t->kind == GroupTab::Kind::File;
    const bool canClose = isFile || (findTool(t->toolId) && findTool(t->toolId)->onClose);
    const bool canSplit = isFile || hasOthers;
    const bool hasRightNeighbor = splitTree_.neighbor(gid, Direction::Right, treeBounds(), theme::splitter).has_value();
    const bool canMoveRight = hasOthers || hasRightNeighbor;

    const auto runForTab = [this, gid, isFile, path = t->path, toolId = t->toolId](auto fn) {
        EditorGroup* grp = findGroup(gid);
        if (!grp) return;
        GroupTab* found = isFile ? findFileTab(grp, path) : findToolTab(grp, toolId);
        if (found) fn(grp, found);
    };

    std::vector<ui::MenuItem> items{
        {core::tr("閉じる"), [this, runForTab] { runForTab([this](EditorGroup* grp, GroupTab* tab) { closeTabIn(grp, tab); }); }, canClose},
        {core::tr("その他を閉じる"),
         [this, gid, isFile, path = t->path, toolId = t->toolId] {
             if (EditorGroup* grp = findGroup(gid)) {
                 closeGroupTabs(grp, [&](const GroupTab& x, size_t) {
                     return isFile ? (x.kind != GroupTab::Kind::File || !core::samePath(x.path, path))
                                   : (x.kind != GroupTab::Kind::Tool || x.toolId != toolId);
                 });
             }
         },
         hasOthers},
        {core::tr("右側を閉じる"),
         [this, gid, idx] {
             if (EditorGroup* grp = findGroup(gid)) {
                 closeGroupTabs(grp, [&](const GroupTab&, size_t i) { return i > idx; });
             }
         },
         hasRight},
        {core::tr("すべて閉じる"),
         [this, gid] {
             if (EditorGroup* grp = findGroup(gid)) closeGroupTabs(grp, [](const GroupTab&, size_t) { return true; });
         }},
        {"", {}},
        {core::tr("右に分割"),
         [this, runForTab] {
             runForTab([this](EditorGroup* grp, GroupTab* tab) {
                 showTab(grp, tab, false);
                 splitEditor(SplitDirection::Right);
             });
         },
         canSplit},
        {core::tr("下に分割"),
         [this, runForTab] {
             runForTab([this](EditorGroup* grp, GroupTab* tab) {
                 showTab(grp, tab, false);
                 splitEditor(SplitDirection::Down);
             });
         },
         canSplit},
        {core::tr("右のグループに移動"),
         [this, runForTab] {
             runForTab([this](EditorGroup* grp, GroupTab* tab) {
                 showTab(grp, tab, false);
                 moveTabToGroup(SplitDirection::Right);
             });
         },
         canMoveRight},
    };

    if (isFile) {
        const ui::FileKind kind = ui::fileKindOf(t->path);
        items.push_back({"", {}});
        items.push_back({core::tr("この種類の色を変える..."), [this, kind] { fileColorMenu(kind, false); }});
        if (ui::hasCustomFileKindColor(kind)) items.push_back({core::tr("既定の色に戻す"), [this, kind] { fileColorMenu(kind, true); }});
    }
    ui::popupMenu(GetAncestor(hwnd(), GA_ROOT), screen, items);
}

// ---- テスト用の状態 ----

void EditorAreaImpl::fillTestState(json::Value& s) const {
    const Document* d = active();
    const EditorGroup* cg = currentGroup_;
    const HWND h = cg ? cg->sciHwnd() : nullptr;

    s.set("active", d ? json::Value(core::pathUtf8(d->path())) : json::Value());
    s.set("version", d ? d->version() : 0);
    s.set("languageId", d ? json::Value(d->languageId()) : json::Value());

    // tabs: 全グループの順に並べたファイルタブ (ツールタブは入れない)
    auto tabs = json::Value::makeArray();
    auto groupsJson = json::Value::makeArray();
    for (const int id : splitTree_.leaves()) {
        const EditorGroup* g = findGroup(id);
        if (!g) continue;
        RECT gr{};
        GetWindowRect(g->hwnd(), &gr);
        MapWindowPoints(nullptr, hwnd(), reinterpret_cast<LPPOINT>(&gr), 2);

        auto grect = json::Value::makeArray();
        grect.push(static_cast<int>(gr.left)).push(static_cast<int>(gr.top))
            .push(static_cast<int>(gr.right - gr.left)).push(static_cast<int>(gr.bottom - gr.top));

        auto gtabs = json::Value::makeArray();
        for (size_t i = 0; i < g->tabs().size(); ++i) {
            const GroupTab& t = *g->tabs()[i];
            const ui::Rect tr = g->tabRectDip(i);
            auto trect = json::Value::makeArray();
            trect.push(static_cast<int>(gr.left) + g->px(tr.x))
                .push(static_cast<int>(gr.top) + g->px(tr.y))
                .push(g->px(tr.w))
                .push(g->px(tr.h));

            auto to = json::Value::makeObject();
            if (t.kind == GroupTab::Kind::File) {
                const bool dirty = t.doc && t.doc->dirty();
                to.set("kind", "file")
                    .set("path", core::pathUtf8(t.path))
                    .set("title", nameOf(t.path))
                    .set("active", g->activeTab() == &t)
                    .set("dirty", dirty)
                    .set("rect", std::move(trect));

                auto flat = json::Value::makeObject();
                flat.set("path", core::pathUtf8(t.path)).set("dirty", dirty);
                tabs.push(std::move(flat));
            } else {
                const ToolTab* tool = findTool(t.toolId);
                to.set("kind", "tool")
                    .set("id", t.toolId)
                    .set("title", tool ? tool->title : t.toolId)
                    .set("active", g->activeTab() == &t)
                    .set("dirty", false)
                    .set("rect", std::move(trect));
            }
            gtabs.push(std::move(to));
        }

        auto go = json::Value::makeObject();
        go.set("id", id)
            .set("hwnd", static_cast<long long>(reinterpret_cast<intptr_t>(g->hwnd())))
            .set("sciHwnd", static_cast<long long>(reinterpret_cast<intptr_t>(g->sciHwnd())))
            .set("findHwnd", static_cast<long long>(reinterpret_cast<intptr_t>(g->findBar().hwnd())))
            .set("rect", std::move(grect))
            .set("tabs", std::move(gtabs))
            .set("focused", g == focusedGroup_)
            .set("current", g == currentGroup_);
        groupsJson.push(std::move(go));
    }

    const lsp::Pos at = caret();
    const lsp::Range sel = selection();
    auto selectionValue = json::Value::makeArray();
    for (const int n : {sel.start.line, sel.start.col, sel.end.line, sel.end.col}) selectionValue.push(n);
    s.set("tabs", std::move(tabs)).set("groups", std::move(groupsJson)).set("selection", std::move(selectionValue));
    s.set("caret", json::Value::makeObject().set("line", at.line).set("col", at.col));
    s.set("firstLine", firstVisibleLine()).set("visibleLines", visibleLines());
    s.set("encoding", d ? encodingName(d->encoding()) : "").set("eol", !d ? "" : d->eol() == Eol::Lf ? "LF" : "CRLF");

    auto tints = json::Value::makeArray();
    auto decorations = json::Value::makeObject();
    if (d && cg && h) {
        decorations = cg->attachedDoc()->decorations();
        constexpr unsigned mask = ((1u << ids::tintCount) - 1) << ids::tint;
        for (LRESULT line = sci(h, SCI_MARKERNEXT, 0, static_cast<LPARAM>(mask)); line >= 0;
             line = sci(h, SCI_MARKERNEXT, static_cast<WPARAM>(line + 1), static_cast<LPARAM>(mask))) {
            const auto marks = static_cast<unsigned>(sci(h, SCI_MARKERGET, static_cast<WPARAM>(line)));
            for (size_t i = tints_.size(); i-- > 0;)
                if (marks >> (ids::tint + i) & 1) {
                    tints.push(json::Value::makeObject().set("line", static_cast<int>(line)).set("rgb", tints_[i].rgb));
                    break;
                }
        }
    }
    s.set("squiggles", d ? decorations["squiggles"] : json::Value::makeArray());
    s.set("marks", d ? decorations["marks"] : json::Value::makeObject());
    s.set("tints", std::move(tints));
    s.set("backgrounds", d ? decorations["backgrounds"] : json::Value::makeArray());

    auto hints = json::Value::makeArray();
    if (d && cg && hintsVisible_) {
        for (const auto& hi : cg->attachedDoc()->hints()) {
            auto o = json::Value::makeObject();
            o.set("line", hi.line).set("col", hi.col).set("text", hi.text);
            hints.push(std::move(o));
        }
    }
    s.set("hints", std::move(hints));
    s.set("hintsVisible", hintsVisible_);

    auto notices = json::Value::makeArray();
    for (const Notice* n : noticesFor(cg)) {
        auto actions = json::Value::makeArray();
        for (const auto& a : n->actions) actions.push(a.first);
        auto o = json::Value::makeObject();
        o.set("id", n->id).set("text", n->text).set("actions", std::move(actions));
        notices.push(std::move(o));
    }
    s.set("notices", std::move(notices));
    s.set("find", json::Value::makeObject()
                      .set("visible", cg && cg->findBar().visible())
                      .set("count", cg ? cg->findBar().count() : 0));
    s.set("occurrences", cg ? cg->occurrenceCount() : 0);
    s.set("overview", cg ? cg->overview().testState() : json::Value::makeObject());

    auto tabActions = json::Value::makeArray();
    for (const auto& a : tabActionsFor(cg)) {
        auto o = json::Value::makeObject();
        o.set("id", a.id).set("label", a.label).set("active", a.active);
        tabActions.push(std::move(o));
    }
    s.set("tabActions", std::move(tabActions));
    if (tabDrag_) {
        auto td = json::Value::makeObject();
        td.set("tab", tabDrag_->tabKey).set("overlayVisible", dropOverlay_ && dropOverlay_->visible());
        if (tabDrag_->target.valid()) {
            auto tgt = json::Value::makeObject();
            tgt.set("group", tabDrag_->target.groupId)
                .set("side", dropZoneName(tabDrag_->target.zone))
                .set("index", tabDrag_->target.insertIndex);
            td.set("target", std::move(tgt));
        } else {
            td.set("target", json::Value());
        }
        s.set("tabDrag", std::move(td));
    } else {
        s.set("tabDrag", json::Value());
    }
}

}  // namespace editor
