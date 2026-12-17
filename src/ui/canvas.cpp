#include "ui/canvas.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

#include "core/i18n.h"
#include "core/text.h"
#include "ui/canvas_impl.h"

namespace ui {
namespace {

using Microsoft::WRL::ComPtr;

void checkGraphics(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw std::runtime_error(what);
}

bool hasFont(IDWriteFontCollection* fonts, const wchar_t* name) {
    UINT32 index = 0;
    BOOL exists = FALSE;
    return SUCCEEDED(fonts->FindFamilyName(name, &index, &exists)) && exists;
}

std::wstring singleLine(std::string_view utf8) {
    auto w = core::toWide(utf8);
    for (auto& c : w) {
        if (c < 0x20) c = L' ';
    }
    return w;
}

// 色つきの絵文字は描くのが遅いので、ありそうなときだけ頼む
D2D1_DRAW_TEXT_OPTIONS textOptions(std::wstring_view w) {
    const bool emoji = std::any_of(w.begin(), w.end(), [](wchar_t c) { return (c >= 0xD800 && c < 0xE000) || (c >= 0x2300 && c < 0x2C00) || c == 0xFE0F; });
    return emoji ? D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT : D2D1_DRAW_TEXT_OPTIONS_NONE;
}

D2D1_COLOR_F toD2D(Color c) { return D2D1::ColorF(c.rgb, c.alpha); }

}  // namespace

Graphics& Graphics::get() {
    static Graphics* g = new Graphics;
    return *g;
}

Graphics::Graphics() {
    checkGraphics(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()), core::tr("Direct2D を初期化できません"));
    checkGraphics(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())),
                  core::tr("DirectWrite を初期化できません"));
    ComPtr<IDWriteFontCollection> fonts;
    checkGraphics(dwrite_->GetSystemFontCollection(&fonts), core::tr("フォントの一覧を読めません"));
    if (hasFont(fonts.Get(), L"Segoe Fluent Icons")) iconFont_ = L"Segoe Fluent Icons";
    const wchar_t* code = hasFont(fonts.Get(), theme::codeFont) ? theme::codeFont : L"Consolas";

    struct Spec {
        const wchar_t* family;
        float size;
        DWRITE_FONT_WEIGHT weight;
    };
    const Spec specs[] = {{theme::uiFont, theme::uiSize, DWRITE_FONT_WEIGHT_NORMAL},
                          {theme::uiFont, theme::uiSize, DWRITE_FONT_WEIGHT_SEMI_BOLD},
                          {theme::uiFont, theme::uiSize - 1.5f, DWRITE_FONT_WEIGHT_NORMAL},
                          {theme::uiFont, 16, DWRITE_FONT_WEIGHT_SEMI_BOLD},
                          {code, theme::codePt * 96 / 72, DWRITE_FONT_WEIGHT_NORMAL}};
    for (size_t i = 0; i < std::size(specs); ++i) {
        const auto& s = specs[i];
        checkGraphics(dwrite_->CreateTextFormat(s.family, nullptr, s.weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, s.size, L"ja-jp",
                                                &formats_[i]),
                      core::tr("文字の書式を作れません"));
        // 日本語が混ざって代わりのフォントになっても、行の高さと文字の上下が動かないように固定する
        formats_[i]->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, std::round(s.size * 1.4f), std::round(s.size * 1.4f) * 0.78f);
        checkGraphics(dwrite_->CreateEllipsisTrimmingSign(formats_[i].Get(), &ellipsis_[i]), core::tr("省略記号を作れません"));
    }
}

