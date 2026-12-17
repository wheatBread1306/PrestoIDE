// すべての操作に id と名前とキーをつける。キー、ツールバー、コマンドの検索 (Ctrl+Shift+A)、テストが同じものを呼ぶ
#pragma once
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ui/keys.h"

namespace app {

enum class Focus { Editor, Terminal, Side, Other };
enum class Group { None, File, Edit, Go, Code, View, Build, Debug, Git, Ai, Plugin };

struct Command {
    std::string id;                 // "build.run"
    std::string title;              // "実行"
    std::vector<std::string> keys;  // "Shift+F10"。ui::parseChord の形
    std::function<void()> run;
    std::function<bool()> enabled;  // 空なら常に有効
    // ターミナルにフォーカスがあるときも奪ってよいか。既定はシェルに渡す (Ctrl+R や F10 などを壊さない)
    bool inTerminal = false;
    // Editor / Side ならそこにフォーカスがあるときだけのキー。Other なら場所を問わない。run() と検索からの実行には影響しない
    Focus only = Focus::Other;
    Group group = Group::None;  // ≡メニューの分類
    bool hidden = false;        // true なら≡メニューと検索に出さない (同じ機能の重複など)
};

class Commands {
public:
    void add(Command c);  // 同じ id は置き換える
    void removeIf(const std::function<bool(const Command&)>& pred);
    // 有効で、場所が合うものを探す。同じキーが複数あれば、only が具体的なもの、次に先に足されたものを優先。無ければ nullptr
    const Command* match(const ui::KeyChord& chord, Focus focus) const;
    const Command* find(std::string_view id) const;
    bool run(std::string_view id) const;  // 無いか無効なら false
    const std::vector<Command>& all() const { return list_; }

private:
    std::vector<Command> list_;
};

}  // namespace app
