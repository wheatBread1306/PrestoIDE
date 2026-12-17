// アセンブリの連動 (Alt+2): 今の .cpp の Release の命令を右に並べ、どちらを動かしても対応する行が一緒に動く
#include <algorithm>
#include <array>
#include <memory>

#include "app/asm_lines.h"
#include "app/asm_side.h"
#include "app/features.h"
#include "asm/asm_view.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr size_t kMaxCache = 5;
constexpr size_t kMaxErrors = 5;
constexpr UINT kDelayMs = 80;  // タブを続けて切り替えたとき、通り過ぎたファイルをコンパイルしない

// 単独でコンパイルされるファイル。ヘッダは直前の .cpp の表示を残す
bool isUnit(const fs::path& p) {
    static constexpr std::array list{L".c", L".cc", L".cpp", L".cxx", L".c++", L".cppm", L".ixx"};
    const std::wstring e = p.extension().wstring();
    return std::ranges::any_of(list, [&](const wchar_t* x) { return _wcsicmp(e.c_str(), x) == 0; });
}
// 長くて横にはみ出すうえ、引用符が文字列の始まりとして色づくので、短い形にする
std::string shorten(std::string s) {
    static constexpr std::string_view from = "`anonymous namespace'", to = "(anonymous)";
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
    return s;
}
std::string nameOf(const fs::path& p) { return core::toUtf8(p.filename().wstring()); }

// ファイル 1 つの、最後に成功した結果と、直近の失敗
struct Entry {
    enum class Outcome { None, Ok, Failed };
    fs::path path;
    Outcome outcome = Outcome::None;
    bool has = false;  // rows は成功した結果 (空のこともある)
    bool ltoRemoved = false;
    std::vector<AsmRow> rows;
    std::vector<int> tints;
    LineTrack lines;
    std::string message;
    std::vector<project::Diagnostic> errors;
};

class AsmFeature : public Feature {
public:
    explicit AsmFeature(Shell& shell) : shell_(shell) {
        shell_.commands().add({"asm.toggle", core::tr("アセンブリ"), {"Alt+2"}, [this] { toggle(); }, [this] { return !shell_.root().empty(); }, true,
                               Focus::Other, Group::View});
        auto& e = shell_.editor();
        e.activated.connect([this](editor::Document*) { activated(); });
        e.closing.connect([this](editor::Document* d) {
            if (d == tinted_) tinted_ = nullptr;
        });
        e.changed.connect([this](editor::Document* d) { changed(*d); });
        e.saved.connect([this](editor::Document* d) {
            if (open_ && shown_ && editor::isCppFile(d->path())) request();  // ヘッダを保存したときも変わりうる
        });
        e.caretMoved.connect([this] {
            caretMoved_ = true;
            wake();
        });
        e.viewScrolled.connect([this] { wake(); });
        shell_.projectOpened.connect([this] {
            generator_ = std::make_unique<asmview::Generator>(*shell_.project(), shell_.post());
            if (open_ && shown_) request();
        });
        shell_.projectState.connect([this](project::State s) {
            if (!open_ || !shown_) return;
            if (s == project::State::Ready) {
                if (shell_.project() && !shell_.project()->compileCommandsDir().empty()) request();
                else refresh();
            } else if (s == project::State::Failed && waiting_) {
                start();
            } else {
                refresh();
            }
        });
        shell_.addTestState("asm", [this] { return testState(); });
        shell_.addTestOp("asm", [this](const json::Value& v) { return testOp(v); });
        if (shell_.saved()["asm"]["open"].truthy()) open();
    }
    ~AsmFeature() override {
        generator_.reset();
        shell_.setSide(Side::Asm, nullptr);
    }

private:
    // ---- 開く、閉じる ----

    void toggle() {
        if (open_ && side_->focused()) return close();
        if (!open_) open();
        else shell_.showSide(Side::Asm, false);
        if (side_->visible()) side_->focusText();
    }

