#include <windows.h>

#include <algorithm>
#include <stdexcept>

#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "editor/editor_area_impl.h"
#include "editor/sci_impl.h"

namespace editor {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {
constexpr uint64_t kMaxFileBytes = 64ull * 1024 * 1024;
constexpr size_t kMaxPlaces = 100;
}  // namespace

std::string nameOf(const fs::path& p) { return core::toUtf8(p.filename().wstring()); }

std::unique_ptr<EditorArea> EditorArea::create(HWND parent, core::Post post) {
    return std::make_unique<EditorAreaImpl>(parent, std::move(post));
}

// ---- 作成と破棄 ----

EditorAreaImpl::EditorAreaImpl(HWND parent, core::Post post) : EditorAreaEx(parent), post_(std::move(post)) {
    host_.view = [this](DocumentImpl* d) { return viewFor(d); };
    host_.tintMarker = [this](ui::Color c) { return tintMarker(c); };
    host_.changed = [this](DocumentImpl* d) {
        for (const auto& g : groups_) {
            if (g->attachedDoc() == d) {
                g->clearOccurrences();
                g->findBar().documentChanged(false);
                g->updateOverview();
            }
        }
        if (d == active()) updateCommandState();
        changed(d);
    };
    host_.decorated = [this](DocumentImpl* d) {
        for (const auto& g : groups_) {
            if (g->attachedDoc() == d) {
                g->updateCaretLine();
                g->updateOverview();
            }
        }
    };
    host_.hintsChanged = [this](DocumentImpl* d) {
        for (const auto& g : groups_) {
            if (g->attachedDoc() == d) g->applyHints(hintsVisible_);
        }
    };

    hidden_ = createSci(hwnd());
    if (!hidden_) throw std::runtime_error(core::tr("Scintilla のウィンドウを作れません"));
    ShowWindow(hidden_, SW_HIDE);
    sci(hidden_, SCI_SETMODEVENTMASK, SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT);
    sci(hidden_, SCI_SETPASTECONVERTENDINGS, 1);
    emptyDoc_ = reinterpret_cast<void*>(sci(hidden_, SCI_GETDOCPOINTER));
    sci(hidden_, SCI_ADDREFDOCUMENT, 0, reinterpret_cast<LPARAM>(emptyDoc_));

    // 起動時は 1 グループだけ作り、起動時間を悪くしない
    EditorGroup* first = createGroup(1);
    currentGroup_ = focusedGroup_ = first;
    groupOrder_.push_back(first);
    updateGroupFocusVisuals();
}

EditorAreaImpl::~EditorAreaImpl() {
    cancelTabDrag();
    fileDragLeave();
    alive_.reset();
    worker_.reset();
    currentGroup_ = nullptr;
    focusedGroup_ = nullptr;
    groupOrder_.clear();
    groups_.clear();
    hiddenDoc_ = nullptr;
    if (hidden_ && IsWindow(hidden_)) {
        sci(hidden_, SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(emptyDoc_));
    }
    docs_.clear();
    if (hidden_ && IsWindow(hidden_)) {
        sci(hidden_, SCI_RELEASEDOCUMENT, 0, reinterpret_cast<LPARAM>(emptyDoc_));
    }
}

// ---- 文書のウィンドウと通知 ----

HWND EditorAreaImpl::viewFor(DocumentImpl* d) {
    if (currentGroup_ && currentGroup_->attachedDoc() == d) return currentGroup_->sciHwnd();
    for (const auto& g : groups_) {
        if (g->attachedDoc() == d) return g->sciHwnd();
    }
    if (hiddenDoc_ != d) {
        hiddenDoc_ = nullptr;
        sci(hidden_, SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(d->sciDoc()));
        hiddenDoc_ = d;
    }
    return hidden_;
}

HWND EditorAreaImpl::ownerOf(DocumentImpl* d) const {
    if (!d) return nullptr;
    for (const auto& g : groups_) {
        if (g->attachedDoc() == d) return g->sciHwnd();
    }
    if (hiddenDoc_ == d) return hidden_;
    return nullptr;
}

int EditorAreaImpl::tintMarker(ui::Color c) {
    const auto it = std::ranges::find(tints_, c);
    if (it != tints_.end()) return ids::tint + static_cast<int>(it - tints_.begin());
    if (tints_.size() >= static_cast<size_t>(ids::tintCount)) return ids::tint + ids::tintCount - 1;
    const int n = ids::tint + static_cast<int>(tints_.size());
    tints_.push_back(c);
    for (const auto& g : groups_) g->defineTintMarker(n, c);
    return n;
}

void EditorAreaImpl::setZoom(int z) {
    zoom_ = std::clamp(z, -6, 30);
    for (const auto& g : groups_) g->setZoom(zoom_);
}

void EditorAreaImpl::setHintsVisible(bool visible) {
    if (hintsVisible_ == visible) return;
    hintsVisible_ = visible;
    for (const auto& g : groups_) g->applyHints(hintsVisible_);
}

void EditorAreaImpl::refreshLanguages() {
    for (const auto& d : docs_) d->refreshLanguage();
    for (const auto& g : groups_) {
        if (DocumentImpl* d = g->attachedDoc()) applyStyles(g->sciHwnd(), d->language());
    }
}

void EditorAreaImpl::setChanges(Document* d, std::vector<LineChange> list) {
    DocumentImpl* doc = docOf(d);
    if (!doc) return;
    doc->changes = std::move(list);
    for (const auto& g : groups_) {
        if (g->attachedDoc() != doc) continue;
        g->updateGitMarks();
        g->updateOverview();
    }
}

void EditorAreaImpl::shiftDetachedTabs(DocumentImpl* d, long long at, long long length, bool insert) {
    const auto shift = [&](long long p) {
        if (insert) return p > at ? p + length : p;
        return p <= at ? p : std::max(at, p - length);
    };
    for (const auto& g : groups_) {
        for (const auto& t : g->tabs()) {
            if (t->kind != GroupTab::Kind::File || t->doc != d || !t->hasSavedView) continue;
            if (g->fileTab() == t.get()) continue;  // Scintilla に映しているタブは Scintilla 自身が動かす
            t->caret = shift(t->caret);
            t->anchor = shift(t->anchor);
        }
    }
}

void EditorAreaImpl::onSciFocus(EditorGroup* g) {
    if (!g) return;
    setFocusedGroup(g);
    if (g->attachedDoc()) setCurrentGroup(g, true);
}

void EditorAreaImpl::onSciNotify(EditorGroup* g, const SCNotification& n) {
    if (!g || g->switching() || !g->attachedDoc()) return;
    DocumentImpl* d = g->attachedDoc();
    switch (n.nmhdr.code) {
        case SCN_MODIFIED:
            // 同じ文書を複数グループで映していても、1 回の編集につき代表のウィンドウから 1 回だけ通知する
            if (g->sciHwnd() == ownerOf(d)) {
                const bool insert = (n.modificationType & SC_MOD_INSERTTEXT) != 0;
                shiftDetachedTabs(d, n.position, n.length, insert);
                d->onNotify(n, true);
            }
            break;
        case SCN_SAVEPOINTLEFT:
        case SCN_SAVEPOINTREACHED:
            if (g->sciHwnd() == ownerOf(d)) {
                d->onNotify(n, true);
                for (const auto& grp : groups_) {
                    if (findFileTab(grp.get(), d->path())) grp->invalidate();
                }
                titleChanged();
            }
            break;
        case SCN_CHARADDED:
            g->charAdded(n.ch);
            if (g == currentGroup_ && g->activeTab() == g->fileTab()) typed(d, static_cast<unsigned>(n.ch));
            break;
        case SCN_UPDATEUI:
            if (n.updated & (SC_UPDATE_SELECTION | SC_UPDATE_CONTENT)) {
                g->updateMargins();
                g->updateCaretLine();
                g->updateBraces();
            }
            if (n.updated & SC_UPDATE_CONTENT) g->updateOverview();
            if (n.updated & SC_UPDATE_SELECTION) {
                g->scheduleOccurrences();
                if (g == currentGroup_) caretMoved();
            }
            if (n.updated & SC_UPDATE_V_SCROLL) {
                g->updateOverview();
                if (g == currentGroup_) viewScrolled();
            }
            break;
        case SCN_ZOOM: {
            const int z = static_cast<int>(sci(g->sciHwnd(), SCI_GETZOOM));
            updateInlayHintFontSize(g->sciHwnd());
            if (z != zoom_) {
                zoom_ = z;
                for (const auto& other : groups_) {
                    if (other.get() != g) other->setZoom(zoom_);
                }
            }
            g->resetMarginDigits();
            g->updateMargins();
            g->updateOverview();
            zoomChanged();
            break;
        }
        case SCN_MARGINCLICK:
            onSciFocus(g);
            marginClicked(d, posAt(g->sciHwnd(), n.position).line);
            break;
        case SCN_DWELLSTART:
            if (g == currentGroup_ && n.position >= 0) {
                POINT p{n.x, n.y};
                ClientToScreen(g->sciHwnd(), &p);
                dwell(posAt(g->sciHwnd(), n.position), p);
            }
            break;
        case SCN_DWELLEND:
            if (g == currentGroup_) dwellEnd();
            break;
        default: break;
    }
}

bool EditorAreaImpl::message(UINT m, WPARAM, LPARAM l, LRESULT& result) {
    if (m == WM_NOTIFY) {
        const auto* n = reinterpret_cast<const SCNotification*>(l);
        if (static_cast<HWND>(n->nmhdr.hwndFrom) == hidden_ && hiddenDoc_) {
            if (ownerOf(hiddenDoc_) == hidden_) {
                if (n->nmhdr.code == SCN_MODIFIED) {
                    const bool insert = (n->modificationType & SC_MOD_INSERTTEXT) != 0;
                    shiftDetachedTabs(hiddenDoc_, n->position, n->length, insert);
                }
                hiddenDoc_->onNotify(*n, true);
                if (n->nmhdr.code == SCN_SAVEPOINTLEFT || n->nmhdr.code == SCN_SAVEPOINTREACHED) {
                    for (const auto& grp : groups_) {
                        if (findFileTab(grp.get(), hiddenDoc_->path())) grp->invalidate();
                    }
                    titleChanged();
                }
            }
            result = 0;
            return true;
        }
        return false;
    }
    if (m == WM_CAPTURECHANGED) {
        draggingSash_.reset();
        return false;
    }
    if (m == WM_SETFOCUS) {
        focusText();
        return true;
    }
    return false;
}

// ---- 文書とタブの検索 ----

Document* EditorAreaImpl::active() const {
    return currentGroup_ ? currentGroup_->attachedDoc() : nullptr;
}

Document* EditorAreaImpl::activeFileTab() const {
    const EditorGroup* g = focusedGroup_ ? focusedGroup_ : currentGroup_;
    if (!g || !g->activeTab() || g->activeTab()->kind != GroupTab::Kind::File) return nullptr;
    return g->activeTab()->doc;
}

DocumentImpl* EditorAreaImpl::docOf(const fs::path& file) const {
    for (const auto& d : docs_)
        if (core::samePath(d->path(), file)) return d.get();
    return nullptr;
}

DocumentImpl* EditorAreaImpl::docOf(const Document* d) const {
    if (!d) return nullptr;
    for (const auto& x : docs_)
        if (x.get() == d) return x.get();
    return nullptr;
}

Document* EditorAreaImpl::find(const fs::path& file) const { return docOf(file); }

std::vector<Document*> EditorAreaImpl::documents() const {
    std::vector<Document*> r;
    for (const int id : splitTree_.leaves()) {
        const EditorGroup* g = findGroup(id);
        if (!g) continue;
        for (const auto& t : g->tabs()) {
            if (t->kind == GroupTab::Kind::File && t->doc && std::ranges::find(r, t->doc) == r.end()) {
                r.push_back(t->doc);
            }
        }
    }
    return r;
}

int EditorAreaImpl::countTabsFor(const DocumentImpl* d) const {
    if (!d) return 0;
    int n = 0;
    for (const auto& g : groups_) {
        for (const auto& t : g->tabs()) {
            if (t->kind == GroupTab::Kind::File && t->doc == d) ++n;
        }
    }
    return n;
}

GroupTab* EditorAreaImpl::findFileTab(const EditorGroup* g, const fs::path& path) const {
    if (!g) return nullptr;
    for (const auto& t : g->tabs()) {
        if (t->kind == GroupTab::Kind::File && core::samePath(t->path, path)) return t.get();
    }
    return nullptr;
}

GroupTab* EditorAreaImpl::findToolTab(const EditorGroup* g, const std::string& id) const {
    if (!g) return nullptr;
    for (const auto& t : g->tabs()) {
        if (t->kind == GroupTab::Kind::Tool && t->toolId == id) return t.get();
    }
    return nullptr;
}

std::pair<EditorGroup*, GroupTab*> EditorAreaImpl::locateToolTab(const std::string& id) const {
    for (const auto& g : groups_) {
        if (GroupTab* t = findToolTab(g.get(), id)) return {g.get(), t};
    }
    return {nullptr, nullptr};
}

bool EditorAreaImpl::fail(const fs::path& file, const std::string& why) {
    showNotice({"open", core::trf("{} を開けません: {}", nameOf(file), why), theme::error, {}, nullptr});
    return false;
}

DocumentImpl* EditorAreaImpl::loadDoc(const fs::path& path) {
    if (DocumentImpl* existing = docOf(path)) return existing;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        fail(path, core::tr("ファイルがありません"));
        return nullptr;
    }
    if (fs::file_size(path, ec) > kMaxFileBytes) {
        fail(path, core::tr("64MB を超えています"));
        return nullptr;
    }
    const auto bytes = core::readFile(path, kMaxFileBytes);
    if (!bytes) {
        fail(path, core::tr("読み取れません。ほかのアプリが使っていないか確かめてください"));
        return nullptr;
    }
    auto text = decodeFile(*bytes);
    if (!text) {
        fail(path, core::tr("テキストではないか、対応していない文字コードです"));
        return nullptr;
    }
    const DWORD attributes = GetFileAttributesW(path.c_str());
    const bool locked = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY);
    hiddenDoc_ = nullptr;
    auto made = std::make_unique<DocumentImpl>(host_, hidden_, path, std::move(*text), hashBytes(*bytes), locked);
    DocumentImpl* ptr = made.get();
    docs_.push_back(std::move(made));
    // セッション復元等で未読み込みのまま残っている他グループの同じパスのタブにも紐づける
    for (const auto& grp : groups_) {
        for (const auto& tab : grp->tabs()) {
            if (tab->kind == GroupTab::Kind::File && !tab->doc && core::samePath(tab->path, path)) {
                tab->doc = ptr;
            }
        }
    }
    return ptr;
}

