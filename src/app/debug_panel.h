// 下の「デバッグ」パネル: スタック │ 変数、ウォッチ、レジスタ │ 出力
#pragma once
#include <array>
#include <functional>
#include <string>
#include <string_view>

#include "ui/list_view.h"

namespace app {

// 指した行の全文を吹き出しに出し、Delete と F2 を受け取る一覧
class DebugList : public ui::ListView {
public:
    using ListView::ListView;
    ~DebugList() override;
    std::function<std::string(int)> tip;  // 空なら出さない
    std::function<bool(const ui::KeyChord&)> onKey;

protected:
    void mouse(const ui::MouseEvent& e) override;
    bool key(const ui::KeyChord& k) override;

private:
    void hideTip();
    int tipRow_ = -1;
};

class DebugPanel : public ui::Widget {
public:
    enum class Tone { Program, Error, Console };

    explicit DebugPanel(HWND parent);
    ~DebugPanel() override;

    DebugList& stack() { return stack_; }
    DebugList& variables() { return variables_; }

    void setThread(const std::string& name);  // 空なら「スタック」とだけ出す
    void append(std::string_view utf8, Tone tone);
    void appendLine(const std::string& text, Tone tone);  // 必ず行頭から
    void clearOutput();
    void setOutputHint(bool show);  // 見出しの「printf は flush か終了まで届きません」(CodeLLDB のときだけ)
    std::string outputTail(size_t bytes) const;

    std::array<float, 2> split() const { return split_; }  // スタックと変数の幅の割合
    void setSplit(std::array<float, 2> s);

    std::function<void(POINT)> chooseThread;  // 見出しが押された。画面座標
    std::function<void()> splitChanged;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    HCURSOR cursor(float x, float y) override;
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override;

private:
    std::array<float, 2> edges() const;  // 境目の左端 (DIP)
    int gripAt(float x) const;

    DebugList stack_, variables_;
    HWND sci_ = nullptr;
    std::string thread_;
    std::array<float, 2> split_{0.25f, 0.42f};
    int drag_ = -1;
    bool hoverThread_ = false, lineStart_ = true;
    bool outputHint_ = true;
};

}  // namespace app
