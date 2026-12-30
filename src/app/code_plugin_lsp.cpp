#include "app/code_plugin_lsp.h"

#include <utility>

#include "app/code_colors.h"
#include "app/plugin_targets.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/process.h"
#include "core/text.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr size_t kMaxBytes = 4 * 1024 * 1024;
constexpr UINT kSendDelay = 150, kColorDelay = 400;

// C/C++ の色分けは clangd のもの。プラグインのサーバーが同じ言語を扱っても、触らない
bool colorable(const editor::Document* d) { return d->languageId() != "c" && d->languageId() != "cpp"; }

bool sameDef(const PluginLanguageServer& a, const PluginLanguageServer& b) {
    return a.plugin == b.plugin && a.title == b.title && core::samePath(a.dir, b.dir) &&
           a.command == b.command && json::dump(a.initializationOptions) == json::dump(b.initializationOptions);
}

}  // namespace

PluginLspHost::PluginLspHost(Shell& shell)
    : shell_(shell), sendTimer_([this] { flush(); }), colorTimer_([this] { recolorPending(); }),
      retryTimer_([this] { recolorPending(); }) {
    auto& e = shell_.editor();
    e.opened.connect([this](editor::Document* d) {
        if (!d || d->text().size() >= kMaxBytes) return;
        const auto langIt = langToServer_.find(d->languageId());
        if (langIt == langToServer_.end()) return;
        const auto srvIt = servers_.find(langIt->second);
        if (srvIt == servers_.end()) return;
        documents_[d] = {srvIt->first, false, false};
        if (!srvIt->second->client && !srvIt->second->gaveUp) {
            startServer(*srvIt->second);
        } else if (srvIt->second->client) {
            send(d, true);
        }
        updateStatus();
    });
    e.closing.connect([this](editor::Document* d) {
        const std::wstring pathKey = core::pathKey(d->path());
        lsp_.erase(pathKey);
        const bool hadExternal = external_.erase(pathKey) != 0;
        const auto it = documents_.find(d);
        if (it == documents_.end()) {
            if (hadExternal && diagnostics_.erase(pathKey)) diagnosticsChanged();
            return;
        }
        const std::string serverKey = it->second.serverKey;
        documents_.erase(it);
        if (const auto srvIt = servers_.find(serverKey); srvIt != servers_.end() && srvIt->second->client) {
            srvIt->second->client->close(d->path());
        }
        if (diagnostics_.erase(core::pathKey(d->path()))) diagnosticsChanged();
    });
    e.changed.connect([this](editor::Document* d) {
        const auto it = documents_.find(d);
        if (it == documents_.end()) return;
        it->second.pending = it->second.recolor = true;
        it->second.retries = 0;
        sendTimer_.start(kSendDelay);
        colorTimer_.start(kColorDelay);
    });
    e.saved.connect([this](editor::Document* d) {
        if (!handles(d)) return;
        flush();
        if (auto* c = clientFor(d)) c->save(d->path());
    });
    e.activated.connect([this](editor::Document*) { updateStatus(); });
    shell_.trustGranted.connect([this] { syncDocuments(); });

    // PluginFeature は CodeFeature より後に作られる。メッセージを 1 周させてからつなぐ
    shell_.post()([this, alive = std::weak_ptr<int>(alive_)] {
        if (alive.expired() || !shell_.plugins) return;
        shell_.plugins->manifestsChanged.connect([this] { rebuild(); });
        rebuild();
    });
}

void PluginLspHost::rebuild() {
    langToServer_.clear();
    if (!shell_.plugins) return;

    const auto defs = shell_.plugins->languageServers();
    std::map<std::string, int> indexByPlugin;
    std::map<std::string, std::unique_ptr<Server>> nextServers;

    for (const auto& def : defs) {
        const int idx = indexByPlugin[def.plugin]++;
        const std::string key = def.plugin + "#" + std::to_string(idx);
        if (const auto it = servers_.find(key); it != servers_.end() && sameDef(it->second->def, def)) {
            it->second->def.languages = def.languages;
            nextServers.emplace(key, std::move(it->second));
        } else {
            nextServers.emplace(key, std::make_unique<Server>(key, def, [this, key] {
                                    if (const auto it = servers_.find(key); it != servers_.end()) startServer(*it->second);
                                }));
        }
        for (const auto& lang : def.languages) langToServer_[lang] = key;
    }

    for (auto& [key, srv] : servers_) {
        if (!srv) continue;  // そのまま引き継いだ
        clearColors(*srv);
        stopServer(*srv);
    }
    servers_ = std::move(nextServers);
    publishProblems();
    syncDocuments();
}