void EditorAreaImpl::attachGroupFileTab(EditorGroup* g, GroupTab* t, bool showSci) {
    if (!g || !t || t->kind != GroupTab::Kind::File || !t->doc) return;
    if (hiddenDoc_ == t->doc) {
        hiddenDoc_ = nullptr;
        sci(hidden_, SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(emptyDoc_));
    }
    g->attachFileTab(t, showSci, hintsVisible_);
}

// ---- タブの切り替えと開閉 ----

bool EditorAreaImpl::showTab(EditorGroup* g, GroupTab* t, bool focus) {
    if (!g || !t) return false;
    if (t->kind == GroupTab::Kind::Tool) {
        setFocusedGroup(g);
        g->setActiveTab(t);
        touchToolOrder(t->toolId);
        syncToolWidgets();
        if (focus) {
            if (const ToolTab* tool = findTool(t->toolId); tool && tool->widget) tool->widget->focus();
        }
        return true;
    }

    if (g == currentGroup_ && g->activeTab() == t && g->fileTab() == t && t->doc) {
        setFocusedGroup(g);
        if (focus) g->focusText();
        return true;
    }

    const bool firstLoad = !t->doc && !docOf(t->path);
    if (!t->doc) {
        t->doc = loadDoc(t->path);
        if (!t->doc) {
            removeTabIn(g, t, true);
            return false;
        }
    }
    DocumentImpl* d = t->doc;
    const bool needAttach = (g->fileTab() != t);
    if (needAttach) attachGroupFileTab(g, t, true);
    g->setActiveTab(t);

    std::erase_if(recent_, [&](const fs::path& p) { return core::samePath(p, t->path); });
    recent_.insert(recent_.begin(), t->path);
    if (recent_.size() > 30) recent_.resize(30);

    setFocusedGroup(g);
    setCurrentGroup(g, false);
    syncToolWidgets();

    if (firstLoad) opened(d);
    activated(d);
    titleChanged();
    updateCommandState();
    if (focus) g->focusText();
    return true;
}

