// AI 連携の単体テスト (位置変換、通知ペイロード、登録コマンド組み立て、ツール検出)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "app/ai_logic.cpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    explicit TempDir(const wchar_t* tag) {
        path = fs::temp_directory_path() / (std::wstring(L"prestoide_ui_ai_") + tag + L"_" +
                                            std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void writeEmptyFile(const fs::path& p) {
    std::ofstream f(p, std::ios::binary);
    f << "";
}

}  // namespace

TEST_CASE("byteColToUtf16 / utf16ColToByte: ASCII・日本語・絵文字 (サロゲートペア)") {
    // ASCII
    CHECK(app::byteColToUtf16("abcdef", 0) == 0);
    CHECK(app::byteColToUtf16("abcdef", 3) == 3);
    CHECK(app::byteColToUtf16("abcdef", 6) == 6);
    CHECK(app::byteColToUtf16("abcdef", 99) == 6);
    CHECK(app::byteColToUtf16("abcdef", -5) == 0);
    CHECK(app::utf16ColToByte("abcdef", 3) == 3);

    // 日本語 (UTF-8 で 1 文字 3 バイト、UTF-16 で 1 code unit)
    const std::string jp = "aあbい";  // a(1) あ(3) b(1) い(3) = 8 bytes
    CHECK(app::byteColToUtf16(jp, 0) == 0);
    CHECK(app::byteColToUtf16(jp, 1) == 1);
    CHECK(app::byteColToUtf16(jp, 4) == 2);
    CHECK(app::byteColToUtf16(jp, 5) == 3);
    CHECK(app::byteColToUtf16(jp, 8) == 4);
    CHECK(app::utf16ColToByte(jp, 0) == 0);
    CHECK(app::utf16ColToByte(jp, 1) == 1);
    CHECK(app::utf16ColToByte(jp, 2) == 4);
    CHECK(app::utf16ColToByte(jp, 3) == 5);
    CHECK(app::utf16ColToByte(jp, 4) == 8);

    // 絵文字 U+1F600 (UTF-8 で 4 バイト: F0 9F 98 80、UTF-16 で 2 code units)
    const std::string emoji = "x\xF0\x9F\x98\x80y";  // x(1) emoji(4) y(1) = 6 bytes
    CHECK(app::byteColToUtf16(emoji, 0) == 0);
    CHECK(app::byteColToUtf16(emoji, 1) == 1);
    CHECK(app::byteColToUtf16(emoji, 5) == 3);  // 1 + 2
    CHECK(app::byteColToUtf16(emoji, 6) == 4);
    CHECK(app::utf16ColToByte(emoji, 1) == 1);
    CHECK(app::utf16ColToByte(emoji, 2) == 1);  // サロゲートペアの途中は手前で止まる
    CHECK(app::utf16ColToByte(emoji, 3) == 5);
    CHECK(app::utf16ColToByte(emoji, 4) == 6);
}

TEST_CASE("makeSelectionChangedParams / makeAtMentionedParams の形") {
    const fs::path file = L"C:\\work\\proj\\src\\main.cpp";

    const json::Value sel = app::makeSelectionChangedParams(file, "int x = 1;", 10, 4, 10, 14, false);
    CHECK(sel["text"].str() == "int x = 1;");
    CHECK(sel["filePath"].str() == "C:\\work\\proj\\src\\main.cpp");
    CHECK(sel["fileUrl"].str() == "file:///C:/work/proj/src/main.cpp");
    CHECK(sel["selection"]["start"]["line"].integer() == 10);
    CHECK(sel["selection"]["start"]["character"].integer() == 4);
    CHECK(sel["selection"]["end"]["line"].integer() == 10);
    CHECK(sel["selection"]["end"]["character"].integer() == 14);
    CHECK_FALSE(sel["selection"]["isEmpty"].truthy());

    const json::Value emptySel = app::makeSelectionChangedParams(file, "", 2, 0, 2, 0, true);
    CHECK(emptySel["text"].str().empty());
    CHECK(emptySel["selection"]["isEmpty"].truthy());

    // 行範囲ありの at_mentioned (0 始まり)
    const json::Value mentionRange = app::makeAtMentionedParams(file, 5, 12);
    CHECK(mentionRange["filePath"].str() == "C:\\work\\proj\\src\\main.cpp");
    REQUIRE(mentionRange.find("lineStart") != nullptr);
    REQUIRE(mentionRange.find("lineEnd") != nullptr);
    CHECK(mentionRange["lineStart"].integer() == 5);
    CHECK(mentionRange["lineEnd"].integer() == 12);

    // ファイル全体の at_mentioned (lineStart / lineEnd なし)
    const json::Value mentionFile = app::makeAtMentionedParams(file, std::nullopt, std::nullopt);
    CHECK(mentionFile["filePath"].str() == "C:\\work\\proj\\src\\main.cpp");
    CHECK(mentionFile.find("lineStart") == nullptr);
    CHECK(mentionFile.find("lineEnd") == nullptr);
}

