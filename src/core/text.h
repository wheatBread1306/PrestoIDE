// 文字コードとパスの変換。プログラム内の文字列は UTF-8 (std::string)、Win32 に渡す直前だけ UTF-16
#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace core {

std::wstring toWide(std::string_view utf8);
std::string toUtf8(std::wstring_view wide);
std::string pathUtf8(const std::filesystem::path& p);  // 区切りは '\'
std::filesystem::path pathFromUtf8(std::string_view s);

// file:///S:/a%20b.cpp 形式。ドライブ文字は大文字に揃える。UNC は file://server/share/...
std::string pathToUri(const std::filesystem::path& p);
std::filesystem::path uriToPath(std::string_view uri);  // file: 以外は空。%3A などの表記も受け付ける

// 大文字小文字と区切りの違い、"." ".." を無視した比較用のキー (ファイルの有無は見ない)
std::wstring pathKey(const std::filesystem::path& p);
bool samePath(const std::filesystem::path& a, const std::filesystem::path& b);

// コンソール出力などの非 UTF-8 (CP_ACP) を UTF-8 に直す。既に正しい UTF-8 ならそのまま
std::string ensureUtf8(std::string_view bytes);

}  // namespace core