void EditorAreaImpl::updateCommandState() {
    const bool u = canUndo(), r = canRedo(), b = canGo(-1), f = canGo(1);
    if (u == lastCanUndo_ && r == lastCanRedo_ && b == lastCanBack_ && f == lastCanForward_) return;
    lastCanUndo_ = u;
    lastCanRedo_ = r;
    lastCanBack_ = b;
    lastCanForward_ = f;
    commandStateChanged();
}

void EditorAreaImpl::rememberPlace() {
    const Document* d = active();
    if (!d) return;
    const Place p{d->path(), caret()};
    forward_.clear();
    if (!back_.empty() && core::samePath(back_.back().path, p.path) && back_.back().pos.line == p.pos.line) {
        updateCommandState();
        return;
    }
    back_.push_back(p);
    if (back_.size() > kMaxPlaces) back_.pop_front();
    updateCommandState();
}

void EditorAreaImpl::go(int direction) {
    auto& from = direction < 0 ? back_ : forward_;
    if (from.empty()) return;
    const Place target = from.back();
    from.pop_back();
    if (const Document* d = active()) (direction < 0 ? forward_ : back_).push_back({d->path(), caret()});
    const auto back = back_, forward = forward_;
    open(target.path, target.pos.line, target.pos.col, true);
    back_ = back;
    forward_ = forward;
    updateCommandState();
}

