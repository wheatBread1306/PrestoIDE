// U2: clangd とのつなぎ、補完、説明、移動、修正、問題の一覧
#include <algorithm>
#include <tuple>

#include "app/code_clangd.h"
#include "app/code_hosts.h"
#include "app/code_logic.h"
#include "app/code_plugin_lsp.h"
#include "app/code_tips.h"
#include "app/completion_session.h"
#include "app/features.h"
#include "app/lang_service.h"
#include "app/problems_panel.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "ui/controls.h"

namespace app {

namespace fs = std::filesystem;

namespace {

bool before(lsp::Pos a, lsp::Pos b) { return std::tie(a.line, a.col) < std::tie(b.line, b.col); }

std::string fileName(const fs::path& p) { return core::toUtf8(p.filename().wstring()); }

// どの範囲も、今の内容の中に収まっているか (違う版の編集を当てて壊さないため)
bool fits(const std::vector<lsp::TextEdit>& edits, const std::vector<size_t>& lineLengths) {
    return std::ranges::all_of(edits, [&](const lsp::TextEdit& e) {
        const auto ok = [&](lsp::Pos p) {
            return p.line >= 0 && p.col >= 0 && static_cast<size_t>(p.line) < lineLengths.size() &&
                   static_cast<size_t>(p.col) <= lineLengths[static_cast<size_t>(p.line)];
        };
        return ok(e.range.start) && ok(e.range.end) && !before(e.range.end, e.range.start);
    });
}

std::vector<size_t> lineLengths(const std::string& text) {
    std::vector<size_t> r;
    size_t at = 0;
    for (;;) {
        const size_t end = text.find('\n', at);
        size_t length = std::min(end, text.size()) - at;
        if (length && end != std::string::npos && text[end - 1] == '\r') --length;
        r.push_back(length);
        if (end == std::string::npos) return r;
        at = end + 1;
    }
}

class CodeFeature final : public Feature, public LangService {
public:
    explicit CodeFeature(Shell& shell)
        : shell_(shell), clangd_(shell), pluginLsp_(shell), hosts_(clangd_, pluginLsp_),
          problems_(shell, hosts_), tips_(shell, hosts_), completion_(shell, hosts_) {
        shell_.lang = this;
        clangd_.suppressStatus = [this] { return pluginLsp_.handles(shell_.editor().active()); };
        auto& e = shell_.editor();
        e.keyFilter = [this](const ui::KeyChord& k) { return completion_.key(k) || (k == ui::KeyChord{VK_ESCAPE} && tips_.escape()); };
        e.typed.connect([this](editor::Document*, unsigned ch) {
            tips_.typed(ch);
            completion_.typed(ch);
            tips_.setBelow(completion_.above());
        });
        e.caretMoved.connect([this] {
            completion_.caretMoved();
            tips_.caretMoved();
            tips_.setBelow(completion_.above());
        });
        e.viewScrolled.connect([this] {
            completion_.scrolled();
            tips_.scrolled();
        });
        e.activated.connect([this](editor::Document* d) {
            dismiss();
            if (!pluginLsp_.handles(d)) clangd_.refreshStatus();
        });
        e.closing.connect([this](editor::Document* d) {
            dismiss();
            completion_.forget(d);
        });
        clangd_.diagnosticsChanged.connect([this] { completion_.warm(); });
        e.dwell.connect([this](lsp::Pos pos, POINT) {
            if (!completion_.visible()) tips_.hover(pos, true);
        });
        e.dwellEnd.connect([this] { tips_.mouseLeft(); });
        e.ctrlClicked.connect([this](lsp::Pos pos) { definition(pos); });
        completion_.placed.connect([this] {
            tips_.hideAllButSignature();
            tips_.setBelow(completion_.above());
        });
        shell_.windowActivated.connect([this](bool active) {
            if (!active) dismiss();
        });
        addCommands();
        shell_.addTestState("code", [this] { return testState(); });
    }

    ~CodeFeature() override {
        shell_.lang = nullptr;
        shell_.editor().keyFilter = nullptr;
    }

