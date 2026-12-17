#include "ui/widget.h"

#include <d2d1helper.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <string>
#include <vector>

#include "core/back_buffer.h"
#include "ui/canvas_impl.h"
#include "ui/widget_impl.h"

namespace ui {

KeyChord currentChord(UINT vk) {
    return {vk, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_MENU) < 0};
}

bool isModifierKey(UINT vk) {
    return vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN;
}

void focusNextTab(HWND from, bool back) {
    std::vector<HWND> stops;
    EnumChildWindows(
        GetAncestor(from, GA_ROOT),
        [](HWND h, LPARAM out) -> BOOL {
            if ((GetWindowLongW(h, GWL_STYLE) & WS_TABSTOP) && IsWindowVisible(h) && IsWindowEnabled(h)) {
                reinterpret_cast<std::vector<HWND>*>(out)->push_back(h);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&stops));
    const auto it = std::find(stops.begin(), stops.end(), from);
    if (it == stops.end() || stops.size() < 2) return;
    const size_t i = static_cast<size_t>(it - stops.begin()), n = stops.size();
    SetFocus(stops[(i + (back ? n - 1 : 1)) % n]);
}

void logUiException(const char* where) noexcept {
    try {
        throw;
    } catch (const std::exception& e) {
        OutputDebugStringA(where);
        OutputDebugStringA(": ");
        OutputDebugStringA(e.what());
        OutputDebugStringA("\n");
    } catch (...) {
        OutputDebugStringA(where);
        OutputDebugStringA(": 不明な例外\n");
    }
}

struct Widget::Impl {
    Widget* self = nullptr;
    HWND hwnd = nullptr;
    WidgetStyle style;
    float scale = 1;
    bool tracking = false;  // WM_MOUSELEAVE を頼んである
    float content = 0, view = 0, pos = 0;

    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l);
    LRESULT handle(UINT m, WPARAM w, LPARAM l);
    void paintWindow();
    void paintTo(HDC dc, const RECT* clip = nullptr);
    void scrollTo(float to);
    void clampScroll() { pos = std::clamp(pos, 0.0f, std::max(content - view, 0.0f)); }
    void applyScroll();
    bool releasing = false;  // ボタンを離したので自分で手放している (奪われたのではない)
    void sendMouse(MouseEvent::Kind kind, MouseEvent::Button button, WPARAM w, LPARAM l);
    void updateScale() { scale = static_cast<float>(GetDpiForWindow(hwnd)) / 96; }
};

LRESULT CALLBACK Widget::Impl::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) {
        auto* created = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        created->hwnd = h;
        created->updateScale();
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
    }
    // ~Widget の後は 0 なので、既定の処理だけになる
    auto* impl = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!impl) return DefWindowProcW(h, m, w, l);
    if (m == WM_NCDESTROY) {  // 親と一緒に破棄されたときも、後から触って壊れないようにする
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        impl->hwnd = nullptr;
        return DefWindowProcW(h, m, w, l);
    }
    try {
        return impl->handle(m, w, l);
    } catch (...) {
        logUiException("ui::Widget");
        if (m == WM_PAINT) ValidateRect(h, nullptr);  // 描けないウィンドウが WM_PAINT を出し続けないように
        return 0;
    }
}

