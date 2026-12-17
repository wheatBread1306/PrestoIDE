// 左のパネル「検索」。全文検索と参照で共用する: 上に入力欄と切り替え、2 段目に件数、下にファイルごとの一覧
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "app/search_core.h"
#include "app/shell.h"
#include "ui/controls.h"

namespace app {

class SearchPanel final : public ui::Widget {
public:
    explicit SearchPanel(Shell& shell);

    void reveal(bool toList);  // 見せてフォーカスする
    void toggle();             // 既にフォーカスがあれば閉じる
    bool hasFocus() const { return shell_.activeLeft() == "search" && focused(); }

    Query query() const;
    void setQueryText(const std::string& text) { box_.setText(text, true); }
    void flip(bool Query::*option);  // 大文字小文字 / 単語 / 正規表現

    void clear();                                  // 一覧を空にする。選択は、次に届いた最初の一致へ
    void append(std::vector<FileMatches> part);
    std::optional<lsp::Location> selection() const;  // 選んでいる一致。見出しと無しは nullopt
    void select(const lsp::Location& place);
    void setTitle(const std::string& text, bool running, bool error = false);
    int matches() const { return matches_; }
    json::Value testState(bool ready) const;

    ui::Signal<> queryChanged;

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;

private:
    struct Group {
        FileMatches found;
        std::string name, folder;
        size_t digits = 1;  // 行番号の幅
    };
    struct RowRef {
        int group = 0, match = -1;  // -1 はファイルの見出し
    };
    struct Button {
        ui::Rect rect;
        bool Query::*option;
        const char* text;
        const char* tip;
    };
    std::vector<Button> buttons() const;
    ui::Row row(int index) const;
    bool inputKey(const ui::KeyChord& k);
    void move(int step);  // 一致の行だけを動く
    void open(int index);

    Shell& shell_;
    ui::TextBox box_;
    ui::ListView list_;
    Query options_;  // text は使わない
    std::vector<Group> groups_;
    std::vector<RowRef> rows_;
    int matches_ = 0, hover_ = -1;
    std::string title_;
    bool running_ = false, error_ = false;
};

}  // namespace app
