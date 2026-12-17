// DAP の JSON と画面向けの型の間の変換 (dap の中だけで使う)。どれも例外を投げない
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"
#include "dap/types.h"

namespace dap::wire {

uint64_t parseAddress(std::string_view text);  // "0x7FF7..."。読めなければ 0
std::string formatAddress(uint64_t address);

// 終了コードと例外コード。0xC0000005 などは int を超えるので、32 ビットとして詰め直す
int toExitCode(double number);

// 末尾の、UTF-8 として途中で切れている部分の長さ (0〜3)
size_t incompleteTail(std::string_view bytes);

struct ExceptionInfo {
    uint32_t code = 0;
    std::string text;  // 画面に出す説明
    bool isTrap() const { return code == 0x80000003 || code == 0x80000004; }  // 中断命令と 1 命令の実行。続けてよい
};
// "Exception 0xc0000005 encountered at address ...: ..."。違う形なら nullopt
std::optional<ExceptionInfo> parseException(std::string_view description);

std::vector<Thread> threads(const json::Value& body);
std::vector<Frame> frames(const json::Value& body);
std::vector<Scope> scopes(const json::Value& body);
std::vector<Variable> variables(const json::Value& body);
std::vector<Instruction> instructions(const json::Value& body);

// 利用者が書いたソースとみなせるか (実在し、標準ライブラリや SDK の中ではない)
bool isUserSource(const std::filesystem::path& file);

}  // namespace dap::wire
