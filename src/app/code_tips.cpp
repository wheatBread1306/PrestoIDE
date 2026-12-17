#include "app/code_tips.h"

#include <algorithm>
#include <tuple>

#include "app/code_logic.h"
#include "core/i18n.h"
#include "ui/controls.h"

namespace app {

namespace {

bool before(lsp::Pos a, lsp::Pos b) { return std::tie(a.line, a.col) < std::tie(b.line, b.col); }
bool same(lsp::Pos a, lsp::Pos b) { return a.line == b.line && a.col == b.col; }

}  // namespace

std::string problemText(const std::string& message, const std::string& code) { return code.empty() ? message : message + "  (" + code + ")"; }

CodeTips::CodeTips(Shell& shell, CodeHosts& hosts)
    : shell_(shell), hosts_(hosts), signatureTimer_([this] {
          if (kind_ == Kind::Signature) requestSignature();
      }) {}

void CodeTips::show(Kind kind, lsp::Pos anchor, std::string text, ui::TipOptions options) {
    kind_ = kind;
    anchor_ = anchor;
    caret_ = shell_.editor().caret();
    text_ = std::move(text);
    options_ = options;
    place();
}

void CodeTips::place() {
    auto& e = shell_.editor();
    const int top = e.firstVisibleLine();
    if (anchor_.line < top || anchor_.line > top + e.visibleLines()) return hide();
    POINT p = e.screenPoint(anchor_);
    options_.above = !(kind_ == Kind::Signature && below_);
    if (options_.above) p.y -= e.lineHeightPx();
    ui::showTip(e.sciHwnd(), p, text_, options_);
}

void CodeTips::hide() {
    ++hoverSequence_;
    ++signatureSequence_;
    signatureTimer_.stop();
    if (std::exchange(kind_, Kind::None) != Kind::None) ui::hideTip();
}

void CodeTips::hideAllButSignature() {
    if (kind_ == Kind::None) ++hoverSequence_;  // 引数の応答は待ち続ける
    else if (kind_ != Kind::Signature) hide();
}

bool CodeTips::escape() {
    if (kind_ == Kind::None || ui::activeTip().empty()) return false;
    hide();
    return true;
}

void CodeTips::setBelow(bool below) {
    if (std::exchange(below_, below) != below && kind_ == Kind::Signature) place();
}

// ---- 説明と問題 ----

std::string CodeTips::problemsAt(lsp::Pos pos) const {
    const auto* d = shell_.editor().active();
    std::string r;
    if (!d) return r;
    for (const auto& x : hosts_.diagnosticsOf(d->path())) {
        if (!shownProblem(x) || before(pos, x.range.start) || before(x.range.end, pos)) continue;
        const std::string text = problemText(x.message, x.code);
        if (r.find(text) == std::string::npos) r += (r.empty() ? "" : "\n") + text;
    }
    return r;
}

void CodeTips::problem(const std::string& text) {
    hide();
    show(Kind::Keyboard, shell_.editor().caret(), text);
}

void CodeTips::hover(lsp::Pos pos, bool byMouse) {
    if (byMouse && kind_ == Kind::Signature) return;
    hide();
    auto* d = shell_.editor().active();
    const std::string problems = problemsAt(pos);
    const Kind kind = byMouse ? Kind::Mouse : Kind::Keyboard;
    const lsp::Range word = shell_.editor().wordAt(pos);
    if (!problems.empty()) show(kind, word.start, problems);
    auto* client = hosts_.clientFor(d);
    if (!d || !client) return;
    hosts_.flush();
    const lsp::Pos caret = shell_.editor().caret();
    client->hover(d->path(), pos, [=, this, path = d->path(), version = d->version(), n = ++hoverSequence_](std::string text) {
        auto* now = shell_.editor().active();
        if (n != hoverSequence_ || !now || now != shell_.editor().find(path) || now->version() != version) return;
        if (!byMouse && !same(caret, shell_.editor().caret())) return;
        // 普通の文で頼んでいるので、Markdown で来たときだけ直す (ポインタの ** を消さないため)
        if (text.find("```") != std::string::npos) text = plainText(text);
        while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.pop_back();
        if (text.empty()) {
            if (problems.empty() && !byMouse) hosts_.clangd.flash(core::tr("説明はありません"));
            return;
        }
        show(kind, word.start, problems.empty() ? text : problems + "\n\n" + text);
    });
}

void CodeTips::mouseLeft() {
    if (kind_ == Kind::Mouse) hide();
    else if (kind_ == Kind::None) ++hoverSequence_;  // 待っている分もやめる
}

// ---- 引数 ----

void CodeTips::signature() {
    if (kind_ != Kind::Signature) hide();
    requestSignature();
}

void CodeTips::requestSignature() {
    auto* d = shell_.editor().active();
    auto* client = hosts_.clientFor(d);
    if (!d || !client) return hide();
    hosts_.flush();
    const lsp::Pos at = shell_.editor().caret();
    client->signatureHelp(d->path(), at, [this, at, path = d->path(), n = ++signatureSequence_](lsp::SignatureHelp s) {
        auto* now = shell_.editor().active();
        if (n != signatureSequence_ || !now || now != shell_.editor().find(path) || shell_.editor().caret().line != at.line) return;
        if (s.label.empty()) {
            if (kind_ == Kind::Signature) hide();
            return;
        }
        ui::TipOptions o;
        o.code = true;
        o.strongStart = s.activeStart;
        o.strongEnd = s.activeEnd;
        // 打っている間に左右へ動かないよう、出し始めた場所に置いたままにする
        const bool keep = kind_ == Kind::Signature && anchor_.line == at.line && anchor_.col <= at.col;
        show(Kind::Signature, keep ? anchor_ : at, s.label, o);
    });
}

// ---- 打つ、動く ----

void CodeTips::typed(unsigned ch) {
    hideAllButSignature();
    if (ch == '(' || ch == ',') signature();
    else if (ch == ')' || ch == '\n' || ch == '\r') hide();
}

void CodeTips::caretMoved() {
    if (kind_ == Kind::None || kind_ == Kind::Mouse) return;
    const lsp::Pos at = shell_.editor().caret();
    if (same(at, caret_)) return;
    if (kind_ == Kind::Keyboard || at.line != caret_.line) return hide();
    caret_ = at;
    signatureTimer_.start(80);  // 今の引数が変わったかもしれない
}

void CodeTips::scrolled() {
    if (kind_ == Kind::Mouse) hide();
    else if (kind_ != Kind::None) place();
}

}  // namespace app
