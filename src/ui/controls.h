// 小さな共通部品: 1 行入力、確認、メニュー、候補の選択、吹き出し
#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui/list_view.h"

namespace ui {

// 標準の EDIT を暗い枠で囲んだもの (日本語入力、選択、コピーは EDIT に任せる)
class TextBox : public Widget {
public:
    explicit TextBox(HWND parent, std::string placeholder = {}, bool multiline = false);
    ~TextBox() override;
    std::string text() const;
    void setText(std::string_view utf8, bool selectAll = false);
    void setInvalid(bool invalid);  // 枠を赤にする
    void focusInput();              // EDIT へフォーカス
    HWND input() const;
    Signal<> changed;
    std::function<bool(const KeyChord&)> onKey;  // EDIT より先。true なら渡さない (Enter、Esc、上下)
    std::function<void()> onFocus;               // EDIT にフォーカスが入ったとき

protected:
    void paint(Canvas&) override;
    void layout() override;
    bool message(UINT, WPARAM, LPARAM, LRESULT&) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 選ばれたボタンの番号。Esc と閉じるは -1。左端が既定 (Enter)。中でメッセージを回すので core::Post も届き続ける
int confirm(HWND owner, const std::string& title, const std::string& detail, const std::vector<std::string>& buttons);
// 1 行の入力。取り消しは nullopt
std::optional<std::string> prompt(HWND owner, const std::string& title, const std::string& initial);
// confirm / prompt が出ている間だけ nullptr でない (テスト用)
struct DialogInfo {
    HWND hwnd = nullptr;
    std::string title, detail;
    std::vector<std::string> buttons;
};
const DialogInfo* activeDialog();

struct MenuItem {
    std::string text;  // 空なら区切り線
    std::function<void()> run;
    bool enabled = true;
    bool checked = false;
    std::vector<MenuItem> children;  // 空でなければ子メニュー
};
void popupMenu(HWND owner, POINT screen, const std::vector<MenuItem>& items);

// 中央上に出る、絞り込みつきの選択 (ファイルへ移動、コマンド、構成、ターゲット、参照の一覧など)
struct PickItem {
    std::string text, detail, right;
    Icon icon = Icon::None;
    FileKind fileIcon = FileKind::None;
};
struct PickOptions {
    std::string placeholder;
    int selected = 0;
    // 空なら fuzzyScore で絞る。指定すれば、入力のたびに呼ばれて並べ直した番号を返す
    std::function<std::vector<int>(const std::string& query)> filter;
};
// すぐ戻る。既に開いていれば置き換える。done は選ばれたときだけ 1 回
void pick(HWND owner, std::vector<PickItem> items, PickOptions options, std::function<void(int index)> done);
struct PickInfo {
    std::string query;
    std::vector<std::string> visible;
    int selected = -1;
};
std::optional<PickInfo> activePick();  // テスト用
void closePick();

// カーソル付近の説明 (ホバー、引数、エラー)。フォーカスは奪わない。1 つだけ出る
struct TipOptions {
    bool above = true;
    bool code = false;
    int strongStart = -1, strongEnd = -1;  // バイト位置。その部分を太く明るく出す (今の引数)
};
void showTip(HWND owner, POINT screenAnchor, const std::string& text, TipOptions options = {});
void hideTip();
std::string activeTip();  // テスト用。無ければ空

}  // namespace ui
