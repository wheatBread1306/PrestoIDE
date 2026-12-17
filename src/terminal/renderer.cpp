#include "terminal/renderer.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "core/i18n.h"
#include "terminal/box_glyphs.h"

namespace terminal {
namespace {
using Microsoft::WRL::ComPtr;

constexpr char32_t kGlyphCache = 0x2600;  // これより前の文字は字形番号を覚える
constexpr size_t kMaxLayouts = 2000;

void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw std::runtime_error(what);
}

D2D1_COLOR_F colorF(COLORREF c) {
    return {static_cast<float>(GetRValue(c)) / 255.0f, static_cast<float>(GetGValue(c)) / 255.0f,
            static_cast<float>(GetBValue(c)) / 255.0f, 1.0f};
}

COLORREF mix(COLORREF a, COLORREF b) {
    return RGB((GetRValue(a) + GetRValue(b)) / 2, (GetGValue(a) + GetGValue(b)) / 2, (GetBValue(a) + GetBValue(b)) / 2);
}

void appendUtf16(std::wstring& out, char32_t c) {
    if (c >= 0x10000) {
        c -= 0x10000;
        out += static_cast<wchar_t>(0xD800 + (c >> 10));
        out += static_cast<wchar_t>(0xDC00 + (c & 0x3FF));
    } else {
        out += static_cast<wchar_t>(c);
    }
}

D2D1_RECT_F rectF(int l, int t, int r, int b) {
    return D2D1::RectF(static_cast<float>(l), static_cast<float>(t), static_cast<float>(r), static_cast<float>(b));
}
}  // namespace

Renderer::Renderer(const Theme& theme, UINT dpi) : theme_(theme) {
    check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                              reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())),
          core::tr("DirectWrite を使えません"));
    ComPtr<IDWriteFontCollection> fonts;
    check(dwrite_->GetSystemFontCollection(&fonts), core::tr("フォントの一覧を読めません"));
    UINT32 index = 0;
    BOOL exists = FALSE;
    for (const std::wstring& name : {theme_.font, std::wstring(L"Consolas"), std::wstring(L"Courier New")}) {
        if (SUCCEEDED(fonts->FindFamilyName(name.c_str(), &index, &exists)) && exists) {
            family_ = name;
            break;
        }
    }
    if (!exists) throw std::runtime_error(core::tr("等幅フォントが見つかりません"));
    ComPtr<IDWriteFontFamily> family;
    check(fonts->GetFontFamily(index, &family), core::tr("フォントを読めません"));
    for (int i = 0; i < 4; ++i) {
        ComPtr<IDWriteFont> font;
        check(family->GetFirstMatchingFont((i & 1) ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                           DWRITE_FONT_STRETCH_NORMAL,
                                           (i & 2) ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, &font),
              core::tr("フォントを読めません"));
        check(font->CreateFontFace(&faces_[static_cast<size_t>(i)]), core::tr("フォントを読めません"));
    }
    setDpi(dpi);
}

