// U1: コマンド、開く対象の決定、前回の状態 (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("app/commands.cpp") && __has_include("app/session_store.cpp") && __has_include("app/file_index.cpp") && \
    __has_include("ui/keys.cpp")
#include <fstream>

#include "app/commands.cpp"
#include "app/file_index.cpp"
#include "app/session_store.cpp"
#include "core/process.h"
#include "core/text.h"
#include "ui/keys.cpp"

namespace fs = std::filesystem;
using namespace app;

namespace {
struct TempDir {
    fs::path path = fs::temp_directory_path() / (L"cpp-editor 日本語 " + std::to_wstring(GetCurrentProcessId()));
    TempDir() { fs::remove_all(path); fs::create_directories(path); }
    ~TempDir() { std::error_code e; fs::remove_all(path, e); }
    fs::path file(const fs::path& rel) {
        fs::create_directories((path / rel).parent_path());
        std::ofstream(path / rel) << "x";
        return path / rel;
    }
};
}  // namespace

TEST_CASE("コマンドの選び方") {
    Commands c;
    std::string ran;
    bool debugging = false;
    auto add = [&](std::string id, std::vector<std::string> keys, Focus only, bool inTerminal, std::function<bool()> enabled = {}) {
        c.add({id, id, std::move(keys), [&ran, id] { ran = id; }, std::move(enabled), inTerminal, only});
    };
    add("any", {"F8", "Ctrl+F8"}, Focus::Other, false, [&] { return debugging; });
    add("side", {"F8"}, Focus::Side, false);
    add("second", {"F8"}, Focus::Other, true);
    auto hit = [&](const char* key, Focus f) {
        const Command* m = c.match(*ui::parseChord(key), f);
        return m ? m->id : "";
    };
    CHECK(hit("F8", Focus::Side) == "side");
    CHECK(hit("F8", Focus::Editor) == "second");  // any は無効
    debugging = true;
    CHECK(hit("F8", Focus::Editor) == "any");     // 先に足した方
    CHECK(hit("F8", Focus::Side) == "side");
    CHECK(hit("F8", Focus::Terminal) == "second");
    CHECK(hit("Ctrl+F8", Focus::Terminal) == "");
    CHECK(hit("Shift+F8", Focus::Editor) == "");
    CHECK(c.run("side"));
    CHECK(ran == "side");
    debugging = false;
    CHECK_FALSE(c.run("any"));
    CHECK_FALSE(c.run("none"));
    add("any", {"F1"}, Focus::Other, false);
    CHECK(c.all().size() == 3);
}

TEST_CASE("開く対象") {
    TempDir t;
    const auto src = t.file("p/src/deep/a.cpp");
    t.file("p/src/CMakeLists.txt");
    t.file("p/CMakeLists.txt");
    t.file("p/.git/HEAD");
    t.file("CMakeLists.txt");  // .git より外なので使わない
    auto r = resolveTarget(src);
    REQUIRE(r);
    CHECK(core::samePath(r->project, t.path / "p"));
    CHECK(core::samePath(r->root, t.path / "p"));
    CHECK(core::samePath(r->file, src));
    r = resolveTarget(t.path / "p/src");
    REQUIRE(r);
    CHECK(core::samePath(r->project, t.path / "p/src"));
    CHECK(r->file.empty());

    const auto lone = t.file("q/.git/HEAD").parent_path().parent_path() / "lone.cpp";
    std::ofstream(lone) << "x";
    r = resolveTarget(lone);
    REQUIRE(r);
    CHECK(core::samePath(r->project, lone));
    CHECK(core::samePath(r->root, t.path / "q"));
    CHECK(core::samePath(r->file, lone));
    r = resolveTarget(t.file("q/note.txt"));
    REQUIRE(r);
    CHECK(core::samePath(r->project, t.path / "q"));
    CHECK_FALSE(resolveTarget(t.path / "none.cpp"));
}

TEST_CASE("前回の状態") {
    TempDir t;
    SetEnvironmentVariableW(L"CPP_EDITOR_DATA", (t.path / "data").c_str());
    CHECK(loadState().isObject());
    json::Value s = loadState();
    for (int i = 0; i < 15; ++i) addRecent(s, t.path / std::to_wstring(i));
    addRecent(s, t.path / L"3" / L".");
    auto recent = recentProjects(s);
    REQUIRE(recent.size() == 12);
    CHECK(core::samePath(recent[0], t.path / L"3"));
    CHECK(core::samePath(recent[1], t.path / L"14"));
    saveState(s);
    CHECK(recentProjects(loadState()).size() == 12);

    const fs::path a = t.path / L"一/app", b = t.path / L"二/app";  // 同じ名前のフォルダを混同しない
    saveSession(a, json::Value::makeObject().set("x", 1));
    saveSession(b, json::Value::makeObject().set("x", 2));
    CHECK(loadSession(a)["x"].integer() == 1);
    CHECK(loadSession(b)["x"].integer() == 2);
    CHECK(loadSession(t.path / "c").isObject());
    std::ofstream(t.path / "data/state.json", std::ios::trunc) << "{ broken";
    CHECK(loadState().isObject());
}

