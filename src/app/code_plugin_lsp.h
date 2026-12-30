// プラグインが提供する言語サーバーの起動と再起動、文書の送信、届いた診断と意味の色分け
#pragma once
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "app/code_timer.h"
#include "app/plugin_service.h"
#include "app/shell.h"
#include "lsp/client.h"

namespace app {

class PluginLspHost {
public:
    explicit PluginLspHost(Shell& shell);

    lsp::Client* clientFor(const editor::Document* d) const;  // その文書の言語のサーバー。動いていなければ nullptr
    bool handles(const editor::Document* d) const;
    bool analyzed(const editor::Document* d) const;           // 一度でも診断が届いた
    void flush();

    using FileDiagnostics = std::pair<std::filesystem::path, std::vector<lsp::Diagnostic>>;
    std::vector<FileDiagnostics> diagnostics() const;
    const std::vector<lsp::Diagnostic>& diagnosticsOf(const std::filesystem::path& file) const;

    // 言語サーバー以外 (コンパイラの検査など) の診断。source ごとに置き換え、言語サーバーの診断と並べて出す。空の list で消す
    void setExternalDiagnostics(const std::filesystem::path& file, const std::string& source, std::vector<lsp::Diagnostic> list);

    ui::Signal<> diagnosticsChanged;

private:
    struct Server {
        std::string key;
        PluginLanguageServer def;
        std::unique_ptr<lsp::Client> client;
        std::vector<ULONGLONG> exits;
        bool gaveUp = false;
        std::string failTitle, failDetail, failFix;
        Timer restartTimer;

        Server(std::string k, PluginLanguageServer d, std::function<void()> onRestart)
            : key(std::move(k)), def(std::move(d)), restartTimer(std::move(onRestart)) {}
    };
    struct Sync {
        std::string serverKey;
        bool pending = false;
        bool analyzed = false;
        bool recolor = false;  // 色分けを取り直す
        int retries = 0;       // 色分けに空が返って、頼み直した回数
    };

    void rebuild();
    void syncDocuments();
    void startServer(Server& s);
    void stopServer(Server& s);
    void exited(const std::string& serverKey, const std::string& reason);
    void received(const std::string& serverKey, const std::filesystem::path& file, std::vector<lsp::Diagnostic> list);
    void refresh(editor::Document* d);  // 言語サーバーと検査の診断を合わせて、波線と一覧を更新する
    void send(editor::Document* d, bool open);
    void publishProblems();
    void requestColors(editor::Document* d);
    void recolorPending();
    void retryColors(editor::Document* d);
    void clearColors(const Server& s);
    void updateStatus();
    Server* serverForDoc(const editor::Document* d) const;

    Shell& shell_;
    std::map<std::string, std::unique_ptr<Server>> servers_;
    std::map<std::string, std::string> langToServer_;  // languageId -> server key
    std::map<const editor::Document*, Sync> documents_;
    std::map<std::wstring, FileDiagnostics> diagnostics_;  // 合わせたもの。キーは core::pathKey
    std::map<std::wstring, std::vector<lsp::Diagnostic>> lsp_;
    std::map<std::wstring, std::map<std::string, std::vector<lsp::Diagnostic>>> external_;  // ファイル → source → 診断
    Timer sendTimer_, colorTimer_, retryTimer_;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};

}  // namespace app