void Renderer::setDpi(UINT dpi) {
    const float scale = static_cast<float>(dpi) / 96.0f;
    fontPx_ = theme_.fontPt * static_cast<float>(dpi) / 72.0f;
    layouts_.clear();
    for (size_t i = 0; i < 4; ++i) {
        formats_[i].Reset();
        check(dwrite_->CreateTextFormat(family_.c_str(), nullptr,
                                        (i & 1) ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                        (i & 2) ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                                        DWRITE_FONT_STRETCH_NORMAL, fontPx_, L"ja-jp", &formats_[i]),
              core::tr("文字の書式を作れません"));
        formats_[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    DWRITE_FONT_METRICS m;
    faces_[0]->GetMetrics(&m);
    const float unit = fontPx_ / static_cast<float>(m.designUnitsPerEm);
    const UINT16 em = glyph(0, U'M');
    DWRITE_GLYPH_METRICS gm{};
    check(faces_[0]->GetDesignGlyphMetrics(&em, 1, &gm), core::tr("文字の幅を測れません"));
    auto px = [&](int design) { return static_cast<float>(design) * unit; };
    cellW_ = std::max(1, static_cast<int>(std::lround(px(static_cast<int>(gm.advanceWidth)))));
    cellH_ = std::max(1, static_cast<int>(std::ceil(px(m.ascent + m.descent + m.lineGap))));
    baseline_ = static_cast<int>(std::lround(px(m.ascent) + px(m.lineGap) / 2));
    line_ = std::max(1, static_cast<int>(std::lround(fontPx_ / 14.0f)));
    underlineY_ = std::min(cellH_ - line_, baseline_ + std::max(1, static_cast<int>(std::lround(-px(m.underlinePosition)))));
    strikeY_ = baseline_ - static_cast<int>(std::lround(px(m.strikethroughPosition)));
    padX_ = static_cast<int>(std::lround(6 * scale));
    padY_ = static_cast<int>(std::lround(4 * scale));
    barW_ = static_cast<int>(std::lround(4 * scale));
}

COLORREF Renderer::resolve(const Color& c, COLORREF fallback) const {
    if (c.kind == Color::Kind::Default) return fallback;
    if (c.kind == Color::Kind::Rgb) return RGB(c.r, c.g, c.b);
    const int i = c.index;
    if (i < 16) return theme_.ansi[i];
    if (i >= 232) return RGB(8 + 10 * (i - 232), 8 + 10 * (i - 232), 8 + 10 * (i - 232));
    constexpr BYTE kLevel[] = {0, 95, 135, 175, 215, 255};
    const int n = i - 16;
    return RGB(kLevel[n / 36], kLevel[n / 6 % 6], kLevel[n % 6]);
}

Renderer::Look Renderer::look(const Cell& c) const {
    Look l{resolve(c.fg, theme_.fg), resolve(c.bg, theme_.bg)};
    if (c.reverse) std::swap(l.fg, l.bg);
    if (c.dim) l.fg = mix(l.fg, l.bg);
    return l;
}

UINT16 Renderer::glyph(int face, char32_t c) {
    const auto& f = faces_[static_cast<size_t>(face)];
    const UINT32 cp = c;
    UINT16 g = 0;
    if (c >= kGlyphCache) {
        f->GetGlyphIndices(&cp, 1, &g);
        return g;
    }
    auto& cache = glyphs_[static_cast<size_t>(face)];
    if (cache.empty()) cache.assign(kGlyphCache, -1);
    int& slot = cache[c];
    if (slot < 0) {
        f->GetGlyphIndices(&cp, 1, &g);
        slot = g;
    }
    return static_cast<UINT16>(slot);
}

const Renderer::Layout& Renderer::layout(const std::wstring& text, Style s) {
    std::wstring key = text;
    key += static_cast<wchar_t>(L'0' + s.index());
    if (const auto it = layouts_.find(key); it != layouts_.end()) return it->second;
    if (layouts_.size() >= kMaxLayouts) layouts_.clear();
    Layout l;
    check(dwrite_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                                    formats_[static_cast<size_t>(s.index())].Get(), 10000.0f, 10000.0f, &l.layout),
          core::tr("文字を組めません"));
    DWRITE_TEXT_METRICS tm{};
    DWRITE_LINE_METRICS lm{};
    UINT32 lines = 0;
    check(l.layout->GetMetrics(&tm), core::tr("文字を測れません"));
    l.layout->GetLineMetrics(&lm, 1, &lines);
    l.width = tm.widthIncludingTrailingWhitespace;
    l.baseline = lm.baseline;
    return layouts_.emplace(std::move(key), std::move(l)).first->second;
}

void Renderer::setColor(COLORREF c) { brush_->SetColor(colorF(c)); }

void Renderer::fill(int l, int t, int r, int b, COLORREF c) {
    if (r <= l || b <= t) return;
    setColor(c);
    rt_->FillRectangle(rectF(l, t, r, b), brush_.Get());
}

void Renderer::flushRun() {
    if (run_.glyphs.empty()) return;
    DWRITE_GLYPH_RUN g{};
    g.fontFace = faces_[static_cast<size_t>(run_.face)].Get();
    g.fontEmSize = fontPx_;
    g.glyphCount = static_cast<UINT32>(run_.glyphs.size());
    g.glyphIndices = run_.glyphs.data();
    g.glyphAdvances = run_.advances.data();
    setColor(run_.color);
    rt_->DrawGlyphRun({static_cast<float>(run_.x), static_cast<float>(run_.y + baseline_)}, &g, brush_.Get());
    run_.glyphs.clear();
    run_.advances.clear();
}

void Renderer::drawLayout(const std::wstring& text, Style s, int x, int y, int width, COLORREF color) {
    const Layout& l = layout(text, s);
    const auto w = static_cast<float>(width);
    const float scale = l.width > w ? w / l.width : 1.0f;
    const float left = static_cast<float>(x) + (w - l.width * scale) / 2;
    const float top = static_cast<float>(y + baseline_) - l.baseline;
    setColor(color);
    rt_->PushAxisAlignedClip(rectF(x, y, x + width, y + cellH_), D2D1_ANTIALIAS_MODE_ALIASED);
    if (scale < 1.0f) {
        rt_->SetTransform(D2D1::Matrix3x2F::Scale(scale, 1.0f) * D2D1::Matrix3x2F::Translation(left, top));
        rt_->DrawTextLayout({0, 0}, l.layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    } else {
        rt_->DrawTextLayout({std::round(left), top}, l.layout.Get(), brush_.Get(),
                            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    }
    rt_->PopAxisAlignedClip();
}

// 1 セルを単独で描く。カーソルの上の文字にも使う
void Renderer::drawText(const Cell& c, int x, int y, COLORREF color) {
    if (c.chars[0] == 0 || c.conceal) return;
    const int width = std::max<int>(1, c.width) * cellW_;
    if (isBoxGlyph(c.chars[0])) {
        setColor(color);
        drawBoxGlyph(*rt_, brush_.Get(), c.chars[0], RECT{x, y, x + width, y + cellH_}, line_);
        return;
    }
    std::wstring text;
    for (const char32_t ch : c.chars) {
        if (ch == 0) break;
        appendUtf16(text, ch);
    }
    drawLayout(text, {c.bold, c.italic}, x, y, width, color);
}

void Renderer::paintUnderline(const Cell& c, int x, int y, int width) {
    const COLORREF color = look(c).fg;
    const int u = y + underlineY_;
    if (c.underline == Underline::Single) fill(x, u, x + width, u + line_, color);
    if (c.underline == Underline::Double) {
        const int second = std::min(u + line_ * 2, y + cellH_ - line_);
        fill(x, second - line_ * 2, x + width, second - line_, color);
        fill(x, second, x + width, second + line_, color);
    }
    if (c.underline == Underline::Curly) {  // 三角の波。x で決まるので隣のセルとつながる
        const int amp = line_ * 2, base = std::min(u, y + cellH_ - line_ - amp);
        for (int i = x; i < x + width; ++i) {
            const int phase = i % (amp * 2);
            const int dy = phase < amp ? phase : amp * 2 - phase;
            fill(i, base + dy, i + 1, base + dy + line_, color);
        }
    }
    if (c.strike) fill(x, y + strikeY_, x + width, y + strikeY_ + line_, color);
}

void Renderer::paintRow(const Frame& f, int line, int y) {
    const Screen& s = *f.screen;
    const COLORREF blank = s.reverseVideo() ? theme_.fg : theme_.bg;
    rt_->PushAxisAlignedClip(rectF(0, y, f.client.cx, y + cellH_), D2D1_ANTIALIAS_MODE_ALIASED);
    fill(0, y, f.client.cx, y + cellH_, blank);
    if (line < s.lineCount()) {
        s.readLine(line, cells_);
        for (size_t c = 1; c < cells_.size(); ++c) {  // 全角の右半分は libvterm が属性を持たないので、左に合わせる
            if (cells_[c].width != 0) continue;
            cells_[c] = cells_[c - 1];
            cells_[c].width = 0;
            cells_[c].chars = {};
        }
        const int cols = static_cast<int>(cells_.size());
        auto x = [&](int col) { return padX_ + col * cellW_; };
        auto at = [&](int col) -> const Cell& { return cells_[static_cast<size_t>(col)]; };

        for (int c = 0; c < cols;) {  // 背景
            const COLORREF bg = look(at(c)).bg;
            int end = c + 1;
            while (end < cols && look(at(end)).bg == bg) ++end;
            if (bg != blank) fill(x(c), y, x(end), y + cellH_, bg);
            c = end;
        }
        auto inRange = [&](TextPos from, TextPos to) {  // この行にかかる桁の範囲
            if (from == to || line < from.line || line > to.line) return std::pair{0, 0};
            return std::pair{line == from.line ? from.col : 0, line == to.line ? std::min(to.col, cols) : cols};
        };
        if (const auto [from, to] = inRange(f.selectionFrom, f.selectionTo); from < to)
            fill(x(from), y, x(to), y + cellH_, theme_.selection);

        for (int c = 0; c < cols; ++c) {  // 文字
            const Cell& cell = at(c);
            if (cell.width == 0 || cell.chars[0] == 0 || cell.conceal) continue;
            if (cell.chars[0] == U' ' && cell.chars[1] == 0) continue;
            const COLORREF color = look(cell).fg;
            const int face = Style{cell.bold, cell.italic}.index();
            const UINT16 g = cell.width == 1 && cell.chars[1] == 0 && !isBoxGlyph(cell.chars[0]) ? glyph(face, cell.chars[0]) : 0;
            if (g == 0) {
                drawText(cell, x(c), y, color);
                continue;
            }
            if (!run_.glyphs.empty()) {
                if (run_.face == face && run_.color == color)
                    run_.advances.back() += static_cast<float>((c - run_.next) * cellW_);  // 間の空白
                else flushRun();
            }
            if (run_.glyphs.empty()) run_.x = x(c), run_.y = y, run_.face = face, run_.color = color;
            run_.glyphs.push_back(g);
            run_.advances.push_back(static_cast<float>(cellW_));
            run_.next = c + 1;
        }
        flushRun();

        for (int c = 0; c < cols; ++c) {  // 下線と取り消し線
            const Cell& cell = at(c);
            if ((cell.underline != Underline::None || cell.strike) && !cell.conceal) paintUnderline(cell, x(c), y, cellW_);
        }
        if (const auto [from, to] = inRange(f.linkFrom, f.linkTo); from < to)
            fill(x(from), y + underlineY_, x(to), y + underlineY_ + line_, theme_.ansi[12]);

        if (f.preedit && !f.preedit->empty()) paintPreedit(f, line, y);
        else if (line == s.historyLines() + s.cursor().row) paintCursor(f, cells_, y);
    }
    rt_->PopAxisAlignedClip();
}

void Renderer::paintCursor(const Frame& f, const std::vector<Cell>& cells, int y) {
    const Cursor cur = f.screen->cursor();
    if (!cur.visible || cells.empty() || (f.focused && !f.cursorOn)) return;
    int col = std::clamp(cur.col, 0, static_cast<int>(cells.size()) - 1);
    if (cells[static_cast<size_t>(col)].width == 0 && col > 0) --col;
    const Cell& cell = cells[static_cast<size_t>(col)];
    const int x = padX_ + col * cellW_, w = std::max<int>(1, cell.width) * cellW_;
    const COLORREF color = theme_.cursor;
    if (!f.focused) {
        fill(x, y, x + w, y + line_, color);
        fill(x, y + cellH_ - line_, x + w, y + cellH_, color);
        fill(x, y, x + line_, y + cellH_, color);
        fill(x + w - line_, y, x + w, y + cellH_, color);
    } else if (cur.shape == CursorShape::Bar) {
        fill(x, y, x + line_ * 2, y + cellH_, color);
    } else if (cur.shape == CursorShape::Underline) {
        fill(x, y + cellH_ - line_ * 2, x + w, y + cellH_, color);
    } else {
        fill(x, y, x + w, y + cellH_, color);
        drawText(cell, x, y, look(cell).bg);
    }
}

void Renderer::paintPreedit(const Frame& f, int line, int y) {
    for (const PreeditGlyph& g : *f.preedit) {
        if (g.pos.line != line) continue;
        const int x = padX_ + g.pos.col * cellW_, w = g.width * cellW_;
        fill(x, y, x + w, y + cellH_, theme_.bg);
        drawLayout(g.text, {}, x, y, w, theme_.fg);
        const int thick = g.target ? line_ * 2 : line_;
        fill(x, y + cellH_ - thick, x + w, y + cellH_, theme_.fg);
    }
    if (f.focused && f.cursorOn && f.preeditCaret.line == line) {
        const int x = padX_ + f.preeditCaret.col * cellW_;
        fill(x, y, x + line_ * 2, y + cellH_, theme_.cursor);
    }
}

void Renderer::paintScrollbar(const Frame& f) {
    const int total = f.screen->lineCount(), h = f.client.cy;
    if (f.top >= f.screen->historyLines() || total <= 0) return;
    const int size = std::max(barW_ * 4, MulDiv(h, f.screen->rows(), total));
    const int y = MulDiv(std::max(0, h - size), f.top, std::max(1, f.screen->historyLines()));
    fill(f.client.cx - barW_, y, f.client.cx, y + size, theme_.ansi[8]);
}

void Renderer::paint(ID2D1RenderTarget& rt, const Frame& f, const RECT& dirty) {
    rt_ = &rt;
    brush_.Reset();
    run_.glyphs.clear();
    run_.advances.clear();
    check(rt.CreateSolidColorBrush(colorF(theme_.fg), &brush_), core::tr("ブラシを作れません"));
    rt.SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    const COLORREF blank = f.screen->reverseVideo() ? theme_.fg : theme_.bg;
    const int rows = f.screen->rows(), bottom = padY_ + rows * cellH_;
    if (dirty.top < padY_) fill(0, 0, f.client.cx, padY_, blank);
    if (dirty.bottom > bottom) fill(0, bottom, f.client.cx, f.client.cy, blank);
    const int first = std::max(0, static_cast<int>(dirty.top) - padY_) / cellH_;
    const int last = std::min(rows, (static_cast<int>(dirty.bottom) - padY_ + cellH_ - 1) / cellH_);
    for (int r = first; r < last; ++r) paintRow(f, f.top + r, padY_ + r * cellH_);
    paintScrollbar(f);
    brush_.Reset();
    rt_ = nullptr;
}

}  // namespace terminal
