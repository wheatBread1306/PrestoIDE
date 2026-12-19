#include "editor/editor_group.h"

#include <windows.h>

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "core/i18n.h"
#include "core/text.h"
#include "editor/occurrence.h"
#include "editor/sci_impl.h"

namespace editor {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr float kNoticeHeight = 34.0f;
constexpr float kSplitBtnSize = 24.0f;
constexpr float kSplitBtnPad = 6.0f;

bool isBrace(LRESULT c) { return c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}'; }

std::string fileNameOf(const fs::path& p) { return core::toUtf8(p.filename().wstring()); }

void drawSplitIcon(ui::Canvas& c, const ui::Rect& r, ui::Color color) {
    const float w = 13.0f, h = 11.0f;
    const float x = std::floor(r.x + (r.w - w) * 0.5f) + 0.5f;
    const float y = std::floor(r.y + (r.h - h) * 0.5f) + 0.5f;
    c.frame({x, y, w, h}, color, 1.5f);
    const float mx = std::floor(x + w * 0.5f) + 0.5f;
    c.line(mx, y + 1.0f, mx, y + h - 1.0f, color, 1.0f);
}

}  // namespace

EditorGroup::EditorGroup(HWND parent, int id, Host host) : Widget(parent), id_(id), host_(std::move(host)) {
    sci_ = createSci(hwnd());
    if (!sci_) throw std::runtime_error(core::tr("Scintilla のウィンドウを作れません"));
    sci(sci_, SCI_SETVSCROLLBAR, 0);
    ShowWindow(sci_, SW_HIDE);
    SetWindowSubclass(sci_, sciProc, 2, reinterpret_cast<DWORD_PTR>(this));

    FindBar::Host f;
    f.sci = sci_;
    f.batch = [this](bool begin) {
        if (!fileTab_ || !fileTab_->doc) return;
        if (begin) fileTab_->doc->beginBatch();
        else fileTab_->doc->endBatch();
    };
    f.close = [this] {
        findBar_->closed();
        focusText();
    };
    f.reveal = [this](long long a, long long b) {
        sci(sci_, SCI_SETSEL, static_cast<WPARAM>(a), b);
        const int line = posAt(sci_, a).line, top = firstVisibleLine();
        if (line < top + 3 || line >= top + visibleLines() - 2) scrollTo(line, true);
    };
    f.activated = [this] {
        if (host_.onSciFocus) host_.onSciFocus(this);
    };
    f.beforeHighlight = [this] {
        if (host_.onFindHighlight) host_.onFindHighlight(this);
    };
    findBar_ = std::make_unique<FindBar>(hwnd(), std::move(f));
    findBar_->show(false);

    overview_ = std::make_unique<OverviewStrip>(hwnd(), sci_, [this](int firstLine) {
        if (!fileTab_ || !fileTab_->doc) return;
        sci(sci_, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(std::max(firstLine, 0)));
        updateOverview();
    });
    overview_->show(false);
}

EditorGroup::~EditorGroup() {
    stopTimer(kOccurrenceTimer);
    stopTimer(kTipTimer);
    if (sci_ && IsWindow(sci_)) {
        RemoveWindowSubclass(sci_, sciProc, 2);
        if (host_.emptyDoc) sci(sci_, SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(host_.emptyDoc));
    }
    fileTab_ = nullptr;
    active_ = nullptr;
    tabs_.clear();
}

void EditorGroup::setFocusedGroup(bool on) {
    if (focusedGroup_ == on) return;
    focusedGroup_ = on;
    invalidate();
}

