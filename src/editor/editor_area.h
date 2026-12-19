// 中央の編集画面: タブ + Scintilla 1 枚 + 検索バー + 通知の帯。
// 文書は SCI_SETDOCPOINTER で差し替える。見えていない文書の編集や印は、表示しない 2 枚目の Scintilla で行う。
// 位置はすべて lsp::Pos (0 始まり、バイト単位)。Document* はタブが閉じるまで有効
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/json.h"
#include "core/post.h"
#include "editor/file_text.h"
#include "editor/line_diff.h"
#include "lsp/client.h"
#include "ui/signal.h"
#include "ui/widget.h"

namespace editor {

// 行につく印。編集で行が動けば一緒に動く
enum class Mark { Breakpoint, BreakpointConditional, BreakpointUnverified, ExecLine, FrameLine };

struct Squiggle {
    lsp::Range range;
    lsp::Severity severity = lsp::Severity::Error;
};
struct TextColor {
    int line = 0, col = 0, length = 0;
    ui::Color color;
};
struct LineTint {
    int line = 0;
    ui::Color color;
};
struct InlayHint {
    int line = 0, col = 0;
    std::string text;
};

class Document {
public:
    virtual ~Document() = default;
    virtual const std::filesystem::path& path() const = 0;
    virtual const std::string& languageId() const = 0;
    virtual std::string text() const = 0;
    virtual int version() const = 0;  // 内容が変わるたびに増える。応答が古いかどうかの判定に使う
    virtual bool dirty() const = 0;
    virtual bool readOnly() const = 0;
    virtual Encoding encoding() const = 0;
    virtual Eol eol() const = 0;
    virtual int lineCount() const = 0;
    virtual std::string lineText(int line) const = 0;  // 改行は含まない

    virtual void applyEdits(std::vector<lsp::TextEdit> edits) = 0;  // 1 回の Undo で戻る。カーソルは同じ文字の所に残る

    // どれも、渡した分で全部を置き換える
    virtual void setSquiggles(std::vector<Squiggle> list) = 0;
    virtual void setTextColors(std::vector<TextColor> list) = 0;
    virtual void setTints(std::vector<LineTint> list) = 0;
    // 行の背景色。どの色でも渡せるが、1 つの文書で同時に出せるのは 10 色まで (超えたら近い色にまとめる)。編集で行が動けば一緒に動く
    virtual void setBackgrounds(std::vector<LineTint> list) = 0;
    virtual std::vector<LineTint> backgrounds() const = 0;  // いま付いている背景 (編集で動いた後の行。まとめた後の色)
    virtual void setHints(std::vector<InlayHint> list) = 0;
    virtual const std::vector<InlayHint>& hints() const = 0;
    virtual void setMarks(Mark kind, const std::vector<int>& lines) = 0;
    virtual std::vector<int> marks(Mark kind) const = 0;
};

struct Notice {
    std::string id;  // 同じ id は置き換える
    std::string text;
    ui::Color color = ui::theme::warning;
    std::vector<std::pair<std::string, std::function<void()>>> actions;  // 押すと帯は消える
    Document* document = nullptr;  // 指定すれば、その文書を表示中だけ出す
};

// タブ列の右端に並べる小さな操作ボタン (Markdown のプレビューなど)
struct TabAction {
    std::string id;
    std::string label;
    std::function<void()> run;
    bool active = false;
};

class EditorArea : public ui::Widget {
public:
    static std::unique_ptr<EditorArea> create(HWND parent, core::Post post);

    // ---- 文書 ----
    // 開いていればそのタブへ。line < 0 なら前回の位置。失敗 (無い、バイナリ、64MB 超) なら帯で知らせて nullptr
    virtual Document* open(const std::filesystem::path& file, int line = -1, int col = 0, bool focusEditor = true) = 0;
    virtual Document* active() const = 0;
    virtual std::vector<Document*> documents() const = 0;  // タブの順。まだ読んでいないタブは含まない
    virtual Document* find(const std::filesystem::path& file) const = 0;
    virtual void activate(Document* d) = 0;
    virtual bool save(Document* d) = 0;   // 失敗は帯で知らせて false
    virtual bool saveAll() = 0;           // 変更のあるものだけ。1 つでも失敗したら false
    virtual bool close(Document* d) = 0;  // 未保存なら確認。取り消しなら false
    virtual bool confirmCloseAll() = 0;   // ウィンドウを閉じる前。「すべて保存 / 保存しない / キャンセル」
    virtual void checkDisk(const std::vector<std::filesystem::path>& paths) = 0;  // 外での変更。空なら全部
    virtual json::Value saveSession() const = 0;
    virtual void restoreSession(const json::Value& v) = 0;  // 前面の 1 つだけをすぐ読み、残りは選ばれたときに読む

    // ---- 今見えているもの ----
    virtual lsp::Pos caret() const = 0;
    virtual lsp::Range selection() const = 0;  // 選択がなければ start == end
    virtual void setCaret(lsp::Pos pos, bool center = false) = 0;
    virtual lsp::Range wordAt(lsp::Pos pos) const = 0;
    virtual int firstVisibleLine() const = 0;
    virtual int visibleLines() const = 0;
    virtual void scrollTo(int line, bool center) = 0;   // カーソルは動かさない
    virtual POINT screenPoint(lsp::Pos pos) const = 0;  // 文字の左下
    virtual int lineHeightPx() const = 0;
    virtual HWND sciHwnd() const = 0;  // 上で足りないときの逃げ道 (見た目の設定は変えない)

    virtual void showNotice(Notice n) = 0;
    virtual void clearNotice(const std::string& id) = 0;
    virtual void setTabActions(std::vector<TabAction> actions) = 0;
    virtual void showFind(bool replace) = 0;
    virtual void setChanges(Document* d, std::vector<LineChange> list) = 0;
    virtual bool hintsVisible() const = 0;
    virtual void setHintsVisible(bool visible) = 0;
    virtual void refreshLanguages() = 0;

    // ---- 通知 ----
    ui::Signal<Document*> opened, closing, activated, changed, saved;  // activated は全部閉じたとき nullptr
    ui::Signal<> caretMoved;                   // カーソルか選択。まとめずに毎回出る
    ui::Signal<> viewScrolled;                 // 利用者のスクロールでも、プログラムからでも
    ui::Signal<Document*, unsigned> typed;     // 1 文字打った (コードポイント)。IME の確定も
    ui::Signal<lsp::Pos, POINT> dwell;         // マウスが 400ms 止まった。POINT は画面座標
    ui::Signal<> dwellEnd;
    ui::Signal<Document*, int> marginClicked;  // 余白のクリック (ブレークポイント)。行
    ui::Signal<Document*, int, POINT> marginRightClicked;  // 余白の右クリック (画面座標)
    ui::Signal<lsp::Pos> ctrlClicked;

    // 編集にフォーカスがあるとき、コマンドの割り当てより先に聞く。true なら終わり (補完の上下、Enter、Tab、Esc)
    std::function<bool(const ui::KeyChord&)> keyFilter;

    // open() の最初に聞く。true なら呼び出し側が別の表示 (画像ビューアなど) で開いたので、open() は何もせず nullptr を返す
    std::function<bool(const std::filesystem::path&)> openOverride;

protected:
    using ui::Widget::Widget;
};

}  // namespace editor
