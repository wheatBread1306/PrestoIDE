// 画面の中身
// vterm.h を読むのはこのファイルだけ。windows.h は読まない (rpcndr.h の small マクロとぶつかる)
#include "terminal/screen.h"

#include <vterm.h>

#include <algorithm>
#include <utility>

namespace terminal {

namespace {

constexpr uint32_t kWideRight = static_cast<uint32_t>(-1);  // libvterm の「全角の右側」
constexpr size_t kMaxTitle = 4096;
constexpr int kMaxCsiSeparators = 15;  // libvterm の引数の配列は 16 個で、超えても確かめずに書き込む
constexpr int kMaxCsiDigits = 5;       // 極端に大きい繰り返し回数で固まらないように

// 保存用の色。上位 8 bit が種類、下位 24 bit が番号か RGB
uint32_t packColor(const VTermColor& c, bool background) {
    if (background ? VTERM_COLOR_IS_DEFAULT_BG(&c) : VTERM_COLOR_IS_DEFAULT_FG(&c)) return 0;
    if (VTERM_COLOR_IS_INDEXED(&c)) return 1u << 24 | c.indexed.idx;
    return 2u << 24 | static_cast<uint32_t>(c.rgb.red) << 16 | static_cast<uint32_t>(c.rgb.green) << 8 | c.rgb.blue;
}

Color unpackColor(uint32_t v) {
    Color c;
    c.kind = static_cast<Color::Kind>(v >> 24);
    if (c.kind == Color::Kind::Indexed) c.index = static_cast<uint8_t>(v);
    if (c.kind == Color::Kind::Rgb) {
        c.r = static_cast<uint8_t>(v >> 16);
        c.g = static_cast<uint8_t>(v >> 8);
        c.b = static_cast<uint8_t>(v);
    }
    return c;
}

// 1 セル 12 バイト。結合文字は行ごとの別表に置く
struct Packed {
    uint32_t ch : 21 = 0;
    uint32_t width : 2 = 1;
    uint32_t underline : 2 = 0;
    uint32_t bold : 1 = 0;
    uint32_t dim : 1 = 0;
    uint32_t italic : 1 = 0;
    uint32_t reverse : 1 = 0;
    uint32_t conceal : 1 = 0;
    uint32_t strike : 1 = 0;
    uint32_t combined : 1 = 0;  // 別表に続きがある
    uint32_t fg = 0, bg = 0;

    bool sameStyle(const Packed& o) const {
        return underline == o.underline && bold == o.bold && dim == o.dim && italic == o.italic &&
               reverse == o.reverse && conceal == o.conceal && strike == o.strike && fg == o.fg && bg == o.bg;
    }
    bool blankText() const { return width == 1 && (ch == 0 || ch == U' ') && !combined; }
    bool invisible() const { return blankText() && bg == 0 && !reverse && !underline && !strike; }
};
static_assert(sizeof(Packed) == 12);

struct Combining {
    int col = 0;
    std::array<char32_t, 5> chars{};
};

struct Line {
    std::vector<Packed> cells;  // 末尾の空白は落としてある
    std::unique_ptr<std::vector<Combining>> combining;
    bool wrapped = false;  // 次の行へ続く

