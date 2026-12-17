#include "app/code_clangd.h"

#include <algorithm>

#include "app/code_logic.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "editor/file_text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr size_t kMaxBytes = 4 * 1024 * 1024;
constexpr UINT kSendDelay = 150, kColorDelay = 400;

bool isCpp(const fs::path& p) {
    if (editor::isCppFile(p)) return true;
    if (p.has_extension()) return false;  // <vector> などの標準ヘッダには拡張子がない
    return std::ranges::any_of(p.parent_path(), [](const fs::path& part) {
        return _wcsicmp(part.c_str(), L"include") == 0 || _wcsicmp(part.c_str(), L"c++") == 0;
    });
}

std::string truncateHint(const std::string& s) {
    constexpr size_t kMaxChars = 40;
    size_t chars = 0, cut = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            if (chars == kMaxChars - 1) cut = i;
            if (++chars > kMaxChars) return s.substr(0, cut) + "\xE2\x80\xA6";
        }
    }
    return s;
}

}  // namespace

ClangdHost::ClangdHost(Shell& shell)
    : shell_(shell), sendTimer_([this] { flush(); }),
      colorTimer_([this] {
          for (auto* d : shell_.editor().documents())
              if (const auto it = documents_.find(d); it != documents_.end() && it->second.recolor) requestColors(d);
      }),
      restartTimer_([this] {
          ++restarts_;
          start();
      }),
      flashTimer_([this] {
          flash_.clear();
          updateStatus();
      }),
      resendTimer_([this] {
          for (auto& [d, sync] : documents_) sync.pending = true;
          flush();
      }) {
    auto& e = shell_.editor();
    e.opened.connect([this](editor::Document* d) {
        if (!isCpp(d->path()) || d->text().size() >= kMaxBytes) return;
        documents_[d];
        if (client_) send(d, true);
    });
    e.closing.connect([this](editor::Document* d) {
        if (!documents_.erase(d)) return;
        if (client_) client_->close(d->path());
        if (diagnostics_.erase(core::pathKey(d->path()))) diagnosticsChanged();
    });
    e.changed.connect([this](editor::Document* d) {
        const auto it = documents_.find(d);
        if (it == documents_.end()) return;
        it->second.pending = it->second.recolor = true;
        sendTimer_.start(kSendDelay);
        colorTimer_.start(kColorDelay);
    });
    e.saved.connect([this](editor::Document* d) {
        if (!client_ || !handles(d)) return;
        flush();
        client_->save(d->path());
    });
    shell_.projectOpened.connect([this] { check(false); });
    shell_.projectState.connect([this](project::State s) { check(s == project::State::Ready || s == project::State::Failed); });
    shell_.beforeCleanup.connect([this](std::shared_ptr<void> hold) { suspend(std::move(hold)); });
    shell_.afterCleanup.connect([this] { resume(); });
}

// ---- 起動と再起動 ----

void ClangdHost::check(bool projectReady) {
    const project::Project* p = shell_.project();
    if (!p || gaveUp_ || suspended_) return;
    const fs::path dir = p->compileCommandsDir();
    if (dir.empty() && !projectReady) return;
    if (dir.empty() && client_) return;  // 構成に失敗しても、前の情報で続ける
    fs::path driver;
    if (const auto* c = p->activeConfig(); c && c->toolchain == project::Toolchain::Emscripten) {
        const auto env = p->environment();
        driver = core::findOnPath(env, L"em++.exe");
        if (driver.empty()) driver = core::findOnPath(env, L"em++.bat");
    }
    if (wanted_ && core::samePath(dir, commands_) && core::samePath(driver, queryDriver_)) {
        // 同じ場所に書き直されたかもしれない。clangd が読み直す頃に、もう一度解析させる
        if (projectReady) resendTimer_.start(6000);
        return;
    }
    wanted_ = true;
    commands_ = dir;
    queryDriver_ = driver;
    stop();
    start();
}

