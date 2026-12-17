// アセンブリ表示のデータ側。実際の Release ビルドと同じオプションで、1 ファイル分の /FAs 出力を作る
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/post.h"
#include "project/project.h"

namespace asmview {

struct Line {
    std::string text;        // UTF-8。関数名は読める形 (デマングル済み)
    int sourceLine = 0;      // 表示中のソースの行 (1 始まり)。他のヘッダ由来や対応なしは 0
    bool isFunction = false; // 関数の見出し行
};

struct Result {
    bool ok = false;
    bool ltoRemoved = false;  // /GL を外した (最終的な exe と異なりうる)
    std::vector<Line> lines;  // ディレクティブ、データ、不要なコメントは除いてある
    std::vector<project::Diagnostic> errors;
    std::string message;      // ok でないときの理由
};

// cl /FAs の出力を解析する。source 以外のファイル由来の命令は sourceLine = 0
std::vector<Line> parseMsvcListing(std::string_view listing, const std::filesystem::path& source);

class Generator {
public:
    // project は Generator より長生きすること
    Generator(project::Project& project, core::Post post);
    ~Generator();
    // 生成中に再度呼ぶと、古い方は捨てる (done は呼ばれない)。元のビルドフォルダは変更しない
    void generate(const std::filesystem::path& source, std::function<void(Result)> done);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace asmview