IDWriteTextFormat* Graphics::iconFormat(float size) {
    auto& f = icons_[size];
    if (!f) {
        checkGraphics(dwrite_->CreateTextFormat(iconFont_, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
                                                L"", &f),
                      core::tr("アイコンの書式を作れません"));
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    return f.Get();
}

ID2D1StrokeStyle* Graphics::roundStroke() {
    if (!roundStroke_) {
        D2D1_STROKE_STYLE_PROPERTIES props{};
        props.startCap = D2D1_CAP_STYLE_ROUND;
        props.endCap = D2D1_CAP_STYLE_ROUND;
        props.dashCap = D2D1_CAP_STYLE_FLAT;
        props.lineJoin = D2D1_LINE_JOIN_MITER;
        props.miterLimit = 10.0f;
        props.dashStyle = D2D1_DASH_STYLE_SOLID;
        d2d_->CreateStrokeStyle(props, nullptr, 0, &roundStroke_);
    }
    return roundStroke_.Get();
}

void Graphics::loadFileIconFont() {
    fileIconTried_ = true;
    const HMODULE mod = GetModuleHandleW(nullptr);
    const HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(101), RT_RCDATA);
    if (!res) return;
    const HGLOBAL mem = LoadResource(mod, res);
    const DWORD bytes = SizeofResource(mod, res);
    const void* data = mem ? LockResource(mem) : nullptr;
    if (!data || bytes == 0) return;

    ComPtr<IDWriteFactory5> f5;
    if (FAILED(dwrite_.As(&f5))) return;
    ComPtr<IDWriteInMemoryFontFileLoader> loader;
    if (FAILED(f5->CreateInMemoryFontFileLoader(&loader))) return;
    if (FAILED(f5->RegisterFontFileLoader(loader.Get()))) return;
    struct Unregister {
        IDWriteFactory5* f5 = nullptr;
        IDWriteFontFileLoader* loader = nullptr;
        ~Unregister() {
            if (f5 && loader) f5->UnregisterFontFileLoader(loader);
        }
    } guard{f5.Get(), loader.Get()};

    ComPtr<IDWriteFontFile> fontFile;
    if (FAILED(loader->CreateInMemoryFontFileReference(dwrite_.Get(), data, static_cast<UINT32>(bytes), nullptr, &fontFile))) return;
    ComPtr<IDWriteFontSetBuilder1> builder;
    if (FAILED(f5->CreateFontSetBuilder(&builder))) return;
    if (FAILED(builder->AddFontFile(fontFile.Get()))) return;
    ComPtr<IDWriteFontSet> fontSet;
    if (FAILED(builder->CreateFontSet(&fontSet))) return;
    ComPtr<IDWriteFontCollection1> collection;
    if (FAILED(f5->CreateFontCollectionFromFontSet(fontSet.Get(), &collection))) return;
    ComPtr<IDWriteFontFamily1> family;
    ComPtr<IDWriteLocalizedStrings> names;
    UINT32 len = 0;
    if (FAILED(collection->GetFontFamily(0, &family)) || FAILED(family->GetFamilyNames(&names)) || FAILED(names->GetStringLength(0, &len))) return;
    std::wstring familyName(static_cast<size_t>(len) + 1, L'\0');
    if (FAILED(names->GetString(0, familyName.data(), len + 1))) return;
    familyName.resize(len);
    guard.f5 = nullptr;
    fileIconLoader_ = std::move(loader);
    fileIconCollection_ = std::move(collection);
    fileIconFamily_ = std::move(familyName);
}

