// parseMsvcListing の正解。data/engine/sample.asm は sample.cpp を実際の Release オプションでコンパイルした /FAsu 出力
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>

#include "asm/asm_view.h"

namespace fs = std::filesystem;
using asmview::Line;
using Lines = std::vector<Line>;

namespace {

// 採取したときのパス。実際の場所とは無関係 (文字列としてだけ比べる)
const fs::path kDir = L"S:\\Documents\\Projects\\cpp-editor\\build-mid-e\\asm2";

std::string load(const char* name) {
    std::ifstream in(fs::path(TEST_DATA_DIR) / "engine" / name, std::ios::binary);
    REQUIRE(in.good());
    return {std::istreambuf_iterator<char>(in), {}};
}

bool has(const std::string& s, std::string_view part) { return s.find(part) != std::string::npos; }

// 見出しが head で始まる関数の、見出しを除いた中身
Lines body(const Lines& all, std::string_view head) {
    auto it = std::find_if(all.begin(), all.end(), [&](const Line& l) { return l.isFunction && l.text.starts_with(head); });
    REQUIRE_MESSAGE(it != all.end(), std::string(head));
    auto end = std::find_if(it + 1, all.end(), [](const Line& l) { return l.isFunction; });
    return Lines(it + 1, end);
}

const Line* findLine(const Lines& ls, std::string_view part) {
    auto it = std::find_if(ls.begin(), ls.end(), [&](const Line& l) { return has(l.text, part); });
    return it == ls.end() ? nullptr : &*it;
}

}  // namespace

TEST_CASE("自分のソースに対応する関数だけが、読める名前で並ぶ") {
    const auto lines = asmview::parseMsvcListing(load("sample.asm"), kDir / L"sample.cpp");
    std::vector<std::string> heads;
    for (const auto& l : lines)
        if (l.isFunction) heads.push_back(l.text);
    REQUIRE(heads.size() == 8);
    CHECK(heads[0].starts_with("demo::helper(int)"));
    CHECK(heads[1].starts_with("demo::len2("));
    CHECK(heads[2].starts_with("useHeader(int)"));
    CHECK(heads[3].starts_with("kTable(double)"));
    CHECK(heads[4].starts_with("日本語の関数"));  // UnDecorateSymbolName では戻せないので、リストのコメントの名前を使う
    CHECK(heads[5].starts_with("pick(int)"));
    CHECK(heads[6].starts_with("total("));
    CHECK(heads[7].starts_with("demo::sumAll<int>("));
}

TEST_CASE("命令とソースの行が対応する") {
    const auto lines = asmview::parseMsvcListing(load("sample.asm"), kDir / L"sample.cpp");
    const auto k = body(lines, "kTable");
    REQUIRE(k.size() == 3);
    CHECK(has(k[0].text, "mulsd"));
    CHECK(has(k[2].text, "ret"));
    for (const auto& l : k) CHECK(l.sourceLine == 26);

    const auto p = body(lines, "pick");
    const Line* c30 = findLine(p, "ecx, 30");
    REQUIRE(c30);
    CHECK(c30->sourceLine == 36);
    // 「; 41」「; 42」と続くまとまりは、最後の行に対応させる
    const Line* pop = findLine(p, "pop");
    REQUIRE(pop);
    CHECK(pop->sourceLine == 42);
}

TEST_CASE("他のファイルからインライン展開された命令は 0") {
    const auto lines = asmview::parseMsvcListing(load("sample.asm"), kDir / L"sample.cpp");
    const auto u = body(lines, "useHeader");
    const Line* imul = findLine(u, "imul");
    REQUIRE(imul);
    CHECK(imul->sourceLine == 10);  // demo::helper
    const Line* cmp = findLine(u, "cmp");
    REQUIRE(cmp);
    CHECK(cmp->sourceLine == 0);  // util.h の for
    const Line* ret = findLine(u, "ret");
    REQUIRE(ret);
    CHECK(ret->sourceLine == 24);
}

TEST_CASE("ヘッダを表示中なら、ヘッダの側に対応する") {
    const auto lines = asmview::parseMsvcListing(load("sample.asm"), kDir / L"UTIL.h");  // 大文字小文字は区別しない
    const auto f = body(lines, "addFromHeader(int,int)");
    CHECK(std::any_of(f.begin(), f.end(), [](const Line& l) { return l.sourceLine == 4; }));
    const auto u = body(lines, "useHeader");
    const Line* imul = findLine(u, "imul");
    REQUIRE(imul);
    CHECK(imul->sourceLine == 0);
    // ヘッダの行を 1 つも含まない関数は出さない
    CHECK(std::none_of(lines.begin(), lines.end(), [](const Line& l) { return l.isFunction && l.text.starts_with("kTable"); }));
}

TEST_CASE("余計なものを出さない") {
    const auto lines = asmview::parseMsvcListing(load("sample.asm"), kDir / L"sample.cpp");
    for (const auto& l : lines) {
        CAPTURE(l.text);
        CHECK(!l.text.empty());
        CHECK(!has(l.text, "\t"));
        CHECK(!has(l.text, ";"));
        CHECK(!has(l.text, "\r"));
        CHECK(!has(l.text, "@@"));  // 修飾されたままの名前
        for (auto w : {"PROC", "ENDP", "SEGMENT", "ENDS", "COMDAT", "npad", "PUBLIC", " DD ", " DB ", "ORG ", "INCLUDELIB"})
            CHECK(!has(l.text, w));
    }
    // 参照されないラベルは消し、飛び先とジャンプ表の飛び先は残す
    const auto p = body(lines, "pick");
    CHECK(findLine(p, "$LN15") == nullptr);
    const Line* label = findLine(p, "$LN4@pick:");
    REQUIRE(label);
    const auto t = body(lines, "total");
    CHECK(findLine(t, "$LL6@total:"));
    // 呼び出し先はデマングル済み
    const auto j = body(lines, "日本語の関数");
    const Line* call = findLine(j, "call");
    REQUIRE(call);
    CHECK(has(call->text, "external(int)"));
}

TEST_CASE("壊れた入力でも落ちない") {
    CHECK(asmview::parseMsvcListing("", kDir / L"sample.cpp").empty());
    const auto s = load("sample.asm");
    for (size_t n = 0; n < s.size(); n += 997) asmview::parseMsvcListing(std::string_view(s).substr(0, n), kDir / L"sample.cpp");
}
