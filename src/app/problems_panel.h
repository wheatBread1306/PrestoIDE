// 下のパネル「問題」。clangd とビルドの問題を 1 つの一覧にする
#pragma once
#include <vector>

#include "app/code_hosts.h"
#include "app/code_logic.h"
#include "ui/list_view.h"

namespace app {

class ProblemsPanel {
public:
    ProblemsPanel(Shell& shell, CodeHosts& hosts);

    const std::vector<ProblemRow>& rows() const { return rows_; }
    const std::vector<project::Diagnostic>& buildDiagnostics() const { return build_; }
    void step(int direction, const std::function<void(const std::string&)>& show);  // 前面のファイルの次 (1) か前 (-1) へ。端で一周
    void toggle();  // パネルを見せる。既にフォーカスがあれば閉じる

private:
    void refresh();
    void open(int index);

    Shell& shell_;
    CodeHosts& hosts_;
    std::vector<project::Diagnostic> build_;
    std::vector<ProblemRow> rows_;
    ui::ListView list_;
};

}  // namespace app
