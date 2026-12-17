// ターミナルのパネル ("terminal")。左に前面の terminal::View、2 つ以上のときは右に一覧を出す。「実行」のパネルは feature_build が持つ
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/code_timer.h"
#include "app/shell.h"
#include "app/terminal_service.h"
#include "terminal/terminal_view.h"

namespace app {

// ターミナルの中で押されたキーのうち、骨組みのコマンドになるものを動かす (terminal::Events::filterKey 用)
std::function<bool(UINT, bool, bool, bool)> terminalKeyFilter(Shell& shell);
// 「パス:行:列」のクリックで編集を開く (terminal::Events::onOpenFile 用)
std::function<void(std::filesystem::path, int, int)> terminalOpenFile(Shell& shell);
// URL のクリックで組み込みブラウザを開く (terminal::Events::onOpenUrl 用)
std::function<void(std::string)> terminalOpenUrl(Shell& shell);

class Terminals final : public TerminalService {
public:
    explicit Terminals(Shell& shell);
    ~Terminals() override;
    void addCommands();
    json::Value testState() const;
    json::Value testUiState() const;

    // TerminalService
    std::string create(std::string title,
                       const std::filesystem::path& cwd,
                       std::string command = {},
                       std::vector<std::pair<std::string, std::string>> extraEnv = {},
                       bool showAndFocus = true) override;
    void activate(const std::string& id, bool focusView) override;
    void close(const std::string& id) override;
    bool send(const std::string& id, std::string_view text, bool pressEnter = false) override;
    bool activeRunning() const override;
    bool pasteActive(std::string_view text) override;
    bool alive(const std::string& id) const override;
    uint64_t lastOutputMs(const std::string& id) const override;
    std::string tailText(const std::string& id, int maxLines = 10) const override;

private:
    class Container;
    class ListWidget;
    struct Tab {
        std::string id, title;
        std::unique_ptr<terminal::View> view;
        ULONGLONG startedAt = 0;
        uint64_t lastOutputAt = 0;
        std::string pendingCommand;
        std::unique_ptr<Timer> commandTimer;
        bool titleLocked = false;
        bool failed = false;
        bool closedNotified = false;
    };
    Tab* ensureFirst();
    Tab* startTab(const std::string& id,
                  bool showAndFocus,
                  std::string title = {},
                  const std::filesystem::path& cwd = {},
                  std::string command = {},
                  std::vector<std::pair<std::string, std::string>> extraEnv = {});
    void onPanelShown(const std::string& id);
    void createDefault();
    void toggle();
    void exited(const std::string& id, int code);
    void flushPendingCommand(const std::string& id);
    void syncUi();
    Tab* find(const std::string& id);
    const Tab* find(const std::string& id) const;
    Tab* active();
    const Tab* active() const;
    Tab* focused();

    Shell& shell_;
    std::unique_ptr<Container> container_;
    std::vector<std::unique_ptr<Tab>> tabs_;
    std::string activeId_;
    int number_ = 1;
    bool autoStarted_ = false;
};

}  // namespace app
