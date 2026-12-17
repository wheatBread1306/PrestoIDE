// 補完の 1 回分: いつ頼み、どう絞り、確定でどう書き換えるか
#pragma once
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "app/code_hosts.h"
#include "app/completion_popup.h"

namespace app {

// 編集の文字列は \n で届くので、その文書の改行に合わせる
std::vector<lsp::TextEdit> withEol(std::vector<lsp::TextEdit> edits, editor::Eol eol);

class CompletionSession {
public:
    CompletionSession(Shell& shell, CodeHosts& hosts);

    void begin(char trigger);  // 今のカーソルの位置で頼む
    void typed(unsigned ch);
    void caretMoved();
    void scrolled();
    void close();
    void warm();  // 解析が済んだ文書で、よく使う候補を先に取っておく
    void forget(const editor::Document* d) {  // 閉じた
        std::erase_if(remembered_, [d](const Remembered& r) { return r.document == d; });
        warmed_.erase(d);
    }
    bool key(const ui::KeyChord& k);  // 使ったら true
    bool visible() const { return popup_ && popup_->visible(); }
    bool above() const { return above_; }  // 行の上に出している
    json::Value testState() const;         // 出ていなければ Null

    ui::Signal<> placed;  // 出した、または動かした

private:
    void request(char trigger);
    void received(lsp::CompletionList list, lsp::Pos at);
    void use(lsp::CompletionList list, int requestedCol);
    void useRemembered();  // 同じ "std::" などの前回の候補を、応答を待たずに出す
    void remember(const editor::Document* d, const std::string& scope, lsp::CompletionList list, bool whole);
    static std::string scopeBefore(const std::string& line, int end);
    void refresh();  // 今のカーソルで絞り直す。範囲を外れていたら閉じる
    bool needsMore() const;
    void accept();
    std::string lineText() const;

    Shell& shell_;
    CodeHosts& hosts_;
    std::unique_ptr<CompletionPopup> popup_;  // 初めて出すときに作る
    editor::Document* document_ = nullptr;    // nullptr なら始まっていない
    int line_ = 0, start_ = 0;                // 置き換える語の始まり
    int requestCol_ = 0;                      // items_ を頼んだときのカーソル
    int lastCol_ = -1;
    int sequence_ = 0;                        // 前の回の応答を捨てる
    bool inFlight_ = false, again_ = false;   // 応答を待っている。その間に打ったので、届いたら頼み直す
    bool include_ = false;                    // #include の中では . と - も名前の続き
    bool above_ = false;
    lsp::CompletionList list_;
    std::string prefix_;

    struct Remembered {
        const editor::Document* document;
        std::string scope;  // "std::chrono::"
        std::string head;   // 文書の先頭 (additional が触る行まで)。変わっていたら #include を足す位置が違う
        lsp::CompletionList list;
    };
    std::vector<Remembered> remembered_;  // 新しい順
    std::set<const editor::Document*> warmed_;
    std::chrono::steady_clock::time_point began_;  // テスト用: 始めた時刻
    double firstMs_ = -1, serverMs_ = -1;   // テスト用: 最初に出るまで、clangd の応答まで
};

}  // namespace app
