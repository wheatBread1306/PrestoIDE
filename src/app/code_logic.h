// 補完などの、ウィンドウのない部分 (code_logic.cpp、tests/ui_code_test.cpp)
#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "editor/editor_area.h"
#include "lsp/client.h"
#include "project/project.h"
#include "ui/theme.h"

namespace app {

// prefix に合うものの番号を良い順に。filterText への一致の種類 (完全 > 前方 > 単語の先頭 ...) だけで比べ、同じ種類は clangd の順を保つ。
// 長さでは比べない (近くの変数を知っているのは clangd だけ。短い名前を優先すると、無関係な std の名前が上に来る)。
// 空の prefix は全部をそのままの順で
std::vector<int> filterCompletions(const std::vector<lsp::CompletionItem>& items, std::string_view prefix);

// 補完を自動で出すか。before はカーソルより前の行の内容 (打った文字を含む)。
// 出すとき: 識別子の 1 文字目 → '\0'、"." → '.'、"->" → '>'、"::" → ':'、#include の行の '<' '"' '/' → その文字。
// 出さないとき: 行コメントと文字列の中、数値の途中 ("1." や "0x")、識別子の 2 文字目以降 (開いていれば絞り込むだけ)
std::optional<char> completionTrigger(std::string_view before);

// semantic token の type ("function" "method" "property" "class" ...) を色に。lexer の色のままでよいものは nullopt
std::optional<ui::Color> tokenColor(const lsp::SemanticToken& t);

// 文書に塗る色の一覧。cppLine (行の内容) を渡すと、C++ の auto はキーワードの色のままにする
std::vector<editor::TextColor> semanticColors(const std::vector<lsp::SemanticToken>& tokens,
                                              const std::function<std::string(int)>& cppLine = {});

// Markdown を画面用の普通の文に: コードの囲みの行と ` と **、見出しの #、--- だけの行を除き、続く空行は 1 行に。前後の空行も除く
std::string plainText(std::string_view markdown);

// 問題の一覧の 1 行。clangd とビルドの両方をまとめる
struct ProblemRow {
    std::filesystem::path file;
    int line = 0, col = 0;  // 1 始まり。不明は 0
    lsp::Severity severity = lsp::Severity::Error;
    std::string message, code;
    bool fromBuild = false;
};
// 並び: エラー → 警告 → 提案、その中はファイル名、行。提案は clangd の Info と Hint のうち source が "clang-tidy" のもの
// (modernize-* などは Hint で届く)。それ以外の Info と Hint、ビルドの Note は出さない。
// 同じファイル・行・重大度が clangd にもあるビルドの項目は捨てる
std::vector<ProblemRow> mergeProblems(
    const std::vector<std::pair<std::filesystem::path, std::vector<lsp::Diagnostic>>>& clangd,
    const std::vector<project::Diagnostic>& build);

}  // namespace app
