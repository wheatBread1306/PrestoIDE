// DAP で共通に使う型定義
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace dap {

struct Breakpoint {
    int line = 0;           // 1 始まり (要求した行)
    std::string condition;  // 空なら無条件
};
struct BreakpointStatus { int requestedLine = 0; int actualLine = 0; bool verified = false; std::string message; };

struct Frame {
    int id = 0;
    std::string name;
    std::filesystem::path file;  // ソースが無ければ空
    int line = 0;                // 1 始まり。無ければ 0
    uint64_t address = 0;        // 命令の位置
};
struct Thread { int id = 0; std::string name; };
struct Variable {
    std::string name, value, type;
    int reference = 0;  // 0 でなければ variables() で中身を開ける
};
struct Scope { std::string name; int reference = 0; bool expensive = false; };  // Locals / Globals / Registers
struct Instruction {
    uint64_t address = 0;
    std::string bytes, text;       // text は "mov eax, dword ptr [rsp + 8]" の形 (Intel 記法)
    std::filesystem::path file;    // 分かれば
    int line = 0;
    std::string function;          // 分かれば
};

struct Stopped { int threadId = 0; std::string reason; std::string description; };  // reason: breakpoint / step / exception / pause / entry

struct Events {
    std::function<void(Stopped)> onStopped;
    std::function<void()> onContinued;
    std::function<void(std::string category, std::string text)> onOutput;  // category: console / stdout / stderr
    std::function<void(std::filesystem::path, std::vector<BreakpointStatus>)> onBreakpoints;
    std::function<void(int exitCode, std::string error)> onEnded;  // 必ず 1 回。起動の失敗も error に理由を入れてここへ
    std::function<void()> onLaunched;                            // configurationDone が成功し、デバッギの起動が済んだ
};

enum class Step { Over, Into, Out, InstructionOver, InstructionInto };

}  // namespace dap
