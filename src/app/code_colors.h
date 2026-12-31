// 意味の色分けの要求と反映 (clangd とプラグインの言語サーバーで共通)
#pragma once
#include <functional>
#include <utility>
#include <vector>

#include "app/code_logic.h"
#include "editor/editor_area.h"
#include "lsp/client.h"

namespace app {

// d の色分けを取り直す。閉じた文書、担当から外れた文書、古い版への応答は捨てる。
// 空は、解析がまだか失敗。今の色を消さずに、empty を呼ぶ。cppAuto は semanticColors の auto の扱い
inline void requestSemanticColors(lsp::Client& client, editor::EditorArea& editor, const editor::Document* d, bool cppAuto,
                                  std::function<bool(const editor::Document*)> handles,
                                  std::function<void(editor::Document*)> empty = {}) {
    client.semanticTokens(d->path(), [&editor, cppAuto, path = d->path(), version = d->version(), handles = std::move(handles),
                                      empty = std::move(empty)](std::vector<lsp::SemanticToken> tokens) {
        auto* now = editor.find(path);
        if (!now || !handles(now) || now->version() != version) return;
        if (tokens.empty()) {
            if (empty) empty(now);
            return;
        }
        std::function<std::string(int)> line;
        if (cppAuto) line = [now](int n) { return now->lineText(n); };
        now->setTextColors(semanticColors(tokens, line));
    });
}

}  // namespace app