IDWriteTextFormat* Graphics::fileIconFormat(float size) {
    if (!fileIconTried_) loadFileIconFont();
    if (!fileIconCollection_) return nullptr;
    auto& f = fileIcons_[size];
    if (!f) {
        if (FAILED(dwrite_->CreateTextFormat(fileIconFamily_.c_str(), fileIconCollection_.Get(), DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, size, L"", &f)))
            return nullptr;
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    return f.Get();
}

Graphics::Line& Graphics::line(std::string_view utf8, Font font) {
    utf8 = utf8.substr(0, 4096);  // 見えない先まで並べない
    std::string key(1, static_cast<char>(font));
    key += utf8;
    if (const auto it = lines_.find(key); it != lines_.end()) return it->second;
    if (lines_.size() >= 1000) lines_.clear();

    const auto w = singleLine(utf8);
    const auto i = static_cast<size_t>(font);
    Line line;
    line.options = textOptions(w);
    checkGraphics(dwrite_->CreateTextLayout(w.c_str(), static_cast<UINT32>(w.size()), formats_[i].Get(), unlimited, lineBox, &line.layout),
                  core::tr("文字を並べられません"));
    line.layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    line.layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    line.layout->SetTrimming(&trimming, ellipsis_[i].Get());
    DWRITE_TEXT_METRICS m{};
    line.layout->GetMetrics(&m);
    line.width = std::ceil(m.widthIncludingTrailingWhitespace);  // この幅に描いて「…」にならないよう切り上げる
    return lines_.emplace(std::move(key), std::move(line)).first->second;
}

ComPtr<IDWriteTextLayout> Graphics::paragraph(std::string_view utf8, Font font, float width, StrongRange strong) {
    const auto w = core::toWide(utf8);
    ComPtr<IDWriteTextLayout> layout;
    checkGraphics(dwrite_->CreateTextLayout(w.c_str(), static_cast<UINT32>(w.size()), formats_[static_cast<size_t>(font)].Get(), std::max(width, 1.0f),
                                            100000, &layout),
                  core::tr("文字を並べられません"));
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);  // 長いパスも途中で折る
    if (strong.start >= 0 && strong.end > strong.start && static_cast<size_t>(strong.end) <= utf8.size()) {
        const auto from = static_cast<UINT32>(core::toWide(utf8.substr(0, strong.start)).size());
        const auto to = static_cast<UINT32>(core::toWide(utf8.substr(0, strong.end)).size());
        layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, {from, to - from});
    }
    return layout;
}

ID2D1SolidColorBrush* TargetCanvas::use(Color c) {
    brush_->SetColor(toD2D(c));
    return brush_;
}

float TargetCanvas::snap(float dip) const { return std::round(dip * scale_) / scale_; }

D2D1_RECT_F TargetCanvas::snapped(const Rect& r) const { return {snap(r.x), snap(r.y), snap(r.x + r.w), snap(r.y + r.h)}; }

void TargetCanvas::fill(const Rect& r, Color c, float radius) {
    if (r.w <= 0 || r.h <= 0) return;
    if (radius > 0) {
        target_->FillRoundedRectangle({snapped(r), radius, radius}, use(c));
    } else {
        target_->FillRectangle(snapped(r), use(c));
    }
}

void TargetCanvas::frame(const Rect& r, Color c, float radius, float width) {
    if (r.w <= 0 || r.h <= 0) return;
    const float w = std::max(std::round(width * scale_), 1.0f) / scale_;
    auto d = snapped(r);
    d = {d.left + w / 2, d.top + w / 2, d.right - w / 2, d.bottom - w / 2};
    if (radius > 0) {
        target_->DrawRoundedRectangle({d, radius, radius}, use(c), w);
    } else {
        target_->DrawRectangle(d, use(c), w);
    }
}

void TargetCanvas::line(float x1, float y1, float x2, float y2, Color c, float width) {
    const float w = std::max(std::round(width * scale_), 1.0f) / scale_;
    if (x1 == x2) {  // 縦と横の線は、にじまないようピクセルに合わせた面で引く
        const float x = snap(x1 - w / 2);
        target_->FillRectangle({x, snap(std::min(y1, y2)), x + w, snap(std::max(y1, y2))}, use(c));
    } else if (y1 == y2) {
        const float y = snap(y1 - w / 2);
        target_->FillRectangle({snap(std::min(x1, x2)), y, snap(std::max(x1, x2)), y + w}, use(c));
    } else {
        target_->DrawLine({x1, y1}, {x2, y2}, use(c), width);
    }
}