Document* EditorAreaImpl::open(const fs::path& file, int line, int col, bool focusEditor) {
    std::error_code ec;
    const fs::path path = fs::absolute(file, ec).lexically_normal();
    if (openOverride && openOverride(path)) return nullptr;

    // 1. フォーカス中のグループにあればそこ / 2. 前に出しているグループ / 3. 今の文書のグループ
    EditorGroup* targetGroup = nullptr;
    GroupTab* t = nullptr;
    if (focusedGroup_) {
        if (GroupTab* found = findFileTab(focusedGroup_, path)) {
            targetGroup = focusedGroup_;
            t = found;
        }
    }
    if (!t) {
        for (const auto& g : groups_) {
            if (g->activeTab() && g->activeTab()->kind == GroupTab::Kind::File && core::samePath(g->activeTab()->path, path)) {
                targetGroup = g.get();
                t = g->activeTab();
                break;
            }
        }
    }
    if (!t) {
        targetGroup = currentGroup_ ? currentGroup_ : ensureGroup();
        t = findFileTab(targetGroup, path);
    }

    const Document* prev = active();
    if (!t || !prev || !core::samePath(prev->path(), path) || (line >= 0 && std::abs(caret().line - line) > 3)) rememberPlace();

    if (!t) {
        auto made = std::make_unique<GroupTab>();
        made->kind = GroupTab::Kind::File;
        made->path = path;
        made->doc = docOf(path);
        t = made.get();
        auto& tabs = targetGroup->tabs();
        const auto at = std::ranges::find_if(tabs, [&](const auto& x) { return x.get() == targetGroup->activeTab(); });
        tabs.insert(at == tabs.end() ? at : at + 1, std::move(made));
    }

    if (!showTab(targetGroup, t, false)) return nullptr;
    clearNotice("open");
    if (line >= 0) {
        const int top = firstVisibleLine();
        setCaret({line, col}, line < top + 2 || line >= top + visibleLines() - 2);
    }
    if (focusEditor) targetGroup->focusText();
    return t->doc;
}

void EditorAreaImpl::activate(Document* d) {
    if (!d) return;
    if (active() == d && currentGroup_ && currentGroup_->activeTab() == currentGroup_->fileTab()) return;
    // 今のグループにあればそこ、なければ見えているグループ、最初に見つかったグループ
    EditorGroup* target = nullptr;
    GroupTab* tab = nullptr;
    if (currentGroup_) {
        if (GroupTab* t = findFileTab(currentGroup_, d->path())) {
            target = currentGroup_;
            tab = t;
        }
    }
    if (!tab) {
        for (const auto& g : groups_) {
            if (GroupTab* t = findFileTab(g.get(), d->path())) {
                target = g.get();
                tab = t;
                if (g->activeTab() == t) break;
            }
        }
    }
    if (!target || !tab) return;
    rememberPlace();
    showTab(target, tab, false);
}

void EditorAreaImpl::moveTab(int delta) {
    EditorGroup* g = focusedGroup_ ? focusedGroup_ : currentGroup_;
    if (!g || g->tabs().size() < 2) return;
    const auto& tabs = g->tabs();
    const auto it = std::ranges::find_if(tabs, [&](const auto& t) { return t.get() == g->activeTab(); });
    const int n = static_cast<int>(tabs.size());
    const int cur = it == tabs.end() ? 0 : static_cast<int>(it - tabs.begin());
    showTab(g, tabs[static_cast<size_t>((cur + delta + n) % n)].get(), true);
}

void EditorAreaImpl::lastTab() {
    EditorGroup* g = focusedGroup_ ? focusedGroup_ : currentGroup_;
    if (!g || g->tabs().size() < 2) return;
    if (GroupTab* next = g->nextUsedTab()) showTab(g, next, true);
    else moveTab(1);
}

bool EditorAreaImpl::closeTab() {
    EditorGroup* g = focusedGroup_ ? focusedGroup_ : currentGroup_;
    return g && g->activeTab() && closeTabIn(g, g->activeTab());
}

bool EditorAreaImpl::closeTabIn(EditorGroup* g, GroupTab* t) {
    if (!g || !t) return false;
    if (t->kind == GroupTab::Kind::Tool) {
        const ToolTab* tool = findTool(t->toolId);
        if (tool && tool->onClose) {
            auto cb = tool->onClose;
            cb();
            return true;
        }
        return false;
    }
    // 未保存の確認は、その文書の最後のタブを閉じるときだけ
    if (t->doc && t->doc->dirty() && countTabsFor(t->doc) == 1) {
        const int gid = g->id();
        const fs::path path = t->path;
        DocumentImpl* d = t->doc;
        const int choice = ui::confirm(GetAncestor(hwnd(), GA_ROOT), core::trf("{} を保存しますか?", nameOf(path)),
                                       core::tr("保存しないと、変更した内容は失われます。"),
                                       {core::tr("保存"), core::tr("保存しない"), core::tr("キャンセル")});
        // 確認の間にグループや文書が消えていないか、生のポインタに触る前に引き直す
        g = findGroup(gid);
        if (!g || docOf(d) != d || findFileTab(g, path) != t || (choice != 0 && choice != 1)) return false;
        if (choice == 0 && !save(d)) return false;
        g = findGroup(gid);
        if (!g || findFileTab(g, path) != t) return false;
    }
    removeTabIn(g, t, true);
    return true;
}

