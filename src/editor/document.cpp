#include "editor/document.h"

#include <algorithm>
#include <array>
#include <map>

#include "editor/color_quantize.h"
#include "editor/sci_impl.h"

namespace editor {

namespace {

constexpr size_t kNoLexerBytes = 4 * 1024 * 1024;

struct Indent {
    bool tabs = false;
    int width = 4;
};

Indent guessIndent(std::string_view text) {
    int tabLines = 0, spaceLines = 0, previous = 0;
    std::array<int, 9> steps{};
    size_t at = 0;
    for (int i = 0; i < 200 && at < text.size(); ++i) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string_view line = text.substr(at, end - at);
        at = end + 1;
        const size_t n = line.find_first_not_of(" \t\r");
        if (n == std::string_view::npos) continue;
        if (line[0] == '\t') {
            ++tabLines;
            continue;
        }
        const int width = static_cast<int>(n);
        if (width > 0) ++spaceLines;
        const int step = std::abs(width - previous);
        if (step >= 2 && step <= 8 && line[n] != '*') ++steps[static_cast<size_t>(step)];
        previous = width;
    }
    Indent r;
    r.tabs = tabLines > spaceLines;
    if (!r.tabs) {
        const auto best = std::ranges::max_element(steps);
        if (*best > 0) r.width = static_cast<int>(best - steps.begin());
    }
    return r;
}

}  // namespace

uint64_t hashBytes(std::string_view bytes) {
    uint64_t h = 14695981039346656037ull;
    for (const char c : bytes) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return h ^ bytes.size();
}

long long posOf(HWND h, lsp::Pos p) {
    if (p.line < 0) return 0;
    if (p.line >= sci(h, SCI_GETLINECOUNT)) return sci(h, SCI_GETLENGTH);
    const auto line = static_cast<WPARAM>(p.line);
    const LRESULT start = sci(h, SCI_POSITIONFROMLINE, line), end = sci(h, SCI_GETLINEENDPOSITION, line);
    return std::clamp<LRESULT>(start + p.col, start, end);
}

lsp::Pos posAt(HWND h, long long pos) {
    const LRESULT line = sci(h, SCI_LINEFROMPOSITION, static_cast<WPARAM>(pos));
    return {static_cast<int>(line), static_cast<int>(pos - sci(h, SCI_POSITIONFROMLINE, static_cast<WPARAM>(line)))};
}

DocumentImpl::DocumentImpl(Host& host, HWND anyView, std::filesystem::path path, FileText text, uint64_t hash, bool readOnly)
    : diskHash(hash), host_(host), anyView_(anyView), path_(std::move(path)), encoding_(text.encoding), eol_(text.eol),
      language_(Language::Plain), languageId_("plaintext"), readOnly_(readOnly) {
    doc_ = reinterpret_cast<void*>(sci(anyView_, SCI_CREATEDOCUMENT, text.text.size() + 1024, SC_DOCUMENTOPTION_DEFAULT));
    const HWND v = view();
    sci(v, SCI_SETCODEPAGE, SC_CP_UTF8);
    sci(v, SCI_SETUNDOCOLLECTION, 0);
    sci(v, SCI_ADDTEXT, text.text.size(), reinterpret_cast<LPARAM>(text.text.data()));
    sci(v, SCI_SETUNDOCOLLECTION, 1);
    sci(v, SCI_EMPTYUNDOBUFFER);
    sci(v, SCI_SETSAVEPOINT);
    sci(v, SCI_SETEOLMODE, eol_ == Eol::Lf ? SC_EOL_LF : SC_EOL_CRLF);
    const Indent indent = guessIndent(text.text);
    sci(v, SCI_SETUSETABS, indent.tabs);
    sci(v, SCI_SETTABWIDTH, static_cast<WPARAM>(indent.tabs ? 4 : indent.width));
    sci(v, SCI_SETINDENT, static_cast<WPARAM>(indent.width));
    sci(v, SCI_SETTABINDENTS, 1);
    sci(v, SCI_SETBACKSPACEUNINDENTS, 1);
    if (text.text.size() < kNoLexerBytes) {
        const LanguageSpec& spec = languageSpecOf(path_);
        language_ = spec.kind;
        languageId_ = spec.id;
        attachLexer(v, spec);
    } else {
        attachLexer(v, Language::Plain);
    }
    sci(v, SCI_SETREADONLY, readOnly_);
    loading_ = false;
}