void ClangdHost::start() {
    const project::Project* p = shell_.project();
    if (!p || suspended_) return;
    lsp::Options o;
    o.clangd = core::findTool(L"clangd/bin/clangd.exe");  // environment() の PATH で先に見つかるのは VS 付属の別物 (D24)
    if (o.clangd.empty()) {
        giveUp(core::tr("clangd が見つかりません"),
               core::tr("tools\\clangd\\bin\\clangd.exe を探しましたが、ありません。補完とエラー表示は使えません。"),
               core::tr("PrestoIDE のインストーラーをもう一度実行してから、開き直してください。"));
        return;
    }
    o.root = shell_.root();
    o.compileCommandsDir = commands_;
    o.env = p->environment();
    o.queryDriver = queryDriver_;
    lsp::Events e;
    e.onDiagnostics = [this](fs::path file, std::vector<lsp::Diagnostic> list) { received(file, std::move(list)); };
    e.onProgress = [this](std::string message, int percent) {
        progress_ = std::move(message);
        if (progress_.empty()) indexed_ = true;
        percent_ = percent;
        updateStatus();
    };
    e.onExit = [this](std::string reason) { exited(reason); };
    client_ = std::make_unique<lsp::Client>(std::move(o), shell_.post(), std::move(e));
    shell_.setProblems("clangd", {});
    shell_.editor().clearNotice("clangd");
    for (auto* d : shell_.editor().documents())
        if (handles(d)) send(d, true);
    updateStatus();
}

void ClangdHost::stop() {
    restartTimer_.stop();
    resendTimer_.stop();
    client_.reset();
    progress_.clear();
    indexed_ = false;
    for (auto& [d, sync] : documents_) sync = {};
    updateStatus();
}

void ClangdHost::suspend(std::shared_ptr<void> hold) {
    suspended_ = true;
    restartTimer_.stop();
    resendTimer_.stop();
    if (auto c = std::move(client_)) {
        progress_.clear();
        indexed_ = false;
        for (auto& [d, sync] : documents_) sync = {};
        updateStatus();
        // プロセスが完全に終わるまで hold を持ち続ける (onExit は抑止されるため警告は出ない)
        c->stopAsync([hold = std::move(hold)] {});
    }
}

void ClangdHost::resume() {
    if (!suspended_) return;
    suspended_ = false;
    commands_.clear();
    if (const auto* p = shell_.project(); p && !p->compileCommandsDir().empty()) check(true);
}

void ClangdHost::exited(const std::string& reason) {
    stop();
    const ULONGLONG now = GetTickCount64();
    std::erase_if(exits_, [&](ULONGLONG t) { return now - t > 5 * 60 * 1000; });
    exits_.push_back(now);
    if (exits_.size() > 3) {
        giveUp(core::tr("clangd が何度も終了します"), reason,
               core::tr("帯の「再起動」を押してください。続くときは、直前に変更したファイルを確かめてください。"));
        return;
    }
    static constexpr UINT delays[] = {1000, 3000, 10000};
    restartTimer_.start(delays[exits_.size() - 1]);
    updateStatus();
}

void ClangdHost::giveUp(const std::string& title, const std::string& detail, const std::string& fix) {
    gaveUp_ = true;
    shell_.setProblems("clangd", {{title, detail, fix}});
    shell_.editor().showNotice({"clangd", core::trf("{}。補完とエラー表示は止まっています", title), theme::warning,
                                {{core::tr("再起動"), [this] { restartByUser(); }}}, nullptr});
    diagnostics_.clear();  // もう更新されないので、古いまま残さない
    for (auto* d : shell_.editor().documents())
        if (handles(d)) {
            d->setSquiggles({});
            d->setHints({});
        }
    diagnosticsChanged();
    updateStatus();
}

void ClangdHost::restartByUser() {
    if (!shell_.project() || suspended_) return;
    gaveUp_ = false;
    exits_.clear();
    stop();
    ++restarts_;
    if (wanted_) start();
    else check(true);
}

void ClangdHost::updateStatus() {
    if (suppressStatus && suppressStatus()) return;
    if (!flash_.empty()) return shell_.setStatus(StatusSlot::Clangd, flash_, theme::text);
    if (gaveUp_) return shell_.setStatus(StatusSlot::Clangd, core::tr("clangd 停止"), theme::warning);
    if (!client_) return shell_.setStatus(StatusSlot::Clangd, restartTimer_.waiting() ? core::tr("clangd 再起動中") : "", theme::textDim);
    if (progress_.empty()) return shell_.setStatus(StatusSlot::Clangd, "clangd", theme::textDim);
    shell_.setStatus(StatusSlot::Clangd, percent_ >= 0 ? "clangd " + std::to_string(percent_) + "%" : core::tr("clangd インデックス作成中"), theme::text);
}

void ClangdHost::flash(const std::string& text) {
    flash_ = text;
    flashTimer_.start(3000);
    updateStatus();
}

// ---- 文書 ----

editor::Document* ClangdHost::activeCpp() const {
    auto* d = shell_.editor().active();
    return d && handles(d) ? d : nullptr;
}

