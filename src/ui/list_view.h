// 行の一覧。ツリー、問題、検索結果、スタック、変数、Git、候補の選択はすべてこれで出す。
// 見えている行だけを row() で問い合わせるので、10 万行でも重くない
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "ui/signal.h"
#include "ui/widget.h"

namespace ui {

struct Row {
    int depth = 0;  // 字下げ
    enum class Expand { None, Closed, Open } expand = Expand::None;
    enum class Check { None, Off, On } check = Check::None;
    Icon icon = Icon::None;
    FileKind fileIcon = FileKind::None;
    Color iconColor = theme::textDim;
    std::string text;
    Color color = theme::text;
    bool bold = false;
    bool code = false;   // 等幅で出す
    std::string detail;  // text の右に薄い色で続ける
    std::string right;   // 右端に寄せる (行番号、キーなど)
};

class ListView : public Widget {
public:
    explicit ListView(HWND parent, WidgetStyle style = {.focusable = true, .vscroll = true});
    ~ListView() override;

    // 内容が変わったら呼ぶ。選択は番号のまま保ち、範囲外なら末尾に直す
    void setRows(int count, std::function<Row(int)> row);
    int count() const;
    Row rowAt(int index) const;  // テストの状態の読み出しにも使う
    int selected() const;        // 無ければ -1
    void select(int index, bool reveal = true);  // selectionChanged は出さない
    void setEmptyText(std::string text);         // 0 行のときに中央へ薄く出す
    int indexAt(float y) const;                  // クライアント座標 DIP。行の外なら -1
    void setDropHighlight(int index);            // -1 で消す
    int dropHighlight() const;
    void dragAutoScroll(float y);                // ドラッグ中に上下の端へ来たら少しずつスクロール

    Signal<int> selectionChanged;    // 利用者の操作だけ
    Signal<int> activated;           // Enter、ダブルクリック
    Signal<int, bool> toggled;       // 開閉。bool は開きたいか (左右キー、三角のクリック)
    Signal<int, bool> checked;       // チェック (Space、クリック)
    Signal<int, POINT> contextMenu;  // 右クリック、アプリケーションキー。画面座標
    Signal<POINT> blankContextMenu;  // 行のない場所の右クリック。画面座標
    Signal<int> dragStarted;         // 左ボタンで閾値を越えて動かした行の番号

protected:
    void paint(Canvas&) override;
    void layout() override;
    void mouse(const MouseEvent&) override;
    bool key(const KeyChord&) override;  // 上下、PageUp/PageDown、Home/End、Enter、左右、Space
    void scrolled() override;
    void focusChanged(bool) override;
    bool message(UINT, WPARAM, LPARAM, LRESULT&) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ui
