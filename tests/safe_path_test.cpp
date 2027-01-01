// フォルダーの外に出ないパスの解決 (組み込みブラウザーと Markdown の仮のホスト) とリンクの行き先
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <windows.h>

#include <filesystem>
#include <fstream>

#include "core/process.h"
#include "core/safe_path.h"
#include "core/text.h"

namespace fs = std::filesystem;
using core::resolveUnder;

namespace {

struct TempDir {
    fs::path path = fs::temp_directory_path() / (L"presto safe 日本語 " + std::to_wstring(GetCurrentProcessId()));
    TempDir() {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    fs::path file(const wchar_t* name) const {
        const fs::path p = path / name;
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << "x";
        return p;
    }
};

void junction(const fs::path& link, const fs::path& target) {
    const auto env = core::currentEnvironment();
    core::ProcessOptions o;
    o.exe = core::findOnPath(env, L"cmd.exe");
    o.rawArgs = L"/d /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\"";
    REQUIRE(core::run(o, 20000).exitCode == 0);
}

}  // namespace

TEST_CASE("ドットで始まる名前、代替ストリーム、デバイス名、末尾の . と空白は返さない") {
    TempDir t;
    t.file(L"web\\index.html");
    t.file(L"web\\sub\\a.js");
    t.file(L"web\\.env");
    t.file(L"web\\.git\\config");
    t.file(L"web\\sub\\.secret");
    const fs::path root = t.path / L"web";

    CHECK(resolveUnder(root, "index.html", false));
    CHECK(resolveUnder(root, "/sub//./a.js", false));
    CHECK(resolveUnder(root, "missing.js", false));  // 無いファイルは場所を返す (404)
    for (const char* bad : {".env", ".git/config", "sub/.secret", "../x", "sub/../.env", "a\\b", "index.html:stream", "index.html::$DATA",
                            "C:/Windows/win.ini", "index.html.", "index.html ", ".env.", "NUL", "sub/CON.txt", "com1", "LPT9.js", "aux "}) {
        CAPTURE(bad);
        CHECK_FALSE(resolveUnder(root, bad, false));
    }
    CHECK(resolveUnder(root, ".env", true));
    CHECK_FALSE(resolveUnder(root, "index.html::$DATA", true));
    CHECK_FALSE(core::isDeviceName(L"console.log"));
    CHECK_FALSE(core::isDeviceName(L"com10"));

    // 8.3 の短い名前で指しても、本当の名前で決める (短い名前を作らないドライブでは確かめられない)
    wchar_t shortName[MAX_PATH]{};
    if (GetShortPathNameW((root / L".env").c_str(), shortName, MAX_PATH)) {
        const std::string name = core::toUtf8(fs::path(shortName).filename().wstring());
        if (name != ".env") {
            CAPTURE(name);
            CHECK_FALSE(resolveUnder(root, name, false));
            CHECK(resolveUnder(root, name, true));
        }
    }
}

TEST_CASE("ジャンクション: 外に出るもの、隠しフォルダーを指すものは返さない。中を指すものは返す") {
    TempDir t;
    t.file(L"web\\lib\\a.js");
    t.file(L"web\\.git\\config");
    t.file(L"outside\\secret.txt");
    const fs::path root = t.path / L"web";
    junction(root / L"out", t.path / L"outside");
    junction(root / L"git", root / L".git");
    junction(root / L"alias", root / L"lib");

    CHECK_FALSE(resolveUnder(root, "out/secret.txt", false));
    CHECK_FALSE(resolveUnder(root, "out/secret.txt", true));
    CHECK_FALSE(resolveUnder(root, "out/missing", false));
    CHECK_FALSE(resolveUnder(root, "git/config", false));
    CHECK(resolveUnder(root, "git/config", true));
    const auto through = resolveUnder(root, "alias/a.js", false);
    REQUIRE(through);
    CHECK(core::isInside(root / L"lib", *through));

    // ルート自体がジャンクションでも、中のファイルは返す
    junction(t.path / L"entry", root);
    CHECK(resolveUnder(t.path / L"entry", "lib/a.js", false));

    const auto followed = core::followLinks(root / L"out" / L"secret.txt");
    REQUIRE(followed);
    CHECK_FALSE(followed->network);
    CHECK(core::samePath(followed->path, t.path / L"outside" / L"secret.txt"));
}

TEST_CASE("ネットワークの先を指すリンクは開かない") {
    CHECK(core::isNetworkPath(L"\\\\server.invalid\\share\\x"));
    CHECK(core::isNetworkPath(L"//server.invalid/share"));
    CHECK(core::isNetworkPath(L"\\\\?\\UNC\\server.invalid\\share"));
    CHECK_FALSE(core::isNetworkPath(L"C:\\x"));
    CHECK_FALSE(core::isNetworkPath(L"\\\\?\\C:\\x"));

    TempDir t;
    // 作るには開発者モードか管理者の権限が要る
    std::error_code ec;
    fs::create_directory_symlink(L"\\\\server.invalid\\share", t.path / L"net", ec);
    if (ec) {
        MESSAGE("シンボリックリンクを作れないので飛ばします");
        return;
    }
    const auto followed = core::followLinks(t.path / L"net" / L"a.txt");
    REQUIRE(followed);
    CHECK(followed->network);
    CHECK_FALSE(resolveUnder(t.path, "net/a.txt", true));
}
