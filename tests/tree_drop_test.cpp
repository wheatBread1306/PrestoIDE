// ツリーのドラッグ＆ドロップ判定とフォルダー移動時のパス付け替え (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "app/tree_drop.cpp"

namespace fs = std::filesystem;

TEST_CASE("resolveTreeDropDir: フォルダー行・ファイル行・空き領域") {
    const fs::path root = L"C:\\proj";
    CHECK(core::samePath(app::resolveTreeDropDir(root, L"C:\\proj\\src", true), L"C:\\proj\\src"));
    CHECK(core::samePath(app::resolveTreeDropDir(root, L"C:\\proj\\src\\main.cpp", false), L"C:\\proj\\src"));
    CHECK(core::samePath(app::resolveTreeDropDir(root, L"C:\\proj\\README.md", false), L"C:\\proj"));
    CHECK(core::samePath(app::resolveTreeDropDir(root, {}, false), L"C:\\proj"));
    CHECK(app::resolveTreeDropDir({}, L"C:\\proj\\src", true).empty());
}

TEST_CASE("isSameOrDescendant: 同一・配下・区切り境界・大小文字") {
    CHECK(app::isSameOrDescendant(L"C:\\a\\foo", L"C:\\a\\foo"));
    CHECK(app::isSameOrDescendant(L"c:/A/FOO/bar.cpp", L"C:\\a\\foo"));
    CHECK(app::isSameOrDescendant(L"C:\\a\\foo\\sub\\x.cpp", L"C:\\a\\foo\\"));
    CHECK_FALSE(app::isSameOrDescendant(L"C:\\a\\foobar", L"C:\\a\\foo"));
    CHECK_FALSE(app::isSameOrDescendant(L"C:\\a\\foobar\\x.cpp", L"C:\\a\\foo"));
    CHECK_FALSE(app::isSameOrDescendant(L"C:\\a", L"C:\\a\\foo"));
    CHECK(app::isSameOrDescendant(L"C:\\a\\foo", L"C:\\"));
    CHECK_FALSE(app::isSameOrDescendant({}, L"C:\\a\\foo"));
    CHECK_FALSE(app::isSameOrDescendant(L"C:\\a\\foo", {}));
}

TEST_CASE("decideTreeDrop: ツリー内移動・Ctrl コピー・外部コピー・禁止条件") {
    const fs::path srcFile = L"C:\\proj\\src\\a.cpp";
    const fs::path srcDir = L"C:\\proj\\src";
    const fs::path otherDir = L"C:\\proj\\lib";

    // ツリー発: 既定は移動、Ctrl でコピー
    CHECK(app::decideTreeDrop({srcFile}, otherDir, true, false) == app::TreeDropKind::Move);
    CHECK(app::decideTreeDrop({srcFile}, otherDir, true, true) == app::TreeDropKind::Copy);

    // 外部発: Ctrl の有無にかかわらずコピー
    CHECK(app::decideTreeDrop({L"D:\\ext\\x.cpp"}, otherDir, false, false) == app::TreeDropKind::Copy);
    CHECK(app::decideTreeDrop({L"D:\\ext\\x.cpp"}, otherDir, false, true) == app::TreeDropKind::Copy);

    // 移動で元の親と同じフォルダーは不可、コピーは可
    CHECK(app::decideTreeDrop({srcFile}, srcDir, true, false) == app::TreeDropKind::None);
    CHECK(app::decideTreeDrop({srcFile}, srcDir, true, true) == app::TreeDropKind::Copy);
    CHECK(app::decideTreeDrop({L"C:\\proj\\src\\"}, L"C:\\proj", true, false) == app::TreeDropKind::None);

    // 元自身・元の子孫への移動とコピーはどちらも不可
    CHECK(app::decideTreeDrop({srcDir}, srcDir, true, false) == app::TreeDropKind::None);
    CHECK(app::decideTreeDrop({srcDir}, srcDir, true, true) == app::TreeDropKind::None);
    CHECK(app::decideTreeDrop({srcDir}, L"C:\\proj\\src\\nested", true, false) == app::TreeDropKind::None);
    CHECK(app::decideTreeDrop({srcDir}, L"C:\\proj\\src\\nested", true, true) == app::TreeDropKind::None);
    CHECK(app::decideTreeDrop({srcDir}, L"C:\\proj\\src\\nested", false, false) == app::TreeDropKind::None);

    // 前方一致だが別フォルダー (src -> src2) は可
    CHECK(app::decideTreeDrop({srcDir}, L"C:\\proj\\src2", true, false) == app::TreeDropKind::Move);

    // 複数件のうち 1 件でも不可なら全体が不可
    CHECK(app::decideTreeDrop({L"C:\\proj\\a.cpp", L"C:\\proj\\lib\\b.cpp"}, otherDir, true, false) == app::TreeDropKind::None);

    // 空は不可
    CHECK(app::decideTreeDrop({}, otherDir, true, false) == app::TreeDropKind::None);
    CHECK(app::decideTreeDrop({srcFile}, {}, true, false) == app::TreeDropKind::None);
}

TEST_CASE("remapMovedPath: 単体ファイル・フォルダー配下・境界") {
    // 単体ファイル
    const auto single = app::remapMovedPath(L"C:\\proj\\a.cpp", L"C:\\proj\\a.cpp", L"C:\\proj\\sub\\a.cpp");
    REQUIRE(single.has_value());
    CHECK(core::samePath(*single, L"C:\\proj\\sub\\a.cpp"));

    // フォルダー配下 (相対部分の大小文字を保つ)
    const auto nested = app::remapMovedPath(L"C:\\proj\\src\\Sub\\Main.cpp", L"c:/proj/SRC", L"C:\\proj\\lib\\src");
    REQUIRE(nested.has_value());
    CHECK(*nested == fs::path(L"C:\\proj\\lib\\src\\Sub\\Main.cpp"));

    // 末尾の区切りがあっても一致
    const auto trailing = app::remapMovedPath(L"C:\\a\\foo\\bar.h", L"C:\\a\\foo\\", L"C:\\b\\baz");
    REQUIRE(trailing.has_value());
    CHECK(*trailing == fs::path(L"C:\\b\\baz\\bar.h"));

    // 区切りの境界: a/foo が a/foobar に当たらない
    CHECK_FALSE(app::remapMovedPath(L"C:\\a\\foobar\\bar.h", L"C:\\a\\foo", L"C:\\b\\baz").has_value());
    CHECK_FALSE(app::remapMovedPath(L"C:\\a\\other.cpp", L"C:\\a\\foo", L"C:\\b\\baz").has_value());
}