void EditorGroup::setUpView(const std::vector<ui::Color>& tints, int zoom) {
    const HWND h = sci_;
    sci(h, SCI_SETMODEVENTMASK, SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT);
    sci(h, SCI_SETPASTECONVERTENDINGS, 1);
    sci(h, SCI_SETMARGINTYPEN, 0, SC_MARGIN_COLOUR);
    sci(h, SCI_SETMARGINBACKN, 0, static_cast<LPARAM>(theme::editorBg.ref()));
    sci(h, SCI_SETMARGINMASKN, 0, static_cast<LPARAM>(ids::marginMask));
    sci(h, SCI_SETMARGINTYPEN, 1, SC_MARGIN_NUMBER);
    sci(h, SCI_SETMARGINMASKN, 1, 0);
    sci(h, SCI_SETMARGINTYPEN, 2, SC_MARGIN_COLOUR);
    sci(h, SCI_SETMARGINBACKN, 2, static_cast<LPARAM>(theme::editorBg.ref()));
    sci(h, SCI_SETMARGINMASKN, 2, static_cast<LPARAM>(ids::gitMask));
    // マーカー 25〜31 は Scintilla が折りたたみ用に予約している。マスクにそれが入ったマージンは、折りたたみ用の地 (既定は白) で塗られる。
    // 折りたたみは使っていないので、その地を編集画面の色にして、ブレークポイントの列と変更マーカーの列が白く浮かないようにする
    sci(h, SCI_SETFOLDMARGINCOLOUR, 1, static_cast<LPARAM>(theme::editorBg.ref()));
    sci(h, SCI_SETFOLDMARGINHICOLOUR, 1, static_cast<LPARAM>(theme::editorBg.ref()));
    sci(h, SCI_SETMARGINSENSITIVEN, 0, 1);
    sci(h, SCI_SETMARGINSENSITIVEN, 1, 1);
    sci(h, SCI_SETMARGINLEFT, 0, px(6));
    const auto marker = [&](int n, int symbol, ui::Color fore, ui::Color back) {
        sci(h, SCI_MARKERDEFINE, static_cast<WPARAM>(n), symbol);
        sci(h, SCI_MARKERSETFORE, static_cast<WPARAM>(n), static_cast<LPARAM>(fore.ref()));
        sci(h, SCI_MARKERSETBACK, static_cast<WPARAM>(n), static_cast<LPARAM>(back.ref()));
    };
    marker(ids::breakpoint, SC_MARK_CIRCLE, theme::breakpoint, theme::breakpoint);
    marker(ids::breakpoint + 1, SC_MARK_CIRCLEPLUS, theme::text, theme::breakpoint);
    marker(ids::breakpoint + 2, SC_MARK_CIRCLE, theme::breakpoint, theme::editorBg);
    marker(ids::gitAdded, SC_MARK_FULLRECT, theme::gitAdded, theme::gitAdded);
    marker(ids::gitModified, SC_MARK_FULLRECT, theme::gitModified, theme::gitModified);
    marker(ids::gitDeleted, SC_MARK_FULLRECT, theme::gitDeleted, theme::gitDeleted);
    marker(ids::frameLine, SC_MARK_BACKGROUND, theme::text, theme::frameLine);
    marker(ids::execLine, SC_MARK_BACKGROUND, theme::text, theme::execLine);
    marker(ids::execArrow, SC_MARK_SHORTARROW, theme::warning, theme::warning);
    const auto indicator = [&](int n, int style, ui::Color c) {
        sci(h, SCI_INDICSETSTYLE, static_cast<WPARAM>(n), style);
        sci(h, SCI_INDICSETFORE, static_cast<WPARAM>(n), static_cast<LPARAM>(c.ref()));
    };
    indicator(ids::squiggle, INDIC_SQUIGGLE, theme::error);
    indicator(ids::squiggle + 1, INDIC_SQUIGGLE, theme::warning);
    indicator(ids::squiggle + 2, INDIC_SQUIGGLE, theme::info);
    indicator(ids::squiggle + 3, INDIC_SQUIGGLE, theme::textDim);
    indicator(ids::textColor, INDIC_TEXTFORE, theme::code);
    sci(h, SCI_INDICSETFLAGS, ids::textColor, SC_INDICFLAG_VALUEFORE);
    indicator(ids::find, INDIC_FULLBOX, theme::findMatch);
    sci(h, SCI_INDICSETUNDER, ids::find, 1);
    sci(h, SCI_INDICSETALPHA, ids::find, 255);
    sci(h, SCI_INDICSETOUTLINEALPHA, ids::find, 255);
    indicator(ids::occurrence, INDIC_FULLBOX, theme::occurrenceMatch);
    sci(h, SCI_INDICSETUNDER, ids::occurrence, 1);
    sci(h, SCI_INDICSETALPHA, ids::occurrence, 220);
    sci(h, SCI_INDICSETOUTLINEALPHA, ids::occurrence, 255);
    sci(h, SCI_SETCARETLINEVISIBLEALWAYS, 1);
    sci(h, SCI_SETCARETLINEVISIBLE, 1);
    sci(h, SCI_SETMULTIPLESELECTION, 1);
    sci(h, SCI_SETADDITIONALSELECTIONTYPING, 1);
    sci(h, SCI_SETMULTIPASTE, SC_MULTIPASTE_EACH);
    sci(h, SCI_SETVIRTUALSPACEOPTIONS, SCVS_RECTANGULARSELECTION);
    sci(h, SCI_SETMOUSEDWELLTIME, 400);
    sci(h, SCI_SETYCARETPOLICY, CARET_SLOP | CARET_STRICT | CARET_EVEN, 2);

    for (size_t i = 0; i < tints.size(); ++i) defineTintMarker(ids::tint + static_cast<int>(i), tints[i]);
    setZoom(zoom);
}

void EditorGroup::defineTintMarker(int markerNum, ui::Color c) {
    sci(sci_, SCI_MARKERDEFINE, static_cast<WPARAM>(markerNum), SC_MARK_BACKGROUND);
    sci(sci_, SCI_MARKERSETBACK, static_cast<WPARAM>(markerNum), static_cast<LPARAM>(c.ref()));
}

void EditorGroup::setZoom(int z) {
    sci(sci_, SCI_SETZOOM, static_cast<WPARAM>(std::clamp(z, -6, 30)));
    updateInlayHintFontSize(sci_);
}

void EditorGroup::storeFileView() {
    if (!fileTab_ || !fileTab_->doc) return;
    fileTab_->caret = sci(sci_, SCI_GETCURRENTPOS);
    fileTab_->anchor = sci(sci_, SCI_GETANCHOR);
    fileTab_->firstLine = firstVisibleLine();
    fileTab_->xOffset = static_cast<int>(sci(sci_, SCI_GETXOFFSET));
    fileTab_->hasSavedView = true;
}

void EditorGroup::attachFileTab(GroupTab* t, bool showSci, bool hintsVisible) {
    if (!t || t->kind != GroupTab::Kind::File || !t->doc) return;
    if (fileTab_ && fileTab_ != t) storeFileView();
    clearOccurrences();
    DocumentImpl* d = t->doc;
    switching_ = true;
    sci(sci_, SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(d->sciDoc()));
    d->defineBackgroundMarkers(sci_);
    fileTab_ = t;
    applyStyles(sci_, d->language());
    applyHints(hintsVisible);
    sci(sci_, SCI_SETSCROLLWIDTH, 1);

    const long long len = sci(sci_, SCI_GETLENGTH);
    if (t->hasSavedView) {
        const long long cPos = std::clamp(t->caret, 0ll, len);
        const long long aPos = std::clamp(t->anchor, 0ll, len);
        sci(sci_, SCI_SETSEL, static_cast<WPARAM>(aPos), cPos);
        scrollTo(t->firstLine, false);
        sci(sci_, SCI_SETXOFFSET, static_cast<WPARAM>(std::max(t->xOffset, 0)));
    } else {
        const long long pos = posOf(sci_, t->pendingCaret);
        sci(sci_, SCI_SETSEL, static_cast<WPARAM>(pos), pos);
        scrollTo(t->pendingFirstLine, false);
        t->caret = t->anchor = pos;
        t->firstLine = t->pendingFirstLine;
        t->hasSavedView = true;
    }

    if (showSci) {
        ShowWindow(sci_, SW_SHOWNA);
        overview_->show(true);
    } else {
        ShowWindow(sci_, SW_HIDE);
        overview_->show(false);
        if (findBar_->visible()) findBar_->closed();
    }
    marginDigits_ = 0;
    updateMargins();
    updateCaretLine();
    updateBraces();
    updateGitMarks();
    updateOverview();
    switching_ = false;
    findBar_->documentChanged(true);
}

