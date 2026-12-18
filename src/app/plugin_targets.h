// プラグインの実行対象 (targets) の解決・展開・出力解析・JSON-RPC 取得
#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"
#include "core/process.h"
#include "project/project.h"

namespace app {

struct ProblemPattern {
    std::string regex;
    int file = 0, line = 0, col = 0, severity = 0, message = 0;  // 0 はなし
    // message がない形で、内容を前の行から取るとき: 何行前まで遡るか (0 なら遡らず、合った行そのもの)。
    // 空の行と、messageSkip に合う行は飛ばす。見つからなければ「エラー」
    int messageBefore = 0;
    std::string messageSkip;
};

struct PluginTarget {
    std::string plugin;                 // プラグイン名
    std::string name;                   // 例 "dev"
    std::string kind;                   // "build" | "run" | "serve"
    std::vector<std::wstring> command;  // 置き換え後
    std::filesystem::path cwd;
    std::vector<ProblemPattern> problems;
    std::string url;                    // 正規表現。空ならなし
    json::Value debug;                  // 段階 4 で使う。なければ Null
    std::string id() const { return "plugin:" + plugin + "/" + name; }
};

struct Expand {
    std::filesystem::path plugin, folder, file;
    int port = 0;
};

// targets.when の 1 要素 (フォルダーからの相対パス)。最後の名前に * と ? を使える (大文字小文字は区別しない)。例 "*.csproj"、"src/*.toml"
// フォルダーの中に当てはまるものがあるか
bool whenExists(const std::filesystem::path& folder, std::string_view pattern);
// 変わったファイル changed が、この要素に当てはまるか
bool whenMatches(const std::filesystem::path& folder, std::string_view pattern, const std::filesystem::path& changed);

// "{plugin}" "{folder}" "{file}" "{port}" を置き換える。パスは \ 区切りの UTF-16
std::wstring expandArg(std::string_view arg, const Expand& e);

// 文字列の中の記号を expandArg で置き換え（UTF-8 に戻す）、配列とオブジェクトは中まで同じように。ほかの型はそのまま
json::Value expandJson(const json::Value& v, const Expand& e);

// command[0] を実行ファイルの絶対パスにする。絶対ならそのまま、なければ env の PATH から探し、拡張子がなければ .exe .cmd .bat の順に試す。見つからなければ空
std::filesystem::path resolveProgram(const std::wstring& name, const core::Environment& env);

// presto/listTargets の result（配列）を読む。不正な要素は飛ばし、理由を errors に足す
std::vector<PluginTarget> parseTargets(const json::Value& result, const std::string& plugin, const Expand& e,
                                       std::vector<std::string>* errors = nullptr);

// 1 行を problems に当てる。合わなければ nullopt。file は folder からの相対なら絶対にする。message の括弧がない形なら、messageBefore に従って前の行から、でなければ合った行そのもの。severity の文字が "warning" なら Warning、"note"/"info" なら Note、ほかは Error
// before(n) は n 行前 (1 始まり) の行。なければ nullopt。messageBefore を使うときだけ呼ぶ
std::optional<project::Diagnostic> matchProblem(const std::string& line, const std::vector<ProblemPattern>& patterns,
                                                const std::filesystem::path& folder,
                                                const std::function<std::optional<std::string>(int)>& before = {});

// url の正規表現の最初の括弧の中身。なければ nullopt
std::optional<std::string> matchUrl(const std::string& line, const std::string& urlRegex);

// 提供元を起動して presto/listTargets を 1 回だけ送り、答えを待つ（10 秒）。UI スレッドから呼ばないこと
struct ListResult {
    bool ok = false;
    json::Value result;
    std::string error;
};
ListResult listTargets(const std::filesystem::path& exe, const std::vector<std::wstring>& args,
                       const std::filesystem::path& cwd, const core::Environment& env);

}  // namespace app
