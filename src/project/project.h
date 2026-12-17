// つなぎ役。フォルダを渡すだけで、道具の検出・構成・ターゲット・ビルド・実行方法を決める。
// 元のプロジェクトには設定ファイルを書かない。
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/post.h"
#include "core/process.h"
#include "project/cleanup.h"

namespace project {

enum class Toolchain { Msvc, ClangCl, Emscripten };
enum class Severity { Error, Warning, Note };

struct Diagnostic {
    std::filesystem::path file;  // 絶対パス。ファイルに結び付かないもの (リンクエラー等) は空
    int line = 0;                // 1 始まり。0 は不明
    int col = 0;                 // 1 始まり (コンパイラの表示のまま)。0 は不明
    Severity severity = Severity::Error;
    std::string code;     // C2065, LNK2019, -Wunused など
    std::string message;  // UTF-8
};

// 足りないものと直し方。画面にそのまま出す
struct Problem {
    std::string title;   // 例: "C++ コンパイラ (MSVC) が見つかりません"
    std::string detail;  // 何を探したか、またはエラー出力の要点
    std::string fix;     // 利用者が次にすること
};

struct Config {
    std::string id;        // プリセット名。自動で用意したものは "debug" / "release" / "relwithdebinfo" / "clang-*"
    std::string name;      // 表示名
    bool fromPreset = false;
    bool release = false;  // 最適化ビルドか
    Toolchain toolchain = Toolchain::Msvc;
    std::filesystem::path buildDir;  // 自動のものは <root>/cmake-build-presto-<id>。プリセットは binaryDir に従う
};

struct Target {
    std::string name;                // cmake --build --target に渡す名前
    std::string type;                // EXECUTABLE / STATIC_LIBRARY / UTILITY ... (File API の値)
    std::filesystem::path artifact;  // 主な成果物。無ければ空
    bool runnable = false;           // EXECUTABLE、または CMakeLists に書かれた UTILITY (run-node など)
};

// 実行やデバッグに必要な一式
struct LaunchSpec {
    std::filesystem::path exe;
    std::vector<std::wstring> args;
    std::filesystem::path cwd;
    core::Environment env;
    std::filesystem::path html;  // 空でなければ組み込みブラウザで開く HTML (Emscripten の .html ターゲット)
};

enum class State { Detecting, Configuring, Ready, Failed };
enum class OutputKind { Configure, Build };
enum class CleanupKind { Cache, BuildFiles, AppCache };

struct BuildResult {
    bool ok = false;
    bool canceled = false;
    std::vector<Diagnostic> diagnostics;  // 重複を除いたもの
};

struct Events {
    std::function<void(State)> onState;                      // 失敗時は problems() を見る
    std::function<void(OutputKind, std::string)> onOutput;   // 構成とビルドの出力 (UTF-8、行の途中で切れることがある)
};

class Project {
public:
    // path: フォルダ、または単独の .cpp / .c。すぐ戻る。前回の構成が残っていれば、それで先に Ready になってよい
    static std::unique_ptr<Project> open(const std::filesystem::path& path, core::Post post, Events events);
    virtual ~Project() = default;  // 動いている構成・ビルドは止める

    virtual const std::filesystem::path& root() const = 0;
    virtual State state() const = 0;
    virtual bool configureReused() const = 0;  // 最後の Ready が、CMake を動かさずに前回の結果を使ったものか
    virtual const std::vector<Problem>& problems() const = 0;

    virtual const std::vector<Config>& configs() const = 0;
    virtual const Config* activeConfig() const = 0;  // 検出前は nullptr
    virtual void setActiveConfig(const std::string& id) = 0;  // 次回も覚えている。必要なら裏で構成する

    virtual const std::vector<Target>& targets() const = 0;  // activeConfig のもの

    virtual void reconfigure() = 0;  // 手動のやり直し。CMakeLists.txt 等の変更は自分で検知して自動でやり直す

    // target が空なら全部。進行中のビルドがあれば止めてから始める
    virtual void build(const std::string& target, std::function<void(BuildResult)> done) = 0;
    virtual void cancelBuild() = 0;

    // ビルド済みのターゲットを動かす方法。UTILITY は cmake --build、Emscripten の .html は html、.js は node になる。無理なら nullopt
    virtual std::optional<LaunchSpec> launchSpec(const std::string& target) const = 0;

    // 検出した道具 (cl / cmake / ninja / emcc / clangd ...) に PATH が通った環境。検出前は現在の環境
    virtual core::Environment environment() const = 0;

    // compile_commands.json のあるフォルダ (activeConfig)。無ければ空
    virtual std::filesystem::path compileCommandsDir() const = 0;

    // アセンブリ表示用に Release (MSVC) 構成の compile_commands.json のフォルダを用意する (必要なら裏で構成)
    virtual void prepareRelease(std::function<void(std::optional<std::filesystem::path>)> done) = 0;

    // 削除の対象と大きさを裏で調べる。done は必ず 1 回呼ぶ
    virtual void inspectCleanup(CleanupKind kind, std::function<void(CleanupPlan)> done) = 0;
    // 今の構成の CMakeCache.txt と CMakeFiles を消して構成をやり直す
    virtual void clearCache(std::function<void(CleanupResult)> done) = 0;
    // このプロジェクトの全ビルド先フォルダを消す。自動では再構成しない
    virtual void removeBuildFiles(std::function<void(CleanupResult)> done) = 0;
    // dataDir() のキャッシュを消す (単独ソースのビルド先も止めてから消す)
    virtual void clearAppCache(std::function<void(CleanupResult)> done) = 0;
};

// compile_commands.json の 1 件
struct CompileCommand {
    std::filesystem::path directory;
    std::filesystem::path file;
    std::vector<std::wstring> args;  // [0] はコンパイラ。@応答ファイルは展開済み
};
// ヘッダなど直接の項目がないファイルは、同名の .cpp、次に同じフォルダのものを借りる。無ければ nullopt
std::optional<CompileCommand> findCompileCommand(const std::filesystem::path& compileCommandsDir,
                                                 const std::filesystem::path& source);

// cl / link / clang / emcc / CMake の出力からエラーと警告を拾う (日本語版 MSVC の「エラー」「警告」も)
std::vector<Diagnostic> parseDiagnostics(std::string_view output, const std::filesystem::path& baseDir);

}  // namespace project