void EditorGroup::detachSci() {
    clearOccurrences();
    fileTab_ = nullptr;
    switching_ = true;
    if (host_.emptyDoc) sci(sci_, SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(host_.emptyDoc));
    switching_ = false;
    applyHints(false);
    overview_->clear();
    overview_->show(false);
    if (findBar_->visible()) findBar_->closed();
    ShowWindow(sci_, SW_HIDE);
}

void EditorGroup::clearTabs() {
    detachSci();
    tabs_.clear();
    used_.clear();
    active_ = nullptr;
    fileTab_ = nullptr;
    hover_ = {};
    dragCand_ = {};
}

void EditorGroup::setActiveTab(GroupTab* t) {
    active_ = t;
    if (t) {
        std::erase(used_, t);
        used_.insert(used_.begin(), t);
    }
    const bool showFile = active_ && active_->kind == GroupTab::Kind::File && fileTab_ == active_ && fileTab_->doc;
    if (showFile) {
        ShowWindow(sci_, SW_SHOWNA);
        overview_->show(true);
    } else {
        ShowWindow(sci_, SW_HIDE);
        overview_->show(false);
        if (findBar_->visible()) findBar_->closed();
    }
    revealActiveTab();
    layout();
}

void EditorGroup::removeFromUsed(GroupTab* t) { std::erase(used_, t); }

GroupTab* EditorGroup::nextUsedTab() const {
    if (used_.size() > 1) return used_[1];
    return nullptr;
}

void EditorGroup::updateMargins() {
    int digits = 3;
    for (LRESULT n = sci(sci_, SCI_GETLINECOUNT); n >= 1000; n /= 10) ++digits;
    if (digits == marginDigits_) return;
    marginDigits_ = digits;
    const std::string sample(static_cast<size_t>(digits), '9');
    sci(sci_, SCI_SETMARGINWIDTHN, 0, px(20));
    sci(sci_, SCI_SETMARGINWIDTHN, 1, sci(sci_, SCI_TEXTWIDTH, STYLE_LINENUMBER, reinterpret_cast<LPARAM>(sample.c_str())) + px(6));
    sci(sci_, SCI_SETMARGINWIDTHN, 2, px(4));
}

void EditorGroup::updateGitMarks() {
    for (const int id : {ids::gitAdded, ids::gitModified, ids::gitDeleted}) sci(sci_, SCI_MARKERDELETEALL, static_cast<WPARAM>(id));
    if (!fileTab_ || !fileTab_->doc) return;
    const auto marks = gutterMarks(fileTab_->doc->changes, static_cast<int>(sci(sci_, SCI_GETLINECOUNT)));
    for (size_t line = 0; line < marks.size(); ++line) {
        if (!marks[line]) continue;
        const int id = *marks[line] == ChangeKind::Added ? ids::gitAdded : *marks[line] == ChangeKind::Modified ? ids::gitModified : ids::gitDeleted;
        sci(sci_, SCI_MARKERADD, line, id);
    }
}

void EditorGroup::updateCaretLine() {
    const LRESULT line = sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(sci(sci_, SCI_GETCURRENTPOS)));
    const auto marks = static_cast<unsigned>(sci(sci_, SCI_MARKERGET, static_cast<WPARAM>(line)));
    if ((marks & ~(ids::marginMask | ids::gitMask)) == 0) sci(sci_, SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK, rgba(theme::caretLine));
    else sci(sci_, SCI_RESETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK);
}

void EditorGroup::updateBraces() {
    const LRESULT pos = sci(sci_, SCI_GETCURRENTPOS);
    const auto at = [&](LRESULT p) { return isBrace(sci(sci_, SCI_GETCHARAT, static_cast<WPARAM>(p))); };
    const LRESULT brace = pos > 0 && at(pos - 1) ? pos - 1 : at(pos) ? pos : INVALID_POSITION;
    const LRESULT other = brace < 0 ? INVALID_POSITION : sci(sci_, SCI_BRACEMATCH, static_cast<WPARAM>(brace));
    sci(sci_, SCI_BRACEHIGHLIGHT, static_cast<WPARAM>(other < 0 ? INVALID_POSITION : brace), other);
}

void EditorGroup::updateOverview() {
    if (!overview_) return;
    if (!fileTab_ || !fileTab_->doc) {
        overview_->clear();
        return;
    }
    const DocumentImpl& d = *fileTab_->doc;
    overview_->setViewport(d.lineCount(), firstVisibleLine(), visibleLines());
    overview_->setChanges(d.changes);
    overview_->setDiagnostics(d.diagnosticLines(lsp::Severity::Error), d.diagnosticLines(lsp::Severity::Warning));
    overview_->setOccurrences(occurrenceLines_);
    overview_->setBackgrounds(d.backgrounds());
}

void EditorGroup::applyHints(bool visible) {
    if (!sci_) return;
    if (!fileTab_ || !fileTab_->doc || !visible) {
        sci(sci_, SCI_SETINLAYHINTS, 0, 0);
        return;
    }
    const auto& src = fileTab_->doc->hints();
    std::vector<Sci_InlayHint> items;
    items.reserve(src.size());
    for (const auto& h : src) items.push_back({static_cast<Sci_Position>(h.line), h.col, h.text.c_str()});
    sci(sci_, SCI_SETINLAYHINTS, items.size(), reinterpret_cast<LPARAM>(items.data()));
}

void EditorGroup::clearOccurrences() {
    stopTimer(kOccurrenceTimer);
    if (occurrenceCount_ > 0 || !occurrenceLines_.empty()) {
        occurrenceCount_ = 0;
        occurrenceLines_.clear();
        if (sci_) {
            sci(sci_, SCI_SETINDICATORCURRENT, ids::occurrence);
            sci(sci_, SCI_INDICATORCLEARRANGE, 0, sci(sci_, SCI_GETLENGTH));
        }
        if (overview_) overview_->setOccurrences({});
    }
}

void EditorGroup::clearOccurrenceStateOnly() {
    stopTimer(kOccurrenceTimer);
    if (occurrenceCount_ > 0 || !occurrenceLines_.empty()) {
        occurrenceCount_ = 0;
        occurrenceLines_.clear();
        if (overview_) overview_->setOccurrences({});
    }
}

