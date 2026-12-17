// clangd の起動と再起動、文書の送信、届いた診断と意味の色分け
#pragma once
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "app/code_timer.h"
#include "app/shell.h"
#include "lsp/client.h"

namespace app {

// 波線と一覧に出すか。提案 (Info と Hint) は clang-tidy のものだけ
inline bool shownProblem(const lsp::Diagnostic& d) { return d.severity <= lsp::Severity::Warning || d.source == "clang-tidy"; }

class ClangdHost {
public:
    explicit ClangdHost(Shell& shell);

    lsp::Client* client() const { return client_.get(); }
    void flush();
    bool handles(const editor::Document* d) const { return documents_.contains(d); }  // clangd に渡している文書
    editor::Document* activeCpp() const;                                              // 前面が C/C++ なら、それ
    void restartByUser();
    void flash(const std::string& text);  // 状態表示に 3 秒だけ出す

    using FileDiagnostics = std::pair<std::filesystem::path, std::vector<lsp::Diagnostic>>;
    std::vector<FileDiagnostics> diagnostics() const;
    const std::vector<lsp::Diagnostic>& diagnosticsOf(const std::filesystem::path& file) const;
    bool analyzed(const editor::Document* d) const;  // 今の clangd から、一度でも診断が届いた
    bool indexing() const;                           // LangService::indexing
    int restarts() const { return restarts_; }
    void refreshStatus() { updateStatus(); }
    std::function<bool()> suppressStatus;

    ui::Signal<> diagnosticsChanged;

private:
    struct Sync {
        bool pending = false;   // まだ送っていない変更がある
        bool recolor = false;   // 変更の後、色分けを取り直していない
        bool analyzed = false;
    };
    void check(bool projectReady);  // 起動するべきか、作り直すべきか
    void start();
    void stop();
    void suspend(std::shared_ptr<void> hold);
    void resume();
    void exited(const std::string& reason);
    void giveUp(const std::string& title, const std::string& detail, const std::string& fix);
    void send(editor::Document* d, bool open);
    void received(const std::filesystem::path& file, std::vector<lsp::Diagnostic> list);
    void requestColors(editor::Document* d);
    void applyColors(editor::Document* d, const std::vector<lsp::SemanticToken>& tokens);
    void requestHints(editor::Document* d);
    void applyHints(editor::Document* d, const std::vector<lsp::InlayHint>& hints);
    void updateStatus();

    Shell& shell_;
    std::unique_ptr<lsp::Client> client_;
    std::filesystem::path commands_, queryDriver_;  // 今の client_ を作ったときの値
    bool wanted_ = false;                           // 一度でも起動する条件が揃った
    bool gaveUp_ = false;
    bool suspended_ = false;                        // ビルド先削除のため一時停止中
    std::map<const editor::Document*, Sync> documents_;
    std::map<std::wstring, FileDiagnostics> diagnostics_;  // キーは core::pathKey
    std::vector<ULONGLONG> exits_;                         // 最近 5 分の異常終了
    int restarts_ = 0;
    std::string progress_, flash_;
    bool indexed_ = false;  // 今の clangd が、索引を一度作り終えた
    int percent_ = -1;
    Timer sendTimer_, colorTimer_, restartTimer_, flashTimer_, resendTimer_;
};

}  // namespace app