// 部品が自分の通知の中で破棄されることがあるので、virtual を呼んだ後は this に触らない
LRESULT Widget::Impl::handle(UINT m, WPARAM w, LPARAM l) {
    const HWND h = hwnd;
    LRESULT result = 0;
    if (self->message(m, w, l, result)) return result;
    if (!IsWindow(h) || !GetWindowLongPtrW(h, GWLP_USERDATA)) return 0;

    using Kind = MouseEvent::Kind;
    using Button = MouseEvent::Button;
    switch (m) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: paintWindow(); return 0;
        case WM_PRINTCLIENT: paintTo(reinterpret_cast<HDC>(w)); return 0;
        case WM_SIZE:
            InvalidateRect(h, nullptr, FALSE);
            self->layout();
            return 0;
        case WM_DPICHANGED:
        case WM_DPICHANGED_AFTERPARENT:
            updateScale();
            InvalidateRect(h, nullptr, FALSE);
            self->layout();
            return 0;
        case WM_MOUSEACTIVATE:
            if (style.popup) return MA_NOACTIVATE;
            break;
        case WM_MOUSEMOVE: {
            if (!tracking) {
                TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
                tracking = TrackMouseEvent(&t) != FALSE;
            }
            const auto held = (w & MK_LBUTTON)   ? Button::Left
                              : (w & MK_RBUTTON) ? Button::Right
                              : (w & MK_MBUTTON) ? Button::Middle
                                                 : Button::None;
            sendMouse(Kind::Move, held, w, l);
            return 0;
        }
        case WM_MOUSELEAVE:
            tracking = false;
            sendMouse(Kind::Leave, Button::None, 0, MAKELPARAM(-1, -1));
            return 0;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDBLCLK: {
            if (style.focusable && GetFocus() != h) SetFocus(h);
            if (!IsWindow(h) || !GetWindowLongPtrW(h, GWLP_USERDATA)) return 0;
            SetCapture(h);  // 境目のドラッグがウィンドウの外へ出ても追えるように
            const bool twice = m == WM_LBUTTONDBLCLK;  // 左以外の 2 回目は、ただの押下として渡す
            const auto button = m == WM_LBUTTONDOWN || twice                     ? Button::Left
                                : m == WM_RBUTTONDOWN || m == WM_RBUTTONDBLCLK ? Button::Right
                                                                                 : Button::Middle;
            sendMouse(twice ? Kind::DoubleClick : Kind::Down, button, w, l);
            return 0;
        }
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
            if (GetCapture() == h && !(w & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON))) {
                releasing = true;
                ReleaseCapture();
                releasing = false;
            }
            sendMouse(Kind::Up, m == WM_LBUTTONUP ? Button::Left : m == WM_RBUTTONUP ? Button::Right : Button::Middle, w, l);
            return 0;
        case WM_MOUSEWHEEL: {
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            MouseEvent e;
            e.kind = Kind::Wheel;
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(h, &p);
            e.x = static_cast<float>(p.x) / scale;
            e.y = static_cast<float>(p.y) / scale;
            e.wheel = static_cast<float>(GET_WHEEL_DELTA_WPARAM(w)) / WHEEL_DELTA *
                      (lines == WHEEL_PAGESCROLL ? std::max(view / theme::rowHeight, 1.0f) : static_cast<float>(lines));
            e.ctrl = (w & MK_CONTROL) != 0;
            e.shift = (w & MK_SHIFT) != 0;
            e.alt = GetKeyState(VK_MENU) < 0;
            if (style.vscroll && !e.ctrl && !e.shift) {
                scrollTo(pos - e.wheel * theme::rowHeight);
            } else {
                self->mouse(e);
            }
            return 0;
        }
        case WM_VSCROLL: {
            SCROLLINFO si{sizeof si, SIF_TRACKPOS, 0, 0, 0, 0, 0};
            GetScrollInfo(h, SB_VERT, &si);  // wParam の位置は 16 ビットしかない
            switch (LOWORD(w)) {
                case SB_LINEUP: scrollTo(pos - theme::rowHeight); break;
                case SB_LINEDOWN: scrollTo(pos + theme::rowHeight); break;
                case SB_PAGEUP: scrollTo(pos - view); break;
                case SB_PAGEDOWN: scrollTo(pos + view); break;
                case SB_TOP: scrollTo(0); break;
                case SB_BOTTOM: scrollTo(content); break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: scrollTo(static_cast<float>(si.nTrackPos) / scale); break;
                default: break;
            }
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            const auto vk = static_cast<UINT>(w);
            if (isModifierKey(vk) || vk == VK_PROCESSKEY) break;
            const auto chord = currentChord(vk);
            if (self->key(chord)) return 0;
            if (!IsWindow(h)) return 0;
            if (vk == VK_TAB && !chord.ctrl && !chord.alt) {
                focusNextTab(h, chord.shift);
                return 0;
            }
            break;
        }
        case WM_CHAR: self->character(static_cast<wchar_t>(w)); return 0;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(h, nullptr, FALSE);
            self->focusChanged(m == WM_SETFOCUS);
            return 0;
        case WM_TIMER: self->onTimer(static_cast<UINT_PTR>(w)); return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT && reinterpret_cast<HWND>(w) == h) {
                POINT p{};
                GetCursorPos(&p);
                ScreenToClient(h, &p);
                const HCURSOR c = self->cursor(static_cast<float>(p.x) / scale, static_cast<float>(p.y) / scale);
                SetCursor(c ? c : LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
            break;
        default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

bool Widget::releasingCapture() const { return impl_->releasing; }

void Widget::Impl::sendMouse(MouseEvent::Kind kind, MouseEvent::Button button, WPARAM w, LPARAM l) {
    MouseEvent e;
    e.kind = kind;
    e.button = button;
    e.x = static_cast<float>(GET_X_LPARAM(l)) / scale;
    e.y = static_cast<float>(GET_Y_LPARAM(l)) / scale;
    e.ctrl = (w & MK_CONTROL) != 0;
    e.shift = (w & MK_SHIFT) != 0;
    e.alt = GetKeyState(VK_MENU) < 0;
    self->mouse(e);
}

namespace {

// 描画先。作るのに数 ms かかるので、UI スレッドの部品すべてで 1 つを使い回す。
// ウィンドウへ直接描かない理由は core/back_buffer.h
// GPU を使うと、それだけで約 50MB 増える (area-U.md の 1)
struct DcTarget {
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> target;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    core::BackBuffer buffer;
    bool busy = false;

    bool ready() {
        if (target) return true;
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        if (SUCCEEDED(Graphics::get().d2d()->CreateDCRenderTarget(&props, &target)) &&
            SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(0), &brush)))
            return true;
        reset();
        return false;
    }
    void reset() {
        target.Reset();
        brush.Reset();
    }
};

}  // namespace