void PluginLspHost::syncDocuments() {
    bool diagDirty = false;
    for (auto it = documents_.begin(); it != documents_.end();) {
        const editor::Document* d = it->first;
        const auto langIt = langToServer_.find(d->languageId());
        if (langIt == langToServer_.end() || langIt->second != it->second.serverKey) {
            if (const auto srvIt = servers_.find(it->second.serverKey); srvIt != servers_.end() && srvIt->second->client) {
                srvIt->second->client->close(d->path());
            }
            const std::wstring pathKey = core::pathKey(d->path());
            lsp_.erase(pathKey);
            external_.erase(pathKey);
            if (diagnostics_.erase(pathKey)) diagDirty = true;
            const_cast<editor::Document*>(d)->setSquiggles({});
            if (colorable(d)) const_cast<editor::Document*>(d)->setTextColors({});
            it = documents_.erase(it);
        } else {
            ++it;
        }
    }
    if (diagDirty) diagnosticsChanged();

    for (auto* d : shell_.editor().documents()) {
        if (!d || d->text().size() >= kMaxBytes) continue;
        const auto langIt = langToServer_.find(d->languageId());
        if (langIt == langToServer_.end()) continue;
        const auto srvIt = servers_.find(langIt->second);
        if (srvIt == servers_.end()) continue;
        const auto [it, fresh] = documents_.try_emplace(d, Sync{srvIt->first, false, false});
        if (!srvIt->second->client && !srvIt->second->gaveUp) {
            startServer(*srvIt->second);
        } else if (fresh && srvIt->second->client) {
            send(d, true);
        }
    }
    updateStatus();
}

void PluginLspHost::startServer(Server& s) {
    if (s.def.command.empty() || !shell_.trusted()) return;
    const core::Environment env = core::currentEnvironment();
    Expand exp;
    exp.plugin = s.def.dir;
    exp.folder = shell_.root();

    std::vector<std::wstring> expanded;
    expanded.reserve(s.def.command.size());
    for (const auto& arg : s.def.command) expanded.push_back(expandArg(arg, exp));

    const fs::path exe = resolveProgram(expanded[0], env);
    if (exe.empty()) {
        const std::string progName = core::toUtf8(expanded[0]);
        s.gaveUp = true;
        s.failTitle = core::trf("{} の言語サーバーを起動できません", s.def.title);
        s.failDetail = core::trf("{} が見つかりません", progName);
        s.failFix = core::tr("プラグインを入れ直してください");
        publishProblems();
        updateStatus();
        return;
    }

    lsp::Options o;
    o.exe = exe;
    o.args = {expanded.begin() + 1, expanded.end()};
    o.initializationOptions = s.def.initializationOptions;
    o.name = s.def.title;
    o.root = shell_.root();
    o.env = env;

    lsp::Events e;
    e.onDiagnostics = [this, key = s.key](fs::path file, std::vector<lsp::Diagnostic> list) { received(key, file, std::move(list)); };
    e.onExit = [this, key = s.key](std::string reason) { exited(key, reason); };

    s.failTitle.clear();
    s.failDetail.clear();
    s.failFix.clear();
    s.client = std::make_unique<lsp::Client>(std::move(o), shell_.post(), std::move(e));
    publishProblems();
    shell_.editor().clearNotice("plugin-lsp");

    for (auto* d : shell_.editor().documents()) {
        const auto it = documents_.find(d);
        if (it != documents_.end() && it->second.serverKey == s.key) send(d, true);
    }
    updateStatus();
}