DocumentImpl::~DocumentImpl() { sci(anyView_, SCI_RELEASEDOCUMENT, 0, reinterpret_cast<LPARAM>(doc_)); }

void DocumentImpl::refreshLanguage() {
    const HWND v = view();
    const auto len = static_cast<size_t>(sci(v, SCI_GETLENGTH));
    if (len < kNoLexerBytes) {
        const LanguageSpec& spec = languageSpecOf(path_);
        language_ = spec.kind;
        languageId_ = spec.id;
        attachLexer(v, spec);
    } else {
        language_ = Language::Plain;
        languageId_ = "plaintext";
        attachLexer(v, Language::Plain);
    }
    applyStyles(v, language_);
}

std::string DocumentImpl::text() const {
    const HWND v = view();
    const auto n = static_cast<size_t>(sci(v, SCI_GETLENGTH));
    return std::string(reinterpret_cast<const char*>(sci(v, SCI_GETCHARACTERPOINTER)), n);
}

int DocumentImpl::lineCount() const { return static_cast<int>(sci(view(), SCI_GETLINECOUNT)); }

std::string DocumentImpl::lineText(int line) const {
    const HWND v = view();
    if (line < 0 || line >= sci(v, SCI_GETLINECOUNT)) return {};
    const LRESULT start = sci(v, SCI_POSITIONFROMLINE, static_cast<WPARAM>(line));
    const LRESULT end = sci(v, SCI_GETLINEENDPOSITION, static_cast<WPARAM>(line));
    if (end <= start) return {};
    return std::string(reinterpret_cast<const char*>(sci(v, SCI_GETRANGEPOINTER, static_cast<WPARAM>(start), end - start)),
                       static_cast<size_t>(end - start));
}

void DocumentImpl::endBatch() {
    if (--batch_ == 0 && std::exchange(batchChanged_, false)) host_.changed(this);
}

void DocumentImpl::applyEdits(std::vector<lsp::TextEdit> edits) {
    if (edits.empty() || readOnly_) return;
    const HWND v = view();
    struct Item {
        long long start, end;
        const std::string* text;
    };
    std::vector<Item> items;
    items.reserve(edits.size());
    for (const auto& e : edits) {
        const long long s = posOf(v, e.range.start);
        items.push_back({s, std::max(s, posOf(v, e.range.end)), &e.text});
    }
    std::ranges::stable_sort(items, {}, &Item::start);
    beginBatch();
    sci(v, SCI_BEGINUNDOACTION);
    for (auto i = items.rbegin(); i != items.rend(); ++i) {  // 後ろから当てれば、前の位置は動かない
        sci(v, SCI_SETTARGETRANGE, static_cast<WPARAM>(i->start), i->end);
        sci(v, SCI_REPLACETARGETMINIMAL, i->text->size(), reinterpret_cast<LPARAM>(i->text->data()));
    }
    sci(v, SCI_ENDUNDOACTION);
    endBatch();
}

void DocumentImpl::replaceAll(const std::string& text) {
    const HWND v = view();
    const bool locked = sci(v, SCI_GETREADONLY) != 0;
    if (locked) sci(v, SCI_SETREADONLY, 0);
    beginBatch();
    sci(v, SCI_BEGINUNDOACTION);
    sci(v, SCI_TARGETWHOLEDOCUMENT);
    sci(v, SCI_REPLACETARGETMINIMAL, text.size(), reinterpret_cast<LPARAM>(text.data()));
    sci(v, SCI_ENDUNDOACTION);
    endBatch();
    if (locked) sci(v, SCI_SETREADONLY, 1);
}