void EditorGroup::scheduleOccurrences() {
    if (!fileTab_ || !fileTab_->doc) {
        clearOccurrences();
        return;
    }
    const LRESULT a = sci(sci_, SCI_GETSELECTIONSTART), b = sci(sci_, SCI_GETSELECTIONEND);
    if (sci(sci_, SCI_GETSELECTIONS) != 1 || b <= a) {
        clearOccurrences();
        return;
    }
    clearOccurrences();
    startTimer(kOccurrenceTimer, 100);
}

void EditorGroup::updateOccurrences() {
    if (!fileTab_ || !fileTab_->doc) return;
    const LRESULT docLen = sci(sci_, SCI_GETLENGTH);
    if (docLen <= 0 || static_cast<size_t>(docLen) > kMaxOccurrenceDocBytes) return;
    const int sels = static_cast<int>(sci(sci_, SCI_GETSELECTIONS));
    const LRESULT selStart = sci(sci_, SCI_GETSELECTIONSTART);
    const LRESULT selEnd = sci(sci_, SCI_GETSELECTIONEND);
    if (sels != 1 || selEnd <= selStart) return;
    if (static_cast<size_t>(selEnd - selStart) > kMaxOccurrenceChars * 4) return;
    const LRESULT line = sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(selStart));
    if (line != sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(selEnd))) return;

    const char* ptr = reinterpret_cast<const char*>(sci(sci_, SCI_GETRANGEPOINTER, static_cast<WPARAM>(selStart), selEnd - selStart));
    if (!ptr) return;
    const std::string needle(ptr, static_cast<size_t>(selEnd - selStart));
    const LRESULT lineStart = sci(sci_, SCI_POSITIONFROMLINE, static_cast<WPARAM>(line));
    const LRESULT lineEnd = sci(sci_, SCI_GETLINEENDPOSITION, static_cast<WPARAM>(line));
    const std::optional<char> prevChar =
        selStart > lineStart ? std::optional(static_cast<char>(sci(sci_, SCI_GETCHARAT, static_cast<WPARAM>(selStart - 1)))) : std::nullopt;
    const std::optional<char> nextChar =
        selEnd < lineEnd ? std::optional(static_cast<char>(sci(sci_, SCI_GETCHARAT, static_cast<WPARAM>(selEnd)))) : std::nullopt;

    const OccurrenceQuery q = classifyOccurrenceSelection(needle, sels, prevChar, nextChar);
    if (!q.valid) return;

    if (host_.onOccurrencesHighlight) host_.onOccurrencesHighlight(this);
    sci(sci_, SCI_SETSEARCHFLAGS, static_cast<WPARAM>(SCFIND_MATCHCASE | (q.wholeWord ? SCFIND_WHOLEWORD : 0)));
    sci(sci_, SCI_SETINDICATORCURRENT, ids::occurrence);
    sci(sci_, SCI_INDICATORCLEARRANGE, 0, docLen);
    for (LRESULT from = 0; from <= docLen;) {
        sci(sci_, SCI_SETTARGETRANGE, static_cast<WPARAM>(from), docLen);
        const LRESULT at = sci(sci_, SCI_SEARCHINTARGET, needle.size(), reinterpret_cast<LPARAM>(needle.data()));
        if (at < 0) break;
        const LRESULT stop = sci(sci_, SCI_GETTARGETEND);
        if (stop > at && !(at == selStart && stop == selEnd)) {
            sci(sci_, SCI_INDICATORFILLRANGE, static_cast<WPARAM>(at), stop - at);
            const int matchLine = static_cast<int>(sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(at)));
            if (occurrenceLines_.empty() || occurrenceLines_.back() != matchLine) occurrenceLines_.push_back(matchLine);
            ++occurrenceCount_;
            if (static_cast<size_t>(occurrenceCount_) >= kMaxOccurrenceMatches) break;
        }
        if (stop <= from) break;
        from = stop;
    }
    if (overview_) overview_->setOccurrences(occurrenceLines_);
}

void EditorGroup::charAdded(int ch) {
    if (!fileTab_ || !fileTab_->doc || sci(sci_, SCI_GETSELECTIONS) > 1) return;
    const LRESULT pos = sci(sci_, SCI_GETCURRENTPOS);
    const LRESULT lineNumber = sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(pos));
    const auto line = static_cast<WPARAM>(lineNumber);
    if (ch == '\n' && lineNumber > 0) {
        const std::string before = fileTab_->doc->lineText(static_cast<int>(lineNumber) - 1);
        LRESULT indent = sci(sci_, SCI_GETLINEINDENTATION, line - 1);
        const size_t last = before.find_last_not_of(" \t");
        const auto lang = fileTab_->doc->language();
        const bool braces = lang == Language::Cpp || lang == Language::Json || lang == Language::Js || lang == Language::Css;
        if (braces && last != std::string::npos && before[last] == '{') indent += sci(sci_, SCI_GETINDENT);
        if (indent <= 0) return;
        sci(sci_, SCI_SETLINEINDENTATION, line, indent);
        sci(sci_, SCI_GOTOPOS, static_cast<WPARAM>(sci(sci_, SCI_GETLINEINDENTPOSITION, line)));
    } else if (ch == '}') {
        if (sci(sci_, SCI_GETLINEINDENTPOSITION, line) != pos - 1) return;
        sci(sci_, SCI_COLOURISE, static_cast<WPARAM>(sci(sci_, SCI_POSITIONFROMLINE, line)), pos);
        const LRESULT open = sci(sci_, SCI_BRACEMATCH, static_cast<WPARAM>(pos - 1));
        if (open < 0) return;
        const LRESULT from = sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(open));
        sci(sci_, SCI_SETLINEINDENTATION, line, sci(sci_, SCI_GETLINEINDENTATION, static_cast<WPARAM>(from)));
        sci(sci_, SCI_GOTOPOS, static_cast<WPARAM>(sci(sci_, SCI_GETLINEINDENTPOSITION, line) + 1));
    }
}

int EditorGroup::firstVisibleLine() const { return static_cast<int>(sci(sci_, SCI_GETFIRSTVISIBLELINE)); }
int EditorGroup::visibleLines() const { return static_cast<int>(sci(sci_, SCI_LINESONSCREEN)); }