    void addCombining(int col, const std::array<char32_t, 5>& chars) {
        if (!combining) combining = std::make_unique<std::vector<Combining>>();
        combining->push_back({col, chars});
    }
    const Combining* combiningAt(int col) const {
        if (combining)
            for (const Combining& c : *combining)
                if (c.col == col) return &c;
        return nullptr;
    }
    // 文字のある部分の長さ。続く行は、行末の空白も中身のうち
    int textLength() const {
        size_t n = cells.size();
        if (!wrapped)
            while (n > 0 && cells[n - 1].blankText()) --n;
        return static_cast<int>(n);
    }
};

Packed pack(const VTermScreenCell& c, int col, Line& line) {
    Packed p;
    if (c.chars[0] == kWideRight) {
        p.width = 0;
    } else {
        p.ch = c.chars[0] & 0x1FFFFFu;
        p.width = c.width == 2 ? 2u : 1u;
        if (c.chars[0] && c.chars[1]) {
            std::array<char32_t, 5> rest{};
            for (size_t i = 1; i < VTERM_MAX_CHARS_PER_CELL && c.chars[i]; ++i) rest[i - 1] = c.chars[i];
            line.addCombining(col, rest);
            p.combined = 1;
        }
    }
    p.underline = c.attrs.underline & 3u;
    p.bold = c.attrs.bold & 1u;
    p.dim = c.attrs.small & 1u;  // third_party/libvterm への変更で、薄い字は small に入ってくる
    p.italic = c.attrs.italic & 1u;
    p.reverse = c.attrs.reverse & 1u;
    p.conceal = c.attrs.conceal & 1u;
    p.strike = c.attrs.strike & 1u;
    p.fg = packColor(c.fg, false);
    p.bg = packColor(c.bg, true);
    return p;
}

void trim(Line& line) {
    if (line.wrapped) {
        // 全角が入りきらずに空いた右端の 1 桁。つないだときに隙間にならないように落とす
        if (!line.cells.empty() && line.cells.back().width == 1 && line.cells.back().ch == 0) line.cells.pop_back();
    } else {
        while (!line.cells.empty() && line.cells.back().invisible()) line.cells.pop_back();
    }
}

void appendUtf8(std::string& out, char32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | c >> 6);
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | c >> 12);
        out += static_cast<char>(0x80 | (c >> 6 & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18 & 7));
        out += static_cast<char>(0x80 | (c >> 12 & 0x3F));
        out += static_cast<char>(0x80 | (c >> 6 & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

void appendCell(std::string& out, const Line& line, int col) {
    const Packed& p = line.cells[static_cast<size_t>(col)];
    if (p.width == 0) return;
    appendUtf8(out, p.ch ? static_cast<char32_t>(p.ch) : U' ');
    if (!p.combined) return;
    if (const Combining* c = line.combiningAt(col))
        for (char32_t x : c->chars)
            if (x) appendUtf8(out, x);
}

std::string sgrColor(uint32_t color, const char* base) {
    const Color c = unpackColor(color);
    if (c.kind == Color::Kind::Indexed) return std::string("\x1b[") + base + ";5;" + std::to_string(c.index) + "m";
    if (c.kind == Color::Kind::Rgb)
        return std::string("\x1b[") + base + ";2;" + std::to_string(c.r) + ";" + std::to_string(c.g) + ";" +
               std::to_string(c.b) + "m";
    return {};
}

// 属性を表す SGR。libvterm の引数は 16 個までなので、色は別の列に分ける
std::string sgr(const Packed& p, bool blink = false) {
    std::string s = "\x1b[0";
    if (p.bold) s += ";1";
    if (p.dim) s += ";2";
    if (p.italic) s += ";3";
    if (p.underline) s += ";4:" + std::to_string(p.underline);
    if (blink) s += ";5";
    if (p.reverse) s += ";7";
    if (p.conceal) s += ";8";
    if (p.strike) s += ";9";
    return s + "m" + sgrColor(p.fg, "38") + sgrColor(p.bg, "48");
}

std::string moveTo(int row, int col) {  // 0 始まり
    return "\x1b[" + std::to_string(row + 1) + ";" + std::to_string(col + 1) + "H";
}

void join(Line& to, const Line& from) {
    const int offset = static_cast<int>(to.cells.size());
    to.cells.insert(to.cells.end(), from.cells.begin(), from.cells.end());
    if (from.combining)
        for (const Combining& c : *from.combining) to.addCombining(offset + c.col, c.chars);
    to.wrapped = from.wrapped;
}

// 1 つの論理行を cols 桁ごとに分ける。全角は行をまたがせない
void split(Line&& line, int cols, std::vector<Line>& out) {
    const size_t width = static_cast<size_t>(cols), total = line.cells.size();
    if (total <= width) {
        out.push_back(std::move(line));
        return;
    }
    size_t nextCombining = 0;
    for (size_t at = 0; at < total;) {
        size_t n = std::min(width, total - at);
        if (at + n < total) {
            size_t cut = n;
            while (cut > 0 && line.cells[at + cut].width == 0) --cut;
            if (cut > 0) n = cut;
        }
        Line piece;
        const auto begin = line.cells.begin() + static_cast<std::ptrdiff_t>(at);
        piece.cells.assign(begin, begin + static_cast<std::ptrdiff_t>(n));
        if (line.combining)
            for (; nextCombining < line.combining->size(); ++nextCombining) {
                const Combining& c = (*line.combining)[nextCombining];
                if (static_cast<size_t>(c.col) >= at + n) break;
                piece.addCombining(c.col - static_cast<int>(at), c.chars);
            }
        at += n;
        piece.wrapped = at < total || line.wrapped;
        out.push_back(std::move(piece));
    }
}

bool isWordCell(const Packed& p) {
    static constexpr std::u32string_view kDelimiters = U"()[]{}<>\"'`,;|";
    return p.width == 0 ||
           (!p.blankText() && kDelimiters.find(static_cast<char32_t>(p.ch)) == std::u32string_view::npos);
}

VTermModifier modifier(bool shift, bool ctrl, bool alt) {
    return static_cast<VTermModifier>((shift ? VTERM_MOD_SHIFT : 0) | (ctrl ? VTERM_MOD_CTRL : 0) |
                                      (alt ? VTERM_MOD_ALT : 0));
}

}  // namespace

struct Screen::Impl {
    Hooks hooks;
    VTerm* vt = nullptr;
    VTermState* state = nullptr;
    VTermScreen* screen = nullptr;
    int rows = 0, cols = 0;

    // スクロールバック。上限までは後ろに足し、上限に達したら輪として使う
    std::vector<Line> ring;
    size_t ringHead = 0;
    int64_t dropped = 0;

    enum class Push { Scroll, Resize, Ignore } pushMode = Push::Scroll;
    int pushedInResize = 0;

    bool alt = false, reverseScreen = false;
    Cursor look;  // 位置以外 (表示、点滅、形)
    MouseMode mouse = MouseMode::None;
    Dirty dirty;

    // libvterm の中から呼び出し側を呼ぶと、その中で feed や破棄をされたときに壊れる。溜めて最後に渡す
    std::string pendingOutput, titleParts, pendingTitle;
    bool titleReady = false;

    enum class Scan { Text, Escape, Csi } scan = Scan::Text;
    int csiSeparators = 0, csiDigits = 0;
    int csiFirst = 0;       // 最初の引数
    bool csiPlain = false;  // 引数と終わりの文字だけの列か

    ~Impl() {
        if (vt) vterm_free(vt);
    }

    static Impl& of(void* user) { return *static_cast<Impl*>(user); }

    // C のコードを例外で通り抜けないように、コールバックの中で止める
    template <class F>
    static int guarded(F f) noexcept {
        try {
            f();
        } catch (...) {  // メモリ不足。この 1 回分を諦める
        }
        return 1;
    }

    static int onDamage(VTermRect r, void* user) {
        of(user).touch(r.start_row, r.end_row);
        return 1;
    }
    static int onProperty(VTermProp prop, VTermValue* val, void* user) {
        return guarded([&] { of(user).property(prop, *val); });
    }
    static int onPush(int count, const VTermScreenCell* cells, void* user) {
        return guarded([&] { of(user).pushFromVterm(count, cells); });
    }
    static int onClearHistory(void* user) {
        of(user).clearHistory();
        return 1;
    }
    static void onOutput(const char* bytes, size_t n, void* user) {
        guarded([&] { of(user).pendingOutput.append(bytes, n); });
    }

    void touch(int first, int last) {
        if (dirty.first == dirty.last) {
            dirty = {first, last};
        } else {
            dirty.first = std::min(dirty.first, first);
            dirty.last = std::max(dirty.last, last);
        }
    }

    void property(VTermProp prop, const VTermValue& v) {
        switch (prop) {
            case VTERM_PROP_CURSORVISIBLE: look.visible = v.boolean != 0; break;
            case VTERM_PROP_CURSORBLINK: look.blink = v.boolean != 0; break;
            case VTERM_PROP_CURSORSHAPE:
                look.shape = v.number == VTERM_PROP_CURSORSHAPE_UNDERLINE  ? CursorShape::Underline
                             : v.number == VTERM_PROP_CURSORSHAPE_BAR_LEFT ? CursorShape::Bar
                                                                           : CursorShape::Block;
                break;
            case VTERM_PROP_ALTSCREEN: alt = v.boolean != 0; break;
            case VTERM_PROP_REVERSE: reverseScreen = v.boolean != 0; break;
            case VTERM_PROP_MOUSE: mouse = static_cast<MouseMode>(v.number); break;
            case VTERM_PROP_TITLE:  // 分割して届く
                if (v.string.initial) titleParts.clear();
                titleParts.append(v.string.str, std::min<size_t>(v.string.len, kMaxTitle - titleParts.size()));
                if (v.string.final) {
                    pendingTitle = std::exchange(titleParts, {});
                    titleReady = true;
                }
                break;
            default: break;
        }
    }

    VTermScreenCell cellAt(int row, int col) const {
        VTermScreenCell c{};
        vterm_screen_get_cell(screen, {row, col}, &c);
        return c;
    }

    // continuation は上書きしても残ることがあるので、右端が埋まっているかも見る
    bool reallyWraps(const VTermScreenCell& last, const VTermScreenCell& beforeLast, int nextRow) const {
        if (last.chars[0] != 0) return true;
        return beforeLast.chars[0] != 0 && nextRow < rows && cellAt(nextRow, 0).width == 2;  // 全角が入らず 1 桁空いた
    }

    void pushFromVterm(int count, const VTermScreenCell* cells) {
        const int row = pushMode == Push::Resize ? pushedInResize++ : 0;
        if (pushMode == Push::Ignore || count < 2) return;
        Line line;
        // スクロールでは lineinfo が先に 1 行ずれている。リサイズではまだ元のまま
        const int info = pushMode == Push::Resize ? row + 1 : 0;
        line.wrapped = info < rows && vterm_state_get_lineinfo(state, info)->continuation &&
                       reallyWraps(cells[count - 1], cells[count - 2], row + 1);
        int used = count;
        if (!line.wrapped)
            while (used > 0 && cells[used - 1].chars[0] == 0 && VTERM_COLOR_IS_DEFAULT_BG(&cells[used - 1].bg) &&
                   !cells[used - 1].attrs.reverse)
                --used;
        line.cells.reserve(static_cast<size_t>(used));
        for (int i = 0; i < used; ++i) line.cells.push_back(pack(cells[i], i, line));
        trim(line);
        pushHistory(std::move(line));
    }

    void pushHistory(Line&& line) {
        if (ring.size() < static_cast<size_t>(kMaxHistory)) {
            ring.push_back(std::move(line));
        } else {
            ring[ringHead] = std::move(line);
            ringHead = (ringHead + 1) % ring.size();
            ++dropped;
        }
    }
    const Line& historyAt(int line) const { return ring[(ringHead + static_cast<size_t>(line)) % ring.size()]; }
    int historySize() const { return static_cast<int>(ring.size()); }

    void clearHistory() {
        // 「行 + droppedLines」で持っている選択や表示位置が、画面の行を指し続けるように足しておく
        dropped += historySize();
        ring.clear();
        ringHead = 0;
        touch(0, rows);
    }

    bool screenWraps(int row) const {
        return row + 1 < rows && vterm_state_get_lineinfo(state, row + 1)->continuation &&
               reallyWraps(cellAt(row, cols - 1), cellAt(row, cols - 2), row + 1);
    }

    Line screenLine(int row) const {
        Line line;
        line.wrapped = screenWraps(row);
        line.cells.reserve(static_cast<size_t>(cols));
        for (int c = 0; c < cols; ++c) line.cells.push_back(pack(cellAt(row, c), c, line));
        trim(line);
        return line;
    }

    // 折り直し用。ConPTY と同じく、行末の空白は色が付いていても数えない。画面全体の反転は描き直すときに付くので外す
    Line contentLine(int row) const {
        Line line = screenLine(row);
        line.cells.resize(static_cast<size_t>(line.textLength()));
        if (reverseScreen)
            for (Packed& p : line.cells) p.reverse ^= 1u;
        return line;
    }

    // 履歴ならそのまま、画面の行なら scratch に作って返す
    const Line& lineAt(int line, Line& scratch) const {
        if (line < historySize()) return historyAt(line);
        scratch = screenLine(line - historySize());
        return scratch;
    }

    int lastUsedRow() const {
        for (int r = rows - 1; r >= 0; --r)
            if (screenLine(r).textLength() > 0) return r;
        return -1;
    }

    VTermPos cursorPos() const {
        VTermPos p{};
        vterm_state_get_cursorpos(state, &p);
        return {std::clamp(p.row, 0, rows - 1), std::clamp(p.col, 0, cols - 1)};
    }

    std::string penSgr() const {
        auto get = [this](VTermAttr a) {
            VTermValue v{};
            vterm_state_get_penattr(state, a, &v);
            return v;
        };
        auto on = [&get](VTermAttr a) { return get(a).boolean ? 1u : 0u; };
        Packed p;
        p.bold = on(VTERM_ATTR_BOLD);
        p.dim = on(VTERM_ATTR_SMALL);
        p.italic = on(VTERM_ATTR_ITALIC);
        p.underline = static_cast<uint32_t>(get(VTERM_ATTR_UNDERLINE).number) & 3u;
        p.reverse = on(VTERM_ATTR_REVERSE);
        p.conceal = on(VTERM_ATTR_CONCEAL);
        p.strike = on(VTERM_ATTR_STRIKE);
        p.fg = packColor(get(VTERM_ATTR_FOREGROUND).color, false);
        p.bg = packColor(get(VTERM_ATTR_BACKGROUND).color, true);
        return sgr(p, on(VTERM_ATTR_BLINK) != 0);
    }

    void write(std::string_view bytes) {
        vterm_input_write(vt, bytes.data(), bytes.size());
        vterm_screen_flush_damage(screen);
    }

    // 自分で列を流す前に、途中まで届いている列を打ち切る。題名などの途中だと ESC から始めても効かないので CAN を使う
    void cancelSequence() {
        scan = Scan::Text;
        write("\x18");
    }

    // 直前の文字を繰り返す (REP)。行の右端までで止める
    void repeatLast(int count) {
        const VTermPos cur = cursorPos();
        const VTermScreenCell here = cellAt(cur.row, cur.col);
        if (cur.col == 0 || (here.chars[0] != 0 && cur.col + here.width >= cols)) return;  // 右端まで埋まっている
        const Line line = screenLine(cur.row);
        int c = cur.col - 1;
        if (c >= static_cast<int>(line.cells.size())) return;
        while (c > 0 && line.cells[static_cast<size_t>(c)].width == 0) --c;
        const int n = std::min(count, (cols - cur.col) / (cur.col - c));
        std::string s;
        for (int i = 0; i < n; ++i) appendCell(s, line, c);
        write(s);
    }

    // libvterm に渡すと落ちるものを取り除く。問題がなければ元のまま渡す
    // - CSI の引数が 16 個を超えると配列の外へ書くので、超えた分を捨てる
    // - REP (CSI n b) は全角だと行の外へ書き、まだ文字がないと終わらないので、自分で処理する
    void feed(std::string_view bytes) {
        std::string filtered;
        size_t copied = 0;
        for (size_t i = 0; i < bytes.size(); ++i) {
            if (scan == Scan::Text) {
                i = bytes.find('\x1b', i);
                if (i == std::string_view::npos) break;
                scan = Scan::Escape;
                continue;
            }
            const char c = bytes[i];
            if (c == '\x1b') {
                scan = Scan::Escape;
            } else if (c == '\x18' || c == '\x1a') {
                scan = Scan::Text;
            } else if (static_cast<unsigned char>(c) < 0x20 || c == '\x7f') {
                // 列の途中の制御文字は、列を終わらせない
            } else if (scan == Scan::Escape) {
                scan = c == '[' ? Scan::Csi : Scan::Text;
                csiSeparators = csiDigits = csiFirst = 0;
                csiPlain = true;
            } else {
                const bool separator = c == ';' || c == ':', digit = c >= '0' && c <= '9';
                if (separator) {
                    ++csiSeparators;
                    csiDigits = 0;
                }
                if (digit && ++csiDigits <= kMaxCsiDigits && csiSeparators == 0) csiFirst = csiFirst * 10 + (c - '0');
                if ((separator || digit) && (csiSeparators > kMaxCsiSeparators || csiDigits > kMaxCsiDigits)) {
                    filtered.append(bytes.substr(copied, i - copied));
                    copied = i + 1;
                } else if (c == 'b' && csiPlain) {
                    filtered.append(bytes.substr(copied, i - copied));
                    copied = i + 1;
                    write(filtered);
                    filtered.clear();
                    cancelSequence();
                    repeatLast(std::max(csiFirst, 1));
                } else if (static_cast<unsigned char>(c) >= 0x40) {
                    scan = Scan::Text;
                } else if (!separator && !digit) {
                    csiPlain = false;
                }
            }
        }
        if (copied == 0) {
            write(bytes);
        } else {
            filtered.append(bytes.substr(copied));
            write(filtered);
        }
    }

    void reflowHistory() {
        std::vector<Line> out;
        out.reserve(ring.size());
        Line joined;
        bool open = false;
        for (int i = 0; i < historySize(); ++i) {
            Line& line = ring[(ringHead + static_cast<size_t>(i)) % ring.size()];
            const bool more = line.wrapped && i + 1 < historySize();
            if (open)
                join(joined, line);
            else
                joined = std::move(line);
            open = more;
            if (!more) split(std::move(joined), cols, out);
        }
        if (out.size() > static_cast<size_t>(kMaxHistory)) {
            const size_t extra = out.size() - static_cast<size_t>(kMaxHistory);
            out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(extra));
            dropped += static_cast<int64_t>(extra);
        }
        ring = std::move(out);
        ringHead = 0;
    }

    // 画面の行を新しい桁で折ったもの。cursor は lines の中での位置
    struct Reflowed {
        std::vector<Line> lines;
        VTermPos cursor{};
    };
    Reflowed reflowScreen(int newCols) const {
        Reflowed out;
        const VTermPos cur = cursorPos();
        const int last = std::max(lastUsedRow(), cur.row);
        for (int r = 0; r <= last; ++r) {
            Line joined = contentLine(r);
            int cursorAt = cur.row == r ? cur.col : -1;
            while (joined.wrapped && r < last) {
                ++r;
                if (cur.row == r) cursorAt = static_cast<int>(joined.cells.size()) + cur.col;
                join(joined, contentLine(r));
            }
            size_t at = out.lines.size();
            split(std::move(joined), newCols, out.lines);
            if (cursorAt < 0) continue;
            while (at + 1 < out.lines.size() && cursorAt >= static_cast<int>(out.lines[at].cells.size()))
                cursorAt -= static_cast<int>(out.lines[at++].cells.size());
            out.cursor = {static_cast<int>(at), std::min(cursorAt, newCols - 1)};
        }
        return out;
    }

    // 画面を lines の from 行目からの内容にする
    void repaint(const std::vector<Line>& lines, size_t from, VTermPos cursor) {
        const std::string pen = penSgr();
        std::string s = "\x1b[m\x1b[2J\x1b[?7h";
        Packed style;
        for (size_t i = from; i < lines.size(); ++i) {
            const Line& line = lines[i];
            // 続きの行は、前の行の右端からあふれさせて書く (libvterm が続きの印を付ける)
            if (i == from || !lines[i - 1].wrapped) s += moveTo(static_cast<int>(i - from), 0);
            const int count = static_cast<int>(line.cells.size());
            for (int c = 0; c < count; ++c) {
                const Packed& p = line.cells[static_cast<size_t>(c)];
                if (p.width == 0) continue;
                if (!p.sameStyle(style)) {
                    s += sgr(p);
                    style = p;
                }
                appendCell(s, line, c);
                // 全角の後は桁を指定し直す。右側だけが残った崩れたセルがあっても、後ろがずれないように
                if (p.width == 2) {
                    int next = c + 1;
                    while (next < count && line.cells[static_cast<size_t>(next)].width == 0) ++next;
                    if (next < count) s += "\x1b[" + std::to_string(next + 1) + "G";
                }
            }
        }
        write(s + pen + moveTo(cursor.row, cursor.col));
    }

    void resize(int newRows, int newCols) {
        if (newRows == rows && newCols == cols) return;
        // スクロール範囲が残っていると libvterm が負の大きさの memmove をするので、先に解除する
        const VTermPos cur = cursorPos();
        cancelSequence();
        write("\x1b[?6l\x1b[r" + moveTo(cur.row, cur.col));

        const bool colsChanged = newCols != cols;
        const bool reflow = colsChanged && !alt;
        Reflowed content;
        if (reflow) content = reflowScreen(newCols);

        // 代替画面の間は、libvterm が代替画面の行を履歴として送ってくるので受け取らない
        pushMode = reflow || alt ? Push::Ignore : Push::Resize;
        pushedInResize = 0;
        vterm_set_size(vt, newRows, newCols);
        pushMode = Push::Scroll;
        rows = newRows;
        cols = newCols;
        if (colsChanged) reflowHistory();

        if (reflow) {
            // 画面からあふれた上の行は ConPTY も送ってこないので、ここで履歴へ移す。
            // 残りは自分でも描き直す。ConPTY の書き直しが届く前に次のリサイズが来ても、プログラムが終わった後でも崩れない
            const size_t total = content.lines.size(), space = static_cast<size_t>(rows);
            const size_t excess = total > space ? total - space : 0;
            repaint(content.lines, excess,
                    {std::max(0, content.cursor.row - static_cast<int>(excess)), content.cursor.col});
            for (size_t i = 0; i < excess; ++i) pushHistory(std::move(content.lines[i]));
        }
        vterm_screen_flush_damage(screen);
        dirty = {0, rows};
    }

    // 呼んだ後はメンバに触らない (呼び出し先で Screen が破棄されることがある)
    void deliver() {
        if (pendingOutput.empty() && !titleReady) return;
        const std::string output = std::exchange(pendingOutput, {});
        std::string title = std::exchange(pendingTitle, {});
        std::function<void(std::string)> onTitle;
        if (std::exchange(titleReady, false)) onTitle = hooks.title;
        if (!output.empty() && hooks.output) hooks.output(output);
        if (onTitle) onTitle(std::move(title));
    }

    TextPos clampPos(TextPos p) const {
        const int lines = historySize() + rows;
        if (p.line < 0) return {0, 0};
        if (p.line >= lines) return {lines - 1, cols};
        return {p.line, std::clamp(p.col, 0, cols)};
    }

    std::string text(TextPos from, TextPos to) const {
        std::string out;
        size_t keep = 0;  // 末尾の空行を落とすための、最後に文字があった位置
        Line scratch;
        for (int i = from.line; i <= to.line; ++i) {
            const Line& line = lineAt(i, scratch);
            const int first = i == from.line ? from.col : 0;
            const int last = std::min(line.textLength(), i == to.line ? to.col : cols);
            for (int c = first; c < last; ++c) appendCell(out, line, c);
            if (first < last) keep = out.size();
            if (i < to.line && !line.wrapped) out += '\n';
        }
        out.resize(keep);
        return out;
    }
};

Screen::Screen(int rows, int cols, Hooks hooks) : impl_(std::make_unique<Impl>()) {
    // libvterm がポインタを持ち続けるので static にする。
    // sb_popline は登録しない。履歴から戻した行は、ConPTY の書き直しで上書きされて消えるため
    static const VTermScreenCallbacks callbacks = [] {
        VTermScreenCallbacks c{};
        c.damage = &Impl::onDamage;
        c.settermprop = &Impl::onProperty;
        c.sb_pushline = &Impl::onPush;
        c.sb_clear = &Impl::onClearHistory;
        return c;
    }();
    Impl& s = *impl_;
    s.hooks = std::move(hooks);
    s.rows = std::max(rows, kMinRows);
    s.cols = std::max(cols, kMinCols);
    s.vt = vterm_new(s.rows, s.cols);
    vterm_set_utf8(s.vt, 1);
    s.state = vterm_obtain_state(s.vt);
    s.screen = vterm_obtain_screen(s.vt);
    vterm_screen_set_callbacks(s.screen, &callbacks, &s);
    vterm_screen_enable_altscreen(s.screen, 1);
    vterm_screen_enable_reflow(s.screen, false);  // 有効にしてリサイズすると libvterm が落ちる
    vterm_screen_set_damage_merge(s.screen, VTERM_DAMAGE_SCROLL);
    vterm_output_set_callback(s.vt, &Impl::onOutput, &s);
    vterm_screen_reset(s.screen, 1);
    s.dirty = {0, s.rows};
}

Screen::~Screen() = default;

void Screen::feed(std::string_view bytes) {
    if (bytes.empty()) return;
    impl_->feed(bytes);
    impl_->deliver();
}

void Screen::resize(int rows, int cols) {
    impl_->resize(std::max(rows, kMinRows), std::max(cols, kMinCols));
    impl_->deliver();
}

int Screen::rows() const { return impl_->rows; }
int Screen::cols() const { return impl_->cols; }
int Screen::historyLines() const { return impl_->historySize(); }
int Screen::lineCount() const { return impl_->historySize() + impl_->rows; }
int64_t Screen::droppedLines() const { return impl_->dropped; }

void Screen::readLine(int line, std::vector<Cell>& out) const {
    const size_t cols = static_cast<size_t>(impl_->cols);
    out.assign(cols, Cell{});
    if (line < 0 || line >= lineCount()) return;
    Line scratch;
    const Line& src = impl_->lineAt(line, scratch);
    const size_t n = std::min(cols, src.cells.size());
    for (size_t i = 0; i < n; ++i) {
        const Packed& p = src.cells[i];
        Cell& c = out[i];
        c.chars[0] = p.ch;
        c.width = static_cast<uint8_t>(p.width);
        c.fg = unpackColor(p.fg);
        c.bg = unpackColor(p.bg);
        c.bold = p.bold;
        c.dim = p.dim;
        c.italic = p.italic;
        c.reverse = p.reverse;
        c.conceal = p.conceal;
        c.strike = p.strike;
        c.underline = static_cast<Underline>(p.underline);
    }
    if (src.combining)
        for (const Combining& c : *src.combining)
            if (static_cast<size_t>(c.col) < n)
                std::copy(c.chars.begin(), c.chars.end(), out[static_cast<size_t>(c.col)].chars.begin() + 1);
}

bool Screen::wrapped(int line) const {
    if (line < 0 || line >= lineCount() - 1) return false;
    const int history = impl_->historySize();
    return line < history ? impl_->historyAt(line).wrapped : impl_->screenWraps(line - history);
}

Cursor Screen::cursor() const {
    Cursor c = impl_->look;
    const VTermPos p = impl_->cursorPos();
    c.row = p.row;
    c.col = p.col;
    return c;
}

bool Screen::altScreen() const { return impl_->alt; }
bool Screen::reverseVideo() const { return impl_->reverseScreen; }
bool Screen::bracketedPaste() const {
    // libvterm には公開の問い合わせ関数がない。vterm_keyboard_start_paste は有効なときだけ出力するので、それで調べる
    const size_t before = impl_->pendingOutput.size();
    vterm_keyboard_start_paste(impl_->vt);
    const bool on = impl_->pendingOutput.size() > before;
    impl_->pendingOutput.resize(before);
    return on;
}
MouseMode Screen::mouseMode() const { return impl_->mouse; }

Screen::Dirty Screen::takeDirty() {
    vterm_screen_flush_damage(impl_->screen);
    Dirty d = std::exchange(impl_->dirty, Dirty{});
    d.first = std::clamp(d.first, 0, impl_->rows);
    d.last = std::clamp(d.last, d.first, impl_->rows);
    return d;
}

void Screen::paste(std::string_view utf8) {
    auto byteAt = [utf8](size_t i) { return i < utf8.size() ? static_cast<unsigned char>(utf8[i]) : 0; };
    std::string clean;
    clean.reserve(utf8.size());
    for (size_t i = 0; i < utf8.size(); ++i) {
        const int c = byteAt(i), next = byteAt(i + 1);
        if (c == '\r' || c == '\n') {
            clean += '\r';
            if (c == '\r' && next == '\n') ++i;
        } else if (c == 0xC2 && next >= 0x80 && next < 0xA0) {
            ++i;  // C1
        } else if (c == '\t' || (c >= 0x20 && c != 0x7F)) {
            clean += utf8[i];
        }
    }
    if (clean.empty()) return;
    vterm_keyboard_start_paste(impl_->vt);  // モードが有効なときだけ出力される
    impl_->pendingOutput += clean;
    vterm_keyboard_end_paste(impl_->vt);
    impl_->deliver();
}

void Screen::mouse(MouseButton b, bool pressed, int row, int col, bool shift, bool ctrl, bool alt) {
    const VTermModifier mod = modifier(shift, ctrl, alt);
    if (impl_->mouse == MouseMode::None) {
        // 押している間に報告が止まると、libvterm の中で押したままになる。離したことだけ伝える (何も出力されない)
        if (!pressed) vterm_mouse_button(impl_->vt, static_cast<int>(b), false, mod);
        return;
    }
    vterm_mouse_move(impl_->vt, std::clamp(row, 0, impl_->rows - 1), std::clamp(col, 0, impl_->cols - 1), mod);
    vterm_mouse_button(impl_->vt, static_cast<int>(b), pressed, mod);
    impl_->deliver();
}

void Screen::mouseMove(int row, int col, bool shift, bool ctrl, bool alt) {
    if (impl_->mouse == MouseMode::None) return;
    vterm_mouse_move(impl_->vt, std::clamp(row, 0, impl_->rows - 1), std::clamp(col, 0, impl_->cols - 1),
                     modifier(shift, ctrl, alt));
    impl_->deliver();
}

void Screen::focus(bool in) {
    if (in)
        vterm_state_focus_in(impl_->state);
    else
        vterm_state_focus_out(impl_->state);
    impl_->deliver();
}

void Screen::clear() {
    Impl& s = *impl_;
    s.clearHistory();
    const VTermPos cur = s.cursorPos();
    if (cur.row == 0 || s.alt) return;  // 代替画面はプログラムが描いているものなので触らない
    s.cancelSequence();
    s.write("\x1b[m" + moveTo(cur.row - 1, s.cols - 1) + "\x1b[1J" + s.penSgr() + moveTo(cur.row, cur.col));
}

void Screen::startSession() {
    Impl& s = *impl_;
    s.cancelSequence();
    // 前のプログラムが残したモードを戻す (文字集合、挿入、自動の折り返しも)
    s.write(
        "\x1b[?1049l\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1006l\x1b[?1004l\x1b[?2004l\x1b[?25h\x1b[?5l"
        "\x1b[?6l\x1b[r\x1b[m\x1b[0 q\x1b(B\x0f\x1b[4l\x1b[?7h");
    // 新しい ConPTY は最初に画面を消すので、その前に履歴へ送る
    const std::string feeds(static_cast<size_t>(s.lastUsedRow() + 1), '\n');
    s.write(moveTo(s.rows - 1, 0) + feeds + moveTo(0, 0));
    s.deliver();
}

std::string Screen::text() const { return impl_->text({0, 0}, {lineCount() - 1, impl_->cols}); }

std::string Screen::text(TextPos from, TextPos to) const {
    from = impl_->clampPos(from);
    to = impl_->clampPos(to);
    return from < to ? impl_->text(from, to) : std::string();
}

TextPos Screen::wordStart(TextPos p) const {
    p = impl_->clampPos(p);
    Line scratch;
    const Line* line = &impl_->lineAt(p.line, scratch);
    auto inWord = [&line](int col) {
        return col < static_cast<int>(line->cells.size()) && isWordCell(line->cells[static_cast<size_t>(col)]);
    };
    if (!inWord(p.col)) return p;
    for (;;) {
        while (p.col > 0 && inWord(p.col - 1)) --p.col;
        if (p.col > 0 || !wrapped(p.line - 1)) return p;
        // 折り返しの前の行へ続く
        Line previous;
        const Line& before = impl_->lineAt(p.line - 1, previous);
        if (before.cells.empty() || !isWordCell(before.cells.back())) return p;
        p = {p.line - 1, static_cast<int>(before.cells.size()) - 1};
        line = &impl_->lineAt(p.line, scratch);
    }
}

TextPos Screen::wordEnd(TextPos p) const {
    p = impl_->clampPos(p);
    Line scratch;
    const Line* line = &impl_->lineAt(p.line, scratch);
    auto inWord = [&line](int col) {
        return col < static_cast<int>(line->cells.size()) && isWordCell(line->cells[static_cast<size_t>(col)]);
    };
    if (!inWord(p.col)) return {p.line, std::min(p.col + 1, impl_->cols)};
    for (;;) {
        while (inWord(p.col)) ++p.col;
        if (p.col < static_cast<int>(line->cells.size()) || !wrapped(p.line)) return p;
        Line following;
        const Line& after = impl_->lineAt(p.line + 1, following);
        if (after.cells.empty() || !isWordCell(after.cells.front())) return p;
        p = {p.line + 1, 0};
        line = &impl_->lineAt(p.line, scratch);
    }
}

}  // namespace terminal
