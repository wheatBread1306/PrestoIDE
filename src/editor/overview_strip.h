// 縦スクロールバー兼目印の帯。
// 文書全体での位置に、見えている範囲のつまみ・Git の差分・エラー・警告・同じ文字列の一致を出す
#pragma once
#include <functional>
#include <optional>
#include <vector>

#include "core/json.h"
#include "editor/editor_area.h"
#include "editor/line_diff.h"
#include "ui/widget.h"

namespace editor {

class OverviewStrip final : public ui::Widget {
public:
    OverviewStrip(HWND parent, HWND wheelTarget, std::function<void(int firstLine)> onScroll);

    void setViewport(int totalLines, int firstLine, int visibleLines);
    void setChanges(std::vector<LineChange> changes);
    void setDiagnostics(std::vector<int> errors, std::vector<int> warnings);
    void setOccurrences(std::vector<int> lines);
    void setBackgrounds(std::vector<LineTint> list);  // 行の背景色 (プラグインなどが付けたもの)
    void clear();

    json::Value testState() const;

protected:
    void paint(ui::Canvas& c) override;
    void mouse(const ui::MouseEvent& e) override;
    bool message(UINT m, WPARAM w, LPARAM l, LRESULT& result) override;

private:
    struct Thumb {
        float top = 0.0f;
        float height = 0.0f;
    };

    int maxFirstLine() const;
    std::optional<Thumb> thumbRect(float h) const;
    float lineY(int line, float h) const;
    void scrollToThumbTop(float top, float h);

    HWND wheelTarget_ = nullptr;
    std::function<void(int)> onScroll_;
    int totalLines_ = 1, firstLine_ = 0, visibleLines_ = 1;
    std::vector<LineChange> changes_;
    std::vector<int> errors_, warnings_, occurrences_;
    std::vector<LineTint> backgrounds_;
    bool hovered_ = false;
    bool dragging_ = false;
    float dragOffset_ = 0.0f;
};

}  // namespace editor