void EditorGroup::scrollTo(int line, bool center) {
    const int top = center ? line - visibleLines() / 2 : line;
    sci(sci_, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(std::max(top, 0)));
}

void EditorGroup::focusText() {
    if (active_ && active_->kind == GroupTab::Kind::File && fileTab_ == active_ && fileTab_->doc) SetFocus(sci_);
    else SetFocus(hwnd());
}

// ---- Scintilla メッセージ ----

LRESULT CALLBACK EditorGroup::sciProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR self) {
    try {
        if (const auto r = reinterpret_cast<EditorGroup*>(self)->sciMessage(m, w, l)) return *r;
    } catch (const std::exception& e) {
        OutputDebugStringA(e.what());
        return 0;
    }
    return DefSubclassProc(h, m, w, l);
}

std::optional<LRESULT> EditorGroup::sciMessage(UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SETFOCUS) {
        if (host_.onSciFocus) host_.onSciFocus(this);
        return std::nullopt;
    }
    const auto closeTo = [&] {
        return sci(sci_, SCI_POSITIONFROMPOINTCLOSE, static_cast<WPARAM>(GET_X_LPARAM(l)), GET_Y_LPARAM(l));
    };
    if (m == WM_LBUTTONDOWN) {
        if (host_.onSciFocus) host_.onSciFocus(this);
        const bool alt = GetKeyState(VK_MENU) < 0, ctrl = (w & MK_CONTROL) != 0, shift = (w & MK_SHIFT) != 0;
        if (shift || alt == ctrl) return std::nullopt;
        const LRESULT pos = closeTo();
        SetFocus(sci_);
        if (pos < 0) return 0;
        if (alt) sci(sci_, SCI_ADDSELECTION, static_cast<WPARAM>(pos), pos);
        else if (host_.onCtrlClick) host_.onCtrlClick(this, posAt(sci_, pos));
        return 0;
    }
    if (m == WM_RBUTTONDOWN || m == WM_RBUTTONUP) {
        POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        LRESULT marginW = 0;
        for (WPARAM i = 0; i < 5; ++i) marginW += sci(sci_, SCI_GETMARGINWIDTHN, i);
        if (pt.x >= 0 && pt.x < marginW && fileTab_ && fileTab_->doc) {
            if (m == WM_RBUTTONDOWN) {
                if (host_.onSciFocus) host_.onSciFocus(this);
                SetFocus(sci_);
                return 0;
            }
            const LRESULT pos = sci(sci_, SCI_POSITIONFROMPOINT, static_cast<WPARAM>(marginW + 2), pt.y);
            const int line = static_cast<int>(sci(sci_, SCI_LINEFROMPOSITION, static_cast<WPARAM>(pos)));
            ClientToScreen(sci_, &pt);
            if (host_.onMarginRightClick) host_.onMarginRightClick(this, line, pt);
            return 0;
        }
        if (m == WM_RBUTTONDOWN) {
            if (host_.onSciFocus) host_.onSciFocus(this);
            const LRESULT pos = closeTo(), a = sci(sci_, SCI_GETSELECTIONSTART), b = sci(sci_, SCI_GETSELECTIONEND);
            SetFocus(sci_);
            if (pos >= 0 && (pos < a || pos > b || a == b)) sci(sci_, SCI_GOTOPOS, static_cast<WPARAM>(pos));
            return 0;
        }
        return std::nullopt;
    }
    if (m == WM_CONTEXTMENU) {
        if (host_.onSciFocus) host_.onSciFocus(this);
        POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (p.x == -1 && p.y == -1) {
            const long long pos = sci(sci_, SCI_GETCURRENTPOS);
            p = {static_cast<LONG>(sci(sci_, SCI_POINTXFROMPOSITION, 0, pos)),
                 static_cast<LONG>(sci(sci_, SCI_POINTYFROMPOSITION, 0, pos)) + static_cast<LONG>(sci(sci_, SCI_TEXTHEIGHT))};
            ClientToScreen(sci_, &p);
        }
        if (host_.onContextMenu) host_.onContextMenu(this, p);
        return 0;
    }
    if (m == WM_KEYDOWN && w == VK_ESCAPE && findBar_->visible()) {
        findBar_->closed();
        return 0;
    }
    return std::nullopt;
}

bool EditorGroup::message(UINT m, WPARAM, LPARAM l, LRESULT& result) {
    if (m == WM_NOTIFY) {
        const auto* n = reinterpret_cast<const SCNotification*>(l);
        if (static_cast<HWND>(n->nmhdr.hwndFrom) == sci_) {
            if (host_.onSciNotify) host_.onSciNotify(this, *n);
            result = 0;
            return true;
        }
        return false;
    }
    if (m == WM_CAPTURECHANGED) {
        if (dragCand_.active && !releasingCapture()) {
            const bool wasStarted = dragCand_.started;
            dragCand_ = {};
            if (wasStarted && host_.onTabDragCancel) host_.onTabDragCancel();
        }
        return false;
    }
    if (m == WM_SETFOCUS && active_ && active_->kind == GroupTab::Kind::File && fileTab_ == active_ && fileTab_->doc) {
        SetFocus(sci_);
        return true;
    }
    return false;
}

// ---- 配置と寸法 ----

RECT EditorGroup::bodyRectPx() const {
    RECT rc{};
    GetClientRect(hwnd(), &rc);
    const auto shown = host_.notices ? host_.notices(this) : std::vector<const Notice*>{};
    const int top = px(noticeTop() + kNoticeHeight * static_cast<float>(shown.size()));
    return {0, top, rc.right, std::max<LONG>(rc.bottom, top)};
}

void EditorGroup::layout() {
    if (!findBar_ || !overview_) return;
    const RECT body = bodyRectPx();
    const bool showFile = active_ && active_->kind == GroupTab::Kind::File && fileTab_ == active_ && fileTab_->doc;
    const int strip = showFile ? px(theme::overviewWidth) : 0;
    const int sciW = std::max<int>(body.right - strip, 0);
    const int bodyH = std::max<int>(body.bottom - body.top, 0);
    SetWindowPos(sci_, nullptr, 0, body.top, sciW, bodyH, SWP_NOZORDER | SWP_NOACTIVATE);
    overview_->setBounds({sciW, body.top, body.right, body.top + bodyH});
    const int right = sciW - px(22), w = std::clamp<int>(right - px(8), 0, px(540));
    SetWindowPos(findBar_->hwnd(), HWND_TOP, right - w, body.top + px(4), w, px(findBar_->preferredHeight()), SWP_NOACTIVATE);
    marginDigits_ = 0;
    updateMargins();
    updateOverview();
    revealActiveTab();
    if (host_.onLayout) host_.onLayout(this);
    invalidate();
}