void Widget::Impl::paintWindow() {
    PAINTSTRUCT ps;
    BeginPaint(hwnd, &ps);
    struct End {
        HWND h;
        PAINTSTRUCT& ps;
        ~End() { EndPaint(h, &ps); }
    } end{hwnd, ps};
    paintTo(ps.hdc, &ps.rcPaint);
}

void Widget::Impl::paintTo(HDC dc, const RECT* clip) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;
    RECT dirty = clip ? *clip : rc;
    dirty.left = std::clamp(dirty.left, 0L, rc.right);
    dirty.top = std::clamp(dirty.top, 0L, rc.bottom);
    dirty.right = std::clamp(dirty.right, dirty.left, rc.right);
    dirty.bottom = std::clamp(dirty.bottom, dirty.top, rc.bottom);
    if (dirty.right <= dirty.left || dirty.bottom <= dirty.top) return;
    // 見えている子ウィンドウの下は描いてもウィンドウに出ない (WS_CLIPCHILDREN)。ソフトウェアの描画は面積に比例して重いので、
    // 子ウィンドウに隠れる部分を除いた範囲だけ描く。パネルの境界のドラッグで、入れ物が 1 回 4ms ほど使っていた
    if (clip) {
        const HRGN area = CreateRectRgnIndirect(&dirty);
        for (HWND child = GetWindow(hwnd, GW_CHILD); area && child; child = GetWindow(child, GW_HWNDNEXT)) {
            if (!IsWindowVisible(child)) continue;
            RECT cr{};
            GetWindowRect(child, &cr);
            MapWindowPoints(nullptr, hwnd, reinterpret_cast<LPPOINT>(&cr), 2);
            if (const HRGN covered = CreateRectRgnIndirect(&cr)) {
                CombineRgn(area, area, covered, RGN_DIFF);
                DeleteObject(covered);
            }
        }
        if (area) {
            const int kind = GetRgnBox(area, &dirty);
            DeleteObject(area);
            if (kind == NULLREGION) return;
        }
    }
    static DcTarget shared;
    DcTarget own;  // 描いている最中に別の部品が描くことになったときだけ使う
    DcTarget& t = shared.busy ? own : shared;
    for (int attempt = 0; attempt < 2; ++attempt) {  // 描画先が無効になっていたら、作り直して 1 回だけやり直す
        if (!t.ready()) return;
        t.target->SetDpi(scale * 96, scale * 96);
        const HDC memory = t.buffer.prepare(rc.right, rc.bottom);
        if (!memory) return;
        // 描く範囲だけを結ぶ。DC の描画先は結んだ範囲を丸ごと読み書きするので、ウィンドウ全体を結ぶと面積の分だけ重い
        if (FAILED(t.target->BindDC(memory, &dirty))) {
            t.reset();
            continue;
        }
        t.busy = true;
        t.target->BeginDraw();
        t.target->SetTransform(D2D1::Matrix3x2F::Translation(-static_cast<float>(dirty.left) / scale, -static_cast<float>(dirty.top) / scale));
        if (clip)
            t.target->PushAxisAlignedClip({static_cast<float>(dirty.left) / scale, static_cast<float>(dirty.top) / scale,
                                           static_cast<float>(dirty.right) / scale, static_cast<float>(dirty.bottom) / scale},
                                          D2D1_ANTIALIAS_MODE_ALIASED);
        bool failed = false;
        try {
            TargetCanvas canvas(t.target.Get(), t.brush.Get(), scale);
            self->paint(canvas);
        } catch (...) {
            logUiException("ui::Widget::paint");
            failed = true;
        }
        if (clip && !failed) t.target->PopAxisAlignedClip();
        const HRESULT hr = t.target->EndDraw();
        t.busy = false;
        if (failed || FAILED(hr)) t.reset();  // clip が積まれたままかもしれないので、次は作り直す
        if (!failed && SUCCEEDED(hr))
            BitBlt(dc, dirty.left, dirty.top, dirty.right - dirty.left, dirty.bottom - dirty.top, memory, dirty.left, dirty.top, SRCCOPY);
        if (failed || SUCCEEDED(hr)) return;
    }
}

