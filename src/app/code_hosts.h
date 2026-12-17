// clangd とプラグイン言語サーバーの振り分け
#pragma once
#include <filesystem>
#include <vector>

#include "app/code_clangd.h"
#include "app/code_plugin_lsp.h"

namespace app {

class CodeHosts {
public:
    CodeHosts(ClangdHost& clangd, PluginLspHost& plugins) : clangd(clangd), plugins(plugins) {}

    lsp::Client* clientFor(const editor::Document* d) const {
        if (!d) return nullptr;
        if (clangd.handles(d)) return clangd.client();
        return plugins.clientFor(d);
    }

    bool handles(const editor::Document* d) const { return d && (clangd.handles(d) || plugins.handles(d)); }

    bool analyzed(const editor::Document* d) const {
        if (!d) return false;
        if (clangd.handles(d)) return clangd.analyzed(d);
        return plugins.analyzed(d);
    }

    void flush() {
        clangd.flush();
        plugins.flush();
    }

    const std::vector<lsp::Diagnostic>& diagnosticsOf(const std::filesystem::path& file) const {
        const auto& c = clangd.diagnosticsOf(file);
        if (!c.empty()) return c;
        return plugins.diagnosticsOf(file);
    }

    std::vector<ClangdHost::FileDiagnostics> diagnostics() const {
        auto out = clangd.diagnostics();
        auto p = plugins.diagnostics();
        out.insert(out.end(), std::make_move_iterator(p.begin()), std::make_move_iterator(p.end()));
        return out;
    }

    ClangdHost& clangd;
    PluginLspHost& plugins;
};

}  // namespace app
