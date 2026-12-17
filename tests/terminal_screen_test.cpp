// 画面モデルの正解テスト (プロセスもウィンドウも使わない)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <chrono>
#include <random>
#include <string>
#include <vector>

#include "terminal/screen.h"

using namespace terminal;

namespace {
struct Fixture {
    std::string out, title;
    Screen s;
    Fixture(int rows = 5, int cols = 40)
        : s(rows, cols, {[this](std::string_view b) { out += b; }, [this](std::string t) { title = std::move(t); }}) {}
    Cell cell(int line, int col) {
        std::vector<Cell> v;
        s.readLine(line, v);
        REQUIRE(static_cast<int>(v.size()) == s.cols());
        return v[static_cast<size_t>(col)];
    }
};
int countOf(const std::string& s, const std::string& w) {
    int n = 0;
    for (size_t p = s.find(w); p != std::string::npos; p = s.find(w, p + w.size())) ++n;
    return n;
}
std::string tag(int i) { return "<" + std::to_string(i) + ">"; }
}  // namespace

TEST_CASE("文字と属性") {
    Fixture f;
    f.s.feed("\x1b[1;3;4;7;9mA\x1b[0m\x1b[4:3mB\x1b[0m\x1b[91mC\x1b[38;5;196mD\x1b[48;2;1;2;3mE\x1b[m F");
    const Cell a = f.cell(0, 0);
    CHECK(a.chars[0] == U'A');
    CHECK((a.bold && a.italic && a.reverse && a.strike));
    CHECK(a.underline == Underline::Single);
    CHECK(a.fg.kind == Color::Kind::Default);
    CHECK(a.bg.kind == Color::Kind::Default);
    CHECK(f.cell(0, 1).underline == Underline::Curly);
    CHECK(f.cell(0, 2).fg == Color{Color::Kind::Indexed, 9, 0, 0, 0});
    CHECK(f.cell(0, 3).fg == Color{Color::Kind::Indexed, 196, 0, 0, 0});
    CHECK(f.cell(0, 4).bg == Color{Color::Kind::Rgb, 0, 1, 2, 3});
    CHECK(f.s.text() == "ABCDE F");
}

TEST_CASE("文字の幅") {
    Fixture f;
    f.s.feed("日本\r\n─═█…○α⚠|\r\n😀|\r\ne\xCC\x81|");
    CHECK(f.cell(0, 0).width == 2);
    CHECK(f.cell(0, 1).width == 0);
    CHECK(f.cell(0, 1).chars[0] == 0);
    CHECK(f.cell(0, 2).chars[0] == U'本');
    for (int i = 0; i < 7; ++i) CHECK(f.cell(1, i).width == 1);  // 曖昧幅は 1 セル
    CHECK(f.cell(1, 7).chars[0] == U'|');
    CHECK(f.cell(2, 0).chars[0] == 0x1F600);
    CHECK(f.cell(2, 2).chars[0] == U'|');
    CHECK(f.cell(3, 0).chars[0] == U'e');
    CHECK(f.cell(3, 0).chars[1] == 0x301);
    CHECK(f.cell(3, 0).chars[2] == 0);
    CHECK(f.cell(3, 1).chars[0] == U'|');
}

// third_party/libvterm への小さな変更 (area-T.md の「libvterm への変更」) が入っていること
TEST_CASE("libvterm の変更: 薄い字、新しい絵文字、異体字セレクタ") {
    Fixture f;
    f.s.feed("\x1b[2mA\x1b[22mB\x1b[m\r\n\xF0\x9F\xAB\xA0|\r\n\xE2\x9D\xA4\xEF\xB8\x8F|");
    CHECK(f.cell(0, 0).dim);
    CHECK_FALSE(f.cell(0, 1).dim);
    CHECK(f.cell(1, 2).chars[0] == U'|');
    CHECK(f.cell(2, 2).chars[0] == U'|');
}

TEST_CASE("UTF-8 とエスケープが途中で切れても同じ結果") {
    const std::string src = "\x1b[31m日本\x1b[0m語😀\r\n\x1b]0;題名\x07x";
    Fixture whole, bytes;
    whole.s.feed(src);
    for (const char& c : src) bytes.s.feed({&c, 1});
    CHECK(whole.s.text() == "日本語😀\nx");
    CHECK(bytes.s.text() == whole.s.text());
    CHECK(whole.title == "題名");
    CHECK(bytes.title == "題名");
}

