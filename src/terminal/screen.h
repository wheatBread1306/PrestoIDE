// 画面の中身 (libvterm + スクロールバック)。ウィンドウもプロセスも知らない。1 つのスレッドだけで使う。private
// libvterm の型は外に出さない (vterm.h は windows.h の small マクロとぶつかるので screen.cpp だけが読む)
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace terminal {

struct Color {
    enum class Kind : uint8_t { Default, Indexed, Rgb };
    Kind kind = Kind::Default;
    uint8_t index = 0;          // Indexed: 0..255
    uint8_t r = 0, g = 0, b = 0;  // Rgb
    bool operator==(const Color&) const = default;
};

enum class Underline : uint8_t { None, Single, Double, Curly };

struct Cell {
    std::array<char32_t, 6> chars{};  // [0] が 0 なら空白。2 文字目以降は結合文字。6 個に満たなければ 0 で終わる
    uint8_t width = 1;                // 1 か 2。全角の右半分は 0 (chars も 0。描かずに飛ばす)
    Color fg, bg;                     // reverse は入れ替えずに、そのまま渡す
    bool bold = false, dim = false, italic = false, reverse = false, conceal = false, strike = false;
    Underline underline = Underline::None;
    bool operator==(const Cell&) const = default;
};

enum class CursorShape : uint8_t { Block, Underline, Bar };
struct Cursor {
    int row = 0, col = 0;  // row は画面の中の行 (0 始まり)
    bool visible = true, blink = true;
    CursorShape shape = CursorShape::Block;
};

enum class MouseMode : uint8_t { None, Click, Drag, Move };
// ホイールは WheelUp / WheelDown を pressed = true で送る
enum class MouseButton : uint8_t { Left = 1, Middle = 2, Right = 3, WheelUp = 4, WheelDown = 5 };

// 行番号 (line): 0 が残っているスクロールバックの先頭。historyLines() が画面の最上行。最後は lineCount()-1
struct TextPos {
    int line = 0, col = 0;
    auto operator<=>(const TextPos&) const = default;
};

class Screen {
public:
    static constexpr int kMinRows = 2, kMinCols = 20;  // これより小さいと libvterm が壊れる (area-T.md)
    static constexpr int kMaxHistory = 10000;

    struct Hooks {
        std::function<void(std::string_view)> output;  // プログラムへ返すバイト列 (問い合わせへの返事、マウス、フォーカス)
        std::function<void(std::string)> title;        // UTF-8
    };

    Screen(int rows, int cols, Hooks hooks);
    ~Screen();
    Screen(const Screen&) = delete;
    Screen& operator=(const Screen&) = delete;

    void feed(std::string_view bytes);
    void resize(int rows, int cols);  // 最小値に丸める。桁が変わればスクロールバックも折り返し直す

    int rows() const;
    int cols() const;
    int historyLines() const;
    int lineCount() const;         // historyLines() + rows()
    int64_t droppedLines() const;  // 上限を超えて捨てた行の合計。選択範囲をずらすのに使う

    void readLine(int line, std::vector<Cell>& out) const;  // out は必ず cols() 個になる
    bool wrapped(int line) const;                           // 次の行へ折り返して続いているか

    Cursor cursor() const;
    bool altScreen() const;
    bool reverseVideo() const;  // DECSCNM。Cell::reverse には反映済みなので、余白の色にだけ使う
    bool bracketedPaste() const;
    MouseMode mouseMode() const;

    // 前回の takeDirty() から変わった画面の行 [first, last)。スクロールしたら全部。変わっていなければ first == last
    struct Dirty {
        int first = 0, last = 0;
    };
    Dirty takeDirty();  // カーソルの移動は含めない (描く側が前回の位置と比べる)

    // 以下は hooks.output に出る
    void paste(std::string_view utf8);  // 改行を \r にし、ESC などの制御文字を除き、必要なら bracketed paste で囲む
    void mouse(MouseButton b, bool pressed, int row, int col, bool shift, bool ctrl, bool alt);
    void mouseMove(int row, int col, bool shift, bool ctrl, bool alt);
    void focus(bool in);

    void clear();        // スクロールバックと、カーソル行より上を消す。カーソルは動かさない
    void startSession();  // 今の画面をスクロールバックへ送り、モードを初期状態に戻す。次のプログラムを始める直前に呼ぶ

    std::string text() const;                       // 全文。折り返しはつなぎ、行末の空白と末尾の空行は落とす。改行は \n
    std::string text(TextPos from, TextPos to) const;  // [from, to)。同じ規則
    TextPos wordStart(TextPos p) const;             // ダブルクリック用。空白と ()[]{}<>"'`,;| で区切る
    TextPos wordEnd(TextPos p) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct FileLink {
    std::string path;       // 書かれていたまま (UTF-8)
    int line = 1, col = 1;  // 書かれていなければ 1
    size_t begin = 0, end = 0;  // text の中の範囲 (バイト)。下線を引くのに使う
};
// text (1 つの論理行) の at バイト目を含む "path:line[:col]" "path(line[,col])" を探す。ファイルの有無は見ない。
// 行番号のないもの、URL、at が範囲の外のものは nullopt
std::optional<FileLink> findFileLink(std::string_view text, size_t at);
// 行番号のないパス ("docs/a.md" "S:\\x\\y.txt") の候補。at を含む、空白・括弧・句読点 (全角を含む) で区切られた語で、
// "." か区切りを含むもの。asciiOnly なら日本語などとの境目でも切る ("ファイルdocs/a.mdを")。
// ファイルの有無は見ないので、使う側が確かめる。line, col は 1
std::optional<FileLink> findBarePath(std::string_view text, size_t at, bool asciiOnly = false);

struct UrlLink {
    std::string url;            // 正規化済み (0.0.0.0 は localhost に置換)
    size_t begin = 0, end = 0;  // text の中の範囲 (バイト)。下線を引くのに使う
};
// text (1 つの論理行) の at バイト目を含む http:// または https:// の URL を探す
std::optional<UrlLink> findUrlLink(std::string_view text, size_t at);

// キーを ConPTY の win32-input-mode の形 (ESC [ Vk;Sc;Uc;Kd;Cs;Rc _) の「押す・離す」にする。
// controlState は KEY_EVENT_RECORD の dwControlKeyState。unicode は 0 でもよい
std::string encodeKey(unsigned vk, unsigned scan, char16_t unicode, unsigned controlState);

// bracketedPaste が有効なときの Shift+Enter は、ConPTY が Shift を落とすため Alt+Enter 相当 (中に ESC CR) で送る。
// それ以外は encodeKey と同じ
std::string encodeTerminalKey(unsigned vk, unsigned scan, char16_t unicode, unsigned controlState, bool bracketedPaste);

struct ClipboardFormats {
    bool text = false;   // CF_UNICODETEXT
    bool image = false;  // CF_DIB / CF_DIBV5 / CF_BITMAP / "PNG"
    bool files = false;  // CF_HDROP
};

enum class PasteAction : uint8_t { None, Text, ImageKey, FilePaths };

// クリップボードにある形式と bracketed paste の状態から、貼り付け時の動作を決める
PasteAction choosePasteAction(ClipboardFormats formats, bool bracketedPaste);

// CF_HDROP のパス一覧を貼り付け用の 1 行にする。空白を含むパスは二重引用符で囲み、複数は空白区切り
std::string formatDropPaths(const std::vector<std::string>& paths);

}  // namespace terminal
