// 言語サーバー (LSP) のクライアント。外からは UTF-8 のバイト単位で扱い、UTF-16 のサーバーとは中で変換する
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/json.h"
#include "core/post.h"
#include "core/process.h"

namespace lsp {

struct Pos { int line = 0; int col = 0; };  // 0 始まり。col は行頭からのバイト数
struct Range { Pos start, end; };
struct Location { std::filesystem::path file; Range range; };
struct TextEdit { Range range; std::string text; };
struct FileEdit { std::filesystem::path file; std::vector<TextEdit> edits; };  // edits は互いに重ならない

enum class Severity { Error = 1, Warning = 2, Info = 3, Hint = 4 };
struct Diagnostic {
    Range range;
    Severity severity = Severity::Error;
    std::string code;     // "undeclared_var_use" や "modernize-use-nullptr"
    std::string source;   // "clang" / "clang-tidy"
    std::string message;
    std::string raw;      // codeAction に渡すための元の JSON
};

struct CompletionItem {
    std::string label;       // 表示 (先頭の空白や • は除く)
    std::string detail;      // 型など
    std::string filterText;  // 絞り込みに使う文字列
    TextEdit edit;           // 置き換える範囲と文字列 (スニペットは使わない)
    std::vector<TextEdit> additional;  // #include の追加など
    int kind = 0;            // LSP CompletionItemKind
};
struct CompletionList { bool incomplete = false; std::vector<CompletionItem> items; };  // 並びは clangd の sortText 順

struct CodeAction { std::string title; bool preferred = false; std::vector<FileEdit> edits; };
struct SemanticToken { int line; int col; int length; std::string type; bool declaration; bool readonly; };
struct InlayHint { Pos pos; std::string label; };
struct SignatureHelp { std::string label; int activeStart = -1, activeEnd = -1; };  // 引数の範囲は label 内のバイト位置

struct Options {
    std::filesystem::path clangd;             // 空なら core::findTool("clangd/bin/clangd.exe")
    std::filesystem::path root;
    std::filesystem::path compileCommandsDir; // 空なら指定しない
    core::Environment env;                    // project::Project::environment()
    std::filesystem::path queryDriver;        // Emscripten の em++ など。空なら指定しない
    std::filesystem::path exe;                // 空なら clangd (今までどおり core::findTool と arguments(o))
    std::vector<std::wstring> args;           // exe を使うときの引数 (そのまま渡す)
    json::Value initializationOptions;        // exe を使うときの initializationOptions。Null なら送らない
    std::string name;                         // 画面の文言に出す名前。空なら "clangd"
};

enum class Feature {
    Completion,
    SignatureHelp,
    Hover,
    Definition,
    References,
    Rename,
    Format,
    CodeAction,
    SemanticTokens,
    InlayHints,
    SwitchSourceHeader,
};

struct Events {
    std::function<void(std::filesystem::path file, std::vector<Diagnostic>)> onDiagnostics;
    std::function<void(std::string message, int percent)> onProgress;  // インデックス作成。percent は不明なら -1、終わりは message が空
    std::function<void(std::string reason)> onExit;                    // 想定外の終了 (再起動は呼び出し側が決める)
};

class Client {
public:
    // すぐ戻る。初期化が済むまでの要求は中で溜めておく。起動できなければ onExit が呼ばれる
    Client(Options o, core::Post post, Events events);
    ~Client();  // shutdown/exit を送り、少し待って残っていれば終了させる (UI を 300ms 以上止めない)
    // プロセスが本当に終わるまで裏で待ち、終わったら post 経由で done を 1 回呼ぶ (onExit は呼ばない)
    void stopAsync(std::function<void()> done);

    // initialize の応答が来るまでは false
    bool supports(Feature f) const;

    void open(const std::filesystem::path& file, std::string text, std::string languageId = {});
    void change(const std::filesystem::path& file, std::string text);  // 全文を渡す (中で版を管理)
    void save(const std::filesystem::path& file);
    void close(const std::filesystem::path& file);

    // 失敗やタイムアウトでは空の結果で必ず 1 回呼ぶ
    void completion(const std::filesystem::path& file, Pos pos, char trigger, std::function<void(CompletionList)> cb);  // trigger が '\0' なら手動
    void signatureHelp(const std::filesystem::path& file, Pos pos, std::function<void(SignatureHelp)> cb);
    void hover(const std::filesystem::path& file, Pos pos, std::function<void(std::string text)> cb);
    void definition(const std::filesystem::path& file, Pos pos, std::function<void(std::vector<Location>)> cb);
    void references(const std::filesystem::path& file, Pos pos, std::function<void(std::vector<Location>)> cb);
    void rename(const std::filesystem::path& file, Pos pos, std::string newName,
                std::function<void(std::vector<FileEdit>, std::string error)> cb);
    void format(const std::filesystem::path& file, std::function<void(std::vector<TextEdit>)> cb);
    void codeActions(const std::filesystem::path& file, Range range, std::vector<Diagnostic> diagnostics,
                     std::function<void(std::vector<CodeAction>)> cb);
    void semanticTokens(const std::filesystem::path& file, std::function<void(std::vector<SemanticToken>)> cb);
    void inlayHints(const std::filesystem::path& file, Range range, std::function<void(std::vector<InlayHint>)> cb);
    void switchSourceHeader(const std::filesystem::path& file, std::function<void(std::filesystem::path)> cb);

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace lsp