TEST_CASE("buildAiRegisterCommand: 各ツールのコマンド行と .cmd の cmd /c ラップ") {
    const fs::path presto = L"C:\\Program Files\\PrestoIDE\\PrestoIDE.exe";
    const fs::path fakeCmd = L"C:\\Windows\\System32\\cmd.exe";

    // claude (.exe)
    {
        const auto r = app::buildAiRegisterCommand("claude", L"C:\\bin\\claude.exe", presto, fakeCmd);
        REQUIRE(r.has_value());
        CHECK(r->exe == fs::path(L"C:\\bin\\claude.exe"));
        CHECK(r->rawArgs.empty());
        CHECK(r->args == std::vector<std::wstring>{L"mcp", L"add", L"--scope", L"user", L"presto-ide", L"--",
                                                   presto.wstring(), L"--mcp"});
        CHECK(r->displayCommand ==
              "claude mcp add --scope user presto-ide -- \"C:\\Program Files\\PrestoIDE\\PrestoIDE.exe\" --mcp");
    }

    // codex (.exe)
    {
        const auto r = app::buildAiRegisterCommand("codex", L"C:\\bin\\codex.exe", presto, fakeCmd);
        REQUIRE(r.has_value());
        CHECK(r->exe == fs::path(L"C:\\bin\\codex.exe"));
        CHECK(r->args == std::vector<std::wstring>{L"mcp", L"add", L"presto-ide", L"--", presto.wstring(), L"--mcp"});
        CHECK(r->displayCommand ==
              "codex mcp add presto-ide -- \"C:\\Program Files\\PrestoIDE\\PrestoIDE.exe\" --mcp");
    }

    // codex (.cmd -> cmd /c。npm で入れると .cmd になる)
    {
        const auto r = app::buildAiRegisterCommand("codex", L"C:\\npm\\codex.cmd", presto, fakeCmd);
        REQUIRE(r.has_value());
        CHECK(r->exe == fakeCmd);
        CHECK(r->args.empty());
        CHECK(r->rawArgs.starts_with(L"/e:ON /v:OFF /d /s /c \""));
        CHECK(r->rawArgs.find(L"codex.cmd") != std::wstring::npos);
        CHECK(r->rawArgs.find(L"mcp add presto-ide --") != std::wstring::npos);
    }

    // gemini は agy（Antigravity CLI）になったので、別の道具として扱わない
    CHECK_FALSE(app::buildAiRegisterCommand("gemini", L"C:\\npm\\gemini.cmd", presto, fakeCmd).has_value());

    // agy (.exe)
    {
        const auto r = app::buildAiRegisterCommand("agy", L"C:\\bin\\agy.exe", presto, fakeCmd);
        REQUIRE(r.has_value());
        CHECK(r->exe == fs::path(L"C:\\bin\\agy.exe"));
        CHECK(r->args == std::vector<std::wstring>{L"mcp", L"add", L"presto-ide", L"--", presto.wstring(), L"--mcp"});
        CHECK(r->displayCommand ==
              "agy mcp add presto-ide -- \"C:\\Program Files\\PrestoIDE\\PrestoIDE.exe\" --mcp");
    }

    // 未知のツール
    CHECK_FALSE(app::buildAiRegisterCommand("unknown", L"C:\\bin\\unknown.exe", presto, fakeCmd).has_value());

    // 既登録エラーの判定
    CHECK(app::isAlreadyRegisteredOutput("Error: MCP server presto-ide already exists in user config"));
    CHECK(app::isAlreadyRegisteredOutput("Server is already configured."));
    CHECK_FALSE(app::isAlreadyRegisteredOutput("Permission denied"));
}

TEST_CASE("detectAiTools: PATH から .exe と .cmd を検出する") {
    TempDir dir(L"detect");
    writeEmptyFile(dir.path / L"claude.exe");
    writeEmptyFile(dir.path / L"agy.cmd");
    writeEmptyFile(dir.path / L"gemini.cmd");  // 拾わない

    core::Environment env;
    env[L"PATH"] = dir.path.wstring();

    const auto found = app::detectAiTools(env);
    REQUIRE(found.size() == 2);
    CHECK(found[0].id == "claude");
    CHECK(found[0].path == dir.path / L"claude.exe");
    CHECK(found[1].id == "agy");
    CHECK(found[1].path == dir.path / L"agy.cmd");
}

TEST_CASE("isNetworkOrDevicePath") {
    for (const wchar_t* p : {LR"(\\server\share\a)", L"//server/share/a", LR"(\/server)", LR"(/\server)",
                             LR"(\\?\C:\a)", LR"(\\.\pipe\x)", LR"(\??\UNC\server\a)"}) {
        CHECK_MESSAGE(app::isNetworkOrDevicePath(p), core::toUtf8(p));
    }
    for (const wchar_t* p : {LR"(C:\a)", LR"(\a)", L"/a", L"a\\b", L""}) {
        CHECK_MESSAGE(!app::isNetworkOrDevicePath(p), core::toUtf8(p));
    }
}