TEST_CASE("スクロールバックと折り返し") {
    Fixture f(5, 20);
    f.s.feed("0123456789012345678901234\r\n");  // 25 桁 → 2 行
    for (int i = 0; i < 10; ++i) f.s.feed(tag(i) + "\r\n");
    CHECK(f.s.historyLines() == 8);
    CHECK(f.s.lineCount() == 13);
    CHECK(f.s.wrapped(0));
    CHECK_FALSE(f.s.wrapped(1));
    CHECK(f.s.text().rfind("0123456789012345678901234\n<0>\n<1>", 0) == 0);
    f.s.resize(5, 40);  // 広げるとスクロールバックの折り返しも戻る
    CHECK(f.s.text().rfind("0123456789012345678901234\n<0>\n<1>", 0) == 0);
    CHECK(f.cell(0, 24).chars[0] == U'4');
    f.s.feed("\x1b[3J");
    CHECK(f.s.historyLines() == 0);
}

TEST_CASE("上限を超えたら古い行を捨てる") {
    Fixture f;
    std::string big;
    for (int i = 0; i < Screen::kMaxHistory + 500; ++i) big += tag(i) + "\r\n";
    const auto t = std::chrono::steady_clock::now();
    f.s.feed(big);
    CHECK(std::chrono::steady_clock::now() - t < std::chrono::seconds(1));
    CHECK(f.s.historyLines() == Screen::kMaxHistory);
    CHECK(f.s.droppedLines() == 500 + 1 - f.s.rows());
    CHECK(f.s.text().rfind(tag(Screen::kMaxHistory + 499)) != std::string::npos);
}

// ConPTY は大きさが変わると画面全体を左上から書き直す。戻した行を上書きされて履歴が消えないように、
// 履歴から画面へは戻さない
TEST_CASE("行数の変更で履歴が消えない・増えない") {
    Fixture f(10, 40);
    for (int i = 0; i < 30; ++i) f.s.feed(tag(i) + "\r\n");
    for (int r : {5, 12, 3, 10, 2, 20}) {
        const int before = f.s.historyLines();
        f.s.resize(r, 40);
        CHECK(f.s.historyLines() >= before);
        for (int i = 0; i < 30; ++i) CHECK_MESSAGE(countOf(f.s.text(), tag(i)) == 1, "rows=", r, " ", tag(i));
    }
}

TEST_CASE("桁を縮めたとき、画面からあふれる行は履歴に残る") {
    Fixture f(6, 40);
    const std::string x30(30, 'x');
    for (int i = 0; i < 5; ++i) f.s.feed(tag(i) + x30 + "\r\n");
    f.s.resize(6, 20);
    // ConPTY の書き直しと同じものを流す: 33 桁の行が 2 行ずつになり、下の 6 行だけが見える
    f.s.feed("\x1b[H" + std::string(13, 'x') + "\x1b[K\r\n" + tag(3) + x30 + "\x1b[K\r\n" + tag(4) + x30 +
             "\x1b[K\r\n\x1b[K");
    const std::string t = f.s.text();
    for (int i = 0; i < 5; ++i) CHECK_MESSAGE(countOf(t, tag(i)) == 1, tag(i));
}

