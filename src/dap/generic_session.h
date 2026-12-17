// 一般の DAP アダプター用セッション (stdio / TCP、startDebugging の子セッション対応)
#pragma once
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/json.h"
#include "core/post.h"
#include "core/process.h"
#include "dap/debugger.h"
#include "dap/types.h"

namespace dap {

struct GenericOptions {
    std::filesystem::path exe;           // アダプター（絶対パス）
    std::vector<std::wstring> args;      // 置き換え済み
    std::filesystem::path cwd;
    core::Environment env;               // 空なら今の環境
    bool tcp = false;                    // true なら 127.0.0.1:port に、こちらからつなぐ
    int port = 0;
    std::string adapterId;               // initialize の adapterID。例 "pwa-node"
    json::Value launch;                  // launch / attach の引数そのもの。"request" が "attach" なら attach を送る
    std::string name;                    // 画面の文言に出す名前。例 "JavaScript デバッガー"
};

// 空いている TCP のポートを 1 つ選ぶ（127.0.0.1 に bind して getsockname し、閉じる）。失敗したら 0
int freeTcpPort();

class GenericSession final : public Debugger {
public:
    GenericSession(GenericOptions o, std::map<std::filesystem::path, std::vector<Breakpoint>> breakpoints, core::Post post, Events events);
    ~GenericSession() override;  // 動いていれば終わらせる（アダプターのプロセスも）。300ms 以上待たない

    void setBreakpoints(const std::filesystem::path& file, std::vector<Breakpoint> list) override;
    void resume() override;
    void pause() override;
    void step(Step kind) override;
    void stop() override;
    void threads(std::function<void(std::vector<Thread>)> cb) override;
    void stack(int threadId, std::function<void(std::vector<Frame>)> cb) override;
    void scopes(int frameId, std::function<void(std::vector<Scope>)> cb) override;
    void variables(int reference, std::function<void(std::vector<Variable>)> cb) override;
    void evaluate(const std::string& expr, int frameId, std::function<void(Variable, std::string)> cb) override;
    void setVariable(int reference, const std::string& name, const std::string& value, std::function<void(Variable, std::string)> cb) override;
    void disassemble(uint64_t address, int before, int after, std::function<void(std::vector<Instruction>)> cb) override;
    bool supportsDisassembly() const override { return false; }

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace dap
