// ブレークポイントの記録 (debug_model.cpp、tests/ui_debug_test.cpp)。行は 1 始まり。ファイルは core::pathKey で同じとみなす
#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "core/json.h"
#include "dap/session.h"

namespace app {

class BreakpointModel {
public:
    bool toggle(const std::filesystem::path& file, int line);  // 付いたら true
    void setCondition(const std::filesystem::path& file, int line, std::string condition);  // 無ければ作る
    // 編集で動いた行を取り込む。lines は今の印の行の全部 (順不同)。重なった行は 1 つにする。
    // 件数が同じなら、条件は行の順に引き継ぐ。減ったときは、行が同じものだけ条件を引き継ぐ
    void syncLines(const std::filesystem::path& file, std::vector<int> lines);
    std::vector<dap::Breakpoint> of(const std::filesystem::path& file) const;                // 行の昇順
    std::map<std::filesystem::path, std::vector<dap::Breakpoint>> all() const;  // 空のファイルは含まない
    json::Value toJson() const;
    void fromJson(const json::Value& v);  // 全部を置き換える。壊れた項目は捨てる

private:
    struct File {
        std::filesystem::path path;
        std::vector<dap::Breakpoint> list;
    };
    std::map<std::wstring, File> files_;  // キーは core::pathKey
};

}  // namespace app
