// feature_build (U3) が他の機能に見せるもの
#pragma once
#include <functional>
#include <string>
#include <string_view>

#include "project/project.h"
#include "ui/signal.h"

namespace app {

class BuildService {
public:
    virtual ~BuildService() = default;
    virtual std::string target() const = 0;  // 選ばれている実行ターゲット。無ければ空
    // 全部保存 → target をビルド → 起動方法を渡す。失敗したらパネルに理由が出て、next は呼ばれない
    virtual void buildThen(std::function<void(project::LaunchSpec)> next) = 0;
    virtual bool busy() const = 0;  // 構成中かビルド中
    virtual bool buildingThen() const = 0;  // buildThen の構成待ち・ビルド中
    virtual bool runRunning() const { return false; }
    virtual bool pasteToRun(std::string_view) { return false; }
    ui::Signal<> thenChanged;               // buildingThen() が変わった
};

}  // namespace app