void Widget::Impl::applyScroll() {
    SCROLLINFO si{sizeof si, SIF_RANGE | SIF_PAGE | SIF_POS, 0, static_cast<int>(std::ceil(content * scale)) - 1,
                  static_cast<UINT>(std::max(view * scale, 0.0f)), static_cast<int>(std::lround(pos * scale)), 0};
    if (content <= view) si.nMax = 0;                      // 収まるときは隠す
    if (content <= view && si.nPage == 0) si.nPage = 1;
    SetScrollInfo(hwnd, SB_VERT, &si, TRUE);               // 出し入れで WM_SIZE → layout が入れ子で来ることがある
}

void Widget::Impl::scrollTo(float to) {
    const float before = pos;
    pos = to;
    clampScroll();
    if (pos == before) return;
    applyScroll();
    InvalidateRect(hwnd, nullptr, FALSE);
    self->scrolled();
}

Widget::Widget(HWND parent, WidgetStyle style) : impl_(std::make_unique<Impl>()) {
    impl_->self = this;
    impl_->style = style;
    static const ATOM cls = [] {
        WNDCLASSW wc{};
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = &Impl::proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"CppEditorWidget";
        return RegisterClassW(&wc);
    }();
    // 子はすぐ見せ、ポップアップは show(true) まで隠す
    const DWORD base = style.popup ? WS_POPUP : WS_CHILD | WS_VISIBLE;
    const DWORD flags = base | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | (style.focusable ? WS_TABSTOP : 0) | (style.vscroll ? WS_VSCROLL : 0);
    const DWORD ex = style.popup ? WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW : 0;
    const HWND h = CreateWindowExW(ex, MAKEINTATOM(cls), L"", flags, 0, 0, 0, 0, parent, nullptr, GetModuleHandleW(nullptr), impl_.get());
    if (!h) {
        OutputDebugStringA("ui::Widget: ウィンドウを作れません\n");
        return;
    }
    if (style.vscroll) {
        darkScrollBars(h);
        impl_->applyScroll();
    }
    if (style.popup) {  // Windows 11 の角丸、影、細い枠。古い Windows では何も起きない
        const int corner = 3 /* DWMWCP_ROUNDSMALL */;
        DwmSetWindowAttribute(h, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof corner);
        const COLORREF border = theme::selectionInactive.ref();
        DwmSetWindowAttribute(h, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof border);
    }
}