void EditorAreaImpl::removeTabIn(EditorGroup* g, GroupTab* t, bool pruneEmpty) {
    if (!g || !t) return;
    const int gid = g->id();
    const bool hadSciFocus = (GetFocus() == g->sciHwnd() || g->findFocused());
    DocumentImpl* doc = (t->kind == GroupTab::Kind::File) ? t->doc : nullptr;
    const bool notifyClosing = doc && countTabsFor(doc) == 1;

    if (notifyClosing) {
        // closing の通知内で別タブ (Markdown プレビュー等) やグループが閉じられることがあるため、
        // イテレータを持つ前に通知し、戻ってからグループとタブを引き直す
        closing(doc);
        std::erase_if(notices_, [&](const Notice& n) { return n.document == doc; });
    }

    g = findGroup(gid);
    if (!g) {
        if (doc && countTabsFor(doc) == 0) {
            if (hiddenDoc_ == doc) {
                hiddenDoc_ = nullptr;
                sci(hidden_, SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(emptyDoc_));
            }
            std::erase_if(docs_, [&](const auto& x) { return x.get() == doc; });
        }
        return;
    }
    auto& tabs = g->tabs();
    const auto it = std::ranges::find_if(tabs, [&](const auto& x) { return x.get() == t; });
    if (it == tabs.end()) {
        if (doc && countTabsFor(doc) == 0) {
            if (hiddenDoc_ == doc) {
                hiddenDoc_ = nullptr;
                sci(hidden_, SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(emptyDoc_));
            }
            std::erase_if(docs_, [&](const auto& x) { return x.get() == doc; });
        }
        return;
    }

    const bool wasActive = (t == g->activeTab());
    const bool wasFileTab = (t == g->fileTab());
    const bool isLastDocTab = doc && countTabsFor(doc) == 1;

    if (wasFileTab) g->detachSci();
    if (isLastDocTab && hiddenDoc_ == doc) {
        hiddenDoc_ = nullptr;
        sci(hidden_, SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(emptyDoc_));
    }

    g->removeFromUsed(t);
    const size_t index = static_cast<size_t>(it - tabs.begin());
    std::unique_ptr<GroupTab> dead = std::move(*it);
    tabs.erase(it);
    g->clearHover();

    if (isLastDocTab) {
        std::erase_if(docs_, [&](const auto& x) { return x.get() == doc; });
    }

    // グループが空になって他にグループがあれば消す
    if (tabs.empty() && pruneEmpty && groups_.size() > 1) {
        pruneEmptyGroup(g);
        return;
    }

    if (wasActive) {
        GroupTab* next = nullptr;
        if (!tabs.empty()) {
            // used_ に残っていれば先頭、なければ隣
            next = g->mostRecentTab();
            if (!next) next = tabs[std::min(index, tabs.size() - 1)].get();
        }
        if (next) {
            if (next->kind == GroupTab::Kind::File) {
                showTab(g, next, hadSciFocus);
            } else {
                // 次がツールタブでも、他にファイルタブがあれば裏に差しておく
                if (wasFileTab) {
                    for (const auto& x : tabs) {
                        if (x->kind == GroupTab::Kind::File && x->doc) {
                            attachGroupFileTab(g, x.get(), false);
                            break;
                        }
                    }
                }
                showTab(g, next, false);
                if (g == currentGroup_ && !g->attachedDoc()) fallbackCurrentGroup(true);
            }
        } else {
            g->setActiveTab(nullptr);
            if (hadSciFocus) SetFocus(g->hwnd());
            if (g == currentGroup_) fallbackCurrentGroup(true);
            syncToolWidgets();
            titleChanged();
            updateCommandState();
        }
    } else if (wasFileTab) {
        // ツールタブが前に出ていた状態で、裏のファイルタブが消された
        for (const auto& x : tabs) {
            if (x->kind == GroupTab::Kind::File && x->doc) {
                attachGroupFileTab(g, x.get(), false);
                break;
            }
        }
        if (g == currentGroup_ && !g->attachedDoc()) fallbackCurrentGroup(true);
        g->refreshLayout();
    } else {
        g->revealActiveTab();
        g->refreshLayout();
    }
}

bool EditorAreaImpl::close(Document* d) {
    DocumentImpl* doc = docOf(d);
    if (!doc) return false;
    if (doc->dirty()) {
        const int choice = ui::confirm(GetAncestor(hwnd(), GA_ROOT), core::trf("{} を保存しますか?", nameOf(doc->path())),
                                       core::tr("保存しないと、変更した内容は失われます。"),
                                       {core::tr("保存"), core::tr("保存しない"), core::tr("キャンセル")});
        if (docOf(d) != doc || (choice != 0 && choice != 1)) return false;
        if (choice == 0 && !save(doc)) return false;
    }
    const fs::path path = doc->path();
    std::vector<EditorGroup*> list;
    for (const auto& g : groups_) list.push_back(g.get());
    for (EditorGroup* g : list) {
        if (std::ranges::none_of(groups_, [&](const auto& x) { return x.get() == g; })) continue;
        if (GroupTab* t = findFileTab(g, path)) removeTabIn(g, t, true);
    }
    return true;
}

void EditorAreaImpl::closeGroupTabs(EditorGroup* g, const std::function<bool(const GroupTab&, size_t)>& which) {
    if (!g) return;
    struct Target {
        GroupTab::Kind kind;
        fs::path path;
        std::string toolId;
    };
    std::vector<Target> list;
    for (size_t i = 0; i < g->tabs().size(); ++i) {
        const GroupTab& t = *g->tabs()[i];
        if (which(t, i)) list.push_back({t.kind, t.path, t.toolId});
    }
    const int gid = g->id();
    for (const auto& item : list) {
        EditorGroup* grp = findGroup(gid);
        if (!grp) return;
        GroupTab* t = item.kind == GroupTab::Kind::File ? findFileTab(grp, item.path) : findToolTab(grp, item.toolId);
        if (t && !closeTabIn(grp, t)) return;
    }
}

// ---- 保存と、外での変更 ----

bool EditorAreaImpl::save(Document* document) {
    DocumentImpl* d = docOf(document);
    if (!d) return false;
    const fs::path path = d->path();
    const std::string text = d->text();
    Encoding encoding = d->encoding();
    auto bytes = encodeFile(text, encoding);
    if (!bytes) {
        const int choice = ui::confirm(GetAncestor(hwnd(), GA_ROOT), core::tr("UTF-8 で保存しますか?"),
                                       core::trf("{} に、{} では表せない文字があります。", nameOf(path), encodingName(encoding)),
                                       {core::tr("UTF-8 で保存"), core::tr("キャンセル")});
        if (choice != 0 || docOf(document) != d) return false;
        encoding = Encoding::Utf8;
        bytes = text;
    }
    std::string error;
    const std::string key = core::pathUtf8(path);
    if (!core::writeFileAtomic(path, *bytes, &error)) {
        const auto retry = [this, path] {
            if (Document* again = find(path)) save(again);
        };
        showNotice({"save:" + key, core::trf("{} を保存できません: {}", nameOf(path), error), theme::error,
                    {{core::tr("もう一度保存"), retry}}, d});
        return false;
    }
    clearNotice("save:" + key);
    clearNotice("disk:" + key);
    d->markSaved(encoding, hashBytes(*bytes));
    for (const auto& g : groups_) {
        if (findFileTab(g.get(), path)) g->invalidate();
    }
    titleChanged();
    saved(d);
    return true;
}

bool EditorAreaImpl::saveAll() {
    bool ok = true;
    for (Document* d : documents())
        if (docOf(d) && d->dirty()) ok = save(d) && ok;
    return ok;
}

