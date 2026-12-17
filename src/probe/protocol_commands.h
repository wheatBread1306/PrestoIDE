// probe のうち、clangd とデバッガを使うコマンド
#pragma once
#include <string>
#include <vector>

// probe の main から呼ぶ。args は cmd より後ろの引数。知らない cmd なら -1、ほかは終了コード
int protocolMain(const std::string& cmd, std::vector<std::wstring> args);

// 終了コードは 0 成功 / 1 失敗 / 2 引数の間違い
int lspCommand(const std::vector<std::wstring>& args);    // lsp <path> <source> (protocol_lsp.cpp)
int debugCommand(const std::vector<std::wstring>& args);  // debug <path> <target> <source:line> (protocol_debug.cpp)