void PluginLspHost::stopServer(Server& s) {
    s.restartTimer.stop();
    s.client.reset();
    for (auto& [d, sync] : documents_) {
        if (sync.serverKey == s.key) {
            sync.pending = false;
            sync.analyzed = false;
            sync.recolor = false;
            sync.retries = 0;
        }
    }
    updateStatus();
}

void PluginLspHost::exited(const std::string& serverKey, const std::string& reason) {
    const auto srvIt = servers_.find(serverKey);
    if (srvIt == servers_.end()) return;
    Server& s = *srvIt->second;
    stopServer(s);

    const ULONGLONG now = GetTickCount64();
    std::erase_if(s.exits, [&](ULONGLONG t) { return now - t > 5 * 60 * 1000; });
    s.exits.push_back(now);
    if (s.exits.size() > 3) {
        s.gaveUp = true;
        s.failTitle = core::trf("{} の言語サーバーが何度も終了します", s.def.title);
        s.failDetail = reason;
        s.failFix = core::tr("プラグインの設定や言語サーバーの状態を確認してください");
        publishProblems();
        clearColors(s);  // もう更新されないので、古いまま残さない
        shell_.editor().showNotice({"plugin-lsp", core::trf("{} の言語サーバーが何度も終了するため停止しました", s.def.title),
                                    theme::warning, {}, nullptr});
        for (auto* d : shell_.editor().documents()) {
            const auto it = documents_.find(d);
            if (it != documents_.end() && it->second.serverKey == s.key && lsp_.erase(core::pathKey(d->path()))) refresh(d);  // 検査の診断は残す
        }
        updateStatus();
        return;
    }

    static constexpr UINT delays[] = {1000, 3000, 10000};
    s.restartTimer.start(delays[s.exits.size() - 1]);
    updateStatus();
}

void PluginLspHost::received(const std::string& serverKey, const fs::path& file, std::vector<lsp::Diagnostic> list) {
    editor::Document* d = shell_.editor().find(file);
    const auto it = documents_.find(d);
    if (!d || it == documents_.end() || it->second.serverKey != serverKey) return;
    const bool first = !std::exchange(it->second.analyzed, true);
    lsp_[core::pathKey(file)] = std::move(list);
    refresh(d);
    if (first) requestColors(d);
}

void PluginLspHost::setExternalDiagnostics(const fs::path& file, const std::string& source, std::vector<lsp::Diagnostic> list) {
    editor::Document* d = shell_.editor().find(file);
    if (!d) return;
    const std::wstring key = core::pathKey(file);
    if (list.empty()) {
        const auto it = external_.find(key);
        if (it == external_.end() || !it->second.erase(source)) return;  // 変わらない
        if (it->second.empty()) external_.erase(it);
    } else {
        external_[key][source] = std::move(list);
    }
    refresh(d);
}

void PluginLspHost::refresh(editor::Document* d) {
    const std::wstring key = core::pathKey(d->path());
    std::vector<lsp::Diagnostic> all;
    if (const auto it = lsp_.find(key); it != lsp_.end()) all = it->second;
    if (const auto it = external_.find(key); it != external_.end()) {
        for (const auto& [_, list] : it->second) all.insert(all.end(), list.begin(), list.end());
    }
    std::vector<editor::Squiggle> marks;
    for (const auto& x : all) {
        if (x.severity <= lsp::Severity::Warning) marks.push_back({x.range, x.severity});
    }
    d->setSquiggles(std::move(marks));
    if (all.empty()) diagnostics_.erase(key);
    else diagnostics_[key] = {d->path(), std::move(all)};
    diagnosticsChanged();
}

void PluginLspHost::send(editor::Document* d, bool open) {
    const auto it = documents_.find(d);
    if (it == documents_.end()) return;
    const auto srvIt = servers_.find(it->second.serverKey);
    if (srvIt == servers_.end() || !srvIt->second->client) return;
    it->second.pending = false;
    if (!open) {
        srvIt->second->client->change(d->path(), d->text());
        return;
    }
    it->second.retries = 0;
    srvIt->second->client->open(d->path(), d->text(), d->languageId());
    requestColors(d);
}