bool EditorAreaImpl::saveAs(Document* document, const fs::path& dstPath) {
    DocumentImpl* d = docOf(document);
    if (!d || dstPath.empty()) return false;
    std::error_code ec;
    const fs::path dst = fs::absolute(dstPath, ec).lexically_normal();
    if (ec || dst.empty()) return false;
    if (core::samePath(dst, d->path())) return save(d);

    const std::string text = d->text();
    Encoding encoding = d->encoding();
    auto bytes = encodeFile(text, encoding);
    if (!bytes) {
        const int choice = ui::confirm(GetAncestor(hwnd(), GA_ROOT), core::tr("UTF-8 で保存しますか?"),
                                       core::trf("{} に、{} では表せない文字があります。", nameOf(dst), encodingName(encoding)),
                                       {core::tr("UTF-8 で保存"), core::tr("キャンセル")});
        if (choice != 0 || docOf(document) != d) return false;
        encoding = Encoding::Utf8;
        bytes = text;
    }
    std::string error;
    const std::string key = core::pathUtf8(dst);
    if (!core::writeFileAtomic(dst, *bytes, &error)) {
        showNotice({"save:" + key, core::trf("{} を保存できません: {}", nameOf(dst), error), theme::error, {}, d});
        return false;
    }
    clearNotice("save:" + key);
    clearNotice("disk:" + key);

    EditorGroup* g = focusedGroup_ ? focusedGroup_ : currentGroup_;
    if (!g || !findFileTab(g, d->path())) {
        for (const auto& grp : groups_) {
            if (findFileTab(grp.get(), d->path())) {
                g = grp.get();
                break;
            }
        }
    }
    if (!g) return true;
    const int gid = g->id();
    lsp::Pos pos{0, 0};
    int top = 0;
    if (g->attachedDoc() == d) {
        pos = posAt(g->sciHwnd(), sci(g->sciHwnd(), SCI_GETCURRENTPOS));
        top = g->firstVisibleLine();
    }
    const fs::path oldPath = d->path();
    GroupTab* oldTab = findFileTab(g, oldPath);
    size_t insertIdx = g->tabs().size();
    if (oldTab) {
        for (size_t i = 0; i < g->tabs().size(); ++i) {
            if (g->tabs()[i].get() == oldTab) {
                insertIdx = i;
                break;
            }
        }
        removeTabIn(g, oldTab, false);
    }
    g = findGroup(gid);
    if (!g) return true;

    if (DocumentImpl* existing = docOf(dst)) {
        if (const auto reread = decodeFile(*bytes)) {
            acceptDisk(dst, *reread, hashBytes(*bytes));
        }
        GroupTab* dstTab = findFileTab(g, dst);
        if (!dstTab) {
            auto made = std::make_unique<GroupTab>();
            made->kind = GroupTab::Kind::File;
            made->path = dst;
            made->doc = existing;
            dstTab = made.get();
            const size_t at = std::min(insertIdx, g->tabs().size());
            g->tabs().insert(g->tabs().begin() + static_cast<std::ptrdiff_t>(at), std::move(made));
        }
        if (!showTab(g, dstTab, true)) return false;
        setCaret(pos, false);
        scrollTo(top, false);
        return true;
    }

    auto made = std::make_unique<GroupTab>();
    made->kind = GroupTab::Kind::File;
    made->path = dst;
    GroupTab* dstTab = made.get();
    const size_t at = std::min(insertIdx, g->tabs().size());
    g->tabs().insert(g->tabs().begin() + static_cast<std::ptrdiff_t>(at), std::move(made));
    if (!showTab(g, dstTab, true)) return false;
    setCaret(pos, false);
    scrollTo(top, false);
    if (dstTab->doc) saved(dstTab->doc);
    return true;
}

bool EditorAreaImpl::revert(Document* document) {
    DocumentImpl* d = docOf(document);
    if (!d) return false;
    const fs::path path = d->path();
    if (d->dirty()) {
        const int choice = ui::confirm(GetAncestor(hwnd(), GA_ROOT), core::trf("{} を元に戻しますか?", nameOf(path)),
                                       core::tr("未保存の変更は失われます。"), {core::tr("元に戻す"), core::tr("キャンセル")});
        if (choice != 0 || docOf(document) != d) return false;
    }
    const auto bytes = core::readFile(path, kMaxFileBytes);
    const std::string key = core::pathUtf8(path);
    std::error_code ec;
    if (!bytes && fs::file_size(path, ec) > kMaxFileBytes && !ec) {
        showNotice({"revert:" + key, core::trf("{} を読み直せません。64MB を超えています", nameOf(path)), theme::error, {}, d});
        return false;
    }
    if (!bytes) {
        showNotice({"revert:" + key, core::trf("{} を読み直せません。ファイルが見つからないか開けません", nameOf(path)), theme::error, {}, d});
        return false;
    }
    const auto text = decodeFile(*bytes);
    if (!text) {
        showNotice({"revert:" + key, core::trf("{} を読み直せません。テキストではないか、対応していない文字コードです", nameOf(path)), theme::error, {}, d});
        return false;
    }
    clearNotice("revert:" + key);
    clearNotice("disk:" + key);
    acceptDisk(path, *text, hashBytes(*bytes));
    return true;
}

bool EditorAreaImpl::confirmCloseAll() {
    std::string names;
    for (const Document* d : documents())
        if (d->dirty()) names += (names.empty() ? "" : "\n") + nameOf(d->path());
    if (names.empty()) return true;
    const int choice = ui::confirm(GetAncestor(hwnd(), GA_ROOT), core::tr("変更を保存しますか?"), names,
                                   {core::tr("すべて保存"), core::tr("保存しない"), core::tr("キャンセル")});
    return choice == 1 || (choice == 0 && saveAll());
}

struct EditorAreaImpl::Reread {
    fs::path path;
    uint64_t before = 0, hash = 0;
    bool missing = false;
    bool tooLarge = false;  // 外で 64MB を超えた。読み込まない
    std::optional<FileText> text;
};