    void open() {
        open_ = true;
        remember();
        side_ = std::make_unique<AsmSide>(shell_.sideParent());
        side_->due = [this] { start(); };
        side_->shown = [this](bool on) {
            if (!on) return clearTints();
            later([this] {  // 入れ替わりで、ほかの機能が色を消し終わってから
                applyTints();
                wake();
            });
        };
        side_->pane().scrolledByUser.connect([this] { paneScrolled(); });
        side_->pane().rowSelected.connect([this](int row) { rowSelected(row); });
        side_->pane().rowActivated.connect([this](int row) { rowActivated(row); });
        shell_.setSide(Side::Asm, side_.get(), [this] { close(); });
        activated();
        refresh();
    }

    void close() {
        open_ = false;
        remember();
        clearTints();
        shell_.setSide(Side::Asm, nullptr);
        ++running_;  // 動いている生成の結果を捨てる
        pending_ = waiting_ = false;
        shown_ = nullptr;
        cache_.clear();
        active_ = 0;
        // 画面の通知 (押したキーなど) の途中かもしれないので、ウィンドウの破棄は後にする
        later([dead = std::shared_ptr<AsmSide>(std::move(side_))] {});
    }

    void remember() { shell_.saved().set("asm", json::Value::makeObject().set("open", open_)); }

    void later(std::function<void()> f) {
        shell_.post()([f = std::move(f), alive = std::weak_ptr<bool>(alive_)] {
            if (alive.lock()) f();
        });
    }

    // ---- どのファイルを見せるか ----

    void activated() {
        if (!open_) return;
        const editor::Document* d = shell_.editor().active();
        if (tinted_ && tinted_ != d) clearTints();
        if (d && isUnit(d->path())) {
            const bool same = shown_ && core::samePath(shown_->path, d->path());
            if (!same) {
                shown_ = entryFor(d->path());
                active_ = 0;
                side_->pane().highlight(0);
                side_->pane().setRows(shown_->rows, false);
                refreshMessage();
            }
            request();
        }
        if (linked()) alignToSource(true);
        applyTints();
        refresh();
    }

    Entry* entryFor(const fs::path& path) {
        const auto it = std::ranges::find_if(cache_, [&](const auto& e) { return core::samePath(e->path, path); });
        if (it != cache_.end()) {
            std::rotate(cache_.begin(), it, it + 1);
        } else {
            auto made = std::make_unique<Entry>();
            made->path = path;
            cache_.insert(cache_.begin(), std::move(made));
            if (cache_.size() > kMaxCache) cache_.pop_back();
        }
        return cache_.front().get();
    }

    // 右の行と対応する文書が前面にあり、右が見えている。そうでなければ nullptr
    editor::Document* linked() const {
        if (!open_ || !side_->visible() || !shown_ || !shown_->has) return nullptr;
        editor::Document* d = shell_.editor().active();
        return d && core::samePath(d->path(), shown_->path) ? d : nullptr;
    }

    // ---- 生成 ----

    void request() {
        pending_ = true;
        waiting_ = false;
        ++running_;
        side_->schedule(kDelayMs);
        refresh();
    }

    void start() {
        if (!open_ || !shown_ || !pending_) return;
        const auto* project = shell_.project();
        const auto state = project ? project->state() : project::State::Detecting;
        if (state == project::State::Failed) {
            asmview::Result r;
            r.message = core::tr("プロジェクトを構成できていません。「ビルド」のパネルに理由があります");
            return finished(std::move(r));
        }
        if (state != project::State::Ready || !generator_) {
            waiting_ = true;  // Ready になったら request される
            return refresh();
        }
        waiting_ = false;
        const editor::Document* d = shell_.editor().find(shown_->path);
        if (d && !d->dirty()) {
            compiling_.reset(d->text());
        } else {  // コンパイルされるのはディスクの内容
            const auto bytes = core::readFile(shown_->path);
            auto text = bytes ? editor::decodeFile(*bytes) : std::nullopt;
            compiling_.reset(text ? std::move(text->text) : std::string());
            if (d) compiling_.update(d->text());
        }
        generator_->generate(shown_->path, [this, id = ++running_](asmview::Result r) {
            if (open_ && id == running_) finished(std::move(r));
        });
    }

