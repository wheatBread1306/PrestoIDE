// 実行の対象を返す小さなプログラム (<言語>-targets.exe) の共通部分。標準入力から JSON-RPC の要求 (presto/listTargets) を 1 つ読み、
// 答えを標準出力に書いて終わる。何を対象にするかは言語ごとに違うので、プラグイン側が文字列 (JSON の配列) で返す
#pragma once
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace targets {

inline std::string quote(const std::string& s) {
    std::string out = "\"";
    for (const unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out + "\"";
}

inline std::string str(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

inline std::string array(const std::vector<std::string>& items) {
    std::string out = "[";
    for (size_t i = 0; i < items.size(); ++i) out += (i ? "," : "") + quote(items[i]);
    return out + "]";
}

// 要求の id (数値) を取り出す。なければ "0"
inline std::string requestId(const std::string& body) {
    const size_t k = body.find("\"id\"");
    if (k == std::string::npos) return "0";
    size_t i = body.find(':', k);
    if (i == std::string::npos) return "0";
    ++i;
    while (i < body.size() && body[i] == ' ') ++i;
    size_t j = i;
    while (j < body.size() && body[j] >= '0' && body[j] <= '9') ++j;
    return j > i ? body.substr(i, j - i) : "0";
}

// wmain の中身。引数 1 は対象のフォルダー ({folder})。list はそのフォルダーの対象を JSON の配列で返す
inline int serve(int argc, wchar_t** argv, std::string (*list)(const std::filesystem::path&)) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    const std::string input((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
    const size_t head = input.find("\r\n\r\n");
    if (head == std::string::npos) return 0;
    const std::string body = input.substr(head + 4);
    if (body.find("presto/listTargets") == std::string::npos) return 0;

    const std::filesystem::path folder = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::current_path();
    const std::string reply = "{\"jsonrpc\":\"2.0\",\"id\":" + requestId(body) + ",\"result\":" + list(folder) + "}";
    std::printf("Content-Length: %zu\r\n\r\n%s", reply.size(), reply.c_str());
    std::fflush(stdout);
    return 0;
}

}  // namespace targets