void EditorAreaImpl::checkDisk(const std::vector<fs::path>& paths) {
    auto list = std::make_shared<std::vector<Reread>>();
    for (const auto& d : docs_) {
        if (!paths.empty() && std::ranges::none_of(paths, [&](const fs::path& p) { return core::samePath(p, d->path()); })) continue;
        Reread r;
        r.path = d->path();
        r.before = d->diskHash;
        list->push_back(std::move(r));
    }
    if (list->empty()) return;
    worker_->add([list, post = post_, alive = std::weak_ptr<bool>(alive_), self = this] {
        std::erase_if(*list, [](Reread& r) {
            std::error_code ec;
            if (fs::file_size(r.path, ec) > kMaxFileBytes && !ec) {
                r.tooLarge = true;
                return false;
            }
            auto bytes = core::readFile(r.path, kMaxFileBytes);
            if (!bytes) {
                Sleep(200);
                bytes = core::readFile(r.path, kMaxFileBytes);
            }
            if (!bytes) {
                r.missing = GetFileAttributesW(r.path.c_str()) == INVALID_FILE_ATTRIBUTES;
                return !r.missing;
            }
            r.hash = hashBytes(*bytes);
            if (r.hash != r.before) r.text = decodeFile(*bytes);
            return false;
        });
        post([list, alive, self] {
            if (!alive.lock()) return;
            for (auto& r : *list) self->applyReread(r);
        });
    });
}

void EditorAreaImpl::acceptDisk(const fs::path& path, const FileText& text, uint64_t hash) {
    DocumentImpl* d = docOf(path);
    if (!d) return;
    struct SavedPos {
        int groupId;
        lsp::Pos at;
        int top;
    };
    std::vector<SavedPos> views;
    for (const auto& g : groups_) {
        if (g->attachedDoc() == d) {
            views.push_back({g->id(), posAt(g->sciHwnd(), sci(g->sciHwnd(), SCI_GETCURRENTPOS)), g->firstVisibleLine()});
        }
    }
    d->replaceAll(text.text);
    d->markSaved(text.encoding, hash);
    for (const auto& v : views) {
        EditorGroup* g = findGroup(v.groupId);
        if (!g || g->attachedDoc() != d) continue;
        const lsp::Pos now = posAt(g->sciHwnd(), sci(g->sciHwnd(), SCI_GETCURRENTPOS));
        if (now.line != v.at.line) sci(g->sciHwnd(), SCI_GOTOPOS, static_cast<WPARAM>(posOf(g->sciHwnd(), v.at)));
        g->scrollTo(v.top, false);
        g->invalidate();
    }
    titleChanged();
    saved(d);
}

void EditorAreaImpl::applyReread(Reread& r) {
    DocumentImpl* d = docOf(r.path);
    if (!d || d->diskHash != r.before) return;
    const std::string id = "disk:" + core::pathUtf8(r.path), name = nameOf(r.path);
    const fs::path path = r.path;
    if (r.missing) {
        if (std::exchange(d->missing, true)) return;
        const auto again = [this, path] {
            if (Document* x = find(path)) save(x);
        };
        const auto shut = [this, path] {
            if (Document* x = find(path)) close(x);
        };
        showNotice({id, core::trf("{} は外で削除されました。内容はここに残っています", name), theme::warning,
                    {{core::tr("保存し直す"), again}, {core::tr("閉じる"), shut}}, d});
        return;
    }
    if (std::exchange(d->missing, false)) clearNotice(id);
    if (r.tooLarge) {
        showNotice({id, core::trf("{} は外で 64MB を超えたので、読み直していません。保存すると上書きします", name), theme::warning, {}, d});
        return;
    }
    if (r.hash == r.before || !r.text) return;
    if (!d->dirty()) {
        acceptDisk(path, *r.text, r.hash);
        return;
    }
    if (d->text() == r.text->text) {
        d->markSaved(r.text->encoding, r.hash);
        clearNotice(id);
        for (const auto& g : groups_) g->invalidate();
        return;
    }
    const auto reread = [this, path, text = std::move(*r.text), hash = r.hash] { acceptDisk(path, text, hash); };
    const auto keep = [this, path, hash = r.hash] {
        if (DocumentImpl* x = docOf(path)) x->diskHash = hash;
    };
    showNotice({id, core::trf("{} は外で変更されました。未保存の変更があります", name), theme::warning,
                {{core::tr("読み直す"), reread}, {core::tr("自分のを残す"), keep}}, d});
}

// ---- 前回の状態の保存と復元 ----

json::Value EditorAreaImpl::saveSession() const {
    auto groupsJson = json::Value::makeArray();
    for (const int id : splitTree_.leaves()) {
        const EditorGroup* g = findGroup(id);
        if (!g) continue;
        auto tabsJson = json::Value::makeArray();
        int activeFileIdx = -1;
        for (const auto& t : g->tabs()) {
            if (t->kind != GroupTab::Kind::File) continue;
            lsp::Pos pos = t->pendingCaret;
            int top = t->pendingFirstLine;
            if (g->fileTab() == t.get() && t->doc) {
                pos = posAt(g->sciHwnd(), sci(g->sciHwnd(), SCI_GETCURRENTPOS));
                top = g->firstVisibleLine();
            } else if (t->hasSavedView && t->doc) {
                pos = posAt(const_cast<EditorAreaImpl*>(this)->viewFor(t->doc), t->caret);
                top = t->firstLine;
            }
            if (g->activeTab() == t.get() || (activeFileIdx < 0 && g->fileTab() == t.get())) {
                activeFileIdx = static_cast<int>(tabsJson.array.size());
            }
            auto o = json::Value::makeObject();
            o.set("path", core::pathUtf8(t->path)).set("line", pos.line).set("col", pos.col).set("top", top);
            tabsJson.push(std::move(o));
        }
        auto go = json::Value::makeObject();
        go.set("id", id).set("tabs", std::move(tabsJson)).set("active", activeFileIdx);
        groupsJson.push(std::move(go));
    }

    auto recent = json::Value::makeArray();
    for (const auto& p : recent_) recent.push(core::pathUtf8(p));

    auto r = json::Value::makeObject();
    r.set("tree", splitTree_.toJson())
        .set("groups", std::move(groupsJson))
        .set("currentGroup", currentGroup_ ? currentGroup_->id() : 1)
        .set("recent", std::move(recent));
    return r;
}

