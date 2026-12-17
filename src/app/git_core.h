// git の出力の解析 (git_core.cpp、tests/ui_git_test.cpp)
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace app {

struct GitEntry {
    std::string path;               // リポジトリの根からの相対、'/' 区切り、UTF-8
    std::string oldPath;            // 名前の変更のときだけ
    char index = '.', work = '.';   // porcelain v2 の XY (M A D R U など)。未追跡は両方 '?'
    bool conflicted = false;        // u の行
};
struct GitStatus {
    std::string branch;    // 切り離されているときは "(detached)"
    std::string upstream;  // 追跡先 (例: "origin/main")。無ければ空
    bool unborn = false;   // まだ 1 つもコミットがない (# branch.oid (initial))
    bool hasAb = false;    // # branch.ab があった (追跡先の参照が実在する)
    int ahead = 0, behind = 0;
    std::vector<GitEntry> entries;  // 出力の順
};
struct GitRef {
    enum class Kind { Head, Local, Remote, Tag, Other } kind = Kind::Other;
    std::string name;
};
struct GitBranch {
    std::string name;
    std::string upstream;  // 追跡先。無ければ空
    bool current = false;
};
struct GitCommit {
    std::string hash;
    std::vector<std::string> parents;
    std::vector<GitRef> refs;
    std::string author;
    int64_t time = 0;  // UNIX 秒 (%ct)
    std::string subject;
    bool head = false;
};

// git status --porcelain=v2 --branch -z の出力。知らない行は飛ばす
GitStatus parseStatus(std::string_view out);
// git log --decorate=full -z --format=%H%x1f%P%x1f%D%x1f%an%x1f%ct%x1f%s の出力
std::vector<GitCommit> parseLog(std::string_view out);
// git branch --format=%(HEAD)%x1f%(refname:short)%x1f%(upstream:short) の出力。切り離し中の行は飛ばす
std::vector<GitBranch> parseBranches(std::string_view out);
// 新しいブランチの名前として使えるか (git check-ref-format --branch と同じ決まり。先頭の "-" も不可)
bool isValidBranchName(std::string_view name);
// git push の失敗出力が「送り先が進んでいて拒否」か
bool isPushRejected(std::string_view out);

}  // namespace app
