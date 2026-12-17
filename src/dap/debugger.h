// デバッガーの共通インターフェース
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "dap/types.h"

namespace dap {

class Debugger {
public:
    virtual ~Debugger() = default;
    virtual void setBreakpoints(const std::filesystem::path& file, std::vector<Breakpoint> list) = 0;
    virtual void resume() = 0;
    virtual void pause() = 0;
    virtual void step(Step kind) = 0;
    virtual void stop() = 0;
    virtual void threads(std::function<void(std::vector<Thread>)> cb) = 0;
    virtual void stack(int threadId, std::function<void(std::vector<Frame>)> cb) = 0;
    virtual void scopes(int frameId, std::function<void(std::vector<Scope>)> cb) = 0;
    virtual void variables(int reference, std::function<void(std::vector<Variable>)> cb) = 0;
    virtual void evaluate(const std::string& expr, int frameId, std::function<void(Variable, std::string)> cb) = 0;
    virtual void setVariable(int reference, const std::string& name, const std::string& value, std::function<void(Variable, std::string)> cb) = 0;
    virtual void disassemble(uint64_t address, int before, int after, std::function<void(std::vector<Instruction>)> cb) = 0;
    virtual bool supportsDisassembly() const = 0;  // 逆アセンブル、レジスター、命令単位のステップ
};

}  // namespace dap
