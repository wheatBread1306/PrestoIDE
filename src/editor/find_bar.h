// 編集の右上に重ねる検索と置換。一致の色づけ、件数、選択の移動まで受け持つ
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "ui/controls.h"

namespace editor {

class FindBar : public ui::Widget {
public:
    struct Host {
        HWND sci = nullptr;
        std::function<void(bool)> batch;                  // true で始め、false で終わり (changed をまとめる)
        std::function<void()> close;                      // 閉じて編集へ戻る
        std::function<void(long long, long long)> reveal; // 選択して見せる
        std::function<void()> activated;                  // フォーカスかクリックされた
        std::function<void()> beforeHighlight;            // 同じ文書の別グループの検索結果を空にする
    };
    FindBar(HWND parent, Host host);

    void open(bool replace);  // 選択 (1 行) があれば初期値にして、入力欄へフォーカス
    void closed();            // 色を消す
    void clearMatches();      // 他グループが検索を描いたときに自分の件数表示だけ空にする
    void step(int direction);  // 次 (1) / 前 (-1)。閉じていても前回の語で動く
    void documentChanged(bool switched);
    bool canStep() const { return !query_.empty(); }
    int count() const { return static_cast<int>(matches_.size()); }
    float preferredHeight() const { return replace_ ? 74.0f : 38.0f; }

protected:
    void paint(ui::Canvas& c) override;
    void layout() override;
    void mouse(const ui::MouseEvent& e) override;
    void onTimer(UINT_PTR id) override;

private:
    struct Match {
        long long start, end;
    };
    struct Button {
        ui::Rect rect;
        int id;
        std::string text, tip;
        ui::Icon icon = ui::Icon::None;
        bool on = false;
    };
    void search(bool jump);
    void recount();
    void highlight();
    void replaceOne();
    void replaceAll();
    void press(int id);
    bool inputKey(const ui::KeyChord& k, bool replaceBox);
    int flags() const;
    std::vector<Button> buttons() const;
    int hit(float x, float y) const;

    Host host_;
    ui::TextBox find_, with_;
    bool replace_ = false, case_ = false, word_ = false, regex_ = false, invalid_ = false, truncated_ = false;
    bool ownsHighlight_ = false;
    std::string query_;
    std::vector<Match> matches_;
    int current_ = -1;
    long long origin_ = 0;  // 打ち始めたときの位置。打つたびにここから探し直す
    int hover_ = 0;
};

}  // namespace editor
