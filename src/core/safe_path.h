// フォルダーの外へ出ないパスの解決と、リンク (シンボリックリンク、ジャンクション) の行き先
#pragma once
#include <filesystem>
#include <optional>
#include <string_view>

namespace core {

struct LinkTarget {
    std::filesystem::path path;  // リンクをたどった後の場所
    bool network = false;        // リンクの先がほかのネットワークの場所。そこは開かず、書いてある行き先を返している
};
// path の途中のリンクを 1 つずつ読んで、本当の場所を求める。リンクの先のネットワークには接続しない。
// 読めないリンク、たどり切れないリンクは nullopt。無い所から後ろは、そのまま付ける
std::optional<LinkTarget> followLinks(const std::filesystem::path& path);

// \\server\share や \\.\ で始まる場所
bool isNetworkPath(const std::filesystem::path& path);

// path が base か、その下にあるか (名前だけで比べる)
bool isInside(const std::filesystem::path& base, const std::filesystem::path& path);

// Windows がデバイスとして扱う名前 (CON、NUL、COM1 など。拡張子が付いていても)
bool isDeviceName(std::wstring_view name);

// root の下の relative ('/' 区切りの UTF-8。パーセント記号の解読は済み) を開いてよい場所にする。nullopt は拒否。
// 拒否するもの: ".."、':' (別のデータ ストリーム)、'\'、末尾の '.' や空白、デバイス名、リンクで root の外に出るもの。
// allowDotNames でなければ、"." で始まるファイルとフォルダーも拒否する (短い名前やリンクで指しても同じ)。
// 無いファイルは、その場所を返す (呼び出し側が 404 にする)
std::optional<std::filesystem::path> resolveUnder(const std::filesystem::path& root, std::string_view relative,
                                                  bool allowDotNames);

}  // namespace core
