// 右に出す 1 枚: アセンブリの画面と、見せる結果がないときの説明 (生成中、失敗とエラーの一覧) を重ねたもの
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/asm_pane.h"

namespace app {

struct AsmMessage {
    struct Item {
        std::string text, detail;
        std::function<void()> run;
    };
    std::string text;  // 空なら出さない
    std::vector<Item> items;
};

class AsmSide : public ui::Widget {
public:
    explicit AsmSide(HWND parent);
    ~AsmSide() override;
    AsmPane& pane() { return *pane_; }
    const AsmPane& pane() const { return *pane_; }
    void setMessage(AsmMessage m);
    const std::string& message() const;
    void focusText();
    void schedule(UINT ms);  // 後で due を呼ぶ。待っている間に呼べば延びる

    std::function<void(bool)> shown;  // 見えた、隠れた (デバッグの画面と入れ替わったとき)
    std::function<void()> due;

protected:
    void layout() override;
    void onTimer(UINT_PTR id) override;
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override;

private:
    class MessageView;
    std::unique_ptr<AsmPane> pane_;
    std::unique_ptr<MessageView> view_;
};

}  // namespace app
