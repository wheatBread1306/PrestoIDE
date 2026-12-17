// 標準入出力 (stdio) と名前付きパイプをつなぐ MCP ブリッジ。
// 環境変数 PRESTOIDE_MCP_PIPE または cwd から親フォルダへ順にたどって見つかったパイプへ中継する
#pragma once
#include <windows.h>

#include <filesystem>

namespace mcp {

// GetStdHandle の標準入出力と名前付きパイプを中継する。GUI サブシステムの exe からも動作する。
// つながるパイプが見つからない場合は MCP の initialize 要求に対してエラー応答を返して終了する
int runBridge(const std::filesystem::path& cwd);

// テスト用: 標準入出力の代わりに任意の読み取り・書き込みハンドルを渡して中継する
int runBridgeWithHandles(const std::filesystem::path& cwd, HANDLE inHandle, HANDLE outHandle);

}  // namespace mcp
