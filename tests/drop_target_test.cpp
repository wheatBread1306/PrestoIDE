#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "editor/drop_target.cpp"

using namespace editor;

namespace {

DropGroupInfo makeGroup(int id, float x, float y, float w, float h, int tabs = 2, int active = 0) {
    DropGroupInfo g;
    g.id = id;
    g.rect = {x, y, w, h};
    g.tabBarHeight = 34.0f;
    g.tabCount = tabs;
    g.activeTabIndex = active;
    g.tabBarRightLimit = x + w - 36.0f;
    for (int i = 0; i < tabs; ++i) {
        g.tabSpans.emplace_back(x + static_cast<float>(i) * 100.0f, x + static_cast<float>(i + 1) * 100.0f);
    }
    return g;
}

}  // namespace

TEST_CASE("DropTarget: 範囲外は無効") {
    const std::vector<DropGroupInfo> groups{makeGroup(1, 0, 0, 800, 434, 2, 0)};
    const DropSource src{1, 0, false, false};
    CHECK_FALSE(computeDropTarget(-10, 100, groups, src).valid());
    CHECK_FALSE(computeDropTarget(850, 100, groups, src).valid());
    CHECK_FALSE(computeDropTarget(100, 500, groups, src).valid());
}

TEST_CASE("DropTarget: タブ列の挿入位置と無意味な位置") {
    const std::vector<DropGroupInfo> groups{makeGroup(1, 0, 0, 800, 434, 3, 1)};
    const DropSource src{1, 1, false, false};  // 真ん中のタブ (index=1)

    // 同じ位置 (index 1, 2) は無意味なので None
    CHECK_FALSE(computeDropTarget(120, 15, groups, src).valid());
    CHECK_FALSE(computeDropTarget(180, 15, groups, src).valid());

    // 先頭 (index 0) への並べ替え
    auto r = computeDropTarget(20, 15, groups, src);
    REQUIRE(r.zone == DropZone::TabBar);
    CHECK(r.groupId == 1);
    CHECK(r.insertIndex == 0);

    // 末尾 (index 3) への並べ替え
    r = computeDropTarget(280, 15, groups, src);
    REQUIRE(r.zone == DropZone::TabBar);
    CHECK(r.insertIndex == 3);

    // 同じグループへの Ctrl コピーは無効
    const DropSource copySrc{1, 1, false, true};
    CHECK_FALSE(computeDropTarget(20, 15, groups, copySrc).valid());
}

TEST_CASE("DropTarget: 本文の端 (1/4) と角の判定") {
    // 本文は y=34..434 (高さ 400), x=0..800 (幅 800)
    // 端のしきい値: 左右 200, 上下 100
    const std::vector<DropGroupInfo> groups{makeGroup(1, 0, 0, 800, 434, 2, 0)};
    const DropSource src{1, 0, false, false};

    // 左端 (x=190 -> rx=0.2375 <= 0.25)
    auto r = computeDropTarget(190, 234, groups, src);
    CHECK(r.zone == DropZone::Left);
    CHECK(r.previewRect.w == doctest::Approx(400.0f));

    // 左端より内側 (x=210 -> rx=0.2625 > 0.25) → 同一グループの中央なので None
    CHECK_FALSE(computeDropTarget(210, 234, groups, src).valid());

    // 右端
    r = computeDropTarget(700, 234, groups, src);
    CHECK(r.zone == DropZone::Right);
    CHECK(r.previewRect.x == doctest::Approx(400.0f));

    // 上端 (y=34+50=84 -> ry=0.125)
    r = computeDropTarget(400, 84, groups, src);
    CHECK(r.zone == DropZone::Up);
    CHECK(r.previewRect.h == doctest::Approx(200.0f));

    // 下端 (y=34+360=394 -> dBottom=0.10)
    r = computeDropTarget(400, 394, groups, src);
    CHECK(r.zone == DropZone::Down);
    CHECK(r.previewRect.y == doctest::Approx(234.0f));

    // 角では比率が近いほうの端が勝つ
    // 左上角: rx=0.05 (x=40) vs ry=0.20 (y=34+80=114) → Left
    CHECK(computeDropTarget(40, 114, groups, src).zone == DropZone::Left);
    // 左上角: rx=0.20 (x=160) vs ry=0.05 (y=34+20=54) → Up
    CHECK(computeDropTarget(160, 54, groups, src).zone == DropZone::Up);
    // 右下角: dRight=0.05 (x=760) vs dBottom=0.20 (y=34+320=354) → Right
    CHECK(computeDropTarget(760, 354, groups, src).zone == DropZone::Right);
    // 右下角: dRight=0.20 (x=640) vs dBottom=0.05 (y=34+380=414) → Down
    CHECK(computeDropTarget(640, 414, groups, src).zone == DropZone::Down);
}

