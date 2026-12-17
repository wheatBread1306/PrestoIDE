#include "app/completion_session.h"

#include <algorithm>
#include <set>

#include "app/code_logic.h"
#include "Scintilla.h"
#include "editor/sci.h"

namespace app {

namespace {

bool nameChar(char c, bool include) {
    const auto u = static_cast<unsigned char>(c);
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || u == '_' || u >= 0x80 || (include && (u == '.' || u == '-' || u == '+'));
}

bool includeLine(const std::string& s) {
    const size_t hash = s.find_first_not_of(" \t");
    if (hash == std::string::npos || s[hash] != '#') return false;
    const size_t word = s.find_first_not_of(" \t", hash + 1);
    return word != std::string::npos && s.compare(word, 7, "include") == 0;
}

// edits を当てた後の、main の文字列の終わり
lsp::Pos endAfter(const lsp::TextEdit& main, const std::vector<lsp::TextEdit>& others) {
    const auto lines = [](const std::string& s) { return static_cast<int>(std::ranges::count(s, '\n')); };
    const auto tail = [](const std::string& s) {
        const size_t n = s.rfind('\n');
        return static_cast<int>(n == std::string::npos ? s.size() : s.size() - n - 1);
    };
    lsp::Pos at = main.range.start;
    const lsp::Pos start = at;
    for (const auto& e : others) {
        const lsp::Pos end = e.range.end;
        if (end.line > start.line || (end.line == start.line && end.col > start.col)) continue;  // 後ろの編集は影響しない
        at.line += lines(e.text) - (end.line - e.range.start.line);
        if (end.line == start.line) at.col += tail(e.text) - end.col + (lines(e.text) ? 0 : e.range.start.col);
    }
    if (const int n = lines(main.text)) return {at.line + n, tail(main.text)};
    return {at.line, at.col + static_cast<int>(main.text.size())};
}

}  // namespace

std::vector<lsp::TextEdit> withEol(std::vector<lsp::TextEdit> edits, editor::Eol eol) {
    for (auto& e : edits) {
        if (e.text.find('\n') == std::string::npos) continue;
        std::string fixed;
        for (size_t i = 0; i < e.text.size(); ++i) {
            if (e.text[i] == '\r' && i + 1 < e.text.size() && e.text[i + 1] == '\n') continue;
            if (e.text[i] == '\n' && eol == editor::Eol::CrLf) fixed += '\r';
            fixed += e.text[i];
        }
        e.text = std::move(fixed);
    }
    return edits;
}

CompletionSession::CompletionSession(Shell& shell, CodeHosts& hosts) : shell_(shell), hosts_(hosts) {}

std::string CompletionSession::lineText() const { return document_->lineText(line_); }

void CompletionSession::begin(char trigger) {
    close();
    auto* d = shell_.editor().active();
    if (!d || !hosts_.handles(d) || d->readOnly() || !hosts_.clientFor(d) || SendMessageW(shell_.editor().sciHwnd(), SCI_GETSELECTIONS, 0, 0) > 1) {
        document_ = nullptr;
        return;
    }
    document_ = d;
    const lsp::Pos at = shell_.editor().caret();
    line_ = at.line;
    start_ = at.col;
    const std::string text = lineText();
    include_ = includeLine(text);
    while (start_ > 0 && nameChar(text[static_cast<size_t>(start_) - 1], include_)) --start_;
    lastCol_ = at.col;
    began_ = std::chrono::steady_clock::now();
    firstMs_ = serverMs_ = -1;
    useRemembered();
    if (document_) request(trigger);  // 前回の候補を出しても、最新を取り直す
}

// end の前が "std::chrono::" の形なら、その文字列。式や型引数が絡むものは、前回と同じ意味とは限らないので空
std::string CompletionSession::scopeBefore(const std::string& line, int end) {
    const auto to = static_cast<size_t>(end);
    size_t from = to;
    while (from >= 2 && line[from - 1] == ':' && line[from - 2] == ':') {
        size_t name = from - 2;
        while (name > 0 && nameChar(line[name - 1], false)) --name;
        if (name == from - 2) return {};
        from = name;
    }
    if (from == to || (from > 0 && (line[from - 1] == '.' || line[from - 1] == '>' || line[from - 1] == ':'))) return {};
    return line.substr(from, to - from);
}

namespace {

// additional が触る行までの内容
std::string headOf(const editor::Document& d, const lsp::CompletionList& list) {
    int last = -1;
    for (const auto& i : list.items)
        for (const auto& e : i.additional) last = std::max(last, e.range.end.line);
    std::string r;
    for (int line = 0; line <= last; ++line) r += d.lineText(line) + "\n";
    return r;
}

}  // namespace

void CompletionSession::remember(const editor::Document* d, const std::string& scope, lsp::CompletionList list, bool whole) {
    if (scope.empty() || list.items.empty()) return;
    const auto old = std::ranges::find_if(remembered_, [&](const Remembered& r) { return r.document == d && r.scope == scope; });
    if (old != remembered_.end()) {
        // clangd は 100 件ずつしか返さないので、これまでに見たものと合わせていく。並びは、絞らずに頼んだ分を先にする
        if (headOf(*d, old->list) == old->head) {
            if (!whole) std::swap(list.items, old->list.items);
            // 関数は引数の違うものを別に残す。型は、索引と解析で表記が違うことがある
            const auto key = [](const lsp::CompletionItem& i) { return i.kind >= 2 && i.kind <= 4 ? i.label : i.edit.text; };
            std::set<std::string> have;
            for (const auto& i : list.items) have.insert(key(i));
            for (auto& i : old->list.items)
                if (list.items.size() < 1000 && have.insert(key(i)).second) list.items.push_back(std::move(i));
        }
        remembered_.erase(old);
    }
    std::string head = headOf(*d, list);
    remembered_.insert(remembered_.begin(), {d, scope, std::move(head), std::move(list)});
    if (remembered_.size() > 8) remembered_.pop_back();
}

// 開いた文書に既にある "std::" の直後で一度頼んでおき、最初の 1 回も待たせない
void CompletionSession::warm() {
    const auto* d = hosts_.clangd.activeCpp();
    if (!d || document_ || !hosts_.clangd.client() || !hosts_.clangd.analyzed(d) || !warmed_.insert(d).second) return;
    const std::string scope = "std::";
    for (int line = 0; line < d->lineCount(); ++line) {
        const std::string text = d->lineText(line);
        for (size_t at = text.find(scope); at != std::string::npos; at = text.find(scope, at + 1)) {
            const int col = static_cast<int>(at + scope.size());
            if (scopeBefore(text, col) != scope || completionTrigger(std::string_view(text).substr(0, static_cast<size_t>(col))) != ':') continue;
            hosts_.clangd.flush();
            hosts_.clangd.client()->completion(d->path(), {line, col}, ':', [this, d, scope, version = d->version()](lsp::CompletionList list) {
                if (warmed_.contains(d) && d->version() == version) remember(d, scope, std::move(list), true);
            });
            return;
        }
    }
}

void CompletionSession::useRemembered() {
    const std::string scope = scopeBefore(lineText(), start_);
    const auto it = std::ranges::find_if(remembered_, [&](const Remembered& r) { return r.document == document_ && r.scope == scope; });
    if (scope.empty() || it == remembered_.end()) return;
    lsp::CompletionList list = it->list;
    if (headOf(*document_, list) != it->head) {  // #include の並びが変わった。足す位置が違うので使わない
        remembered_.erase(it);
        return;
    }
    for (auto& i : list.items) i.edit.range = {{line_, start_}, {line_, start_}};
    list.incomplete = true;  // 寄せ集めなので、足りない分は応答を待つ
    use(std::move(list), start_);
}

void CompletionSession::request(char trigger) {
    auto* client = hosts_.clientFor(document_);
    if (!client) return close();
    if (inFlight_) {  // 打つのが速いときに、応答を捨て続けて何も出ないことがないように、1 つずつ頼む
        again_ = true;
        return;
    }
    hosts_.flush();
    const lsp::Pos at = shell_.editor().caret();
    inFlight_ = true;
    client->completion(document_->path(), at, trigger, [this, at, n = sequence_](lsp::CompletionList list) {
        if (n != sequence_ || !document_) return;
        inFlight_ = false;
        if (serverMs_ < 0) serverMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began_).count();
        received(std::move(list), at);
    });
}

