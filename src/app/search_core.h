// 全文検索のウィンドウのない部分 (search_core.cpp、tests/ui_search_test.cpp)
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/post.h"

namespace app {

struct Query {
    std::string text;
    bool matchCase = false, wholeWord = false, regex = false;
};
struct Match {
    int line = 0, col = 0, length = 0;  // line は 0 始まり、col と length はバイト
    std::string lineText;               // 改行なし、500 バイトまで (文字の途中では切らない)
};

// 大文字小文字を無視するのは ASCII だけ。正規表現は std::regex (ECMAScript) で 1 行ごと。2000 バイトを超える行は正規表現では飛ばす。
// 不正な式なら error に理由を入れて空を返す。空の text は 0 件
std::vector<Match> searchText(std::string_view utf8, const Query& q, size_t limit, std::string* error = nullptr);

struct FileMatches {
    std::filesystem::path file;
    std::vector<Match> matches;
};
// 裏の 1 スレッドで順に読む。破棄ですぐ止まる (読んでいるファイル 1 つ分だけ待つ)
class SearchJob {
public:
    using Override = std::pair<std::filesystem::path, std::string>;  // 未保存の文書の内容。ディスクより優先
    // files は絶対パス。5MB を超えるファイルとバイナリは飛ばす。全体で 5000 件まで。onPart は 100ms ごとにまとめて
    SearchJob(std::vector<std::filesystem::path> files, std::vector<Override> overrides, Query q, core::Post post,
              std::function<void(std::vector<FileMatches>)> onPart,
              std::function<void(bool truncated, std::string error)> onDone);
    ~SearchJob();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace app
