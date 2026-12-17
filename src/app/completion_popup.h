// 補完の一覧のウィンドウ。フォーカスは編集のまま。中身の決め方は completion_session
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "lsp/client.h"
#include "ui/widget.h"

namespace app {

class CompletionPopup : public ui::Widget {
public:
    explicit CompletionPopup(HWND owner) : ui::Widget(owner, {.popup = true, .vscroll = true}) {}

    void setItems(const std::vector<lsp::CompletionItem>& items);  // 中身が変わったら呼ぶ
    void setShown(std::vector<int> shown);                         // 出す番号。選択は先頭に戻る
    // anchor は置き換える語の左下 (画面座標)。下に入らなければ行の上に出す。上に出したら true
    bool place(POINT anchor, int lineHeight);
    void hide();

    const std::vector<int>& shown() const { return shown_; }
    const lsp::CompletionItem& itemAt(int row) const { return (*items_)[static_cast<size_t>(shown_[static_cast<size_t>(row)])]; }
    int selected() const { return selected_; }  // shown の中の位置
    void move(int delta, bool page);

    std::function<void()> clicked;  // 選ばれている行で確定

protected:
    void paint(ui::Canvas& c) override;
    void mouse(const ui::MouseEvent& e) override;

private:
    static constexpr float kRow = 24, kRows = 10, kMark = 30;
    void reveal();
    int rowAt(float y) const;

    const std::vector<lsp::CompletionItem>* items_ = nullptr;  // 持ち主は completion_session
    struct Widths {
        float name = -1, type = 0;  // 負ならまだ測っていない
    };
    const Widths& widthsOf(int index);  // 候補は千件を超えることがあるので、出す行だけ測る
    std::vector<Widths> widths_;
    std::vector<int> shown_;
    int selected_ = 0, hover_ = -1;
    float width_ = 0;  // 打っている間に縮んで揺れないよう、広がるだけにする
};

}  // namespace app