std::string EditorGroup::tabTitle(const GroupTab& t, std::string* folder) const {
    if (t.kind == GroupTab::Kind::Tool) {
        const ToolTab* tool = host_.findTool ? host_.findTool(t.toolId) : nullptr;
        return tool ? tool->title : t.toolId;
    }
    const std::wstring name = t.path.filename().wstring();
    if (folder && host_.hasDuplicateName && host_.hasDuplicateName(t.path, &t)) *folder = fileNameOf(t.path.parent_path());
    return core::toUtf8(name);
}

float EditorGroup::tabWidth(const GroupTab& t) const {
    std::string folder;
    float w = std::ceil(ui::measureText(tabTitle(t, &folder))) + 62.0f;
    if (!folder.empty()) w += std::ceil(ui::measureText(folder, ui::Font::UiSmall)) + 6.0f;
    return std::min(w, 260.0f);
}

ui::Rect EditorGroup::splitButtonRect() const {
    if (tabs_.empty()) return {};
    return {client().w - kSplitBtnPad - kSplitBtnSize, (theme::tabHeight - kSplitBtnSize) * 0.5f, kSplitBtnSize, kSplitBtnSize};
}

float EditorGroup::rightButtonsWidth(const std::vector<TabAction>& actions) const {
    if (tabs_.empty()) return 0.0f;
    float w = kSplitBtnPad + kSplitBtnSize + 6.0f;
    for (const auto& a : actions) w += std::ceil(ui::measureText(a.label, ui::Font::UiSmall)) + 18.0f + 6.0f;
    return w;
}

ui::Rect EditorGroup::tabActionRect(const std::vector<TabAction>& actions, size_t index) const {
    float right = splitButtonRect().x - 6.0f;
    for (size_t i = actions.size(); i-- > 0;) {
        const float w = std::ceil(ui::measureText(actions[i].label, ui::Font::UiSmall)) + 18.0f;
        const ui::Rect r{right - w, 5.0f, w, theme::tabHeight - 10.0f};
        if (i == index) return r;
        right = r.x - 6.0f;
    }
    return {};
}

ui::Rect EditorGroup::tabRectDip(size_t index) const {
    if (index >= tabs_.size()) return {};
    float x = -tabScroll_;
    for (size_t i = 0; i < index; ++i) x += tabWidth(*tabs_[i]);
    return {x, 0.0f, tabWidth(*tabs_[index]), theme::tabHeight};
}

float EditorGroup::tabBarRightLimitDip() const {
    const auto actions = host_.tabActions ? host_.tabActions(this) : std::vector<TabAction>{};
    return std::max(client().w - rightButtonsWidth(actions), 0.0f);
}

bool EditorGroup::scrollTabsBy(float deltaDip) {
    float total = 0.0f;
    for (const auto& t : tabs_) total += tabWidth(*t);
    const float view = tabBarRightLimitDip();
    const float next = std::clamp(tabScroll_ + deltaDip, 0.0f, std::max(total - view, 0.0f));
    if (std::abs(next - tabScroll_) < 0.01f) return false;
    tabScroll_ = next;
    invalidate();
    return true;
}

HCURSOR EditorGroup::cursor(float, float) {
    if (host_.isTabDragging && host_.isTabDragging()) {
        return LoadCursorW(nullptr, (host_.isTabDragValid && host_.isTabDragValid()) ? IDC_ARROW : IDC_NO);
    }
    return nullptr;
}

void EditorGroup::revealActiveTab() {
    float total = 0.0f, start = 0.0f, end = 0.0f;
    for (const auto& t : tabs_) {
        const float w = tabWidth(*t);
        if (t.get() == active_) {
            start = total;
            end = total + w;
        }
        total += w;
    }
    const auto actions = host_.tabActions ? host_.tabActions(this) : std::vector<TabAction>{};
    const float view = std::max(client().w - rightButtonsWidth(actions), 0.0f);
    if (end - tabScroll_ > view) tabScroll_ = end - view;
    if (start < tabScroll_) tabScroll_ = start;
    tabScroll_ = std::clamp(tabScroll_, 0.0f, std::max(total - view, 0.0f));
}

ui::Rect EditorGroup::noticeButton(size_t index, const Notice& n, size_t action) const {
    ui::Rect r{client().w - 32.0f, noticeTop() + kNoticeHeight * static_cast<float>(index) + 5.0f, 24.0f, 24.0f};
    for (size_t i = n.actions.size(); i > action; --i) {
        const float w = std::ceil(ui::measureText(n.actions[i - 1].first)) + 20.0f;
        r = {r.x - 6.0f - w, r.y, w, r.h};
    }
    return r;
}

EditorGroup::Hit EditorGroup::hit(float x, float y) const {
    if (!tabs_.empty() && y < theme::tabHeight) {
        if (splitButtonRect().contains(x, y)) return {Part::SplitBtn, 0, 0};
        const auto actions = host_.tabActions ? host_.tabActions(this) : std::vector<TabAction>{};
        for (size_t i = 0; i < actions.size(); ++i)
            if (tabActionRect(actions, i).contains(x, y)) return {Part::TabAction, i, 0};
        if (x >= client().w - rightButtonsWidth(actions)) return {};
        float at = -tabScroll_;
        for (size_t i = 0; i < tabs_.size(); ++i) {
            const float w = tabWidth(*tabs_[i]);
            if (x >= at && x < at + w) return {x >= at + w - 28.0f ? Part::TabClose : Part::Tab, i, 0};
            at += w;
        }
        return {};
    }
    const auto shown = host_.notices ? host_.notices(this) : std::vector<const Notice*>{};
    for (size_t i = 0; i < shown.size(); ++i)
        for (size_t a = 0; a <= shown[i]->actions.size(); ++a)
            if (noticeButton(i, *shown[i], a).contains(x, y))
                return {a == shown[i]->actions.size() ? Part::NoticeClose : Part::NoticeAction, i, a};
    return {};
}

