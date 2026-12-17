#include "app/debug_disasm.h"

#include <algorithm>
#include <format>

#include "app/debug_text.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace theme = ui::theme;

namespace {
constexpr int kBefore = 30, kAfter = 70, kMore = 80, kEdge = 10;
constexpr size_t kLimit = 4000;  // これ以上は取り足さない
}  // namespace

DebugDisasm::DebugDisasm(Shell& shell, DebugLines& lines) : shell_(shell), lines_(lines) {}

DebugDisasm::~DebugDisasm() { end(); }

void DebugDisasm::open(bool explicitByUser) {
    if (shown_) return;
    if (!explicitByUser && closedByUser_) return;
    closedByUser_ = false;
    if (!pane_) {
        pane_ = AsmPane::create(shell_.sideParent());
        pane_->scrolledByUser.connect([this] { checkEdges(); });
        pane_->rowSelected.connect([this](int row) {
            if (row >= 0 && row < static_cast<int>(rows_.size())) pane_->highlight(rows_[static_cast<size_t>(row)].sourceLine);
            showSource(row, false);
        });
        pane_->rowActivated.connect([this](int row) { showSource(row, true); });
        pane_->shown = [this](bool on) {
            if (!on) return clearTints();
            if (shown_) tint();
        };
    }
    shown_ = true;
    shell_.setSide(Side::Debug, pane_.get(), [this] { closeByUser(); });
}

void DebugDisasm::closeByUser() {
    if (!shown_) return;
    closedByUser_ = true;
    shown_ = false;
    clearTints();
    shell_.setSide(Side::Debug, nullptr);
}

void DebugDisasm::reopen() {
    open(true);
    if (session_ && lastFrame_) show(*session_, *lastFrame_);
    focus();
}

void DebugDisasm::focus() {
    if (!shown_) return;
    shell_.showSide(Side::Debug, false);
    pane_->focusText();
}

void DebugDisasm::show(dap::Debugger& session, const dap::Frame& frame) {
    session_ = &session;
    lastFrame_ = frame;
    open(false);
    if (!shown_) return;
    live_ = true;
    ++request_;
    up_ = down_ = false;
    address_ = frame.address;
    function_ = frame.name;
    note_ = frame.file.empty() ? core::tr("ソースがありません") : core::tr("ここで F8 / F7 を押すと 1 命令ずつ進みます");
    pane_->setStale(false);
    const bool sameFile = core::samePath(file_, frame.file) || frame.file.empty();
    if (!frame.file.empty()) file_ = frame.file;
    header();
    // 今の命令が範囲にある間は取り直さない
    if (rowOf(address_) >= 0) {
        if (!sameFile) buildRows();
        place(false);
        tint();
        checkEdges();
        return;
    }
    if (!address_) {
        setInstructions({}, false);
        return;
    }
    fetch(address_, kBefore, kAfter, [this](std::vector<dap::Instruction> list) {
        if (list.empty()) {
            note_ = core::tr("逆アセンブリを取得できません");
            header();
        }
        setInstructions(std::move(list), false);
        place(true);
        tint();
        checkEdges();
    });
}

// 前の分にコードでない所 (.text の先頭より前など) が入ると、アダプタは全部の命令の関数名と行を落とす。
// 名前が 1 つもなければ、前を減らして取り直す。最後までなければ、本当に名前の無い所
void DebugDisasm::fetch(uint64_t address, int before, int after, Done done, std::vector<dap::Instruction> bare) {
    session_->disassemble(address, before, after, [=, this, n = request_](std::vector<dap::Instruction> list) {
        if (n != request_) return;
        if (std::ranges::any_of(list, [](const auto& i) { return !i.function.empty(); })) return done(std::move(list));
        if (before == 0) return done(bare.empty() ? std::move(list) : bare);
        fetch(address, before / 2, after, done, bare.empty() ? std::move(list) : bare);
    });
}

void DebugDisasm::running() {
    ++request_;
    up_ = down_ = false;
    live_ = false;
    if (!pane_) return;
    pane_->setCurrent(-1);
    pane_->setStale(true);
}

void DebugDisasm::end() {
    ++request_;
    live_ = false;
    closedByUser_ = false;
    session_ = nullptr;
    lastFrame_.reset();
    address_ = 0;
    clearTints();  // アセンブリの画面が色を塗り直す前に消す
    if (shown_) {
        shown_ = false;
        shell_.setSide(Side::Debug, nullptr);
    }
    if (pane_) {
        setInstructions({}, false);
        pane_->highlight(0);
    }
    file_.clear();
}

void DebugDisasm::header() {
    const bool warn = note_ == core::tr("逆アセンブリを取得できません") || note_ == core::tr("ソースがありません");
    pane_->setHeader(function_.empty() ? core::tr("逆アセンブリ") : shortName(function_), note_, warn ? theme::warning : theme::textDim);
}

int DebugDisasm::rowOf(uint64_t address) const {
    if (!address) return -1;
    const auto it = std::ranges::find(rows_, address, &AsmRow::address);
    return it == rows_.end() ? -1 : static_cast<int>(it - rows_.begin());
}