TEST_CASE("小さすぎる大きさと、乱暴なリサイズで壊れない") {
    Fixture tiny(1, 1);
    CHECK(tiny.s.rows() == Screen::kMinRows);
    CHECK(tiny.s.cols() == Screen::kMinCols);
    std::mt19937 r(1);
    auto below = [&r](unsigned n) { return static_cast<int>(r() % n); };
    for (int n = 0; n < 300; ++n) {
        const int rows = below(12), cols = below(60);
        Fixture f(rows, cols);
        for (int k = 0; k < 30; ++k) {
            std::string t;
            for (int q = below(40); q > 0; --q) {
                const std::string a = std::to_string(1 + below(12)), b = std::to_string(1 + below(60));
                switch (below(10)) {
                    case 0: t += "\r\n"; break;
                    case 1: t += "日"; break;
                    case 2: t += "\x1b[" + a + ";" + b + "H"; break;
                    case 3: t += below(2) ? "\x1b[?1049h" : "\x1b[?1049l"; break;
                    case 4: t += "\x1b[" + a + ";" + b + "r"; break;
                    case 5: t += "か\xE3\x82\x99"; break;
                    default: t += static_cast<char>('a' + below(26));
                }
            }
            f.s.feed(t);
            if (below(2)) {
                const int nr = below(12), nc = below(60);
                f.s.resize(nr, nc);
            }
            const Cursor c = f.s.cursor();
            REQUIRE((c.row >= 0 && c.row < f.s.rows() && c.col >= 0 && c.col < f.s.cols()));
            std::vector<Cell> v;
            for (int i = 0; i < f.s.lineCount(); ++i) {
                f.s.readLine(i, v);
                REQUIRE(static_cast<int>(v.size()) == f.s.cols());
            }
        }
    }
}

TEST_CASE("代替画面とカーソルとモード") {
    Fixture f;
    f.s.feed("main\x1b[?1049h\x1b[Halt\x1b[5 q\x1b[?1002h\x1b[?1006h");
    CHECK(f.s.altScreen());
    CHECK(f.s.text().find("alt") != std::string::npos);
    CHECK(f.s.cursor().shape == CursorShape::Bar);
    CHECK(f.s.cursor().blink);
    CHECK(f.s.mouseMode() == MouseMode::Drag);
    f.s.feed("\x1b[?1002l\x1b[?1049l\x1b[4 q\x1b[?25l");
    CHECK_FALSE(f.s.altScreen());
    CHECK(f.s.text() == "main");
    CHECK(f.s.cursor().shape == CursorShape::Underline);
    CHECK_FALSE(f.s.cursor().visible);
    CHECK(f.s.mouseMode() == MouseMode::None);
}

TEST_CASE("プログラムへ返すもの") {
    Fixture f;
    f.s.feed("ab\x1b[6n");
    CHECK(f.out == "\x1b[1;3R");
    f.out.clear();
    f.s.paste("a\r\nb\nc\x1b[201~\td");
    CHECK(f.out == "a\rb\rc[201~\td");
    f.out.clear();
    f.s.feed("\x1b[?2004h");
    f.s.paste("日本\n");
    CHECK(f.out == "\x1b[200~日本\r\x1b[201~");
    f.out.clear();
    f.s.mouse(MouseButton::Left, true, 1, 2, false, false, false);
    f.s.mouse(MouseButton::Left, false, 1, 2, false, false, false);
    CHECK(f.out.empty());  // 報告を頼まれていない
    f.s.feed("\x1b[?1000h\x1b[?1006h");
    f.s.mouse(MouseButton::Left, true, 1, 2, false, false, false);
    f.s.mouse(MouseButton::Left, false, 1, 2, false, false, false);
    f.s.mouse(MouseButton::WheelUp, true, 1, 2, false, false, false);
    CHECK(f.out == "\x1b[<0;3;2M\x1b[<0;3;2m\x1b[<64;3;2M");
    f.out.clear();
    f.s.focus(true);
    CHECK(f.out.empty());
    f.s.feed("\x1b[?1004h");
    f.s.focus(true);
    f.s.focus(false);
    CHECK(f.out == "\x1b[I\x1b[O");
}

TEST_CASE("変わった行だけを知らせる") {
    Fixture f;
    f.s.takeDirty();
    Screen::Dirty d = f.s.takeDirty();
    CHECK(d.first == d.last);
    f.s.feed("\x1b[3;1Hx");
    d = f.s.takeDirty();
    CHECK(d.first == 2);
    CHECK(d.last == 3);
    f.s.feed("\x1b[5;1H\n");
    d = f.s.takeDirty();
    CHECK(d.first == 0);
    CHECK(d.last == 5);
}