Widget::~Widget() {
    if (const HWND h = impl_->hwnd) {
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);  // ここから先のメッセージは既定の処理だけ
        impl_->hwnd = nullptr;
        DestroyWindow(h);
    }
}

HWND Widget::hwnd() const { return impl_->hwnd; }
float Widget::scale() const { return impl_->scale; }
int Widget::px(float dip) const { return static_cast<int>(std::lround(dip * impl_->scale)); }

Rect Widget::client() const {
    RECT rc{};
    if (impl_->hwnd) GetClientRect(impl_->hwnd, &rc);
    return {0, 0, static_cast<float>(rc.right) / impl_->scale, static_cast<float>(rc.bottom) / impl_->scale};
}

void Widget::setBounds(const RECT& r) {
    SetWindowPos(impl_->hwnd, nullptr, r.left, r.top, std::max(r.right - r.left, 0L), std::max(r.bottom - r.top, 0L), SWP_NOZORDER | SWP_NOACTIVATE);
}

void Widget::show(bool visible) { ShowWindow(impl_->hwnd, visible ? SW_SHOWNA : SW_HIDE); }
bool Widget::visible() const { return impl_->hwnd && (GetWindowLongW(impl_->hwnd, GWL_STYLE) & WS_VISIBLE); }

void Widget::invalidate() {
    if (impl_->hwnd) InvalidateRect(impl_->hwnd, nullptr, FALSE);  // nullptr のまま渡すと全画面が描き直される
}

void Widget::invalidate(const Rect& r) {
    if (!impl_->hwnd) return;
    const RECT rc{static_cast<LONG>(std::floor(r.x * impl_->scale)),
                  static_cast<LONG>(std::floor(r.y * impl_->scale)),
                  static_cast<LONG>(std::ceil((r.x + r.w) * impl_->scale)),
                  static_cast<LONG>(std::ceil((r.y + r.h) * impl_->scale))};
    InvalidateRect(impl_->hwnd, &rc, FALSE);
}

void Widget::focus() {
    if (impl_->hwnd) SetFocus(impl_->hwnd);
}

bool Widget::focused() const {
    const HWND f = GetFocus();
    return f && impl_->hwnd && (f == impl_->hwnd || IsChild(impl_->hwnd, f));
}

void Widget::setScroll(float content, float view, float pos) {
    if (!impl_->style.vscroll || !impl_->hwnd) return;
    const float before = impl_->pos;
    const bool sameSize = impl_->content == content && impl_->view == view;
    impl_->content = content;
    impl_->view = view;
    impl_->pos = pos;
    impl_->clampScroll();
    if (impl_->pos != before) invalidate();
    if (impl_->pos != before || !sameSize) impl_->applyScroll();
}

float Widget::scrollPos() const { return impl_->pos; }

void Widget::startTimer(UINT_PTR id, UINT ms) {
    if (impl_->hwnd) SetTimer(impl_->hwnd, id, ms, nullptr);
}

void Widget::stopTimer(UINT_PTR id) {
    if (impl_->hwnd) KillTimer(impl_->hwnd, id);
}

}  // namespace ui