TEST_CASE("起動時に開く先の決定") {
    TempDir t;
    const fs::path projA = t.path / L"projA";
    const fs::path projB = t.path / L"projB";
    const fs::path gone = t.path / L"gone";
    fs::create_directories(projA);
    fs::create_directories(projB);
    const fs::path lone = t.file("single/a.cpp");

    json::Value state = json::Value::makeObject();
    addRecent(state, projA);
    addRecent(state, projB);

    // 1) 引数あり: 存在するフォルダー・単独ファイル・存在しないパス・--new-window
    {
        const std::vector<std::wstring> args{projA.wstring()};
        auto r = chooseStartupTarget(args, state, true);
        REQUIRE(r);
        CHECK(core::samePath(r->root, projA));
    }
    {
        const std::vector<std::wstring> args{lone.wstring()};
        auto r = chooseStartupTarget(args, state, true);
        REQUIRE(r);
        CHECK(core::samePath(r->project, lone));
    }
    {
        const std::vector<std::wstring> args{gone.wstring()};
        CHECK_FALSE(chooseStartupTarget(args, state, false));
    }
    {
        const std::vector<std::wstring> args{std::wstring(kNewWindowArg)};
        CHECK_FALSE(chooseStartupTarget(args, state, false));
    }
    {
        const std::vector<std::wstring> args{std::wstring(kNewWindowArg), projA.wstring()};
        CHECK_FALSE(chooseStartupTarget(args, state, false));
    }

    // 2) 引数なし & lastClosed 未設定 (前の版からの初回) -> 最近のプロジェクトを開く
    const std::vector<std::wstring> noArgs;
    {
        auto r = chooseStartupTarget(noArgs, state, false);
        REQUIRE(r);
        CHECK(core::samePath(r->project, projB));
    }
    // ほかのウィンドウが開いていればようこそ画面
    CHECK_FALSE(chooseStartupTarget(noArgs, state, true));

    // 3) lastClosed がフォルダー
    state.set("lastClosed", core::pathUtf8(projA));
    {
        auto r = chooseStartupTarget(noArgs, state, false);
        REQUIRE(r);
        CHECK(core::samePath(r->project, projA));
    }
    CHECK_FALSE(chooseStartupTarget(noArgs, state, true));

    // 4) lastClosed が単独ファイル
    state.set("lastClosed", core::pathUtf8(lone));
    {
        auto r = chooseStartupTarget(noArgs, state, false);
        REQUIRE(r);
        CHECK(core::samePath(r->project, lone));
    }

    // 5) lastClosed が何もなし (ようこそ画面で閉じた) -> recent があってもようこそ画面
    state.set("lastClosed", std::string());
    CHECK_FALSE(chooseStartupTarget(noArgs, state, false));

    // 6) lastClosed のフォルダーが消えていた -> recent に戻らずようこそ画面
    state.set("lastClosed", core::pathUtf8(gone));
    CHECK_FALSE(chooseStartupTarget(noArgs, state, false));

    // 7) 同じデータ場所なら同じインスタンス名、違えば別の名前
    CHECK(windowInstanceName(t.path / L"Data") == windowInstanceName(t.path / L"data" / L"."));
    CHECK(windowInstanceName(t.path / L"data1") != windowInstanceName(t.path / L"data2"));
}

