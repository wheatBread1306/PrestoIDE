// 生成したときのソースの行と、その後に編集された今の行の対応。
// アセンブリは保存した内容のものなので、未保存の変更がある間も正しい行を指すために使う
#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace app {

class LineTrack {
public:
    void reset(std::string text);       // この内容でコンパイルする
    void update(std::string_view now);  // 編集された
    int lineCount() const { return static_cast<int>(origin_.size()); }
    int origin(int line) const;   // 今の行 (0 始まり) → 生成時の行 (1 始まり)。後から足した行は 0
    int nearest(int line) const;  // 同じ。足した行なら、後ろ、無ければ前の近い行で答える
    int current(int origin) const;  // 生成時の行 (1 始まり) → 今の行 (0 始まり)。消えた行は -1

private:
    std::string_view originalLine(int origin) const;
    std::string base_;            // reset の内容と、その各行の始まり
    std::vector<size_t> starts_;
    std::string text_;            // 今の内容
    std::vector<int> origin_;
};

}  // namespace app