void DocumentImpl::markSaved(Encoding e, uint64_t hash) {
    encoding_ = e;
    diskHash = hash;
    missing = false;
    sci(view(), SCI_SETSAVEPOINT);
    dirty_ = false;
}

void DocumentImpl::onNotify(const SCNotification& n, bool visible) {
    if (loading_) return;
    switch (n.nmhdr.code) {
        case SCN_SAVEPOINTREACHED: dirty_ = false; break;
        case SCN_SAVEPOINTLEFT: dirty_ = true; break;
        case SCN_MODIFIED: {
            const long long at = n.position, length = n.length;
            const bool insert = (n.modificationType & SC_MOD_INSERTTEXT) != 0;
            const auto shift = [&](long long p, bool stay) {  // stay: ちょうどその位置への挿入では動かない
                if (insert) return p > at || (p == at && !stay) ? p + length : p;
                return p <= at ? p : std::max(at, p - length);
            };
            for (auto& s : squiggles_) {
                s.start = shift(s.start, false);
                s.end = std::max(s.start, shift(s.end, true));
            }
            std::erase_if(squiggles_, [](const Span& s) { return s.start == s.end; });
            if (!hints_.empty()) {
                const int startLine = posAt(view(), at).line;
                const int delta = static_cast<int>(n.linesAdded);
                const int endLine = delta < 0 ? startLine - delta : startLine;
                bool hintsTouched = false;
                const size_t before = hints_.size();
                std::erase_if(hints_, [&](const InlayHint& h) { return h.line >= startLine && h.line <= endLine; });
                if (hints_.size() != before) hintsTouched = true;
                if (delta != 0) {
                    for (auto& h : hints_) {
                        if (h.line > endLine) {
                            h.line += delta;
                            hintsTouched = true;
                        }
                    }
                }
                if (hintsTouched) host_.hintsChanged(this);
            }
            if (!visible) {
                caret = shift(caret, true);
                anchor = shift(anchor, true);
            }
            ++version_;
            if (batch_) batchChanged_ = true;
            else host_.changed(this);
            break;
        }
        default: break;
    }
}

void DocumentImpl::setSquiggles(std::vector<Squiggle> list) {
    const HWND v = view();
    const LRESULT size = sci(v, SCI_GETLENGTH);
    for (int i = 0; i < 4; ++i) {
        sci(v, SCI_SETINDICATORCURRENT, static_cast<WPARAM>(ids::squiggle + i));
        sci(v, SCI_INDICATORCLEARRANGE, 0, size);
    }
    squiggles_.clear();
    for (const auto& s : list) {
        Span p{posOf(v, s.range.start), posOf(v, s.range.end), s.severity};
        if (p.end <= p.start) {  // 幅がないものは語か 1 文字に広げる
            p.end = sci(v, SCI_WORDENDPOSITION, static_cast<WPARAM>(p.start), 1);
            const LRESULT lineEnd =
                sci(v, SCI_GETLINEENDPOSITION, static_cast<WPARAM>(sci(v, SCI_LINEFROMPOSITION, static_cast<WPARAM>(p.start))));
            if (p.end <= p.start) p.end = std::min<long long>(sci(v, SCI_POSITIONAFTER, static_cast<WPARAM>(p.start)), lineEnd);
            if (p.end <= p.start) p.start = sci(v, SCI_POSITIONBEFORE, static_cast<WPARAM>(p.end));
        }
        if (p.end <= p.start) continue;
        squiggles_.push_back(p);
        const int kind = std::clamp(static_cast<int>(s.severity) - 1, 0, 3);
        sci(v, SCI_SETINDICATORCURRENT, static_cast<WPARAM>(ids::squiggle + kind));
        sci(v, SCI_INDICATORFILLRANGE, static_cast<WPARAM>(p.start), p.end - p.start);
    }
    host_.decorated(this);
}