TEST_CASE("選択の文字列と単語") {
    Fixture f(5, 20);
    f.s.feed("foo bar.cpp 日本語\r\n01234567890123456789ABC\r\nend");
    CHECK(f.s.text({0, 4}, {0, 11}) == "bar.cpp");
    CHECK(f.s.text({0, 12}, {0, 16}) == "日本");
    CHECK(f.s.text({0, 4}, {1, 2}) == "bar.cpp 日本語\n01");
    CHECK(f.s.text({1, 18}, {3, 3}) == "89ABC\nend");  // 折り返しはつなぐ
    CHECK(f.s.wordStart({0, 6}) == TextPos{0, 4});
    CHECK(f.s.wordEnd({0, 6}) == TextPos{0, 11});
}

TEST_CASE("消去と次のプログラムの準備") {
    Fixture f(5, 40);
    for (int i = 0; i < 9; ++i) f.s.feed(tag(i) + "\r\n");
    f.s.feed("prompt>");
    const Cursor c = f.s.cursor();
    f.s.clear();
    CHECK(f.s.historyLines() == 0);
    CHECK(f.s.cursor().row == c.row);
    CHECK(f.s.cursor().col == c.col);
    std::string t = f.s.text();
    CHECK(t.find('<') == std::string::npos);
    CHECK(t.find("prompt>") != std::string::npos);

    // 新しい ConPTY は最初に画面を消すので、その前に履歴へ送る
    f.s.feed("\x1b[?1049h\x1b[?1000h\x1b[?2004h\x1b[?25l\x1b[31m");
    f.s.startSession();
    CHECK_FALSE(f.s.altScreen());
    CHECK(f.s.mouseMode() == MouseMode::None);
    CHECK(f.s.cursor().visible);
    CHECK(f.s.cursor().row == 0);
    CHECK(f.s.cursor().col == 0);
    f.s.feed("\x1b[2J\x1b[m\x1b[Hnew");
    t = f.s.text();
    CHECK(countOf(t, "prompt>") == 1);
    CHECK(t.find("new") > t.find("prompt>"));
    f.out.clear();
    f.s.paste("a");
    CHECK(f.out == "a");
    Fixture empty;
    empty.s.startSession();
    CHECK(empty.s.historyLines() == 0);  // 空の画面からは空行を送らない
}

TEST_CASE("path:line:col の検出") {
    auto at = [](std::string_view s, std::string_view in) { return findFileLink(s, s.find(in)); };
    auto l = at("src/a.cpp:12:3: error", "a.cpp");
    REQUIRE(l);
    CHECK(l->path == "src/a.cpp");
    CHECK(l->line == 12);
    CHECK(l->col == 3);
    CHECK(l->begin == 0);
    CHECK(l->end == 14);
    l = at("S:\\日本 語\\x.cpp(34): error C2065", "x.cpp");  // 行頭の絶対パスは空白を含んでよい
    REQUIRE(l);
    CHECK(l->path == "S:\\日本 語\\x.cpp");
    CHECK(l->line == 34);
    CHECK(l->col == 1);
    l = at("S:\\p\\x.cpp(34,7): warning", "x.cpp");
    REQUIRE(l);
    CHECK(l->col == 7);
    l = at("  at S:/p/b.js:5", "b.js");
    REQUIRE(l);
    CHECK(l->path == "S:/p/b.js");
    CHECK(l->line == 5);
    l = at("\"./q.h:9:1\" と書く", "q.h");
    REQUIRE(l);
    CHECK(l->path == "./q.h");
    CHECK_FALSE(at("http://localhost:8080/", "local"));
    CHECK_FALSE(at("12:34:56 done", "34"));
    CHECK_FALSE(at("src/a.cpp:12 done", "done"));
    CHECK_FALSE(at("src/a.cpp error", "a.cpp"));
    CHECK_FALSE(findFileLink("", 0));
    CHECK_FALSE(findFileLink("a.cpp:1", 99));
}

