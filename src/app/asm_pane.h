// 右に出すアセンブリの画面。中身は読み取り専用の Scintilla (選択、コピーができる)。
// Release の出力 (U4) と、デバッグ中の逆アセンブル (U5) の両方で使う
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ui/signal.h"
#include "ui/widget.h"

namespace app {

struct AsmRow {
    std::string text;
    int sourceLine = 0;  // 1 始まり。対応なしは 0
    bool isFunction = false;
    uint64_t address = 0;  // 0 でなければ余白に出す
};

// ---- ウィンドウのない部分 (asm_map.cpp、tests/ui_asm_test.cpp)。行番号はソースが 1 始まり、rows の添字は 0 始まり ----
std::vector<int> rowsForLine(const std::vector<AsmRow>& rows, int sourceLine);
// rowsForLine のうち topRow に一番近いもの (同じ距離なら上)。その行に命令がなければ、命令のある次の行、無ければ前の行で探す。
// 1 つも無ければ -1
int bestRow(const std::vector<AsmRow>& rows, int sourceLine, int topRow);
// その行の sourceLine。0 なら同じ関数の中 (関数の見出し行を越えない) で上、次に下へ探す。無ければ 0
int sourceLineAt(const std::vector<AsmRow>& rows, int row);
// ソース行 → theme::asmTint の番号。命令のある行に、行の昇順で 0,1,..7,0,.. と割り当てる。
// 添字はソースの行番号 (要素数は最大の行 + 1)、対応なしは -1
std::vector<int> tintIndexes(const std::vector<AsmRow>& rows);

class AsmPane : public ui::Widget {
public:
    static std::unique_ptr<AsmPane> create(HWND parent);
    virtual void setRows(std::vector<AsmRow> rows, bool keepScroll) = 0;
    virtual const std::vector<AsmRow>& rows() const = 0;
    virtual void setHeader(const std::string& title, const std::string& note, ui::Color noteColor) = 0;  // 上の 1 行
    virtual void setStale(bool stale) = 0;       // 全体を薄くする
    virtual void highlight(int sourceLine) = 0;  // 対応行を asmActive で。0 で消す
    virtual void setCurrent(int row) = 0;        // 停止中の命令 (execLine と ▶)。-1 で消す
    virtual int topRow() const = 0;
    virtual int visibleRows() const = 0;
    virtual void scrollToRow(int row, bool center) = 0;  // scrolledByUser は出さない
    virtual void focusText() = 0;                        // 中の Scintilla へ

    ui::Signal<int> rowSelected;  // カーソルのある行 (利用者の操作だけ)
    ui::Signal<> scrolledByUser;
    ui::Signal<int> rowActivated;  // ダブルクリックか Enter。ソースへ飛ぶ
    std::function<void(bool)> shown;  // 見えた、隠れた (右のタブが切り替わったとき)

protected:
    using ui::Widget::Widget;
};

}  // namespace app
