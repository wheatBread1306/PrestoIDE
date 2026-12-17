// カーソル付近の吹き出し: 説明、問題の内容、引数
#pragma once
#include <string>
#include <vector>

#include "app/code_hosts.h"
#include "ui/controls.h"

namespace app {

class CodeTips {
public:
    CodeTips(Shell& shell, CodeHosts& hosts);

    void hover(lsp::Pos pos, bool byMouse);    // その場所の問題を先に、clangd の説明を後に
    void problem(const std::string& text);     // 今のカーソルの所に
    void signature();                          // 今のカーソルの引数
    void typed(unsigned ch);
    void caretMoved();
    void scrolled();
    void mouseLeft();
    void hide();    // 自分が出したものだけ
    void hideAllButSignature();
    bool escape();  // 出していれば消して true
    void setBelow(bool below);  // 補完の一覧が行の上にあるので、引数は下に出す
    bool showingSignature() const { return kind_ == Kind::Signature && !ui::activeTip().empty(); }

private:
    enum class Kind { None, Mouse, Keyboard, Signature };
    void show(Kind kind, lsp::Pos anchor, std::string text, ui::TipOptions options = {});
    void place();
    void requestSignature();
    std::string problemsAt(lsp::Pos pos) const;

    Shell& shell_;
    CodeHosts& hosts_;
    Kind kind_ = Kind::None;
    lsp::Pos anchor_, caret_;  // 出した場所と、そのときのカーソル
    std::string text_;
    ui::TipOptions options_;
    bool below_ = false;
    int hoverSequence_ = 0, signatureSequence_ = 0;
    Timer signatureTimer_;
};

// 一覧と吹き出しに出す問題の文
std::string problemText(const std::string& message, const std::string& code);

}  // namespace app