void DocumentImpl::setTextColors(std::vector<TextColor> list) {
    const HWND v = view();
    const auto direct = reinterpret_cast<SciFnDirect>(sci(v, SCI_GETDIRECTFUNCTION));
    const sptr_t self = sci(v, SCI_GETDIRECTPOINTER);
    const auto call = [&](unsigned m, uptr_t w = 0, sptr_t l = 0) { return direct(self, m, w, l); };
    call(SCI_SETINDICATORCURRENT, ids::textColor);
    call(SCI_INDICATORCLEARRANGE, 0, call(SCI_GETLENGTH));
    const sptr_t lines = call(SCI_GETLINECOUNT);
    for (const auto& c : list) {
        if (c.line < 0 || c.line >= lines) continue;
        const auto line = static_cast<uptr_t>(c.line);
        const sptr_t first = call(SCI_POSITIONFROMLINE, line), last = call(SCI_GETLINEENDPOSITION, line);
        const sptr_t start = std::min(first + c.col, last), end = std::min(start + c.length, last);
        if (end <= start) continue;
        call(SCI_SETINDICATORVALUE, static_cast<uptr_t>(c.color.ref() | SC_INDICVALUEBIT));
        call(SCI_INDICATORFILLRANGE, static_cast<uptr_t>(start), end - start);
    }
}

void DocumentImpl::setTints(std::vector<LineTint> list) {
    const HWND v = view();
    for (int i = 0; i < ids::tintCount; ++i) sci(v, SCI_MARKERDELETEALL, static_cast<WPARAM>(ids::tint + i));
    const LRESULT lines = sci(v, SCI_GETLINECOUNT);
    for (const auto& t : list)
        if (t.line >= 0 && t.line < lines) sci(v, SCI_MARKERADD, static_cast<WPARAM>(t.line), host_.tintMarker(t.color));
    host_.decorated(this);
}

void DocumentImpl::setBackgrounds(std::vector<LineTint> list) {
    const HWND v = view();
    for (int i = 0; i < ids::backgroundCount; ++i) sci(v, SCI_MARKERDELETEALL, static_cast<WPARAM>(ids::background + i));
    const LRESULT lines = sci(v, SCI_GETLINECOUNT);
    std::erase_if(list, [lines](const LineTint& t) { return t.line < 0 || t.line >= lines; });
    std::vector<uint32_t> rgbs;
    rgbs.reserve(list.size());
    for (const auto& t : list) rgbs.push_back(t.color.rgb);
    const Quantized q = quantizeColors(rgbs, ids::backgroundCount);
    backgroundPalette_ = q.palette;
    defineBackgroundMarkers(v);
    for (size_t i = 0; i < list.size(); ++i)
        sci(v, SCI_MARKERADD, static_cast<WPARAM>(list[i].line), static_cast<LPARAM>(ids::background + q.index[i]));
    host_.decorated(this);
}

void DocumentImpl::defineBackgroundMarkers(HWND v) const {
    for (size_t i = 0; i < backgroundPalette_.size(); ++i) {
        const WPARAM n = static_cast<WPARAM>(ids::background) + i;
        sci(v, SCI_MARKERDEFINE, n, SC_MARK_BACKGROUND);
        sci(v, SCI_MARKERSETBACK, n, static_cast<LPARAM>(ui::Color{backgroundPalette_[i]}.ref()));
    }
}

std::vector<LineTint> DocumentImpl::backgrounds() const {
    std::vector<LineTint> out;
    for (size_t i = 0; i < backgroundPalette_.size(); ++i)
        for (const int line : markerLines(1u << (ids::background + static_cast<int>(i)))) out.push_back({line, ui::Color{backgroundPalette_[i]}});
    std::ranges::sort(out, {}, &LineTint::line);
    return out;
}