// ---- 描画 ----

void EditorGroup::paint(ui::Canvas& c) {
    const ui::Rect r = client();
    c.fill(r, theme::editorBg);
    if (!tabs_.empty()) {
        const auto actions = host_.tabActions ? host_.tabActions(this) : std::vector<TabAction>{};
        const ui::Rect bar{0, 0, r.w, theme::tabHeight};
        const float tabsW = std::max(r.w - rightButtonsWidth(actions), 0.0f);
        c.fill(bar, theme::panelBg);
        c.line(0, bar.h - 0.5f, r.w, bar.h - 0.5f, theme::border);
        c.pushClip({0, 0, tabsW, bar.h});
        float x = -tabScroll_;
        for (size_t i = 0; i < tabs_.size(); ++i) {
            const GroupTab& t = *tabs_[i];
            const float w = tabWidth(t);
            const bool front = &t == active_;
            const bool over = (hover_.part == Part::Tab || hover_.part == Part::TabClose) && hover_.index == i;
            if (front) c.fill({x, 0, w, bar.h}, theme::editorBg);
            else if (over) c.fill({x, 0, w, bar.h - 1}, theme::hover);

            std::string folder;
            const std::string name = tabTitle(t, &folder);
            ui::Color accentColor = theme::accent;
            bool dirty = false;
            bool closable = true;
            if (t.kind == GroupTab::Kind::File) {
                const ui::FileKind kind = ui::fileKindOf(t.path);
                accentColor = ui::fileKindColor(kind);
                c.fileIcon(kind, {x + 10, 0, 16, bar.h}, accentColor, 15);
                dirty = t.doc && t.doc->dirty();
            } else {
                const ToolTab* tool = host_.findTool ? host_.findTool(t.toolId) : nullptr;
                const ui::Icon icon = tool ? tool->icon : ui::Icon::Code;
                c.icon(icon, {x + 10, 0, 16, bar.h}, front ? (focusedGroup_ ? theme::text : theme::tabTextInactive) : theme::textDim, 14);
                closable = tool && static_cast<bool>(tool->onClose);
            }

            const float textWidth = std::min(std::ceil(ui::measureText(name)) + 1.0f, std::max(w - 58.0f, 0.0f));
            const ui::Color textColor = front ? (focusedGroup_ ? theme::text : theme::tabTextInactive) : theme::textDim;
            c.text(name, {x + 30, 0, textWidth, bar.h}, textColor);
            if (!folder.empty())
                c.text(folder, {x + 36 + textWidth, 0, std::max(w - textWidth - 64.0f, 0.0f), bar.h}, theme::textDim, ui::Font::UiSmall);

            const ui::Rect mark{x + w - 26, (bar.h - 18) / 2, 18, 18};
            const bool overClose = over && hover_.part == Part::TabClose && closable;
            if (overClose) c.fill(mark, theme::selectionInactive, 4);
            if (dirty && !overClose) c.fill({mark.x + 5, mark.y + 5, 8, 8}, theme::text, 4);
            else if (closable && (front || over)) c.icon(ui::Icon::Close, mark, theme::textDim, 9);

            if (front) c.fill({x, bar.h - 2, w, 2}, focusedGroup_ ? accentColor : theme::tabAccentInactive);
            x += w;
        }
        c.popClip();

        for (size_t i = 0; i < actions.size(); ++i) {
            const TabAction& a = actions[i];
            const ui::Rect b = tabActionRect(actions, i);
            const bool over = hover_.part == Part::TabAction && hover_.index == i;
            if (a.active) {
                c.fill(b, over ? theme::hover : theme::selection, 4);
                c.frame(b, theme::accent, 4);
            } else {
                c.fill(b, over ? theme::hover : theme::editorBg, 4);
                c.frame(b, theme::border, 4);
            }
            c.text(a.label, b, a.active || over ? theme::text : theme::textDim, ui::Font::UiSmall, ui::Align::Center);
        }

        const ui::Rect sb = splitButtonRect();
        const bool overSplit = hover_.part == Part::SplitBtn;
        if (overSplit) c.fill(sb, theme::hover, 4);
        drawSplitIcon(c, sb, overSplit ? theme::text : theme::textDim);
    } else {
        const std::pair<const char*, const char*> hints[] = {
            {core::tr("ファイルに移動"), core::tr("Shift を 2 回")},
            {core::tr("コマンド パレット"), "Ctrl+Shift+A"},
            {core::tr("最近使用したファイル"), "Ctrl+E"},
            {core::tr("ターミナル"), "Alt+F12"},
        };
        float y = r.h / 2 - 60;
        for (const auto& [name, key] : hints) {
            c.text(name, {0, y, r.w / 2 - 12, 24}, theme::textDim, ui::Font::Ui, ui::Align::Right);
            c.text(key, {r.w / 2 + 12, y, r.w / 2 - 12, 24}, theme::link);
            y += 28;
        }
    }

    const auto shown = host_.notices ? host_.notices(this) : std::vector<const Notice*>{};
    for (size_t i = 0; i < shown.size(); ++i) {
        const Notice& n = *shown[i];
        const ui::Rect box{0, noticeTop() + kNoticeHeight * static_cast<float>(i), r.w, kNoticeHeight};
        c.fill(box, theme::panelBg);
        c.fill({0, box.y, 3, box.h}, n.color);
        c.line(0, box.y + box.h - 0.5f, r.w, box.y + box.h - 0.5f, theme::border);
        c.text(n.text, {14, box.y, std::max(noticeButton(i, n, 0).x - 22.0f, 0.0f), box.h}, theme::text);
        for (size_t a = 0; a <= n.actions.size(); ++a) {
            const ui::Rect b = noticeButton(i, n, a);
            const bool close = a == n.actions.size();
            if (hover_ == Hit{close ? Part::NoticeClose : Part::NoticeAction, i, a}) c.fill(b, theme::hover, 4);
            if (close) c.icon(ui::Icon::Close, b, theme::textDim, 10);
            else c.text(n.actions[a].first, b, theme::link, ui::Font::Ui, ui::Align::Center);
        }
    }
}