    lsp::Client* client() const override { return clangd_.client(); }
    lsp::Client* clientFor(const editor::Document* d) const override { return hosts_.clientFor(d); }
    void flush() override { hosts_.flush(); }
    bool indexing() const override { return clangd_.indexing(); }
    bool applyFileEdits(const std::vector<lsp::FileEdit>& edits) override;
    void goTo(const std::vector<lsp::Location>& places) override;
    std::vector<FileDiagnostics> clangdDiagnostics() const override { return clangd_.diagnostics(); }
    std::vector<FileDiagnostics> allDiagnostics() const override { return hosts_.diagnostics(); }
    std::vector<project::Diagnostic> buildDiagnostics() const override { return problems_.buildDiagnostics(); }
    void setCheckDiagnostics(const fs::path& file, const std::string& source, std::vector<lsp::Diagnostic> list) override {
        pluginLsp_.setExternalDiagnostics(file, source, std::move(list));
    }

private:
    void addCommands();
    void dismiss() {
        completion_.close();
        tips_.hide();
    }
    bool ready();  // clangd に頼めるか。だめなら理由を出す
    void definition(lsp::Pos pos);
    void fix();
    void switchHeader();
    json::Value testState() const;

    Shell& shell_;
    ClangdHost clangd_;
    PluginLspHost pluginLsp_;
    CodeHosts hosts_;
    ProblemsPanel problems_;
    CodeTips tips_;
    CompletionSession completion_;
    int sequence_ = 0;  // 移動と修正。新しい操作をしたら、前の応答は捨てる
};

void CodeFeature::addCommands() {
    const auto add = [this](const char* id, const char* title, std::vector<std::string> keys, Group group, std::function<void()> run) {
        Command c;
        c.id = id;
        c.title = title;
        c.keys = std::move(keys);
        c.run = std::move(run);
        c.group = group;
        if (c.id == "panel.problems") c.inTerminal = true;
        else c.enabled = [this] { return shell_.editor().active() != nullptr; };
        shell_.commands().add(std::move(c));
    };
    const auto step = [this](int direction) {
        dismiss();
        problems_.step(direction, [this](const std::string& text) { tips_.problem(text); });
    };
    add("panel.problems", core::tr("問題"), {"Alt+6"}, Group::View, [this] { problems_.toggle(); });
    add("code.nextProblem", core::tr("次の問題 (エラー、警告、情報) へ移動"), {"F2"}, Group::Go, [step] { step(1); });
    add("code.prevProblem", core::tr("前の問題 (エラー、警告、情報) へ移動"), {"Shift+F2"}, Group::Go, [step] { step(-1); });
    add("code.fix", core::tr("クイック フィックス"), {"Alt+Enter"}, Group::Code, [this] { fix(); });
    add("code.complete", core::tr("候補をトリガー"), {"Ctrl+Space"}, Group::Code, [this] {
        if (ready()) completion_.begin('\0');
    });
    add("code.signature", core::tr("パラメーター ヒントをトリガー"), {"Ctrl+P"}, Group::Code, [this] {
        if (ready()) tips_.signature();
    });
    add("code.hover", core::tr("ホバーの表示"), {"Ctrl+Q"}, Group::Code, [this] {
        completion_.close();
        if (ready()) tips_.hover(shell_.editor().caret(), false);
    });
    add("code.definition", core::tr("定義へ移動"), {"Ctrl+B"}, Group::Go, [this] { definition(shell_.editor().caret()); });
    add("code.switchHeader", core::tr("ヘッダー/ソースの切り替え"), {"F10"}, Group::Go, [this] { switchHeader(); });
}

bool CodeFeature::ready() {
    auto* d = shell_.editor().active();
    if (d && hosts_.handles(d)) {
        if (hosts_.clientFor(d)) return true;
        clangd_.flash(clangd_.handles(d) ? core::tr("clangd が動いていません") : core::tr("言語サーバーが動いていません"));
        return false;
    }
    clangd_.flash(clangd_.activeCpp() ? core::tr("clangd が動いていません") : core::tr("この種類のファイルには言語サーバーがありません"));
    return false;
}

// ---- 移動 ----

void CodeFeature::definition(lsp::Pos pos) {
    dismiss();
    if (!ready()) return;
    auto* d = shell_.editor().active();
    auto* client = hosts_.clientFor(d);
    if (!d || !client) return;
    hosts_.flush();
    client->definition(d->path(), pos, [this, path = d->path(), version = d->version(), n = ++sequence_](std::vector<lsp::Location> places) {
        auto* now = shell_.editor().active();
        if (n != sequence_ || !now || now != shell_.editor().find(path) || now->version() != version) return;
        if (places.empty()) clangd_.flash(core::tr("定義が見つかりません"));
        else goTo(places);
    });
}

void CodeFeature::goTo(const std::vector<lsp::Location>& places) {
    if (places.empty()) return;
    const auto jump = [this](const lsp::Location& p) { shell_.editor().open(p.file, p.range.start.line, p.range.start.col); };
    if (places.size() == 1) return jump(places.front());
    std::vector<ui::PickItem> items;
    for (const auto& p : places) {
        ui::PickItem i;
        i.icon = ui::Icon::Code;
        i.text = fileName(p.file) + ":" + std::to_string(p.range.start.line + 1);
        if (const auto* d = shell_.editor().find(p.file)) {
            i.detail = d->lineText(p.range.start.line);
            i.detail.erase(0, std::min(i.detail.find_first_not_of(" \t"), i.detail.size()));
        }
        const fs::path folder = p.file.parent_path(), relative = folder.lexically_relative(shell_.root());
        i.right = core::pathUtf8(relative.empty() || *relative.begin() == L".." ? folder : relative);
        items.push_back(std::move(i));
    }
    ui::PickOptions o;
    o.placeholder = core::tr("移動先");
    ui::pick(shell_.hwnd(), std::move(items), std::move(o), [jump, places](int i) { jump(places[static_cast<size_t>(i)]); });
}

void CodeFeature::switchHeader() {
    dismiss();
    auto* d = shell_.editor().active();
    if (!d) return;
    // clangd が分からないときと動いていないときは、同じ場所の同じ名前から探す
    const auto finish = [this, path = d->path()](fs::path to) {
        if (to.empty()) {
            const std::wstring own = path.extension().wstring();
            const bool header = !own.empty() && towlower(own[1]) == L'h';
            std::error_code ec;
            for (const wchar_t* x : {L".cpp", L".cc", L".cxx", L".c", L".h", L".hpp", L".hh", L".hxx"}) {
                fs::path p = path;
                p.replace_extension(x);
                if ((x[1] == L'h') == header || !fs::is_regular_file(p, ec)) continue;
                to = p;
                break;
            }
        }
        if (to.empty()) clangd_.flash(core::tr("対応するファイルが見つかりません"));
        else shell_.editor().open(to);
    };
    if (!clangd_.handles(d) || !clangd_.client()) return finish({});
    clangd_.flush();
    clangd_.client()->switchSourceHeader(d->path(), [this, finish, path = d->path(), n = ++sequence_](fs::path to) {
        const auto* now = shell_.editor().active();
        if (n == sequence_ && now && now == shell_.editor().find(path)) finish(std::move(to));
    });
}

// ---- 修正 ----

void CodeFeature::fix() {
    dismiss();
    if (!ready()) return;
    auto* d = shell_.editor().active();
    auto* client = hosts_.clientFor(d);
    if (!d || !client) return;
    const lsp::Range range = shell_.editor().selection();
    std::vector<lsp::Diagnostic> touching, onLine;
    for (const auto& x : hosts_.diagnosticsOf(d->path())) {
        if (!before(range.end, x.range.start) && !before(x.range.end, range.start)) touching.push_back(x);
        else if (x.range.start.line <= range.end.line && x.range.end.line >= range.start.line) onLine.push_back(x);
    }
    if (touching.empty()) touching = std::move(onLine);  // 波線にぴったり合わせなくてよいように
    hosts_.flush();
    client->codeActions(d->path(), range, std::move(touching),
                                  [this, path = d->path(), version = d->version(), n = ++sequence_](std::vector<lsp::CodeAction> list) {
        const auto current = [this, path, version, n] {
            const auto* now = shell_.editor().active();
            return n == sequence_ && now && now == shell_.editor().find(path) && now->version() == version;
        };
        if (!current()) return;
        if (list.empty()) return clangd_.flash(core::tr("修正の候補はありません"));
        std::ranges::stable_sort(list, std::ranges::greater{}, &lsp::CodeAction::preferred);
        std::vector<ui::PickItem> items;
        for (const auto& a : list) {
            ui::PickItem i;
            i.text = a.title;
            if (a.edits.size() > 1) i.right = core::trf("{} ファイル", a.edits.size());
            items.push_back(std::move(i));
        }
        ui::PickOptions o;
        o.placeholder = core::tr("クイック フィックス");
        ui::pick(shell_.hwnd(), std::move(items), std::move(o), [this, current, list](int i) {
            if (current()) applyFileEdits(list[static_cast<size_t>(i)].edits);
        });
    });
}

bool CodeFeature::applyFileEdits(const std::vector<lsp::FileEdit>& edits) {
    struct OnDisk {
        fs::path file;
        std::string before, after;
    };
    std::vector<OnDisk> disk;
    std::vector<std::pair<editor::Document*, std::vector<lsp::TextEdit>>> open;
    const auto fail = [&](const fs::path& file, const std::string& why) {
        shell_.editor().showNotice({"edits", core::trf("{} を書き換えられません: {}", fileName(file), why), ui::theme::error, {}, nullptr});
        return false;
    };
    // 先に全部を確かめる。1 つでも合わなければ何も書かない
    const char* stale = core::tr("解析した後に内容が変わっています。もう一度試してください");
    for (const auto& f : edits) {
        if (auto* d = shell_.editor().find(f.file)) {
            if (d->readOnly()) return fail(f.file, core::tr("読み取り専用です"));
            if (!fits(f.edits, lineLengths(d->text()))) return fail(f.file, stale);
            open.emplace_back(d, withEol(f.edits, d->eol()));
            continue;
        }
        auto bytes = core::readFile(f.file);
        if (!bytes) return fail(f.file, core::tr("読み取れません"));
        const auto text = editor::decodeFile(*bytes);
        if (!text) return fail(f.file, core::tr("対応していない文字コードです"));
        if (!fits(f.edits, lineLengths(text->text))) return fail(f.file, stale);
        auto after = editor::encodeFile(editor::applyEdits(text->text, withEol(f.edits, text->eol)), text->encoding);
        if (!after) return fail(f.file, core::tr("このファイルの文字コードでは表せない文字があります"));
        disk.push_back({f.file, std::move(*bytes), std::move(*after)});
    }
    for (size_t i = 0; i < disk.size(); ++i) {
        std::string error;
        if (core::writeFileAtomic(disk[i].file, disk[i].after, &error)) continue;
        const fs::path failed = disk[i].file;
        while (i > 0) {  // 半分だけ変わった状態を残さない
            --i;
            core::writeFileAtomic(disk[i].file, disk[i].before);
        }
        return fail(failed, error);
    }
    for (auto& [d, list] : open) d->applyEdits(std::move(list));
    shell_.editor().clearNotice("edits");
    return true;
}

// ---- テスト ----

json::Value CodeFeature::testState() const {
    auto list = json::Value::makeArray();
    for (const auto& p : problems_.rows()) {
        auto o = json::Value::makeObject();
        o.set("file", core::pathUtf8(p.file)).set("line", p.line).set("col", p.col).set("severity", static_cast<int>(p.severity));
        o.set("message", p.message).set("code", p.code).set("build", p.fromBuild);
        list.push(std::move(o));
    }
    auto r = json::Value::makeObject();
    const auto* d = shell_.editor().active();
    r.set("running", d ? hosts_.clientFor(d) != nullptr : clangd_.client() != nullptr)
        .set("analyzed", hosts_.analyzed(d))
        .set("restarts", clangd_.restarts())
        .set("indexing", clangd_.indexing());
    r.set("completion", completion_.testState()).set("problems", std::move(list));
    return r;
}

}  // namespace

std::unique_ptr<Feature> makeCodeFeature(Shell& shell) { return std::make_unique<CodeFeature>(shell); }

}  // namespace app