void TargetCanvas::arc(float cx, float cy, float radius, float startDeg, float sweepDeg, Color c, float width) {
    if (radius <= 0 || sweepDeg == 0) return;
    if (std::fabs(sweepDeg) >= 360.0f) {
        target_->DrawEllipse({{cx, cy}, radius, radius}, use(c), width);
        return;
    }
    constexpr float toRad = std::numbers::pi_v<float> / 180.0f;
    const float a0 = startDeg * toRad, a1 = (startDeg + sweepDeg) * toRad;
    const D2D1_POINT_2F start{cx + radius * std::cos(a0), cy + radius * std::sin(a0)};
    const D2D1_POINT_2F end{cx + radius * std::cos(a1), cy + radius * std::sin(a1)};
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(Graphics::get().d2d()->CreatePathGeometry(&geo))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(start, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc({end, {radius, radius}, 0.0f,
                  sweepDeg > 0 ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                  std::fabs(sweepDeg) > 180.0f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return;
    target_->DrawGeometry(geo.Get(), use(c), width, Graphics::get().roundStroke());
}

void TargetCanvas::circle(float cx, float cy, float radius, Color c) {
    if (radius <= 0) return;
    target_->FillEllipse(D2D1::Ellipse({cx, cy}, radius, radius), use(c));
}

void TargetCanvas::ring(float cx, float cy, float radius, Color c, float width) {
    if (radius <= 0) return;
    target_->DrawEllipse(D2D1::Ellipse({cx, cy}, radius, radius), use(c), width);
}

void TargetCanvas::curve(float x1, float y1, float cx1, float cy1, float cx2, float cy2, float x2, float y2, Color c, float width) {
    ComPtr<ID2D1PathGeometry> path;
    if (FAILED(Graphics::get().d2d()->CreatePathGeometry(&path))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(&sink))) return;
    sink->BeginFigure({x1, y1}, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddBezier(D2D1::BezierSegment({cx1, cy1}, {cx2, cy2}, {x2, y2}));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return;
    target_->DrawGeometry(path.Get(), use(c), width);
}

void TargetCanvas::text(std::string_view utf8, const Rect& r, Color c, Font font, Align align) {
    if (utf8.empty() || r.w <= 0 || r.h <= 0) return;
    auto& line = Graphics::get().line(utf8, font);
    // 幅を変えると並べ直しになるので、省略が要るときだけ変える。寄せるのも置く位置でずらす
    const float limit = line.width > r.w ? r.w : Graphics::unlimited;
    if (line.limit != limit) {
        line.layout->SetMaxWidth(limit);
        line.limit = limit;
    }
    const float room = std::max(r.w - line.width, 0.0f);
    const float x = r.x + (align == Align::Left ? 0 : align == Align::Center ? room / 2 : room);
    target_->DrawTextLayout({x, r.y + (r.h - Graphics::lineBox) / 2}, line.layout.Get(), use(c), line.options);
}

float TargetCanvas::paragraph(std::string_view utf8, const Rect& r, Color c, Font font) {
    const auto layout = Graphics::get().paragraph(utf8, font, r.w);
    target_->DrawTextLayout({r.x, r.y}, layout.Get(), use(c), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return std::ceil(m.height);
}

void TargetCanvas::strongParagraph(std::string_view utf8, const Rect& r, Color c, Color strongColor, Font font, StrongRange strong) {
    const auto layout = Graphics::get().paragraph(utf8, font, r.w, strong);
    ComPtr<ID2D1SolidColorBrush> bright;
    if (strong.start >= 0 && strong.end > strong.start && static_cast<size_t>(strong.end) <= utf8.size() &&
        SUCCEEDED(target_->CreateSolidColorBrush(toD2D(strongColor), &bright))) {
        const auto from = static_cast<UINT32>(core::toWide(utf8.substr(0, strong.start)).size());
        const auto to = static_cast<UINT32>(core::toWide(utf8.substr(0, strong.end)).size());
        layout->SetDrawingEffect(bright.Get(), {from, to - from});
    }
    target_->DrawTextLayout({r.x, r.y}, layout.Get(), use(c), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

void TargetCanvas::icon(Icon i, const Rect& r, Color c, float size) {
    if (i == Icon::None) return;
    if (i == Icon::PanelLeft || i == Icon::PanelLeftActive || i == Icon::PanelBottom || i == Icon::PanelBottomActive) {
        const float boxW = std::round(size);
        const float boxH = std::round(size * 0.85f);
        const Rect box{r.x + (r.w - boxW) / 2, r.y + (r.h - boxH) / 2, boxW, boxH};
        frame(box, c, 1.5f, 1.2f);
        if (i == Icon::PanelLeft || i == Icon::PanelLeftActive) {
            const float split = std::round(boxW * 0.36f);
            if (i == Icon::PanelLeftActive) fill({box.x + 1, box.y + 1, split - 1, box.h - 2}, c, 0);
            else line(box.x + split, box.y + 1, box.x + split, box.y + box.h - 1, c, 1.2f);
        } else {
            const float split = std::round(boxH * 0.62f);
            if (i == Icon::PanelBottomActive) fill({box.x + 1, box.y + split, box.w - 2, box.h - split - 1}, c, 0);
            else line(box.x + 1, box.y + split, box.x + box.w - 1, box.y + split, c, 1.2f);
        }
        return;
    }
    if (i == Icon::Agents) {
        // エージェントワークスペース (並列ワークツリー / ロボット顔風の自前アイコン)
        const float cx = r.x + r.w * 0.5f;
        const float cy = r.y + r.h * 0.5f;
        const float headW = std::round(size * 0.84f);
        const float headH = std::round(size * 0.64f);
        const Rect head{cx - headW * 0.5f, cy - headH * 0.36f, headW, headH};
        frame(head, c, 2.5f, 1.3f);
        line(cx, head.y - size * 0.18f, cx, head.y, c, 1.2f);
        circle(cx, head.y - size * 0.21f, 1.3f, c);
        const float eyeY = head.y + headH * 0.48f;
        const float eyeDx = headW * 0.22f;
        circle(cx - eyeDx, eyeY, 1.35f, c);
        circle(cx + eyeDx, eyeY, 1.35f, c);
        return;
    }
    const wchar_t ch = static_cast<wchar_t>(i);
    target_->DrawTextW(&ch, 1, Graphics::get().iconFormat(size), {r.x, r.y, r.x + r.w, r.y + r.h}, use(c));
}

void TargetCanvas::fileIcon(FileKind kind, const Rect& r, Color c, float size) {
    if (kind == FileKind::None) return;
    const FileKindInfo& info = fileKindInfo(kind);
    // Seti の字は枠の中で小さいので、VS Code と同じくらいに拡大する
    if (IDWriteTextFormat* fmt = Graphics::get().fileIconFormat(size * 1.4f); fmt && info.glyph != 0) {
        const wchar_t ch = info.glyph;
        target_->DrawTextW(&ch, 1, fmt, {r.x, r.y, r.x + r.w, r.y + r.h}, use(c));
        return;
    }
    text(info.fallback, r, c, Font::UiSmall, Align::Center);
}

void TargetCanvas::pushClip(const Rect& r) {
    auto d = snapped(r);
    d.right = std::max(d.right, d.left);
    d.bottom = std::max(d.bottom, d.top);
    target_->PushAxisAlignedClip(d, D2D1_ANTIALIAS_MODE_ALIASED);
}

void TargetCanvas::popClip() { target_->PopAxisAlignedClip(); }

float measureText(std::string_view utf8, Font font) { return utf8.empty() ? 0 : Graphics::get().line(utf8, font).width; }

float measureParagraph(std::string_view utf8, float width, Font font) {
    float used = 0;
    return measureStrongParagraph(utf8, width, font, {}, used);
}

float measureStrongParagraph(std::string_view utf8, float maxWidth, Font font, StrongRange strong, float& usedWidth) {
    const auto layout = Graphics::get().paragraph(utf8, font, maxWidth, strong);
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    usedWidth = std::ceil(m.width);
    return std::ceil(m.height);
}

}  // namespace ui