void CompletionSession::received(lsp::CompletionList list, lsp::Pos at) {
    if (shell_.editor().active() != document_ || shell_.editor().caret().line != line_) return close();
    const bool again = std::exchange(again_, false);
    if (list.items.empty()) {
        if (again) request('\0');
        else if (list_.items.empty()) close();
        return;
    }
    const auto& range = list.items.front().edit.range;
    if (range.start.line == line_ && range.start.col <= at.col) start_ = range.start.col;
    const std::string scope = scopeBefore(lineText(), start_);
    const bool whole = at.col == start_, more = whole && list.incomplete && !scope.empty();
    remember(document_, scope, list, whole);
    if (more) useRemembered();  // 届いた 100 件だけにすると、続きを打ったときに足りない
    else use(std::move(list), at.col);
    if (!document_) return;
    if (again && needsMore()) request('\0');
}

void CompletionSession::use(lsp::CompletionList list, int requestedCol) {
    const bool had = visible() && popup_->selected() > 0;
    const std::string chosen = had ? popup_->itemAt(popup_->selected()).label : std::string();
    list_ = std::move(list);
    requestCol_ = requestedCol;
    if (!popup_) {
        popup_ = std::make_unique<CompletionPopup>(shell_.hwnd());
        popup_->clicked = [this] { accept(); };
    }
    popup_->setItems(list_.items);
    refresh();
    if (had && visible()) {  // 取り直しで、動かした選択を先頭に戻さない
        for (int i = 0; i < static_cast<int>(popup_->shown().size()); ++i)
            if (popup_->itemAt(i).label == chosen) {
                popup_->move(i, false);
                break;
            }
    }
}

