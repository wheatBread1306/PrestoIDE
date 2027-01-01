#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/post.h"

namespace core {

std::filesystem::path exeDir();
// exe のフォルダから 6 階層まで遡って tools/<relative> を探す。無ければ空
std::filesystem::path findTool(const std::filesystem::path& relative);
// %LOCALAPPDATA%\wheatBread1306\PrestoIDE (環境変数 CPP_EDITOR_DATA があればそちら。テスト用)。無ければ作る
std::filesystem::path dataDir();

// これより大きいファイルは、readFile では読まない (一度にメモリーへ載せない)
inline constexpr uint64_t kMaxReadBytes = 1ull << 30;
// 無い、読めない、maxBytes より大きい、メモリーが足りないときは nullopt
std::optional<std::string> readFile(const std::filesystem::path& p, uint64_t maxBytes = kMaxReadBytes);
// 同じフォルダの一時ファイルに書いてから置き換える。途中で落ちても元の内容は壊れない。既存ファイルの属性は保つ
bool writeFileAtomic(const std::filesystem::path& p, std::string_view bytes, std::string* error = nullptr);

// 自動で決めるビルド先 <プロジェクト>/cmake-build-presto-<構成> の名前の頭
inline constexpr std::wstring_view kBuildDirPrefix = L"cmake-build-presto-";

// フォルダ以下 (再帰) の変更を、約 150ms ごとにまとめて post 経由で通知する。
// paths が空なら「取りこぼしたので全部見直す」の意味。直下の自動のビルド先の中は、量が多く誰も要らないので知らせない
class DirWatcher {
public:
    using OnChange = std::function<void(std::vector<std::filesystem::path> paths)>;
    DirWatcher(const std::filesystem::path& dir, Post post, OnChange cb);
    ~DirWatcher();  // 持ち主のスレッドで破棄する。以後コールバックは呼ばれない

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace core
