// 「ビルド」「CMake」パネル: 上に任意の細い帯と足りないもののカード、下に出力
#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "project/project.h"
#include "ui/signal.h"
#include "ui/widget.h"

namespace app {

// 足りないものと直し方。長ければ自分でスクロールする
class ProblemCards : public ui::Widget {
public:
    explicit ProblemCards(HWND parent) : Widget(parent, {.focusable = true, .vscroll = true}) {}
    struct Card {
        project::Problem problem;
        bool retry = false;  // ［やり直す］を出す
    };
    void set(std::vector<Card> cards);
    bool empty() const { return cards_.empty(); }
    float height(float width) const;  // 全部を出すのに要る高さ
    ui::Signal<> retry;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    bool key(const ui::KeyChord& k) override;
    void scrolled() override { invalidate(); }

private:
    ui::Rect button(size_t index) const;  // 画面の中の位置
    int hit(float x, float y) const;
    std::vector<Card> cards_;
    int hover_ = -1;
};

class BuildPanel : public ui::Widget {
public:
    BuildPanel(HWND parent, std::function<void(const std::filesystem::path&, int line, int col)> open);

    struct HeaderButton {
        std::string id;
        std::string text;
        ui::Icon icon = ui::Icon::None;
        bool enabled = true;
        bool operator==(const HeaderButton&) const = default;
    };

    void setProblems(std::vector<ProblemCards::Card> cards);
    void setHeader(std::string title, std::string status, ui::Color statusColor, std::vector<HeaderButton> buttons);
    ui::Signal<> retry;
    ui::Signal<std::string> headerAction;

    // ---- 出力。届いた分は 50ms ごとにまとめて出す ----
    enum class Style { Plain, Progress, Title, Ok, Error, Warning, Note };
    void clear();
    void append(std::string_view utf8);                   // 行の途中で切れていてもよい。色と場所は中身から決める
    void addLine(const std::string& text, Style style);   // 自分が書く 1 行
    // エラーの相対パスの基準。CMake はソースから、コンパイラはビルド先から
    void setBases(std::filesystem::path source, std::filesystem::path build);
    const std::string& progress() const { return progress_; }  // 最後に見た "12/40"
    ui::Signal<> progressed;

    void focusOutput();
    std::string tail(size_t bytes);               // テスト用
    bool openLineWith(const std::string& text);  // テスト用: その文字を含む最初の場所つきの行へ飛ぶ

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    HCURSOR cursor(float x, float y) override;
    void onTimer(UINT_PTR id) override;
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override;

private:
    struct Item {
        std::string text;
        Style style = Style::Plain;
        bool parsed = false;  // 届いた出力なら false (まだ見ていない)
    };
    struct Location {
        std::filesystem::path file;
        int line = 0, col = 0;
    };
    static LRESULT CALLBACK outputProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR self);
    void schedule();
    void drain(bool all);
    void trim();
    bool atTail() const;
    void scrollToTail();
    bool openAt(int line);
    void place();
    std::vector<ui::Rect> headerButtonRects() const;
    int hitHeaderButton(float x, float y) const;

    std::function<void(const std::filesystem::path&, int, int)> open_;
    ProblemCards cards_;
    HWND sci_ = nullptr;
    bool hasHeader_ = false;
    std::string headerTitle_, headerStatus_;
    ui::Color headerStatusColor_ = ui::theme::textDim;
    std::vector<HeaderButton> headerButtons_;
    int headerHover_ = -1;
    std::filesystem::path source_, build_;
    std::vector<Item> queue_;
    size_t queuedBytes_ = 0;
    std::string partial_, progress_;
    std::map<int, Location> places_;  // 行番号 + dropped_ → 場所
    int dropped_ = 0;                 // 前から捨てた行の数
    bool lastIsProgress_ = false, follow_ = true, scheduled_ = false;
};

}  // namespace app