TEST_CASE("行番号のないパスの候補") {
    auto at = [](std::string_view s, std::string_view in) { return findBarePath(s, s.find(in)); };
    auto l = at("細かい値は docs/DECISIONS.md と docs/MORNING.md に書き", "DECISIONS");
    REQUIRE(l);
    CHECK(l->path == "docs/DECISIONS.md");
    CHECK(l->line == 1);
    l = at("インストーラー（S:\\Documents\\dist\\Setup-0.1.2.exe）はすでにあり", "dist");
    REQUIRE(l);
    CHECK(l->path == "S:\\Documents\\dist\\Setup-0.1.2.exe");
    l = at("see `src/app/a.cpp`, then", "a.cpp");
    REQUIRE(l);
    CHECK(l->path == "src/app/a.cpp");
    l = at("編集は src/a.cpp。", "a.cpp");
    REQUIRE(l);
    CHECK(l->path == "src/a.cpp");
    l = at("M src/app/main_window.cpp", "main_window");
    REQUIRE(l);
    CHECK(l->path == "src/app/main_window.cpp");
    CHECK(l->begin == 2);
    CHECK(l->end == 25);
    l = findBarePath("ファイルdocs/a.mdを開く", std::string_view("ファイルdocs/a.mdを開く").find("docs"), true);
    REQUIRE(l);
    CHECK(l->path == "docs/a.md");
    l = at("proj 日本/src/main.cpp を開く", "日本");
    REQUIRE(l);
    CHECK(l->path == "日本/src/main.cpp");
    CHECK_FALSE(at("ただの 言葉 です", "言葉"));
    CHECK_FALSE(at("https://example.com/a.html", "example"));
    CHECK_FALSE(at("src/app/ のフォルダ", "app"));
    CHECK_FALSE(at("a.cpp と b.cpp", "と"));
    CHECK_FALSE(findBarePath("", 0));
}

TEST_CASE("URL の検出") {
    auto at = [](std::string_view s, std::string_view in) { return findUrlLink(s, s.find(in)); };

    auto u = at("Listening on http://localhost:8000/app ready", "localhost");
    REQUIRE(u);
    CHECK(u->url == "http://localhost:8000/app");
    CHECK(u->begin == 13);
    CHECK(u->end == 38);

    u = at("  http://127.0.0.1:3000/index.html?a=1 ", "127.0.0.1");
    REQUIRE(u);
    CHECK(u->url == "http://127.0.0.1:3000/index.html?a=1");

    u = at("IPv6: http://[::1]:5173/path", "[::1]");
    REQUIRE(u);
    CHECK(u->url == "http://[::1]:5173/path");

    // 0.0.0.0 は localhost に替える
    u = at("Serving at http://0.0.0.0:8080/test.html", "0.0.0.0");
    REQUIRE(u);
    CHECK(u->url == "http://localhost:8080/test.html");
    CHECK(u->begin == 11);
    CHECK(u->end == 40);

    u = at("See (https://en.cppreference.com/w/cpp/container/vector).", "cppreference");
    REQUIRE(u);
    CHECK(u->url == "https://en.cppreference.com/w/cpp/container/vector");

    // 対応する括弧は残す
    u = at("wiki https://en.wikipedia.org/wiki/C_(programming_language).", "wikipedia");
    REQUIRE(u);
    CHECK(u->url == "https://en.wikipedia.org/wiki/C_(programming_language)");

    CHECK_FALSE(at("ftp://example.com/a", "example"));
    CHECK_FALSE(at("file:///C:/a.html", "file"));
    CHECK_FALSE(at("http:// empty", "http"));
    CHECK_FALSE(at("http://localhost:8000 done", "done"));
    CHECK_FALSE(findUrlLink("", 0));
    CHECK_FALSE(findUrlLink("http://localhost:8000", 99));
}

TEST_CASE("bracketed paste の状態") {
    Fixture f;
    CHECK_FALSE(f.s.bracketedPaste());
    f.s.feed("\x1b[?2004h");
    CHECK(f.s.bracketedPaste());
    CHECK(f.out.empty());  // 問い合わせても出力コールバックへ漏れない
    f.s.feed("\x1b[?2004l");
    CHECK_FALSE(f.s.bracketedPaste());

    f.s.feed("\x1b[?1004;2004h");
    CHECK(f.s.bracketedPaste());
    f.s.feed("\x1b[?1004;2004l");
    CHECK_FALSE(f.s.bracketedPaste());

    const std::string enable = "\x1b[?2004h";
    for (const char& c : enable) f.s.feed({&c, 1});
    CHECK(f.s.bracketedPaste());

    f.s.feed("\x1b" "c");  // RIS
    CHECK_FALSE(f.s.bracketedPaste());

    f.s.feed("\x1b[?2004h");
    CHECK(f.s.bracketedPaste());
    f.s.startSession();
    CHECK_FALSE(f.s.bracketedPaste());
}