TEST_CASE("ファイル一覧") {
    for (const wchar_t* n : {L".git", L"build", L"Build-debug", L"cmake-build-release", L"out", L"node_modules"}) CHECK(ignoredDir(n));
    for (const wchar_t* n : {L"src", L"builder", L"third_party", L"output"}) CHECK_FALSE(ignoredDir(n));
    CHECK(ignoredFile(L"a.OBJ"));
    CHECK_FALSE(ignoredFile(L"a.cpp"));

    TempDir t;
    t.file("src/a.cpp"); t.file("src/a.obj"); t.file("build-x/b.cpp"); t.file("README.md");
    core::EventQueue q;
    FileIndex index(t.path, q.poster());
    CHECK(q.runUntil([&] { return index.files().size() == 2; }, std::chrono::seconds(5)));
    for (const auto& f : index.files()) CHECK(f.is_relative());
    t.file("src/c.cpp");
    index.refresh();
    CHECK(q.runUntil([&] { return index.files().size() == 3; }, std::chrono::seconds(5)));
}
#else
TEST_CASE("未実装") { FAIL("app/commands.cpp app/session_store.cpp app/file_index.cpp がない"); }
TEST_CASE("信頼したフォルダーの中の、別のリポジトリとジャンクション") {
    TempDir t;
    const fs::path base = t.path / L"base";
    for (const wchar_t* d : {L"base\\plain\\deep", L"base\\clone\\src", L"base\\clone\\vendor\\sub", L"base\\worktree",
                             L"outside\\inner"})
        fs::create_directories(t.path / d);
    fs::create_directories(base / L".git");  // 信頼したフォルダー自身の .git は数えない
    fs::create_directories(base / L"clone" / L".git");
    t.file("base/clone/vendor/sub/.git");  // サブモジュールと worktree はファイル
    t.file("base/worktree/.git");
    const auto junction = [](const fs::path& link, const fs::path& target) {
        core::ProcessOptions o;
        o.exe = core::findOnPath(core::currentEnvironment(), L"cmd.exe");
        o.rawArgs = L"/d /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\"";
        REQUIRE(core::run(o, 20000).exitCode == 0);
    };
    junction(base / L"link", t.path / L"outside");

    json::Value state = json::Value::makeObject();
    addTrusted(state, base);
    CHECK(isTrusted(state, base));
    CHECK(isTrusted(state, base / L"plain" / L"deep"));
    CHECK(isTrusted(state, base / L"notyet"));
    CHECK_FALSE(isTrusted(state, base / L"clone"));
    CHECK_FALSE(isTrusted(state, base / L"clone" / L"src"));
    CHECK_FALSE(isTrusted(state, base / L"clone" / L"vendor" / L"sub"));
    CHECK_FALSE(isTrusted(state, base / L"worktree"));
    // 名前は下にあっても、本当の場所が外なら聞く
    CHECK_FALSE(isTrusted(state, base / L"link"));
    CHECK_FALSE(isTrusted(state, base / L"link" / L"inner"));

    // そのリポジトリを信頼すれば、その下は信頼。中のサブモジュールは聞く
    addTrusted(state, base / L"clone");
    CHECK(isTrusted(state, base / L"clone"));
    CHECK(isTrusted(state, base / L"clone" / L"src"));
    CHECK_FALSE(isTrusted(state, base / L"clone" / L"vendor" / L"sub"));
    // .git より下で信頼したものがあれば、その下は信頼
    addTrusted(state, base / L"clone" / L"vendor" / L"sub");
    CHECK(isTrusted(state, base / L"clone" / L"vendor" / L"sub"));

    // ジャンクションそのものを信頼すれば、開ける
    addTrusted(state, base / L"link");
    CHECK(isTrusted(state, base / L"link"));
    CHECK(isTrusted(state, base / L"link" / L"inner"));
    CHECK(isTrusted(state, t.path / L"outside" / L"inner"));

    // 信頼したフォルダー自体がジャンクションでも、前の記録のまま使える
    junction(t.path / L"alias", base);
    json::Value old = json::Value::makeObject();
    addTrusted(old, t.path / L"alias");
    CHECK(isTrusted(old, t.path / L"alias" / L"plain"));
    CHECK(isTrusted(old, base / L"plain"));
    CHECK_FALSE(isTrusted(old, t.path / L"alias" / L"clone"));
}

TEST_CASE("信頼したフォルダー") {
    auto state = json::Value::makeObject();
    CHECK_FALSE(isTrusted(state, L"C:\\work\\a"));
    addTrusted(state, L"C:\\work\\a");
    addTrusted(state, L"C:\\work\\a\\sub");  // 配下は足さない
    CHECK(state["trusted"].array.size() == 1);
    CHECK(isTrusted(state, L"c:/WORK/a/"));
    CHECK(isTrusted(state, L"C:\\work\\a\\sub"));
    CHECK_FALSE(isTrusted(state, L"C:\\work\\ab"));
    CHECK_FALSE(isTrusted(state, L"C:\\work"));
    CHECK_FALSE(isTrusted(state, L""));
    addTrusted(state, L"D:\\");
    CHECK(isTrusted(state, L"D:\\x"));
}
#endif