void ClangdHost::send(editor::Document* d, bool open) {
    Sync& s = documents_[d];
    s.pending = false;
    if (open) client_->open(d->path(), d->text());
    else client_->change(d->path(), d->text());
    if (open) requestColors(d);
}

void ClangdHost::flush() {
    sendTimer_.stop();
    if (!client_) return;
    for (auto* d : shell_.editor().documents())
        if (const auto it = documents_.find(d); it != documents_.end() && it->second.pending) send(d, false);
}

// ---- 診断 ----

std::vector<ClangdHost::FileDiagnostics> ClangdHost::diagnostics() const {
    std::vector<FileDiagnostics> r;
    for (const auto& [key, value] : diagnostics_) r.push_back(value);
    return r;
}

const std::vector<lsp::Diagnostic>& ClangdHost::diagnosticsOf(const fs::path& file) const {
    static const std::vector<lsp::Diagnostic> none;
    const auto it = diagnostics_.find(core::pathKey(file));
    return it == diagnostics_.end() ? none : it->second.second;
}

bool ClangdHost::analyzed(const editor::Document* d) const {
    const auto it = documents_.find(d);
    return it != documents_.end() && it->second.analyzed;
}

bool ClangdHost::indexing() const {
    if (gaveUp_ || (client_ && commands_.empty())) return false;  // compile_commands.json がなければ、索引は作られない
    return !indexed_ || !progress_.empty();
}

void ClangdHost::received(const fs::path& file, std::vector<lsp::Diagnostic> list) {
    editor::Document* d = shell_.editor().find(file);
    const auto it = documents_.find(d);
    if (!d || it == documents_.end()) return;  // 閉じた後に届いた
    const bool first = !std::exchange(it->second.analyzed, true);
    std::vector<editor::Squiggle> marks;
    for (const auto& x : list)
        if (shownProblem(x)) marks.push_back({x.range, x.severity});
    d->setSquiggles(std::move(marks));
    const std::wstring key = core::pathKey(file);
    if (list.empty()) diagnostics_.erase(key);
    else diagnostics_[key] = {d->path(), std::move(list)};
    diagnosticsChanged();
    if (first) requestColors(d);
}

// ---- 意味の色分け ----

void ClangdHost::requestColors(editor::Document* d) {
    if (!client_) return;
    flush();
    documents_[d].recolor = false;
    client_->semanticTokens(d->path(), [this, path = d->path(), version = d->version()](std::vector<lsp::SemanticToken> tokens) {
        auto* now = shell_.editor().find(path);
        // 空は、解析がまだか失敗。今の色を消さない
        if (now && handles(now) && now->version() == version && !tokens.empty()) applyColors(now, tokens);
    });
    requestHints(d);
}

void ClangdHost::requestHints(editor::Document* d) {
    if (!client_) return;
    const lsp::Range whole{{0, 0}, {d->lineCount(), 0}};
    client_->inlayHints(d->path(), whole, [this, path = d->path(), version = d->version()](std::vector<lsp::InlayHint> list) {
        auto* now = shell_.editor().find(path);
        if (now && handles(now) && now->version() == version) applyHints(now, list);
    });
}

void ClangdHost::applyHints(editor::Document* d, const std::vector<lsp::InlayHint>& hints) {
    std::vector<editor::InlayHint> list;
    list.reserve(hints.size());
    for (const auto& h : hints) {
        if (h.pos.line < 0 || h.pos.col <= 0 || h.label.empty()) continue;
        list.push_back({h.pos.line, h.pos.col, truncateHint(h.label)});
    }
    d->setHints(std::move(list));
}

void ClangdHost::applyColors(editor::Document* d, const std::vector<lsp::SemanticToken>& tokens) {
    std::vector<editor::TextColor> colors;
    colors.reserve(tokens.size());
    for (const auto& t : tokens) {
        const auto color = tokenColor(t);
        if (!color || *color == theme::code) continue;  // 地の文字と同じ色は塗らなくてよい
        // auto は型として届くが、キーワードの色のままにする
        if (t.length == 4 && *color == theme::type) {
            const std::string line = d->lineText(t.line);
            if (static_cast<size_t>(t.col) < line.size() && line.compare(static_cast<size_t>(t.col), 4, "auto") == 0) continue;
        }
        colors.push_back({t.line, t.col, t.length, *color});
    }
    d->setTextColors(std::move(colors));
}

}  // namespace app