    void finished(asmview::Result r) {
        pending_ = waiting_ = false;
        Entry& e = *shown_;
        e.outcome = r.ok ? Entry::Outcome::Ok : Entry::Outcome::Failed;
        e.message = std::move(r.message);
        e.errors = std::move(r.errors);
        if (r.ok) {
            std::vector<AsmRow> rows;
            rows.reserve(r.lines.size());
            for (auto& l : r.lines) rows.push_back({shorten(std::move(l.text)), l.sourceLine, l.isFunction, 0});
            const bool first = !std::exchange(e.has, true);
            const auto equal = [](const AsmRow& a, const AsmRow& b) {
                return a.sourceLine == b.sourceLine && a.isFunction == b.isFunction && a.text == b.text;
            };
            e.ltoRemoved = r.ltoRemoved;
            e.lines = std::move(compiling_);
            if (first || !std::ranges::equal(e.rows, rows, equal)) {
                e.tints = tintIndexes(rows);
                e.rows = std::move(rows);
                side_->pane().setRows(e.rows, !first);
            }
            if (linked()) {
                active_ = 0;
                if (first || !side_->focused()) alignToSource(first);
                else setActive(sourceLineAt(e.rows, centerRow()));
            }
        }
        applyTints();
        refreshMessage();
        refresh();
    }

    // ---- 見出しと説明 ----

    const char* status() const {
        if (!open_ || !shown_) return "none";
        if (pending_) return "updating";
        if (shown_->outcome == Entry::Outcome::Failed) return shown_->has ? "stale" : "failed";
        return shown_->outcome == Entry::Outcome::Ok ? "ok" : "none";
    }

    std::pair<std::string, ui::Color> note() const {
        if (!shown_) return {"", theme::textDim};
        if (pending_) return {waiting_ ? core::tr("構成を待っています…") : core::tr("更新中…"), theme::textDim};
        if (shown_->outcome == Entry::Outcome::Failed) {
            if (!shown_->has) return {"", theme::textDim};
            return {shown_->errors.empty() ? core::tr("更新できないため前回の内容です") : core::tr("コンパイルできないため前回の内容です"), theme::warning};
        }
        const editor::Document* d = shell_.editor().find(shown_->path);
        if (d && d->dirty()) return {core::tr("未保存の変更は含まれません"), theme::warning};
        if (shown_->ltoRemoved) return {core::tr("リンク時最適化を外して生成（最終的な exe と異なることがあります）"), theme::textDim};
        return {"", theme::textDim};
    }

    std::string headerTitle() const { return shown_ ? nameOf(shown_->path) + " — Release (MSVC)" : ""; }

    void refresh() {
        if (!open_) return;
        const auto [text, color] = note();
        auto& pane = side_->pane();
        pane.setHeader(shown_ ? headerTitle() : core::tr("アセンブリ"), text, color);
        pane.setStale(shown_ && shown_->has && shown_->outcome == Entry::Outcome::Failed);
        if (!shown_ && side_->message().empty()) refreshMessage();
    }

