// ≡メニューの中身を Commands から組み立てる (描画や Win32 メニューから切り離してテストできるように)
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "app/commands.h"
#include "ui/controls.h"

namespace app {

struct CommandMenuItem {
    std::string id;    // コマンドの id。区切り線やサブメニュー見出しは空
    std::string text;  // 表示する文 (ショートカットつき)。空なら区切り線
    bool enabled = true;
    std::vector<CommandMenuItem> children;
};

const char* groupName(Group g);
std::vector<CommandMenuItem> buildMenu(const Commands& commands);
std::vector<ui::MenuItem> toUiMenu(const std::vector<CommandMenuItem>& items, const std::function<void(std::string)>& onRun);

}  // namespace app
