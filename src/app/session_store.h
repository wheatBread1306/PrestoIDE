// 前回の状態。dataDir()/state.json (ウィンドウの位置、最近のフォルダ) と dataDir()/sessions/<名前>-<ハッシュ>.json (フォルダごと)
#pragma once
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"

namespace app {

// 何も開かずにようこそ画面で始める起動引数
inline constexpr std::wstring_view kNewWindowArg = L"--new-window";

// 引数 1 つから、開くフォルダ (または単独ファイル) と最初に見せるファイルを決める
struct OpenTarget {
    std::filesystem::path project;  // project::Project::open に渡すもの
    std::filesystem::path root;     // ツリーの根。必ずフォルダ
    std::filesystem::path file;     // 最初に開くファイル。フォルダを渡されたときは空
};
// フォルダならそのまま。ファイルなら、.git のあるフォルダ (含む) かドライブの根まで遡り、
// CMakeLists.txt か CMakePresets.json のある一番上のフォルダを使う。
// 無ければ、.c/.cc/.cpp/.cxx は単独ファイル、それ以外は親フォルダ。存在しなければ nullopt。返すのは絶対パス
std::optional<OpenTarget> resolveTarget(const std::filesystem::path& arg);

// 起動引数 (exe を除いた引数) と state.json、ほかに同じデータ場所のウィンドウが開いているか から、
// 最初に開く先を決める。nullopt ならようこそ画面
std::optional<OpenTarget> chooseStartupTarget(std::span<const std::wstring> args, const json::Value& state, bool otherWindowOpen);

// 同じデータ場所のウィンドウを数えるための名前付きイベント名
std::wstring windowInstanceName(const std::filesystem::path& dataDir);

json::Value loadState();  // 無い、壊れているときは空の Object
void saveState(const json::Value& v);
json::Value loadSession(const std::filesystem::path& root);
void saveSession(const std::filesystem::path& root, const json::Value& v);

// 先頭が最新。同じフォルダは 1 つ、最大 12 件
void addRecent(json::Value& state, const std::filesystem::path& project);
std::vector<std::filesystem::path> recentProjects(const json::Value& state);

// 信頼したフォルダー (state の "trusted")。recent と違い、件数では消さない。
// 配下も信頼する。ただし開くフォルダーか、信頼した上のフォルダーとの間 (上のフォルダーは含まない) に自分の .git があれば、
// その .git のフォルダーより下で信頼したものがない限り聞き直す。ジャンクションの先は本当の場所で決め、ネットワークには接続しない
bool isTrusted(const json::Value& state, const std::filesystem::path& folder);
void addTrusted(json::Value& state, const std::filesystem::path& folder);

}  // namespace app
