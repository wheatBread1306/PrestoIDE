// 左右に並べて比較する差分ビュー部品 (MCP の openDiff や Git 比較の共通 UI)
#pragma once
#include <windows.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "core/json.h"
#include "core/post.h"
#include "ui/widget.h"

namespace editor {

struct DiffOptions {
    std::string leftTitle;
    std::string rightTitle;
    std::string leftText;
    std::string rightText;
    bool editableRight = false;
    bool showDecisionButtons = false;
    std::filesystem::path filePath;  // 字句の色分けの種類を決めるため
};

class DiffView : public ui::Widget {
public:
    static std::unique_ptr<DiffView> create(HWND parent, core::Post post, DiffOptions options);

    virtual std::string rightText() const = 0;
    virtual void setTexts(std::string leftText, std::string rightText) = 0;
    virtual int changeCount() const = 0;
    virtual void goChange(int delta) = 0;
    virtual json::Value testState() const = 0;
    virtual void press(std::string_view id) = 0;

    // 承諾 (true) / 拒否 (false) ボタンが押されたとき
    std::function<void(bool accepted)> onDecision;

protected:
    using ui::Widget::Widget;
};

}  // namespace editor
