// 自前描画のウィンドウ 1 枚。HWND を 1 つ持ち、座標は DIP で渡ってくる。
// ウィンドウの手続きは例外を外に漏らさない (捕まえて OutputDebugString)
#pragma once
#include <windows.h>

#include <memory>

#include "ui/canvas.h"
#include "ui/keys.h"

namespace ui {

struct MouseEvent {
    enum class Kind { Move, Leave, Down, Up, DoubleClick, Wheel } kind = Kind::Move;
    enum class Button { None, Left, Right, Middle } button = Button::None;
    float x = 0, y = 0;
    float wheel = 0;  // 行数。上が正
    bool ctrl = false, shift = false, alt = false;
};

struct WidgetStyle {
    bool popup = false;      // 枠なしのポップアップ (フォーカスを奪わない WS_EX_NOACTIVATE)
    bool focusable = false;  // クリックと Tab でフォーカスを受ける
    bool vscroll = false;    // 標準の暗いスクロールバー (setScroll で動かす)
};

class Widget {
public:
    explicit Widget(HWND parent, WidgetStyle style = {});
    virtual ~Widget();  // HWND も破棄する
    Widget(const Widget&) = delete;
    Widget& operator=(const Widget&) = delete;

    HWND hwnd() const;
    float scale() const;             // dpi / 96
    int px(float dip) const;         // 四捨五入
    Rect client() const;             // DIP
    void setBounds(const RECT& px);  // 親のクライアント座標 (ポップアップは画面座標)、物理ピクセル
    void show(bool visible);
    bool visible() const;
    void invalidate();
    void invalidate(const Rect& r);
    void focus();
    bool focused() const;
    void setScroll(float content, float view, float pos);  // DIP。vscroll のときだけ
    float scrollPos() const;
    void startTimer(UINT_PTR id, UINT ms);  // onTimer に届く。同じ id は上書き
    void stopTimer(UINT_PTR id);

protected:
    virtual void paint(Canvas&) {}
    virtual void layout() {}  // 大きさか DPI が変わった
    virtual void mouse(const MouseEvent&) {}
    virtual bool key(const KeyChord&) { return false; }  // 処理したら true。コマンドの割り当てに無いキーだけが届く
    virtual void character(wchar_t) {}
    virtual void scrolled() {}
    virtual void focusChanged(bool) {}
    virtual void onTimer(UINT_PTR) {}
    virtual HCURSOR cursor(float, float) { return nullptr; }  // nullptr なら矢印
    // それ以外のメッセージ (WM_NOTIFY など)。処理したら true
    virtual bool message(UINT, WPARAM, LPARAM, LRESULT&) { return false; }
    bool releasingCapture() const;  // WM_CAPTURECHANGED のとき、ボタンを離しただけなら true (すぐ後に Up が届く)

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ui
