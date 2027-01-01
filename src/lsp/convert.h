// clangd の JSON と client.h の型の変換 (src/lsp の中だけで使う)
#pragma once
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"
#include "lsp/client.h"

namespace lsp::detail {

// URI をパスにする。開いているファイルなら、利用者が open した綴りに戻す
using ToPath = std::function<std::filesystem::path(const std::string& uri)>;

struct TokenLegend {
    std::vector<std::string> types, modifiers;
};

// line は 1 行の UTF-8。範囲外は行末に丸める。サロゲートペアは UTF-16 で 2 単位
int utf16ToByte(std::string_view line, int utf16Col);
int byteToUtf16(std::string_view line, int byteCol);

json::Value toJson(Pos p);
json::Value toJson(Range r);

std::vector<Diagnostic> parseDiagnostics(const json::Value& list);
CompletionList parseCompletion(const json::Value& v, Pos at);
SignatureHelp parseSignature(const json::Value& v, bool utf16 = false);
std::string parseHover(const json::Value& v);
std::vector<Location> parseLocations(const json::Value& v, const ToPath& toPath);
std::vector<TextEdit> parseEdits(const json::Value& list);
std::vector<FileEdit> parseWorkspaceEdit(const json::Value& v, const ToPath& toPath);
std::vector<CodeAction> parseCodeActions(const json::Value& list, const ToPath& toPath);  // edit の無いものは捨てる
TokenLegend parseLegend(const json::Value& capabilities);
std::vector<SemanticToken> parseTokens(const json::Value& v, const TokenLegend& legend);
// col と length を UTF-16 の単位からバイトに直す。tokens は行の順、text はそのトークンが指す文書の全文
void tokensToByte(std::vector<SemanticToken>& tokens, std::string_view text);
std::vector<InlayHint> parseInlayHints(const json::Value& list);

}  // namespace lsp::detail
