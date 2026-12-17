#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "app/command_menu.cpp"
#include "app/commands.cpp"
#include "ui/keys.cpp"

namespace {

app::Command makeCmd(const char* id, const char* title, std::vector<std::string> keys, app::Group group,
                     std::function<bool()> enabled = {}, bool hidden = false) {
    app::Command c;
    c.id = id;
    c.title = title;
    c.keys = std::move(keys);
    c.group = group;
    c.enabled = std::move(enabled);
    c.hidden = hidden;
    return c;
}

}  // namespace

TEST_CASE("buildMenu: 先頭にコマンド検索、分類ごとに並び、区切り線と有効状態が付く") {
    app::Commands cmds;
    cmds.add(makeCmd("app.commands", "コマンドを探す", {"Ctrl+Shift+A"}, app::Group::Go));
    cmds.add(makeCmd("go.file", "ファイルへ移動", {"Ctrl+Shift+N", "Ctrl+N"}, app::Group::Go));
    cmds.add(makeCmd("go.fileInTerminal", "ファイルへ移動", {"Ctrl+Shift+N"}, app::Group::Go, {}, true));
    cmds.add(makeCmd("app.open", "フォルダを開く", {"Ctrl+O"}, app::Group::File));
    cmds.add(makeCmd("file.saveAll", "すべて保存", {"Ctrl+S"}, app::Group::File, [] { return false; }));
    cmds.add(makeCmd("app.quit", "終了", {}, app::Group::File));
    cmds.add(makeCmd("edit.redo", "やり直す", {"Ctrl+Shift+Z"}, app::Group::Edit, [] { return false; }));
    cmds.add(makeCmd("edit.undo", "元に戻す", {"Ctrl+Z"}, app::Group::Edit, [] { return true; }));
    cmds.add(makeCmd("edit.custom", "追加の編集", {}, app::Group::Edit));
    cmds.add(makeCmd("git.commit", "コミット", {"Ctrl+K"}, app::Group::Git));

    const auto menu = app::buildMenu(cmds);
    // 先頭: コマンドを探す、区切り線、ファイル、編集、移動、Git (空の分類は出ない)
    REQUIRE(menu.size() == 6);
    CHECK(menu[0].id == "app.commands");
    CHECK(menu[0].text == "コマンドを探す\tCtrl+Shift+A");
    CHECK(menu[0].enabled);
    CHECK(menu[1].text.empty());  // 区切り線

    // ファイル
    CHECK(menu[2].text == "ファイル");
    REQUIRE(menu[2].children.size() == 5);
    CHECK(menu[2].children[0].id == "app.open");
    CHECK(menu[2].children[0].text == "フォルダを開く\tCtrl+O");
    CHECK(menu[2].children[0].enabled);
    CHECK(menu[2].children[1].text.empty());
    CHECK(menu[2].children[2].id == "file.saveAll");
    CHECK_FALSE(menu[2].children[2].enabled);
    CHECK(menu[2].children[3].text.empty());
    CHECK(menu[2].children[4].id == "app.quit");
    CHECK(menu[2].children[4].text == "終了");

    // 編集: 登録順と逆に足しても undo -> redo、表に無いコマンドは区切り線の後
    CHECK(menu[3].text == "編集");
    REQUIRE(menu[3].children.size() == 4);
    CHECK(menu[3].children[0].id == "edit.undo");
    CHECK(menu[3].children[0].enabled);
    CHECK(menu[3].children[1].id == "edit.redo");
    CHECK_FALSE(menu[3].children[1].enabled);
    CHECK(menu[3].children[2].text.empty());
    CHECK(menu[3].children[3].id == "edit.custom");

    // 移動: hidden の go.fileInTerminal と先頭に出た app.commands は含まれず、最初のキーだけ付く
    CHECK(menu[4].text == "移動");
    REQUIRE(menu[4].children.size() == 1);
    CHECK(menu[4].children[0].id == "go.file");
    CHECK(menu[4].children[0].text == "ファイルへ移動\tCtrl+Shift+N");

    // Git
    CHECK(menu[5].text == "ソース管理");
    REQUIRE(menu[5].children.size() == 1);
    CHECK(menu[5].children[0].id == "git.commit");
}

TEST_CASE("toUiMenu: 子メニューと実行コールバックに変換される") {
    app::Commands cmds;
    cmds.add(makeCmd("app.commands", "コマンドを探す", {"Ctrl+Shift+A"}, app::Group::Go));
    cmds.add(makeCmd("app.open", "フォルダを開く", {"Ctrl+O"}, app::Group::File));

    std::vector<std::string> ran;
    const auto uiItems = app::toUiMenu(app::buildMenu(cmds), [&](std::string id) { ran.push_back(std::move(id)); });
    REQUIRE(uiItems.size() == 3);
    REQUIRE(uiItems[0].run);
    uiItems[0].run();
    CHECK(uiItems[1].text.empty());
    REQUIRE(uiItems[2].children.size() == 1);
    REQUIRE(uiItems[2].children[0].run);
    uiItems[2].children[0].run();
    CHECK(ran == std::vector<std::string>{"app.commands", "app.open"});
}