TEST_CASE("DropTarget: 1 タブだけのグループと別グループの中央") {
    const std::vector<DropGroupInfo> groups{
        makeGroup(1, 0, 0, 400, 434, 1, 0),
        makeGroup(2, 405, 0, 400, 434, 2, 0),
    };
    const DropSource moveSole{1, 0, false, false};
    const DropSource copySole{1, 0, false, true};
    const DropSource copyTool{1, 0, true, true};

    // 1 タブだけのグループ自身の端や中央は無意味
    CHECK_FALSE(computeDropTarget(380, 234, groups, moveSole).valid());
    CHECK_FALSE(computeDropTarget(200, 234, groups, moveSole).valid());

    // ファイルの Ctrl コピーなら 1 タブだけでも自分の端へ分割できる (中央は不可)
    CHECK(computeDropTarget(380, 234, groups, copySole).zone == DropZone::Right);
    CHECK_FALSE(computeDropTarget(200, 234, groups, copySole).valid());

    // ツールは Ctrl を押していてもコピー不可なので 1 タブの端は無効
    CHECK_FALSE(computeDropTarget(380, 234, groups, copyTool).valid());

    // 別グループの中央は有効で、activeTabIndex の右隣 (0 + 1 = 1) に入る
    const auto r = computeDropTarget(605, 234, groups, moveSole);
    CHECK(r.zone == DropZone::Center);
    CHECK(r.groupId == 2);
    CHECK(r.insertIndex == 1);
}

TEST_CASE("DropTarget: 外部ファイルドロップ (groupId = 0) は 1 グループ 1 タブでも中央・端・タブ列が有効") {
    const std::vector<DropGroupInfo> groups{makeGroup(1, 0, 0, 800, 434, 1, 0)};
    const DropSource external{};  // groupId = 0

    // タブ列の先頭 (index 0) と末尾 (index 1)
    auto r = computeDropTarget(20, 15, groups, external);
    REQUIRE(r.zone == DropZone::TabBar);
    CHECK(r.groupId == 1);
    CHECK(r.insertIndex == 0);

    r = computeDropTarget(80, 15, groups, external);
    REQUIRE(r.zone == DropZone::TabBar);
    CHECK(r.groupId == 1);
    CHECK(r.insertIndex == 1);

    // 本文の中央 (activeTabIndex = 0 の右隣 = 1 に入る)
    r = computeDropTarget(400, 234, groups, external);
    REQUIRE(r.zone == DropZone::Center);
    CHECK(r.groupId == 1);
    CHECK(r.insertIndex == 1);

    // 本文の上下左右の端
    CHECK(computeDropTarget(100, 234, groups, external).zone == DropZone::Left);
    CHECK(computeDropTarget(700, 234, groups, external).zone == DropZone::Right);
    CHECK(computeDropTarget(400, 80, groups, external).zone == DropZone::Up);
    CHECK(computeDropTarget(400, 390, groups, external).zone == DropZone::Down);

    // タブ 0 個の空グループでは端でも分割せず中央になる
    DropGroupInfo empty = makeGroup(1, 0, 0, 800, 434, 0, -1);
    empty.tabBarHeight = 0.0f;
    r = computeDropTarget(700, 200, {empty}, external);
    REQUIRE(r.zone == DropZone::Center);
    CHECK(r.groupId == 1);
    CHECK(r.insertIndex == 0);
}
