// 編集画面のうち、今の文書に対する位置の読み書きと編集の操作
#include <algorithm>

#include "editor/editor_area_impl.h"
#include "editor/sci_impl.h"

namespace editor {

HWND EditorAreaImpl::sciHwnd() const {
    return currentGroup_ ? currentGroup_->sciHwnd() : (groups_.empty() ? nullptr : groups_.front()->sciHwnd());
}

lsp::Pos EditorAreaImpl::caret() const {
    if (!active() || !currentGroup_) return {};
    const HWND h = currentGroup_->sciHwnd();
    return posAt(h, sci(h, SCI_GETCURRENTPOS));
}

lsp::Range EditorAreaImpl::selection() const {
    if (!active() || !currentGroup_) return {};
    const HWND h = currentGroup_->sciHwnd();
    return {posAt(h, sci(h, SCI_GETSELECTIONSTART)), posAt(h, sci(h, SCI_GETSELECTIONEND))};
}

void EditorAreaImpl::setCaret(lsp::Pos pos, bool center) {
    if (!active() || !currentGroup_) return;
    const HWND h = currentGroup_->sciHwnd();
    sci(h, SCI_GOTOPOS, static_cast<WPARAM>(posOf(h, pos)));
    if (center) scrollTo(pos.line, true);
}

lsp::Range EditorAreaImpl::wordAt(lsp::Pos pos) const {
    if (!active() || !currentGroup_) return {pos, pos};
    const HWND h = currentGroup_->sciHwnd();
    const auto p = static_cast<WPARAM>(posOf(h, pos));
    return {posAt(h, sci(h, SCI_WORDSTARTPOSITION, p, 1)), posAt(h, sci(h, SCI_WORDENDPOSITION, p, 1))};
}

int EditorAreaImpl::firstVisibleLine() const {
    return currentGroup_ ? currentGroup_->firstVisibleLine() : 0;
}

int EditorAreaImpl::visibleLines() const {
    return currentGroup_ ? currentGroup_->visibleLines() : 0;
}

void EditorAreaImpl::scrollTo(int line, bool center) {
    if (currentGroup_) currentGroup_->scrollTo(line, center);
}

POINT EditorAreaImpl::screenPoint(lsp::Pos pos) const {
    const HWND h = sciHwnd();
    if (!h) return {};
    const long long p = posOf(h, pos);
    POINT r{static_cast<LONG>(sci(h, SCI_POINTXFROMPOSITION, 0, p)),
            static_cast<LONG>(sci(h, SCI_POINTYFROMPOSITION, 0, p)) + lineHeightPx()};
    ClientToScreen(h, &r);
    return r;
}

int EditorAreaImpl::lineHeightPx() const {
    const HWND h = sciHwnd();
    return h ? static_cast<int>(sci(h, SCI_TEXTHEIGHT)) : 0;
}

void EditorAreaImpl::showFind(bool replace) {
    if (!active() || !currentGroup_) return;
    if (currentGroup_->activeTab() != currentGroup_->fileTab() && currentGroup_->fileTab()) {
        showTab(currentGroup_, currentGroup_->fileTab(), false);
    }
    if (currentGroup_->activeTab() != currentGroup_->fileTab()) return;
    currentGroup_->findBar().open(replace);
    currentGroup_->refreshLayout();
}

void EditorAreaImpl::focusText() {
    if (currentGroup_ && currentGroup_->attachedDoc()) {
        if (currentGroup_->activeTab() != currentGroup_->fileTab() && currentGroup_->fileTab()) {
            showTab(currentGroup_, currentGroup_->fileTab(), true);
        } else {
            currentGroup_->focusText();
        }
    } else if (focusedGroup_) {
        SetFocus(focusedGroup_->hwnd());
    } else {
        SetFocus(hwnd());
    }
}

bool EditorAreaImpl::findFocused() const {
    for (const auto& g : groups_) {
        if (g->findFocused()) return true;
    }
    return false;
}

bool EditorAreaImpl::canUndo() const {
    return active() && currentGroup_ && sci(currentGroup_->sciHwnd(), SCI_CANUNDO) != 0;
}

bool EditorAreaImpl::canRedo() const {
    return active() && currentGroup_ && sci(currentGroup_->sciHwnd(), SCI_CANREDO) != 0;
}

void EditorAreaImpl::run(EditCommand c) {
    if (!active() || !currentGroup_) return;
    const HWND h = currentGroup_->sciHwnd();
    switch (c) {
        case EditCommand::Undo:
            sci(h, SCI_UNDO);
            updateCommandState();
            break;
        case EditCommand::Redo:
            sci(h, SCI_REDO);
            updateCommandState();
            break;
        case EditCommand::Duplicate: sci(h, SCI_SELECTIONDUPLICATE); break;
        case EditCommand::DeleteLine: sci(h, SCI_LINEDELETE); break;
        case EditCommand::Comment: toggleComment(); break;
        case EditCommand::LineUp: sci(h, SCI_MOVESELECTEDLINESUP); break;
        case EditCommand::LineDown: sci(h, SCI_MOVESELECTEDLINESDOWN); break;
        case EditCommand::Expand: expandSelection(); break;
        case EditCommand::NextOccurrence:
            sci(h, SCI_SETSEARCHFLAGS, SCFIND_MATCHCASE);
            sci(h, SCI_TARGETWHOLEDOCUMENT);
            sci(h, SCI_MULTIPLESELECTADDNEXT);
            sci(h, SCI_SCROLLCARET);
            break;
        case EditCommand::FindNext:
        case EditCommand::FindPrev:
            if (currentGroup_->activeTab() != currentGroup_->fileTab() && currentGroup_->fileTab()) {
                showTab(currentGroup_, currentGroup_->fileTab(), true);
            }
            if (currentGroup_->findBar().canStep()) currentGroup_->findBar().step(c == EditCommand::FindNext ? 1 : -1);
            else showFind(false);
            break;
    }
}

void EditorAreaImpl::toggleComment() {
    DocumentImpl* doc = currentGroup_ ? currentGroup_->attachedDoc() : nullptr;
    if (!doc) return;
    const HWND h = currentGroup_->sciHwnd();
    std::string mark;
    switch (doc->language()) {
        case Language::Cpp:
        case Language::Json:
        case Language::Js: mark = "//"; break;
        case Language::Cmake:
        case Language::Python:
        case Language::Props: mark = "#"; break;
        case Language::Asm: mark = ";"; break;
        default: return;
    }
    const auto ask = [&](unsigned m, LRESULT w) { return sci(h, m, static_cast<WPARAM>(w)); };
    const LRESULT selStart = sci(h, SCI_GETSELECTIONSTART), selEnd = sci(h, SCI_GETSELECTIONEND);
    const LRESULT first = ask(SCI_LINEFROMPOSITION, selStart);
    LRESULT last = ask(SCI_LINEFROMPOSITION, selEnd);
    if (last > first && ask(SCI_POSITIONFROMLINE, last) == selEnd) --last;
    const auto start = [&](LRESULT line) { return ask(SCI_GETLINEINDENTPOSITION, line); };
    const auto blank = [&](LRESULT line) { return start(line) == ask(SCI_GETLINEENDPOSITION, line); };
    bool all = true, any = false;
    LRESULT column = 1 << 20;
    for (LRESULT l = first; l <= last; ++l) {
        if (blank(l)) continue;
        any = true;
        const LRESULT offset = start(l) - ask(SCI_POSITIONFROMLINE, l);
        column = std::min(column, offset);
        all = all && doc->lineText(static_cast<int>(l)).compare(static_cast<size_t>(offset), mark.size(), mark) == 0;
    }
    if (!any) return;
    doc->beginBatch();
    sci(h, SCI_BEGINUNDOACTION);
    const std::string insert = mark + " ";
    for (LRESULT l = last; l >= first; --l) {
        if (blank(l)) continue;
        if (all) {
            const LRESULT p = start(l), n = static_cast<LRESULT>(mark.size());
            sci(h, SCI_DELETERANGE, static_cast<WPARAM>(p), n + (ask(SCI_GETCHARAT, p + n) == ' ' ? 1 : 0));
        } else {
            sci(h, SCI_INSERTTEXT, static_cast<WPARAM>(ask(SCI_POSITIONFROMLINE, l) + column), reinterpret_cast<LPARAM>(insert.c_str()));
        }
    }
    sci(h, SCI_ENDUNDOACTION);
    doc->endBatch();
    if (selStart == selEnd) sci(h, SCI_LINEDOWN);
}

void EditorAreaImpl::expandSelection() {
    if (!currentGroup_) return;
    const HWND h = currentGroup_->sciHwnd();
    const LRESULT a = sci(h, SCI_GETSELECTIONSTART), b = sci(h, SCI_GETSELECTIONEND);
    const auto select = [&](LRESULT s, LRESULT e) {
        const int top = firstVisibleLine();
        sci(h, SCI_SETSEL, static_cast<WPARAM>(s), e);
        scrollTo(top, false);
    };
    const LRESULT ws = sci(h, SCI_WORDSTARTPOSITION, static_cast<WPARAM>(a), 1);
    const LRESULT we = sci(h, SCI_WORDENDPOSITION, static_cast<WPARAM>(ws), 1);
    if (we >= b && (ws < a || we > b)) return select(ws, we);
    for (LRESULT p = a - 1; p >= 0 && a - p < 200000; --p) {
        const LRESULT c = sci(h, SCI_GETCHARAT, static_cast<WPARAM>(p));
        const bool closes = c == ')' || c == ']' || c == '}';
        if (!closes && c != '(' && c != '[' && c != '{') continue;
        const LRESULT match = sci(h, SCI_BRACEMATCH, static_cast<WPARAM>(p));
        if (closes) {
            if (match >= 0) p = match;
            continue;
        }
        if (match < b) continue;
        if (p + 1 == a && match == b) return select(p, match + 1);
        return select(p + 1, match);
    }
    select(0, sci(h, SCI_GETLENGTH));
}

}  // namespace editor