TEST_CASE("buildMenu: ビルドメニューで再構成の後に区切りと掃除コマンドが並ぶ") {
    app::Commands cmds;
    cmds.add(makeCmd("build.clearAppCache", "PrestoIDE のキャッシュを削除…", {}, app::Group::Build));
    cmds.add(makeCmd("build.reconfigure", "再構成", {}, app::Group::Build));
    cmds.add(makeCmd("build.removeFiles", "CMake の生成ファイルを削除…", {}, app::Group::Build));
    cmds.add(makeCmd("build.clearCache", "CMake のキャッシュを削除して再構成…", {}, app::Group::Build));

    const auto menu = app::buildMenu(cmds);
    REQUIRE(menu.size() == 1);
    CHECK(menu[0].text == "ビルド");
    REQUIRE(menu[0].children.size() == 5);
    CHECK(menu[0].children[0].id == "build.reconfigure");
    CHECK(menu[0].children[1].text.empty());
    CHECK(menu[0].children[2].id == "build.clearCache");
    CHECK(menu[0].children[3].id == "build.removeFiles");
    CHECK(menu[0].children[4].id == "build.clearAppCache");
}

TEST_CASE("buildMenu: ファイルメニューが VS Code の並びで区切り線付きで並ぶ") {
    app::Commands cmds;
    cmds.add(makeCmd("app.quit", "ウィンドウを閉じる", {"Alt+F4"}, app::Group::File));
    cmds.add(makeCmd("app.closeFolder", "フォルダーを閉じる", {}, app::Group::File));
    cmds.add(makeCmd("file.close", "エディターを閉じる", {"Ctrl+F4"}, app::Group::File));
    cmds.add(makeCmd("file.revert", "ファイルを元に戻す", {}, app::Group::File));
    cmds.add(makeCmd("file.saveAll", "すべて保存", {"Ctrl+S"}, app::Group::File));
    cmds.add(makeCmd("file.saveAs", "名前を付けて保存…", {}, app::Group::File));
    cmds.add(makeCmd("file.save", "保存", {}, app::Group::File));
    cmds.add(makeCmd("app.openFile", "このファイルを単独で開く", {}, app::Group::File));
    cmds.add(makeCmd("app.openRecent", "最近使用した項目を開く…", {}, app::Group::File));
    cmds.add(makeCmd("app.open", "フォルダーを開く…", {"Ctrl+O"}, app::Group::File));
    cmds.add(makeCmd("app.openFileDialog", "ファイルを開く…", {}, app::Group::File));
    cmds.add(makeCmd("project.saveTemplate", "今のフォルダーをテンプレートとして保存…", {}, app::Group::File));
    cmds.add(makeCmd("project.new", "新しいプロジェクト…", {}, app::Group::File));
    cmds.add(makeCmd("app.newWindow", "新しいウィンドウ", {}, app::Group::File));
    cmds.add(makeCmd("file.newFolder", "新しいフォルダー…", {}, app::Group::File));
    cmds.add(makeCmd("file.new", "新しいファイル…", {"Alt+Insert"}, app::Group::File));

    const auto menu = app::buildMenu(cmds);
    REQUIRE(menu.size() == 1);
    std::vector<std::string> got;
    for (const auto& ch : menu[0].children) got.push_back(ch.id);
    const std::vector<std::string> expected = {
        "file.new", "file.newFolder", "app.newWindow", "project.new", "project.saveTemplate", "",
        "app.openFileDialog", "app.open", "app.openRecent", "app.openFile", "",
        "file.save", "file.saveAs", "file.saveAll", "",
        "file.revert", "file.close", "app.closeFolder", "app.quit",
    };
    CHECK(got == expected);
}

TEST_CASE("buildMenu: AI 分類がソース管理の後ろに並ぶ") {
    app::Commands cmds;
    cmds.add(makeCmd("git.commit", "コミット", {"Ctrl+K"}, app::Group::Git));
    cmds.add(makeCmd("ai.register", "MCP を道具に登録…", {}, app::Group::Ai));
    cmds.add(makeCmd("ai.status", "AI の接続を表示", {}, app::Group::Ai));
    cmds.add(makeCmd("ai.mention", "選択範囲を AI に送る", {}, app::Group::Ai));

    const auto menu = app::buildMenu(cmds);
    REQUIRE(menu.size() == 2);
    CHECK(menu[0].text == "ソース管理");
    CHECK(menu[1].text == "AI");
    REQUIRE(menu[1].children.size() == 4);
    CHECK(menu[1].children[0].id == "ai.mention");
    CHECK(menu[1].children[1].text.empty());
    CHECK(menu[1].children[2].id == "ai.status");
    CHECK(menu[1].children[3].id == "ai.register");
}

TEST_CASE("buildMenu: プラグイン分類が AI の後ろに並ぶ") {
    app::Commands cmds;
    cmds.add(makeCmd("ai.status", "AI の接続を表示", {}, app::Group::Ai));
    cmds.add(makeCmd("plugin.hello.show", "Hello プラグイン: Hello を表示", {}, app::Group::Plugin));
    cmds.add(makeCmd("plugin.reload", "プラグインを再読み込み", {}, app::Group::Plugin));
    cmds.add(makeCmd("plugin.new", "新しいプラグイン…", {}, app::Group::Plugin));

    const auto menu = app::buildMenu(cmds);
    REQUIRE(menu.size() == 2);
    CHECK(menu[0].text == "AI");
    CHECK(menu[1].text == "プラグイン");
    REQUIRE(menu[1].children.size() == 4);
    CHECK(menu[1].children[0].id == "plugin.new");
    CHECK(menu[1].children[1].id == "plugin.reload");
    CHECK(menu[1].children[2].text.empty());
    CHECK(menu[1].children[3].id == "plugin.hello.show");
}