    void refreshMessage() {
        AsmMessage m;
        if (!shown_) {
            m.text = core::tr(".cpp を開いてください");
        } else if (shown_->has) {
            if (shown_->rows.empty()) m.text = core::tr("このファイルに対応する命令はありません");
        } else if (shown_->outcome == Entry::Outcome::None) {
            m.text = core::tr("生成しています…");
        } else {
            m.text = shown_->message.empty() ? core::tr("アセンブリを生成できません") : shown_->message;
            for (const auto& e : shown_->errors) {
                if (e.severity != project::Severity::Error) continue;
                if (m.items.size() == kMaxErrors) break;
                AsmMessage::Item item;
                item.text = (e.code.empty() ? "" : e.code + ": ") + e.message;
                if (!e.file.empty()) {
                    item.detail = nameOf(e.file) + (e.line > 0 ? ":" + std::to_string(e.line) : "");
                    item.run = [this, file = e.file, line = e.line, col = e.col] {
                        shell_.editor().open(file, std::max(line, 1) - 1, std::max(col, 1) - 1);
                    };
                }
                m.items.push_back(std::move(item));
            }
        }
        side_->setMessage(std::move(m));
    }

    // ---- 色 ----

    void clearTints() {
        if (auto* d = std::exchange(tinted_, nullptr)) d->setTints({});
    }

    void applyTints() {
        editor::Document* d = linked();
        if (!d) return clearTints();
        std::vector<editor::LineTint> list;
        const auto& tints = shown_->tints;
        for (int i = 0; i < shown_->lines.lineCount(); ++i) {
            const int line = shown_->lines.origin(i);
            if (line <= 0 || line >= static_cast<int>(tints.size()) || tints[static_cast<size_t>(line)] < 0) continue;
            list.push_back({i, line == active_ ? theme::asmActive : theme::asmTint[tints[static_cast<size_t>(line)]]});
        }
        tinted_ = d;
        d->setTints(std::move(list));
    }

    // line は生成時の行 (1 始まり)。0 で消す
    void setActive(int line) {
        if (line == active_) return;
        active_ = line;
        side_->pane().highlight(line);
        applyTints();
    }

    // ---- ソース → 右 ----
    // 通知は描画のときに遅れて来る。まとめて後で 1 回だけ処理し、自分が動かした位置と同じものは無視する

    void changed(const editor::Document& d) {
        if (!open_) return;
        std::string text;
        for (const auto& e : cache_) {
            if (!core::samePath(e->path, d.path())) continue;
            text = d.text();
            e->lines.update(text);
            if (e.get() == shown_ && pending_) compiling_.update(text);
        }
        wake();
    }

    void wake() {
        if (!open_ || std::exchange(awake_, true)) return;
        later([this] {
            awake_ = false;
            follow();
        });
    }

    void follow() {
        if (!open_) return;
        refresh();
        if (!linked()) return;
        auto& e = shell_.editor();
        const lsp::Pos caret = e.caret();
        const int top = e.firstVisibleLine();
        const bool scrolled = top != sourceTop_;
        const bool moved = std::exchange(caretMoved_, false) && (caret.line != caret_.line || caret.col != caret_.col);
        sourceTop_ = top;
        caret_ = caret;
        if (scrolled) matchCenter();
        if (moved) showCaretRow(false);
    }

    void matchCenter() {
        auto& e = shell_.editor();
        auto& pane = side_->pane();
        const int line = shown_->lines.nearest(e.firstVisibleLine() + e.visibleLines() / 2);
        const int row = bestRow(shown_->rows, line, centerRow());
        if (row >= 0) pane.scrollToRow(row, true);
    }

    void showCaretRow(bool center) {
        auto& pane = side_->pane();
        const int line = shell_.editor().caret().line;
        setActive(shown_->lines.origin(line));
        const int top = pane.topRow(), row = bestRow(shown_->rows, shown_->lines.nearest(line), top);
        if (row >= 0 && (center || row < top || row >= top + pane.visibleRows())) pane.scrollToRow(row, true);
    }

    // 右を、今のソースの位置に合わせ直す
    void alignToSource(bool center) {
        auto& e = shell_.editor();
        sourceTop_ = e.firstVisibleLine();
        caret_ = e.caret();
        caretMoved_ = false;
        const bool caretShown = caret_.line >= sourceTop_ && caret_.line < sourceTop_ + e.visibleLines();
        if (caretShown) showCaretRow(center);
        else {
            setActive(shown_->lines.origin(caret_.line));
            matchCenter();
        }
    }