void CompletionSession::typed(unsigned ch) {
    if (document_ && (ch >= 0x80 || nameChar(static_cast<char>(ch), include_))) {
        caretMoved();
        if (document_) return;
    }
    if (document_) close();
    auto* d = shell_.editor().active();
    if (!d || !hosts_.handles(d) || ch == '\n' || ch == '\r') return;
    const lsp::Pos at = shell_.editor().caret();
    if (const auto trigger = completionTrigger(std::string_view(d->lineText(at.line)).substr(0, static_cast<size_t>(at.col)))) begin(*trigger);
}

void CompletionSession::caretMoved() {
    if (!document_) return;
    if (shell_.editor().active() != document_) return close();
    const lsp::Pos at = shell_.editor().caret();
    if (at.line != line_ || at.col < start_) return close();
    if (at.col == lastCol_) return;
    lastCol_ = at.col;
    const std::string text = lineText();
    for (int i = start_; i < at.col && i < static_cast<int>(text.size()); ++i)
        if (!nameChar(text[static_cast<size_t>(i)], include_)) return close();
    if (!list_.items.empty()) refresh();
    if (document_ && needsMore()) request('\0');
}

// clangd は頼んだ位置までの文字で絞って返すので、それより前へ消したときも足りない
bool CompletionSession::needsMore() const { return list_.items.empty() || list_.incomplete || shell_.editor().caret().col < requestCol_; }

void CompletionSession::refresh() {
    const lsp::Pos at = shell_.editor().caret();
    if (at.line != line_ || at.col < start_) return close();
    prefix_ = lineText().substr(static_cast<size_t>(start_), static_cast<size_t>(at.col - start_));
    auto shown = filterCompletions(list_.items, prefix_);
    const auto typedAll = [&](int i) {
        const auto& item = list_.items[static_cast<size_t>(i)];
        return item.edit.text == prefix_ && item.additional.empty();
    };
    if (shown.empty() || (shown.size() == 1 && typedAll(shown.front()))) return popup_->hide();  // 続けて打てば、また出ることがある
    popup_->setShown(std::move(shown));
    above_ = popup_->place(shell_.editor().screenPoint({line_, start_}), shell_.editor().lineHeightPx());
    if (firstMs_ < 0) firstMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began_).count();
    placed();
}

void CompletionSession::scrolled() {
    if (!visible()) return;
    const int top = shell_.editor().firstVisibleLine();
    if (line_ < top || line_ >= top + shell_.editor().visibleLines()) return close();
    above_ = popup_->place(shell_.editor().screenPoint({line_, start_}), shell_.editor().lineHeightPx());
    placed();
}

void CompletionSession::close() {
    ++sequence_;
    inFlight_ = again_ = false;
    document_ = nullptr;
    above_ = false;
    if (popup_) {
        popup_->hide();
        popup_->setShown({});
    }
    list_ = {};
}

bool CompletionSession::key(const ui::KeyChord& k) {
    if (!visible() || k.ctrl || k.alt || k.shift) return false;
    switch (k.vk) {
        case VK_UP: popup_->move(-1, false); return true;
        case VK_DOWN: popup_->move(1, false); return true;
        case VK_PRIOR: popup_->move(-1, true); return true;
        case VK_NEXT: popup_->move(1, true); return true;
        case VK_ESCAPE: close(); return true;
        case VK_RETURN:
        case VK_TAB: {
            const auto& item = popup_->itemAt(popup_->selected());
            if (item.edit.text == prefix_ && item.additional.empty()) {  // 打ち終えている。Enter は改行として通す
                close();
                return false;
            }
            accept();
            return true;
        }
        default: return false;
    }
}

void CompletionSession::accept() {
    if (!visible() || !document_) return;
    auto& editor = shell_.editor();
    auto* d = document_;
    const lsp::CompletionItem item = popup_->itemAt(popup_->selected());
    const lsp::Pos at = editor.caret();
    const int requested = requestCol_;
    const bool include = include_;
    close();
    if (editor.active() != d || at.line != item.edit.range.start.line) return;
    lsp::TextEdit main = item.edit;
    if (main.range.end.line == at.line) main.range.end.col = std::max(main.range.end.col + at.col - requested, at.col);  // 頼んだ後に打った分
    auto edits = withEol(item.additional, d->eol());
    main = withEol({main}, d->eol()).front();
    const lsp::Pos end = endAfter(main, edits);
    edits.push_back(main);
    d->applyEdits(std::move(edits));
    editor.setCaret(end);
    if (include && main.text.ends_with('/')) begin('/');  // フォルダを選んだら、続けて中身を出す
}

json::Value CompletionSession::testState() const {
    if (!visible()) return {};
    auto items = json::Value::makeArray();
    for (int i = 0; i < std::min(static_cast<int>(popup_->shown().size()), 50); ++i) items.push(popup_->itemAt(i).label);
    return json::Value::makeObject().set("items", std::move(items)).set("selected", popup_->selected()).set("firstMs", firstMs_).set("serverMs", serverMs_);
}

}  // namespace app