void PluginLspHost::flush() {
    sendTimer_.stop();
    for (auto* d : shell_.editor().documents()) {
        if (const auto it = documents_.find(d); it != documents_.end() && it->second.pending) send(d, false);
    }
}

// ---- 意味の色分け ----

void PluginLspHost::requestColors(editor::Document* d) {
    lsp::Client* client = clientFor(d);
    if (!client || !colorable(d)) return;
    // flush() は使わない。起動し直しの途中は、まだ開いていない文書があり、didOpen より先に送ってしまう
    if (documents_[d].pending) send(d, false);
    documents_[d].recolor = false;
    requestSemanticColors(*client, shell_.editor(), d, false, [this](const editor::Document* now) { return handles(now); },
                          [this](editor::Document* now) { retryColors(now); });
}

void PluginLspHost::recolorPending() {
    for (auto* d : shell_.editor().documents())
        if (const auto it = documents_.find(d); it != documents_.end() && it->second.recolor) requestColors(d);
}

// 解析が済む前は空や失敗が返る。診断を送らないサーバーもあるので、間を空けて何度か頼み直す
void PluginLspHost::retryColors(editor::Document* d) {
    static constexpr UINT delays[] = {1000, 3000, 10000};
    const lsp::Client* client = clientFor(d);
    const auto it = documents_.find(d);
    if (!client || !client->supports(lsp::Feature::SemanticTokens) || it == documents_.end()) return;
    if (it->second.retries >= static_cast<int>(std::size(delays))) return;
    it->second.recolor = true;
    retryTimer_.start(delays[it->second.retries++]);
}

void PluginLspHost::clearColors(const Server& s) {
    for (auto* d : shell_.editor().documents())
        if (const auto it = documents_.find(d); it != documents_.end() && it->second.serverKey == s.key && colorable(d)) d->setTextColors({});
}

void PluginLspHost::publishProblems() {
    std::vector<project::Problem> probs;
    for (const auto& [_, srv] : servers_) {
        if (srv && !srv->failTitle.empty()) probs.push_back({srv->failTitle, srv->failDetail, srv->failFix});
    }
    shell_.setProblems("plugin-lsp", std::move(probs));
}

void PluginLspHost::updateStatus() {
    const editor::Document* active = shell_.editor().active();
    Server* s = serverForDoc(active);
    if (!s) return;
    if (s->gaveUp) {
        shell_.setStatus(StatusSlot::Clangd, core::trf("{} 停止", s->def.title), theme::warning);
    } else if (!s->client) {
        shell_.setStatus(StatusSlot::Clangd, s->restartTimer.waiting() ? core::trf("{} 再起動中", s->def.title) : "", theme::textDim);
    } else {
        shell_.setStatus(StatusSlot::Clangd, s->def.title, theme::textDim);
    }
}

PluginLspHost::Server* PluginLspHost::serverForDoc(const editor::Document* d) const {
    if (!d) return nullptr;
    const auto it = documents_.find(d);
    if (it == documents_.end()) return nullptr;
    const auto srvIt = servers_.find(it->second.serverKey);
    return srvIt == servers_.end() ? nullptr : srvIt->second.get();
}

lsp::Client* PluginLspHost::clientFor(const editor::Document* d) const {
    Server* s = serverForDoc(d);
    return s ? s->client.get() : nullptr;
}

bool PluginLspHost::handles(const editor::Document* d) const { return documents_.contains(d); }

bool PluginLspHost::analyzed(const editor::Document* d) const {
    const auto it = documents_.find(d);
    return it != documents_.end() && it->second.analyzed;
}

std::vector<PluginLspHost::FileDiagnostics> PluginLspHost::diagnostics() const {
    std::vector<FileDiagnostics> r;
    r.reserve(diagnostics_.size());
    for (const auto& [_, value] : diagnostics_) r.push_back(value);
    return r;
}

const std::vector<lsp::Diagnostic>& PluginLspHost::diagnosticsOf(const fs::path& file) const {
    static const std::vector<lsp::Diagnostic> none;
    const auto it = diagnostics_.find(core::pathKey(file));
    return it == diagnostics_.end() ? none : it->second.second;
}

}  // namespace app