    // ---- 右 → ソース ----

    int centerRow() const {
        const auto& pane = side_->pane();
        return std::clamp(pane.topRow() + pane.visibleRows() / 2, 0, std::max(static_cast<int>(pane.rows().size()) - 1, 0));
    }

    void scrollSource(int line) {
        auto& e = shell_.editor();
        e.scrollTo(line, true);
        sourceTop_ = e.firstVisibleLine();
    }

    void paneScrolled() {
        if (!linked()) return;
        const int line = shown_->lines.current(sourceLineAt(shown_->rows, centerRow()));
        if (line >= 0) scrollSource(line);
    }

    void rowSelected(int row) {
        if (!linked()) return;
        const int origin = sourceLineAt(shown_->rows, row), line = shown_->lines.current(origin);
        setActive(origin);
        const int top = shell_.editor().firstVisibleLine();
        if (line >= 0 && (line < top || line >= top + shell_.editor().visibleLines())) scrollSource(line);
    }

    void rowActivated(int row) {
        if (!shown_) return;
        const int line = shown_->lines.current(sourceLineAt(shown_->rows, row));
        if (line < 0) return;
        const fs::path path = shown_->path;
        auto& e = shell_.editor();
        const editor::Document* d = e.find(path);
        const std::string text = d ? d->lineText(line) : std::string();
        const size_t indent = text.find_first_not_of(" \t");
        e.open(path, line, indent == std::string::npos ? 0 : static_cast<int>(indent));
    }

    // ---- テスト ----

    json::Value testState() const {
        auto o = json::Value::makeObject();
        const bool rows = open_ && shown_;
        auto marked = json::Value::makeArray();
        if (linked())
            for (const int r : rowsForLine(shown_->rows, active_)) marked.push(r);
        o.set("visible", open_).set("status", status()).set("title", headerTitle());
        o.set("note", note().first).set("rows", rows ? shown_->rows.size() : 0).set("top", rows ? side_->pane().topRow() : 0);
        o.set("visibleRows", rows ? side_->pane().visibleRows() : 0).set("highlight", std::move(marked));
        o.set("centerSource", rows ? sourceLineAt(shown_->rows, centerRow()) : 0).set("message", open_ ? side_->message() : "");
        return o;
    }

    json::Value testOp(const json::Value& v) {
        if (!open_) return json::Value::makeObject().set("error", "アセンブリが開いていない");
        auto& pane = side_->pane();
        if (v["scroll"].isNumber()) {
            pane.scrollToRow(v["scroll"].integer(), false);
            paneScrolled();
        }
        if (v["select"].isNumber()) rowSelected(v["select"].integer());
        return json::Value::makeObject();
    }

    Shell& shell_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::unique_ptr<asmview::Generator> generator_;
    std::unique_ptr<AsmSide> side_;
    bool open_ = false;

    std::vector<std::unique_ptr<Entry>> cache_;  // 先頭が最新
    Entry* shown_ = nullptr;
    LineTrack compiling_;             // 生成中の内容
    unsigned running_ = 0;            // 生成の番号。増えたら前のものは捨てる
    bool pending_ = false;            // 生成中か、これから始める
    bool waiting_ = false;            // 構成を待っている

    editor::Document* tinted_ = nullptr;
    int active_ = 0;      // 強調している行 (生成時の行、1 始まり)
    int sourceTop_ = -1;  // 最後に合わせたときの編集の位置
    lsp::Pos caret_{-1, 0};
    bool caretMoved_ = false, awake_ = false;
};

}  // namespace

std::unique_ptr<Feature> makeAsmFeature(Shell& shell) { return std::make_unique<AsmFeature>(shell); }

}  // namespace app
