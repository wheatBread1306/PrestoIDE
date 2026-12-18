// feature_code (U2) が他の機能に見せるもの
#pragma once
#include <filesystem>
#include <utility>
#include <vector>

#include "lsp/client.h"
#include "project/project.h"

namespace editor { class Document; }

namespace app {

class LangService {
public:
    using FileDiagnostics = std::pair<std::filesystem::path, std::vector<lsp::Diagnostic>>;

    virtual ~LangService() = default;
    virtual lsp::Client* client() const = 0;  // 起動前や停止中は nullptr。再起動で変わるので、持ち続けない
    virtual lsp::Client* clientFor(const editor::Document* d) const = 0;
    virtual void flush() = 0;  // 間引いて溜めてある変更をすぐ送る。client に何か頼む前に必ず呼ぶ
    // 索引がまだ揃っていない (最初の索引が始まる前も true)。参照と名前の変更に漏れが出る。待っても揃わないとき (停止中、構成に失敗) は false
    virtual bool indexing() const = 0;
    // ファイルをまたぐ編集。開いている文書は編集し (未保存になる)、開いていないものはディスクへ書く。失敗は帯で知らせて false
    virtual bool applyFileEdits(const std::vector<lsp::FileEdit>& edits) = 0;
    // 1 件ならそこへ、複数なら選ばせる。移動前の位置は「戻る」に積まれる
    virtual void goTo(const std::vector<lsp::Location>& places) = 0;
    // 今の診断 (clangd の診断と、最後のビルドの診断)
    virtual std::vector<FileDiagnostics> clangdDiagnostics() const = 0;
    virtual std::vector<FileDiagnostics> allDiagnostics() const = 0;
    virtual std::vector<project::Diagnostic> buildDiagnostics() const = 0;
    // 言語サーバー以外 (glslang など) の検査の診断。source ごとに置き換わり、言語サーバーの診断と並んで波線と問題の一覧に出る。
    // 開いていないファイルは無視する。空の list で消す
    virtual void setCheckDiagnostics(const std::filesystem::path& file, const std::string& source, std::vector<lsp::Diagnostic> list) {
        (void)file;
        (void)source;
        (void)list;
    }
};

}  // namespace app
