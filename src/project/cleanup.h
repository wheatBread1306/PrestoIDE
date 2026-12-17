// ビルド先やキャッシュの安全な削除とサイズ計測 (UI なしでテストできる)
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace project {

struct CleanupFailure {
    std::filesystem::path path;
    std::string reason;
};

struct CleanupPlan {
    std::vector<std::filesystem::path> targets;  // 削除の対象 (存在するパス)
    uint64_t bytes = 0;
};

struct CleanupResult {
    uint64_t freedBytes = 0;
    std::vector<CleanupFailure> failures;
};

// dir が削除してよいビルド先か。
// root の本当の子孫で、途中に再解析ポイントが無く、.git や source を含まず、
// root 直下の cmake-build-presto-* (CMakeCache.txt が無いか source を指す) か、
// プリセットのビルド先 (CMakeCache.txt があり source を指す) のときだけ true
bool removableBuildDir(const std::filesystem::path& root, const std::filesystem::path& source,
                       const std::filesystem::path& dir);

// パス (ファイルまたはフォルダ) の合計バイト数。再解析ポイントの中には入らない
uint64_t measurePathBytes(const std::filesystem::path& path);
uint64_t measurePathsBytes(const std::vector<std::filesystem::path>& paths);

// ファイルまたはフォルダを再帰的に消す。再解析ポイントは中に入らずリンク自体だけ消す。
// 読み取り専用は属性を外す。消せないものは failures に入れて続ける。空いた容量を freedBytes に足す
void removePathTree(const std::filesystem::path& path, CleanupResult& result);

// dataDir() の掃除対象 (builds, single, asm, toolchain-msvc.json, state/configure-*.json, state/diagnostics-*.json)。
// 生きている他プロセスの asm/<pid>-* は飛ばす。skipSelfAsm が true なら自分の PID の asm も飛ばす
CleanupPlan planAppCacheCleanup(const std::filesystem::path& dataDir, bool skipSelfAsm = false);
CleanupResult cleanAppCache(const std::filesystem::path& dataDir, bool skipSelfAsm = false);

// バイト数を人向けの短い文字列にする ("0 B", "12.3 KB", "4.5 MB", "1.2 GB")
std::string formatBytes(uint64_t bytes);

}  // namespace project
