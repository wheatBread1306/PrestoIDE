// プロジェクトのファイル一覧 (ファイルへ移動、全文検索の対象)
#pragma once
#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

#include "core/post.h"

namespace app {

// 一覧と検索から外すフォルダ名 (大文字小文字は問わない):
// .git .vs .idea .vscode .cache node_modules __pycache__ out build build-* cmake-build-*
bool ignoredDir(std::wstring_view name);
// 外すファイル: 実行形式、オブジェクト、画像、音声、書庫など (拡張子で判定)
bool ignoredFile(std::wstring_view name);

class FileIndex {
public:
    FileIndex(std::filesystem::path root, core::Post post);  // 裏で走査を始める。リンク先のフォルダには入らない
    ~FileIndex();
    const std::vector<std::filesystem::path>& files() const;  // root からの相対。最初の走査が済むまで空。最大 10 万件
    void refresh();                                           // 続けて呼ばれたら 500ms まとめる

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace app