void EditorGroup::mouse(const ui::MouseEvent& e) {
    using Kind = ui::MouseEvent::Kind;
    using Button = ui::MouseEvent::Button;

    // タブのドラッグ中の処理
    if (dragCand_.active) {
        if (e.kind == Kind::Move) {
            if (e.button != Button::Left) return;  // ウィンドウの出し入れで Windows が作る移動は、ボタンの状態も位置もドラッグと関係がない
            if (!dragCand_.started) {
                const float tx = std::max(static_cast<float>(GetSystemMetrics(SM_CXDRAG)) * 2.0f / scale(), 8.0f);
                const float ty = std::max(static_cast<float>(GetSystemMetrics(SM_CYDRAG)) * 2.0f / scale(), 8.0f);
                if (std::abs(e.x - dragCand_.startX) >= tx || std::abs(e.y - dragCand_.startY) >= ty) {
                    dragCand_.started = true;
                    if (host_.onTabDragStart) host_.onTabDragStart(this, dragCand_.tabKey, dragCand_.isTool);
                }
            }
            if (dragCand_.started) {
                if (host_.onTabDragMove) host_.onTabDragMove(this, e.x, e.y, e.ctrl);
                const bool ok = host_.isTabDragValid && host_.isTabDragValid();
                SetCursor(LoadCursorW(nullptr, ok ? IDC_ARROW : IDC_NO));
            }
            return;
        }
        if (e.kind == Kind::Up && e.button == Button::Left) {
            const bool wasStarted = dragCand_.started;
            dragCand_ = {};
            if (wasStarted) {
                if (host_.onTabDragEnd) host_.onTabDragEnd(this, e.x, e.y, e.ctrl);
                return;
            }
        } else if (e.kind == Kind::Down && e.button == Button::Right) {
            const bool wasStarted = dragCand_.started;
            dragCand_ = {};
            if (GetCapture() == hwnd()) ReleaseCapture();
            if (wasStarted && host_.onTabDragCancel) host_.onTabDragCancel();
            return;
        }
    }

    const Hit h = e.kind == Kind::Leave ? Hit{} : hit(e.x, e.y);
    if (h != hover_) {
        hover_ = h;
        ui::hideTip();
        stopTimer(kTipTimer);
        if (h.part == Part::SplitBtn) startTimer(kTipTimer, 500);
        invalidate();
    }
    if (e.kind == Kind::Wheel) {
        if (e.y >= theme::tabHeight) return;
        float total = 0.0f;
        for (const auto& t : tabs_) total += tabWidth(*t);
        const auto actions = host_.tabActions ? host_.tabActions(this) : std::vector<TabAction>{};
        const float view = std::max(client().w - rightButtonsWidth(actions), 0.0f);
        tabScroll_ = std::clamp(tabScroll_ - e.wheel * 30.0f, 0.0f, std::max(total - view, 0.0f));
        invalidate();
        return;
    }
    if (h.part == Part::SplitBtn) {
        if (e.kind == Kind::Down) {
            ui::hideTip();
            stopTimer(kTipTimer);
        } else if (e.kind == Kind::Up && e.button == Button::Left) {
            if (host_.onSplitButton) host_.onSplitButton(this, e.alt ? SplitDirection::Down : SplitDirection::Right);
        }
        return;
    }
    if (h.part == Part::TabAction) {
        if (e.kind == Kind::Up && e.button == Button::Left) {
            const auto actions = host_.tabActions ? host_.tabActions(this) : std::vector<TabAction>{};
            if (h.index < actions.size() && actions[h.index].run) actions[h.index].run();
        }
        return;
    }
    if (h.part == Part::Tab || h.part == Part::TabClose) {
        if (h.index >= tabs_.size()) return;
        GroupTab* t = tabs_[h.index].get();
        const bool down = e.kind == Kind::Down || e.kind == Kind::DoubleClick;
        if (e.kind == Kind::Up && (e.button == Button::Middle || (e.button == Button::Left && h.part == Part::TabClose))) {
            if (host_.onTabClose) host_.onTabClose(this, t);
        } else if (down && e.button == Button::Left && h.part == Part::Tab) {
            dragCand_.active = true;
            dragCand_.started = false;
            dragCand_.isTool = (t->kind == GroupTab::Kind::Tool);
            dragCand_.tabKey = dragCand_.isTool ? t->toolId : core::pathUtf8(t->path);
            dragCand_.startX = e.x;
            dragCand_.startY = e.y;
            if (host_.onTabSelect) host_.onTabSelect(this, t);
        } else if (e.kind == Kind::Up && e.button == Button::Right) {
            POINT p{px(e.x), px(e.y)};
            ClientToScreen(hwnd(), &p);
            if (host_.onTabMenu) host_.onTabMenu(this, t, p);
        }
        return;
    }
    if (e.kind != Kind::Up || e.button != Button::Left) return;
    const auto shown = host_.notices ? host_.notices(this) : std::vector<const Notice*>{};
    if ((h.part != Part::NoticeClose && h.part != Part::NoticeAction) || h.index >= shown.size()) return;
    const std::string id = shown[h.index]->id;
    if (h.part == Part::NoticeClose) {
        if (host_.onNoticeClose) host_.onNoticeClose(id);
    } else if (host_.onNoticeAction) {
        host_.onNoticeAction(id, h.action);
    }
}

void EditorGroup::onTimer(UINT_PTR id) {
    if (id == kOccurrenceTimer) {
        stopTimer(kOccurrenceTimer);
        updateOccurrences();
        return;
    }
    if (id == kTipTimer) {
        stopTimer(kTipTimer);
        if (hover_.part != Part::SplitBtn) return;
        const ui::Rect sb = splitButtonRect();
        POINT p{px(sb.x), px(sb.y + sb.h + 6.0f)};
        ClientToScreen(hwnd(), &p);
        ui::showTip(hwnd(), p, core::tr("エディターを右に分割 (Ctrl+\\) — Alt で下に分割"), {.above = false});
    }
}

}  // namespace editor
