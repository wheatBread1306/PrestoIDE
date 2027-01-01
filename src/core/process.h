// 子プロセス。すべて 1 つの Job Object に入れるので、自分が強制終了されても子は残らない
#pragma once
#include <windows.h>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace core {

struct EnvLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
               CSTR_LESS_THAN;
    }
};
using Environment = std::map<std::wstring, std::wstring, EnvLess>;

Environment currentEnvironment();
std::wstring environmentBlock(const Environment& env);  // CreateProcessW 用 (二重 NUL 終端)
void prependPath(Environment& env, const std::filesystem::path& dir);
// env の PATH にある絶対パスのフォルダだけから探す (現在のフォルダは見ない)。無ければ空
std::filesystem::path findOnPath(const Environment& env, std::wstring_view exeName);

std::wstring quoteArg(std::wstring_view arg);  // CommandLineToArgvW / MSVC CRT の規則
// cmd の /c に続けて書く形。バッチは cmd.exe の規則で囲み、'%' の展開も打ち消す
std::wstring buildCommandLine(const std::filesystem::path& exe, const std::vector<std::wstring>& args);
struct Command {
    std::filesystem::path application;
    std::wstring commandLine;
};
// CreateProcessW に渡す組。バッチは cmd.exe を挟む。バッチの引数に改行か NUL があれば nullopt
std::optional<Command> createCommand(const std::filesystem::path& exe, const std::vector<std::wstring>& args);
// 環境変数に入れて cmd の %名前% で実行させる行。引数に改行か NUL があれば nullopt
std::optional<std::wstring> cmdExpandedLine(const std::filesystem::path& exe, const std::vector<std::wstring>& args);
std::wstring cmdEscape(std::wstring_view text);  // cmd の引用符の外に置く文字列を、そのままの文字にする

HANDLE jobObject();  // プロセス内で 1 つ。JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
bool assignToJob(HANDLE process);

struct ProcessOptions {
    std::filesystem::path exe;  // 絶対パス
    std::vector<std::wstring> args;
    std::wstring rawArgs;              // 空でなければ args の代わりに、そのまま渡す (cmd /c など)
    std::filesystem::path cwd;         // 空なら現在の場所
    const Environment* env = nullptr;  // nullptr なら自分と同じ。start() の間だけ参照する
    bool mergeStderr = false;          // true なら標準エラーも onStdout へ
};

class Process {
public:
    using OnData = std::function<void(std::string_view)>;  // 読み取り用スレッドから直接呼ばれる (Post は通らない)
    using OnExit = std::function<void(int exitCode)>;      // 出力をすべて渡し終えた後に、別スレッドから 1 回だけ

    // 起動に失敗したら nullptr。error に UTF-8 の理由。ウィンドウは出さない (CREATE_NO_WINDOW)。
    // 継承するハンドルは PROC_THREAD_ATTRIBUTE_HANDLE_LIST で必要なパイプだけに限る
    static std::unique_ptr<Process> start(const ProcessOptions& o, OnData onStdout, OnData onStderr, OnExit onExit,
                                          std::string* error = nullptr);
    // 動いていれば子孫ごと終了し、コールバックが終わるのを待つ。コールバックの中から破棄しないこと
    ~Process();

    bool write(std::string_view bytes);  // 標準入力へ。専用スレッドが書くので呼び出し側は待たされない
    void closeStdin();                   // 溜まっている分を書き終えてから閉じる
    void kill();                         // 子孫ごと終了
    bool running() const;
    DWORD pid() const;

private:
    struct Impl;
    explicit Process(std::unique_ptr<Impl> i);
    std::unique_ptr<Impl> impl_;
};

struct RunResult {
    bool started = false;
    bool timedOut = false;
    int exitCode = -1;
    std::string out;  // 標準出力 (mergeStderr なら両方)
    std::string err;  // 標準エラー、または起動失敗の理由
    bool tooLarge = false;  // 出力が maxOutput を超えたので止めた。out と err は途中まで
};
// 終わるまで待つ。UI スレッドからは呼ばないこと。標準出力と標準エラーは、それぞれ maxOutput までしか溜めない
inline constexpr size_t kMaxRunOutput = 64u * 1024 * 1024;
RunResult run(const ProcessOptions& o, DWORD timeoutMs = 60000, std::string_view input = {}, size_t maxOutput = kMaxRunOutput);

}  // namespace core