// 今の命令に ▶ を付け、見える所に出す
bool DebugDisasm::place(bool force) {
    const int row = rowOf(address_);
    pane_->setCurrent(row);
    if (row < 0) return false;
    const int top = pane_->topRow(), bottom = top + pane_->visibleRows();
    if (force || row < top + 2 || row >= bottom - 3) pane_->scrollToRow(row, true);
    return true;
}

void DebugDisasm::setInstructions(std::vector<dap::Instruction> list, bool keep) {
    code_ = std::move(list);
    if (!keep) topDone_ = bottomDone_ = false;
    buildRows();
}

void DebugDisasm::buildRows() {
    rows_.clear();
    std::string function;
    const std::filesystem::path* last = nullptr;
    bool same = false;
    for (const auto& i : code_) {
        if (!i.function.empty() && i.function != function) {
            function = i.function;
            rows_.push_back({shortName(function), 0, true, 0});
        }
        if (!last || *last != i.file) {
            last = &i.file;
            same = !i.file.empty() && core::samePath(i.file, file_);
        }
        rows_.push_back({i.text, same ? i.line : 0, false, i.address});
    }
    pane_->setRows(rows_, true);
    pane_->setCurrent(rowOf(address_));
}

// ---- 取り足し ----

void DebugDisasm::checkEdges() {
    if (!live_ || rows_.empty() || code_.size() > kLimit) return;
    const int top = pane_->topRow(), bottom = top + pane_->visibleRows(), n = static_cast<int>(rows_.size());
    const auto more = [&](bool before) {
        const uint64_t edge = before ? code_.front().address : code_.back().address;
        (before ? up_ : down_) = true;
        fetch(edge, before ? kMore : 0, before ? 0 : kMore, [this, before, edge](std::vector<dap::Instruction> list) {
            (before ? up_ : down_) = false;
            // つなぎ目の命令が合わなければ、境目がずれている。読めない所に当たったときも、そこで終わり
            const auto at = std::ranges::find(list, edge, &dap::Instruction::address);
            const bool longer = at != list.end() && (before ? at != list.begin() : at + 1 != list.end());
            if (!longer || code_.empty() || edge != (before ? code_.front() : code_.back()).address) {
                (before ? topDone_ : bottomDone_) = true;
                return;
            }
            auto merged = std::move(code_);
            if (before) merged.insert(merged.begin(), std::make_move_iterator(list.begin()), std::make_move_iterator(at));
            else merged.insert(merged.end(), std::make_move_iterator(at + 1), std::make_move_iterator(list.end()));
            setInstructions(std::move(merged), true);
            tint();
        });
    };
    if (top < kEdge && !up_ && !topDone_) more(true);
    if (bottom > n - kEdge && !down_ && !bottomDone_) more(false);
}

// ---- ソースとの対応 ----

void DebugDisasm::clearTints() {
    if (auto* d = std::exchange(tinted_, nullptr)) d->setTints({});
}

void DebugDisasm::tint() {
    editor::Document* d = file_.empty() ? nullptr : shell_.editor().find(file_);
    if (d != tinted_) clearTints();
    if (!d || !shown_ || !pane_ || !pane_->visible()) return;
    const auto tints = tintIndexes(rows_);
    std::vector<editor::LineTint> list;
    for (int i = 1; i < static_cast<int>(tints.size()); ++i) {
        const int at = tints[static_cast<size_t>(i)] < 0 ? 0 : lines_.source(file_, i);
        if (at > 0) list.push_back({at - 1, theme::asmTint[tints[static_cast<size_t>(i)]]});
    }
    tinted_ = d;
    d->setTints(std::move(list));
}

void DebugDisasm::closing(const editor::Document* d) {
    if (tinted_ == d) tinted_ = nullptr;
}

void DebugDisasm::edited(const editor::Document& d) {
    if (tinted_ == &d) tint();
}

void DebugDisasm::caretMoved() {
    if (!live_ || !shown_ || !pane_ || !pane_->visible() || rows_.empty()) return;
    auto& e = shell_.editor();
    const editor::Document* d = e.active();
    if (!d || !core::samePath(d->path(), file_)) return;
    const int line = lines_.program(file_, e.caret().line + 1);
    pane_->highlight(line);
    const auto hits = rowsForLine(rows_, line);
    if (hits.empty()) return;
    const int top = pane_->topRow(), bottom = top + pane_->visibleRows();
    if (std::ranges::any_of(hits, [&](int r) { return r >= top && r < bottom; })) return;
    pane_->scrollToRow(bestRow(rows_, line, top), true);
    checkEdges();
}

void DebugDisasm::showSource(int row, bool focusEditor) {
    const int line = lines_.source(file_, sourceLineAt(rows_, row)) - 1;
    if (line < 0) return;
    auto& e = shell_.editor();
    if (focusEditor) {
        e.open(file_, line, 0);
        return;
    }
    const editor::Document* d = e.active();
    if (!d || !core::samePath(d->path(), file_)) return;
    const int top = e.firstVisibleLine();
    if (line < top || line >= top + e.visibleLines()) e.scrollTo(line, true);
}

json::Value DebugDisasm::testState() const {
    const int row = shown_ ? rowOf(address_) : -1;
    auto o = json::Value::makeObject();
    o.set("rows", shown_ ? rows_.size() : 0).set("current", row);
    o.set("currentAddress", row < 0 ? std::string() : std::format("0x{:X}", address_));
    return o;
}

}  // namespace app
