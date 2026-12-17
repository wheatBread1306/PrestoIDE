// デバッグの画面で使う、文字列の小さな処理
#pragma once
#include <windows.h>

#include <string>

namespace app {

// line の [from, to) の語を、止まっているときに評価してよい式にする。a.b や p->x は前の名前までつなげる。
// 式にならないもの (数、f(x).y の途中など) は空
std::string expressionAt(const std::string& line, int from, int to);

// "int __cdecl ns::total(class std::vector<int> const &)" → "ns::total"。一覧で名前が隠れないように
std::string shortName(const std::string& function);

// 長すぎれば、文字の途中を避けて切る
std::string shorten(const std::string& s, size_t bytes);
// それを 1 行に収める
std::string oneLine(const std::string& s, size_t bytes);

// "error: <user expression 1>:1:1: use of …\n 1 | …" → "use of …"
std::string evaluationError(const std::string& error);

// デバッガ自身の Python が標準エラーに書く、害のないエラー (割り込みの行き違い) を除く。対象の標準エラーと同じ管で届くため
class AdapterNoise {
public:
    std::string feed(const std::string& text);  // 出してよい分
    std::string flush();                        // 抱えている残り

private:
    std::string held_;
};

void copyText(HWND owner, const std::string& utf8);  // クリップボードへ

}  // namespace app
