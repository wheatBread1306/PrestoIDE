// src/project/ の中だけで使う宣言。どの関数も作業用スレッドから呼ぶ (待つものがある)
#pragma once
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/process.h"
#include "project/project.h"

namespace project::detail {

namespace fs = std::filesystem;
using Canceled = std::function<bool()>;

// ---- tool_runner.cpp ----
struct ToolRun {
    bool started = false;
    bool canceled = false;
    int exitCode = -1;
    std::string out;  // 1 行ずつ UTF-8 に直したもの
    std::string err;  // mergeStderr でないときの標準エラー、または起動できなかった理由
    bool ok() const { return started && !canceled && exitCode == 0; }
};
// 終わるか canceled が true になるまで待つ。onLine (改行なし) と tick (約 50ms ごと) は呼び出し側のスレッドで呼ぶ
ToolRun runTool(const core::ProcessOptions& o, const Canceled& canceled,
                const std::function<void(const std::string&)>& onLine = {}, const std::function<void()>& tick = {});
std::string lastLines(std::string_view text, size_t count);  // 空行を除いた最後の count 行

// 同じビルド先を、ほかの probe やエディタと同時に触らないための錠
class BuildDirLock {
public:
    BuildDirLock(const fs::path& buildDir, const Canceled& canceled, const std::function<void()>& onWait,
                 DWORD timeoutMs = INFINITE);
    ~BuildDirLock();
    BuildDirLock(const BuildDirLock&) = delete;
    BuildDirLock& operator=(const BuildDirLock&) = delete;
    bool held() const { return held_; }
    bool waited() const { return waited_; }  // ほかが使い終わるのを待ったか

private:
    HANDLE handle_ = nullptr;
    bool held_ = false;
    bool waited_ = false;
};

// ---- toolchain.cpp ----
struct BaseTools {
    fs::path cmake, ninja, clangdDir;
};
BaseTools findBaseTools();

struct MsvcTools {
    std::map<std::wstring, std::wstring> vars;  // vcvars が足した変数 (PATH 以外)
    std::vector<std::wstring> pathFront, pathBack;
    fs::path cl;
    fs::path vc;  // <VS>/VC (キャッシュの vcvars から導出する)
};
std::optional<MsvcTools> detectMsvc(const Canceled& canceled, Problem& problem);

struct ClangClTools {
    fs::path exe;
    std::string stamp;  // fileStamp(exe)。版が変わったら --fresh にするため
};
std::optional<ClangClTools> detectClangCl(const MsvcTools* msvc);

struct EmscriptenTools {
    fs::path root, node, python;
    std::string version;
};
std::optional<EmscriptenTools> detectEmscripten(Problem& problem);

core::Environment makeEnvironment(const BaseTools& base, const MsvcTools* msvc, const EmscriptenTools* em,
                                  const ClangClTools* clangCl = nullptr);

// ---- presets.cpp ----
struct ConfigInfo {
    Config config;
    bool autoDir = false;       // buildDir を autoBuildDir で決めたか
    bool forceNinja = false;    // プリセットに -G Ninja を足すか
    bool relWithDebInfo = false;
    std::string presetName;     // 空なら自動の構成
    bool appendRelease = false; // プリセットに -DCMAKE_BUILD_TYPE=Release を足すか
};
class Presets {
public:
    static Presets load(const fs::path& root);
    bool present() const { return present_; }
    bool needsEmscripten(const core::Environment& env) const;
    const std::vector<fs::path>& files() const { return files_; }  // 読んだもの (無いものも含む)
    ConfigInfo describe(const std::string& name, const core::Environment& env) const;

private:
    struct Preset {
        std::string name, display;
        bool hidden = false;
        std::vector<std::string> inherits;
        std::optional<std::string> generator, binaryDir, toolchainFile;
        std::map<std::string, std::string> cache;
        std::map<std::string, std::string> env;
    };
    void loadFile(const fs::path& file, int depth);
    Preset resolve(const std::string& name, int depth) const;
    std::string expand(const std::string& text, const Preset& p, const core::Environment& env, int depth) const;

    fs::path root_;
    bool present_ = false;
    std::vector<fs::path> files_;
    std::map<std::string, Preset> all_;
};
std::vector<std::string> parsePresetList(std::string_view output);

// ---- file_api.cpp ----
struct TargetInfo {
    Target target;
    std::vector<std::string> dependencies;  // ターゲット名
    fs::path launcher;                      // CROSSCOMPILING_EMULATOR
    std::vector<std::wstring> launcherArgs;
};
struct Reply {
    std::vector<TargetInfo> targets;
    std::vector<fs::path> inputs;  // 変わったら構成し直すファイル
    std::string index;
};
bool writeQuery(const fs::path& buildDir);
std::string latestIndex(const fs::path& buildDir);  // 無ければ空
std::optional<Reply> loadReply(const fs::path& buildDir);

// ---- state_store.cpp ----
std::wstring hash8(const fs::path& p);               // pathKey のハッシュ
std::wstring nameWithHash(const fs::path& p);        // <名前>-<ハッシュ>
// プリセットで決まっていないときのビルド先: <root>/cmake-build-presto-<id>
fs::path autoBuildDir(const fs::path& root, const std::string& id);
std::string fileStamp(const fs::path& p);            // 更新日時と大きさ。無ければ空

struct SavedConfigure {
    std::vector<std::string> args;
    std::string tool;
    bool clean = false;  // 最後の構成が成功で終わったか
    std::map<std::string, std::string> inputs;  // パス → stamp
};
std::optional<SavedConfigure> loadConfigure(const fs::path& buildDir);
void saveConfigure(const fs::path& buildDir, const SavedConfigure& s);
void removeConfigureState(const fs::path& buildDir);

std::string loadActiveConfig(const fs::path& project);
void saveActiveConfig(const fs::path& project, const std::string& id);

using DiagnosticStore = std::map<std::string, std::vector<Diagnostic>>;  // ninja の見出し → 診断
DiagnosticStore loadDiagnostics(const fs::path& buildDir);
void saveDiagnostics(const fs::path& buildDir, const DiagnosticStore& d);
void removeDiagnosticsState(const fs::path& buildDir);
// 今の build.ninja に無いオブジェクトのものを除く
void pruneDiagnostics(const fs::path& buildDir, DiagnosticStore& d);

// ---- project.cpp ----
std::optional<LaunchSpec> buildLaunchSpec(const TargetInfo& info, const Config& config, const fs::path& root,
                                          const fs::path& cmake, const core::Environment& env);

}  // namespace project::detail
