// 停止中の逆アセンブル。右に出し、ソースと色で対応させる
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/asm_pane.h"
#include "app/debug_lines.h"
#include "app/shell.h"
#include "dap/debugger.h"

namespace app {

class DebugDisasm {
public:
    DebugDisasm(Shell& shell, DebugLines& lines);
    ~DebugDisasm();

    void open(bool explicitByUser = false);  // 右に出す (出ていれば何もしない)
    void reopen();                           // 利用者が閉じ直した後に再び出す
    void show(dap::Debugger& session, const dap::Frame& frame);
    void running();  // 動いている間は薄くする
    void end();      // 外して、色を消す
    bool shown() const { return shown_; }
    bool closedByUser() const { return closedByUser_; }
    bool focused() const { return shown_ && pane_->focused(); }
    void focus();

    void caretMoved();  // ソースのカーソル → 対応する命令
    void closing(const editor::Document* d);
    void edited(const editor::Document& d);

    json::Value testState() const;

private:
    using Done = std::function<void(std::vector<dap::Instruction>)>;
    void fetch(uint64_t address, int before, int after, Done done, std::vector<dap::Instruction> bare = {});
    bool place(bool force);
    int rowOf(uint64_t address) const;
    void setInstructions(std::vector<dap::Instruction> list, bool keep);
    void buildRows();
    void checkEdges();
    void tint();
    void clearTints();
    void header();
    void showSource(int row, bool focusEditor);
    void closeByUser();

    Shell& shell_;
    DebugLines& lines_;
    std::unique_ptr<AsmPane> pane_;
    dap::Debugger* session_ = nullptr;
    std::optional<dap::Frame> lastFrame_;
    std::vector<dap::Instruction> code_;
    std::vector<AsmRow> rows_;
    std::filesystem::path file_;  // 色で対応させるソース
    editor::Document* tinted_ = nullptr;
    uint64_t address_ = 0;
    std::string function_, note_;
    unsigned request_ = 0;  // 増えたら、前の応答は捨てる
    bool shown_ = false, closedByUser_ = false, live_ = false, up_ = false, down_ = false, topDone_ = false, bottomDone_ = false;
};

}  // namespace app
