// デバッグの 1 回分 (lldb-dap)。1 セッション = 1 オブジェクト
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/post.h"
#include "dap/debugger.h"
#include "dap/types.h"
#include "project/project.h"

namespace dap {

class Session : public Debugger {
public:
    // adapter が空なら core::findTool("codelldb/extension/adapter/codelldb.exe") (CodeLLDB)。すぐ戻る
    Session(std::filesystem::path adapter, project::LaunchSpec launch,
            std::map<std::filesystem::path, std::vector<Breakpoint>> breakpoints, core::Post post, Events events);
    ~Session() override;  // 動いていれば終了させる

    void setBreakpoints(const std::filesystem::path& file, std::vector<Breakpoint> list) override;  // そのファイルの全部を置き換える。実行中でもよい
    void resume() override;
    void pause() override;
    void step(Step kind) override;  // 最後に止まったスレッド
    void stop() override;

    // 失敗したら空の結果で必ず 1 回呼ぶ
    void threads(std::function<void(std::vector<Thread>)> cb) override;
    void stack(int threadId, std::function<void(std::vector<Frame>)> cb) override;
    void scopes(int frameId, std::function<void(std::vector<Scope>)> cb) override;
    void variables(int reference, std::function<void(std::vector<Variable>)> cb) override;
    void evaluate(const std::string& expr, int frameId, std::function<void(Variable result, std::string error)> cb) override;
    void setVariable(int reference, const std::string& name, const std::string& value,
                     std::function<void(Variable result, std::string error)> cb) override;
    // address の前 before 命令、後 after 命令。境界が取れない分は少なくてよい
    void disassemble(uint64_t address, int before, int after, std::function<void(std::vector<Instruction>)> cb) override;
    bool supportsDisassembly() const override { return true; }

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace dap