void DocumentImpl::setHints(std::vector<InlayHint> list) {
    const bool same = hints_.size() == list.size() &&
                      std::equal(hints_.begin(), hints_.end(), list.begin(), [](const InlayHint& a, const InlayHint& b) {
                          return a.line == b.line && a.col == b.col && a.text == b.text;
                      });
    if (same) return;
    hints_ = std::move(list);
    host_.hintsChanged(this);
}

namespace {
unsigned markMask(Mark kind) {
    switch (kind) {
        case Mark::ExecLine: return 1u << ids::execLine;
        case Mark::FrameLine: return 1u << ids::frameLine;
        default: return 1u << (ids::breakpoint + static_cast<int>(kind));
    }
}
}  // namespace

void DocumentImpl::setMarks(Mark kind, const std::vector<int>& lines) {
    const HWND v = view();
    unsigned mask = markMask(kind);
    if (kind == Mark::ExecLine) mask |= 1u << ids::execArrow;
    for (int i = 0; i < 32; ++i)
        if (mask >> i & 1) sci(v, SCI_MARKERDELETEALL, static_cast<WPARAM>(i));
    const LRESULT count = sci(v, SCI_GETLINECOUNT);
    for (const int line : lines)
        if (line >= 0 && line < count) sci(v, SCI_MARKERADDSET, static_cast<WPARAM>(line), static_cast<LPARAM>(mask));
    host_.decorated(this);
}

std::vector<int> DocumentImpl::markerLines(unsigned mask) const {
    const HWND v = view();
    std::vector<int> r;
    for (LRESULT line = sci(v, SCI_MARKERNEXT, 0, static_cast<LPARAM>(mask)); line >= 0;
         line = sci(v, SCI_MARKERNEXT, static_cast<WPARAM>(line + 1), static_cast<LPARAM>(mask)))
        r.push_back(static_cast<int>(line));
    return r;
}

std::vector<int> DocumentImpl::marks(Mark kind) const { return markerLines(markMask(kind)); }

std::vector<int> DocumentImpl::diagnosticLines(lsp::Severity severity) const {
    const HWND v = view();
    std::vector<int> lines;
    for (const auto& s : squiggles_) {
        if (s.severity != severity) continue;
        lines.push_back(posAt(v, s.start).line);
    }
    std::ranges::sort(lines);
    const auto dup = std::ranges::unique(lines);
    lines.erase(dup.begin(), dup.end());
    return lines;
}

json::Value DocumentImpl::decorations() const {
    const HWND v = view();
    auto r = json::Value::makeObject(), squiggles = json::Value::makeArray(), marksObject = json::Value::makeObject();
    for (const auto& s : squiggles_) {
        const lsp::Pos a = posAt(v, s.start), b = posAt(v, s.end);
        auto o = json::Value::makeObject();
        o.set("line", a.line).set("col", a.col).set("endLine", b.line).set("endCol", b.col);
        o.set("severity", static_cast<int>(s.severity));
        squiggles.push(std::move(o));
    }
    static constexpr std::array<std::pair<Mark, const char*>, 5> names{{{Mark::Breakpoint, "Breakpoint"},
                                                                       {Mark::BreakpointConditional, "BreakpointConditional"},
                                                                       {Mark::BreakpointUnverified, "BreakpointUnverified"},
                                                                       {Mark::ExecLine, "ExecLine"},
                                                                       {Mark::FrameLine, "FrameLine"}}};
    for (const auto& [kind, name] : names) {
        auto lines = json::Value::makeArray();
        for (const int l : marks(kind)) lines.push(l);
        marksObject.set(name, std::move(lines));
    }
    auto backgroundList = json::Value::makeArray();
    for (const auto& b : backgrounds()) backgroundList.push(json::Value::makeObject().set("line", b.line).set("rgb", b.color.rgb));
    r.set("squiggles", std::move(squiggles)).set("marks", std::move(marksObject)).set("backgrounds", std::move(backgroundList));
    return r;
}

}  // namespace editor