TEST_CASE("isInsideFolders: 大文字小文字を無視し、区切りの単位で比べる") {
    const std::vector<fs::path> folders{L"C:\\a", LR"(\\server\share\ws\)", fs::path()};
    CHECK(app::isInsideFolders(L"C:\\a", folders));
    CHECK(app::isInsideFolders(L"c:/A/b.txt", folders));
    CHECK(app::isInsideFolders(LR"(\\?\C:\a\b.txt)", folders));
    CHECK(app::isInsideFolders(LR"(\\SERVER\share\ws\x)", folders));
    CHECK_FALSE(app::isInsideFolders(L"C:\\ab", folders));
    CHECK_FALSE(app::isInsideFolders(L"C:\\a\\..\\b", folders));
    CHECK_FALSE(app::isInsideFolders(LR"(\\server\share\ws2\x)", folders));
    CHECK_FALSE(app::isInsideFolders(L"C:\\x", {}));
    CHECK(app::isInsideFolders(L"C:\\x", {fs::path(L"C:\\")}));
}

TEST_CASE("resolveToolPath: AI からのネットワークパスは、ファイルに触る前に断る") {
    std::vector<fs::path> touched;
    const auto same = [&](const fs::path& p) {
        touched.push_back(p);
        return p;
    };
    const fs::path root = L"C:\\work\\proj";
    const std::vector<fs::path> local{root};

    for (const char* raw : {R"(\\127.0.0.1\none\x.txt)", "//127.0.0.1/none/x.txt", R"(\\?\C:\Windows\win.ini)",
                            R"(\\.\pipe\x)", R"(\??\UNC\127.0.0.1\none)",
                            R"(\\?\C:\work\proj\..\other\a)"}) {
        CHECK_MESSAGE(!app::resolveToolPath(raw, root, local, true, same).has_value(), raw);
    }
    CHECK_FALSE(app::resolveToolPath(std::string_view("C:\\a\0b", 6), root, local, true, same).has_value());
    CHECK(touched.empty());

    // 相対パス、フォルダーの外のローカルのパス (確認は呼び出し側) は通す
    CHECK(app::resolveToolPath("src/a.cpp", root, local, true, same) == root / L"src\\a.cpp");
    CHECK(app::resolveToolPath("..\\b.txt", root, local, true, same) == fs::path(L"C:\\work\\b.txt"));
    CHECK(app::resolveToolPath("", root, local, true, same) == fs::path());

    // プラグインは制限しない
    CHECK(app::resolveToolPath(R"(\\127.0.0.1\none\x.txt)", root, local, false, same).has_value());

    // 共有フォルダーを開いているときは、その中だけ通す
    const fs::path share = LR"(\\server\share\proj)";
    touched.clear();
    CHECK(app::resolveToolPath("a.txt", share, {share}, true, same).has_value());
    CHECK(app::resolveToolPath(R"(\\SERVER\share\proj\a.txt)", share, {share}, true, same).has_value());
    touched.clear();
    CHECK_FALSE(app::resolveToolPath(R"(..\other\a.txt)", share, {share}, true, same).has_value());
    CHECK_FALSE(app::resolveToolPath(R"(\\server\share\proj\..\other)", share, {share}, true, same).has_value());
    CHECK(touched.empty());
}

TEST_CASE("resolveToolPath: 解決した結果も調べ直す (リンク、ネットワークドライブ)") {
    // Z: は \\server\share に割り当てたドライブのつもり
    const auto mapped = [](const fs::path& p) {
        std::wstring s = p.wstring();
        if (s.starts_with(L"Z:")) s.replace(0, 2, LR"(\\server\share)");
        return fs::path(s);
    };
    const fs::path root = L"Z:\\proj";
    const std::vector<fs::path> folders{mapped(root), root};
    CHECK(app::resolveToolPath("a.txt", root, folders, true, mapped) == fs::path(LR"(\\server\share\proj\a.txt)"));
    CHECK(app::resolveToolPath(R"(\\server\share\proj\a.txt)", root, folders, true, mapped).has_value());
    CHECK_FALSE(app::resolveToolPath(R"(Z:\other\a.txt)", root, folders, true, mapped).has_value());
}

TEST_CASE("languageIdForPath: 主な拡張子") {
    CHECK(app::languageIdForPath(L"main.cpp") == "cpp");
    CHECK(app::languageIdForPath(L"header.h") == "cpp");
    CHECK(app::languageIdForPath(L"main.c") == "c");
    CHECK(app::languageIdForPath(L"CMakeLists.txt") == "cmake");
    CHECK(app::languageIdForPath(L"script.py") == "python");
    CHECK(app::languageIdForPath(L"readme.md") == "markdown");
    CHECK(app::languageIdForPath(L"notes.txt") == "plaintext");
}
