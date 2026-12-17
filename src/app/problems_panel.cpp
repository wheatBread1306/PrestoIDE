#include "app/problems_panel.h"

#include <algorithm>
#include <map>

#include "app/code_tips.h"
#include "core/i18n.h"
#include "core/text.h"

namespace app {

namespace theme = ui::theme;

namespace {

std::string oneLine(std::string s) {
    s = s.substr(0, s.find("\n\n"));  // 後ろは補足の注釈
    std::ranges::replace(s, '\n', ' ');
    return s;
}

ui::Row makeRow(const ProblemRow& p) {
    ui::Row r;
    const bool error = p.severity == lsp::Severity::Error, warning = p.severity == lsp::Severity::Warning;
    r.icon = error ? ui::Icon::Error : warning ? ui::Icon::Warning : ui::Icon::Info;
    r.iconColor = error ? theme::error : warning ? theme::warning : theme::textDim;
    r.text = oneLine(p.message);
    if (!p.code.empty()) r.detail = "(" + p.code + ")";
    if (!p.file.empty()) r.right = core::toUtf8(p.file.filename().wstring()) + (p.line > 0 ? ":" + std::to_string(p.line) : "");
    return r;
}

}  // namespace

ProblemsPanel::ProblemsPanel(Shell& shell, CodeHosts& hosts) : shell_(shell), hosts_(hosts), list_(shell.panelParent()) {
    list_.setEmptyText(core::tr("問題は検出されていません"));
    list_.activated.connect([this](int i) { open(i); });
    Panel p;
    p.id = "problems";
    p.title = core::tr("問題");
    p.order = 10;
    p.hwnd = list_.hwnd();
    shell_.addPanel(std::move(p));
    hosts_.clangd.diagnosticsChanged.connect([this] { refresh(); });
    hosts_.plugins.diagnosticsChanged.connect([this] { refresh(); });
    shell_.buildFinished.connect([this](const project::BuildResult& r) {
        if (r.canceled) return;  // 途中までの結果で、前の一覧を消さない
        build_ = r.diagnostics;
        refresh();
    });
    refresh();
}

void ProblemsPanel::refresh() {
    const int before = list_.selected();
    const ProblemRow kept = before >= 0 && before < static_cast<int>(rows_.size()) ? rows_[static_cast<size_t>(before)] : ProblemRow{};
    rows_ = mergeProblems(hosts_.diagnostics(), build_);
    list_.setRows(static_cast<int>(rows_.size()), [this](int i) { return makeRow(rows_[static_cast<size_t>(i)]); });
    if (before >= 0) {  // 同じ項目のうち、行が一番近いもの。上に行が増えると番号も行もずれる
        int best = -1, distance = 0;
        for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
            const ProblemRow& r = rows_[static_cast<size_t>(i)];
            if (r.message != kept.message || r.code != kept.code || r.file != kept.file) continue;
            const int d = std::abs(r.line - kept.line);
            if (best < 0 || d < distance) {
                best = i;
                distance = d;
            }
        }
        if (best >= 0) list_.select(best, false);
    }
    const auto count = [&](lsp::Severity s) { return std::ranges::count(rows_, s, &ProblemRow::severity); };
    const auto errors = count(lsp::Severity::Error), warnings = count(lsp::Severity::Warning);
    shell_.setPanelTitle("problems", core::tr("問題"), errors ? std::to_string(errors) : warnings ? std::to_string(warnings) : "");
    shell_.setProblemCounts(static_cast<int>(errors), static_cast<int>(warnings));
}

void ProblemsPanel::open(int index) {
    if (index < 0 || index >= static_cast<int>(rows_.size())) return;
    const ProblemRow r = rows_[static_cast<size_t>(index)];
    if (!r.file.empty()) shell_.editor().open(r.file, std::max(r.line - 1, 0), std::max(r.col - 1, 0));
}

void ProblemsPanel::toggle() {
    if (list_.focused() && shell_.activePanel() == "problems") shell_.hidePanel();
    else shell_.showPanel("problems", true);
}

void ProblemsPanel::step(int direction, const std::function<void(const std::string&)>& show) {
    const auto* d = shell_.editor().active();
    if (!d) return;
    // 同じ場所の問題はまとめて 1 か所にする
    std::map<std::pair<int, int>, std::string> places;
    for (const auto& r : rows_) {
        if (r.line <= 0 || r.file.empty() || !core::samePath(r.file, d->path())) continue;
        auto& text = places[{r.line - 1, std::max(r.col - 1, 0)}];
        text += (text.empty() ? "" : "\n") + problemText(r.message, r.code);
    }
    if (places.empty()) return hosts_.clangd.flash(core::tr("このファイルに問題はありません"));
    const lsp::Pos at = shell_.editor().caret();
    const std::pair here{at.line, at.col};
    auto it = direction > 0 ? places.upper_bound(here) : places.lower_bound(here);
    if (direction > 0) {
        if (it == places.end()) it = places.begin();
    } else {
        it = std::prev(it == places.begin() ? places.end() : it);
    }
    const auto [pos, text] = *it;
    if (shell_.editor().open(d->path(), pos.first, pos.second)) show(text);
}

}  // namespace app