TEST_CASE("キーの符号化") {
    CHECK(encodeKey(0x0D, 28, u'\r', 0x10) == "\x1b[13;28;13;1;16;1_\x1b[13;28;13;0;16;1_");
    CHECK(encodeKey(0x26, 72, 0, 0x100) == "\x1b[38;72;0;1;256;1_\x1b[38;72;0;0;256;1_");

    // Shift+Enter: bracketed paste が有効なときだけ Alt+Enter 相当に直す
    CHECK(encodeTerminalKey(0x0D, 28, u'\r', 0x10, false) == encodeKey(0x0D, 28, u'\r', 0x10));
    CHECK(encodeTerminalKey(0x0D, 28, u'\r', 0x10, true) == encodeKey(0x0D, 28, u'\r', 0x02));
    CHECK(encodeTerminalKey(0x0D, 28, u'\r', 0x110, true) == encodeKey(0x0D, 28, u'\r', 0x102));

    // それ以外の Enter や他のキーは変えない
    CHECK(encodeTerminalKey(0x0D, 28, u'\r', 0x00, true) == encodeKey(0x0D, 28, u'\r', 0x00));
    CHECK(encodeTerminalKey(0x0D, 28, u'\r', 0x02, true) == encodeKey(0x0D, 28, u'\r', 0x02));
    CHECK(encodeTerminalKey(0x0D, 28, u'\r', 0x08, true) == encodeKey(0x0D, 28, u'\r', 0x08));
    CHECK(encodeTerminalKey(0x0D, 28, u'\r', 0x18, true) == encodeKey(0x0D, 28, u'\r', 0x18));
    CHECK(encodeTerminalKey(0x0D, 28, u'\r', 0x12, true) == encodeKey(0x0D, 28, u'\r', 0x12));
    CHECK(encodeTerminalKey(0x09, 15, u'\t', 0x10, true) == encodeKey(0x09, 15, u'\t', 0x10));
}

TEST_CASE("貼り付けの判定とパス整形") {
    // 文字があれば常に Text
    CHECK(choosePasteAction({true, false, false}, false) == PasteAction::Text);
    CHECK(choosePasteAction({true, true, true}, false) == PasteAction::Text);
    CHECK(choosePasteAction({true, true, true}, true) == PasteAction::Text);

    // 文字がなく画像があるとき: bracketed paste が有効なら Alt+V、無効なら何もしない
    CHECK(choosePasteAction({false, true, false}, true) == PasteAction::ImageKey);
    CHECK(choosePasteAction({false, true, false}, false) == PasteAction::None);

    // 文字がなくファイルがあるとき: パスを貼る
    CHECK(choosePasteAction({false, false, true}, false) == PasteAction::FilePaths);
    CHECK(choosePasteAction({false, false, true}, true) == PasteAction::FilePaths);

    // 画像とファイルが両方あるとき: bracketed paste 有効なら画像、無効ならファイル
    CHECK(choosePasteAction({false, true, true}, true) == PasteAction::ImageKey);
    CHECK(choosePasteAction({false, true, true}, false) == PasteAction::FilePaths);

    // 何もない
    CHECK(choosePasteAction({false, false, false}, false) == PasteAction::None);
    CHECK(choosePasteAction({false, false, false}, true) == PasteAction::None);

    // パス整形
    CHECK(formatDropPaths({}).empty());
    CHECK(formatDropPaths({""}).empty());
    CHECK(formatDropPaths({"C:\\a\\b.cpp"}) == "C:\\a\\b.cpp");
    CHECK(formatDropPaths({"C:\\my dir\\b.cpp"}) == "\"C:\\my dir\\b.cpp\"");
    CHECK(formatDropPaths({"C:\\a.cpp", "C:\\my dir\\b.cpp", "C:\\c.h"}) ==
          "C:\\a.cpp \"C:\\my dir\\b.cpp\" C:\\c.h");
}