void EditorAreaImpl::restoreSession(const json::Value& v) {
    for (const auto& p : v["recent"].array)
        if (p.isString()) recent_.push_back(core::pathFromUtf8(p.string));

    // 起動時に機能 (アセンブリ等) が先に登録したツールタブを一時退避し、ファイル復元後に右側へ並べ直す
    std::vector<std::string> pendingTools;
    for (const auto& g : groups_) {
        for (const auto& t : g->tabs()) {
            if (t->kind == GroupTab::Kind::Tool && tools_.contains(t->toolId) &&
                std::ranges::find(pendingTools, t->toolId) == pendingTools.end()) {
                pendingTools.push_back(t->toolId);
            }
        }
        g->clearTabs();
    }

    const auto restorePendingTools = [&] {
        EditorGroup* savedCurrent = currentGroup_;
        for (const std::string& tid : pendingTools) {
            const auto it = tools_.find(tid);
            if (it == tools_.end() || !it->second.widget) continue;
            EditorGroup* base = savedCurrent ? savedCurrent : ensureGroup();
            EditorGroup* dst = nullptr;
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
            made->toolId = tid;
            GroupTab* ptr = made.get();
            dst->tabs().push_back(std::move(made));
            showTab(dst, ptr, false);
        }
        if (savedCurrent && savedCurrent->attachedDoc()) {
            setFocusedGroup(savedCurrent);
            setCurrentGroup(savedCurrent, false);
        }
        syncToolWidgets();
        layout();
    };

    std::error_code ec;
    const json::Value* groupsVal = v.find("groups");
    if (!groupsVal || !groupsVal->isArray()) {
        // 古い形式 (tabs と active だけ) は 1 グループとして読む
        EditorGroup* g = ensureGroup();
        GroupTab* front = nullptr;
        const int index = v["active"].integer(-1);
        const auto& list = v["tabs"].array;
        for (size_t i = 0; i < list.size(); ++i) {
            const fs::path path = core::pathFromUtf8(list[i]["path"].str());
            if (path.empty() || findFileTab(g, path) || !fs::exists(path, ec)) continue;
            auto t = std::make_unique<GroupTab>();
            t->kind = GroupTab::Kind::File;
            t->path = path;
            t->pendingCaret = {list[i]["line"].integer(), list[i]["col"].integer()};
            t->pendingFirstLine = list[i]["top"].integer();
            if (static_cast<int>(i) == index) front = t.get();
            g->tabs().push_back(std::move(t));
        }
        if (!front && !g->tabs().empty()) front = g->tabs().front().get();
        if (front) showTab(g, front, false);
        while (!g->activeTab() && !g->tabs().empty()) showTab(g, g->tabs().front().get(), false);
        restorePendingTools();
        return;
    }

    // 新形式: グループの木と各グループのタブを復元する
    int maxId = 1;
    auto parsedTree = SplitTree::fromJson(v["tree"], &maxId);
    if (!parsedTree) parsedTree = SplitTree(1);
    const int fallbackLeaf = parsedTree->leaves().front();

    struct RestoredGroup {
        int id = 0;
        std::vector<std::unique_ptr<GroupTab>> tabs;
        int active = -1;
    };
    std::map<int, RestoredGroup> byId;
    for (const auto& gv : groupsVal->array) {
        int id = gv["id"].integer(0);
        if (id <= 0 || !parsedTree->contains(id)) id = fallbackLeaf;
        RestoredGroup& rg = byId[id];
        rg.id = id;
        const int savedActive = gv["active"].integer(-1);
        const auto& tlist = gv["tabs"].array;
        for (size_t i = 0; i < tlist.size(); ++i) {
            const fs::path path = core::pathFromUtf8(tlist[i]["path"].str());
            if (path.empty() || !fs::exists(path, ec)) continue;
            const bool dup = std::ranges::any_of(rg.tabs, [&](const auto& x) { return core::samePath(x->path, path); });
            if (dup) continue;
            auto t = std::make_unique<GroupTab>();
            t->kind = GroupTab::Kind::File;
            t->path = path;
            t->pendingCaret = {tlist[i]["line"].integer(), tlist[i]["col"].integer()};
            t->pendingFirstLine = tlist[i]["top"].integer();
            if (static_cast<int>(i) == savedActive && rg.active < 0) rg.active = static_cast<int>(rg.tabs.size());
            rg.tabs.push_back(std::move(t));
        }
    }
    std::erase_if(byId, [](const auto& kv) { return kv.second.tabs.empty(); });

    // タブが 0 になったグループは木から除く (最低 1 枚は残す)
    for (const int id : parsedTree->leaves()) {
        if (!byId.contains(id) && parsedTree->count() > 1) parsedTree->remove(id);
    }

    const auto leafIds = parsedTree->leaves();
    if (leafIds.empty()) {
        restorePendingTools();
        return;
    }

    // 起動時に作った初期グループ (id=1) を再利用するか差し替える
    splitTree_ = std::move(*parsedTree);
    nextGroupId_ = std::max(maxId + 1, 2);

    // 既存のグループのうち木にないものを消す
    groups_.clear();
    groupOrder_.clear();
    currentGroup_ = focusedGroup_ = nullptr;

    for (const int id : leafIds) {
        EditorGroup* g = createGroup(id);
        groupOrder_.push_back(g);
        if (auto it = byId.find(id); it != byId.end()) {
            g->tabs() = std::move(it->second.tabs);
        }
    }
    layout();  // 大きさが決まってから各グループの前面タブを読み込んでスクロール位置を合わせる

    const int savedCurrent = v["currentGroup"].integer(leafIds.front());
    const int curId = findGroup(savedCurrent) ? savedCurrent : leafIds.front();

    const auto showFront = [&](int gid) {
        EditorGroup* g = findGroup(gid);
        if (!g || g->tabs().empty()) return;
        const auto it = byId.find(gid);
        const int idx = (it != byId.end() && it->second.active >= 0 && it->second.active < static_cast<int>(g->tabs().size()))
                            ? it->second.active
                            : 0;
        showTab(g, g->tabs()[static_cast<size_t>(idx)].get(), false);
        while (EditorGroup* again = findGroup(gid)) {
            if (again->activeTab() || again->tabs().empty()) break;
            showTab(again, again->tabs().front().get(), false);
        }
    };

    // 各グループの前面タブだけを読み込む (最後に currentGroup を前面にして activated を出す)
    for (const int id : leafIds) {
        if (id != curId) showFront(id);
    }
    showFront(curId);
    if (EditorGroup* cur = findGroup(curId)) {
        if (cur->tabs().empty()) {
            setFocusedGroup(cur);
            setCurrentGroup(cur, false);
        }
    }
    restorePendingTools();
}

}  // namespace editor
