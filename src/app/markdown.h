// Markdown から HTML への変換、配色 CSS、CSP、スクリプト埋め込み用のエスケープ (純粋関数)
#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace app {

// .md / .markdown かどうか (大文字小文字を区別しない)
bool isMarkdownPath(const std::filesystem::path& path);

// Markdown (GitHub 方言) を HTML 本文断片へ変換する。
// 見出しに GitHub 規則の id を付け、ブロックに元の 0 始まり行番号 (data-line) を付ける
std::string markdownToHtml(std::string_view markdown);

// プレビュー用の Content-Security-Policy (script / iframe / object / form を禁止)。
// 画像は、開いたことがサーバーに伝わるので、remoteImages でなければ仮のホストと data: だけ
std::string markdownCsp(bool remoteImages = false);

// HTML 断片に、外のサーバーから読む画像があるか (帯を出すかどうか。見落としても読み込まれはしない)
bool hasRemoteImages(std::string_view bodyHtml);

// ui::theme の色とフォントからプレビュー用 CSS を作る
std::string markdownCss();

// HTML 断片を完全な HTML 文書に包む (CSP、base URL、CSS を含む)
std::string markdownDocument(std::string_view bodyHtml, std::string_view baseUrl = {}, bool remoteImages = false);

// ExecuteScript に安全に埋め込める JSON 文字列リテラルへ変換する (</script>、U+2028、U+2029、引用符を退避)
std::string jsonEscapeForScript(std::string_view text);

}  // namespace app
