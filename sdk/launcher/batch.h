// バッチを System32 の cmd.exe で動かすためのコマンド行。引数は cmd.exe が読むので、C の規則では足りない
#pragma once
#include <windows.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace launcher {

inline void appendBatchArg(std::wstring& out, std::wstring_view arg, bool always = false) {
    if (!always && !arg.empty() && arg.back() != L'\\' &&
        arg.find_first_of(L" \t\v\f&|<>^()@!,;=%\"'`+~[]{}") == std::wstring_view::npos) {
        out += arg;
        return;
    }
    out += L'"';
    size_t slashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
        } else {
            if (c == L'"') {
                out.append(slashes, L'\\');  // 直前の '\' は倍にする
                out += L'"';                 // '""' なら引用符が閉じない
            } else if (c == L'%') {
                out += L"%%cd:~,";  // 空になる展開を挟んで、変数名にならないようにする
            }
            slashes = 0;
        }
        out += c;
    }
    out.append(slashes, L'\\');
    out += L'"';
}

// 改行か NUL があれば空を返す (渡す方法がない)
inline std::wstring batchCommandLine(std::wstring path, const std::vector<std::wstring>& args) {
    std::replace(path.begin(), path.end(), L'/', L'\\');
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    std::wstring out = L"\"" + std::wstring(system) + L"\\cmd.exe\" /e:ON /v:OFF /d /s /c \"";
    appendBatchArg(out, path, true);
    for (const auto& a : args) {
        if (a.find_first_of(std::wstring_view(L"\r\n\0", 3)) != std::wstring::npos) return {};
        out += L' ';
        appendBatchArg(out, a);
    }
    out += L'"';
    return out;
}

}  // namespace launcher
