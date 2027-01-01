// feature_plugin が他の機能に見せるもの
#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "app/plugin_manifest.h"
#include "app/plugin_targets.h"
#include "core/json.h"
#include "ui/signal.h"

namespace app {

struct PluginLanguageServer {
    std::string plugin, title;            // プラグイン名と表示名
    std::filesystem::path dir;            // プラグインのフォルダー
    std::vector<std::string> languages;
    std::vector<std::string> command;     // 置き換え前
    json::Value initializationOptions;
};

struct PluginDebugger {
    std::string plugin, title;
    std::filesystem::path dir;
    PluginDebuggerDef def;
};

struct PluginPreview {
    std::string plugin;  // プラグイン名
    PluginPreviewDef def;
};

class PluginService {
public:
    virtual ~PluginService() = default;
    virtual const std::vector<PluginTarget>& targets() const = 0;  // 今のフォルダーの、全プラグインの対象
    virtual void refreshTargets() = 0;                             // 取り直す
    virtual std::string pluginTitle(const std::string& pluginName) const = 0;
    virtual std::vector<PluginLanguageServer> languageServers() const = 0;
    virtual std::vector<PluginDebugger> debuggers() const = 0;
    virtual std::vector<PluginPreview> previews() const = 0;  // 利用者のプラグインが先、次に同梱
    ui::Signal<> targetsChanged;
    ui::Signal<> manifestsChanged;
};

}  // namespace app
