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
        CHECK(r->rawArgs.starts_with(L"/c \""));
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

TEST_CASE("languageIdForPath: 主な拡張子") {
    CHECK(app::languageIdForPath(L"main.cpp") == "cpp");
    CHECK(app::languageIdForPath(L"header.h") == "cpp");
    CHECK(app::languageIdForPath(L"main.c") == "c");
    CHECK(app::languageIdForPath(L"CMakeLists.txt") == "cmake");
    CHECK(app::languageIdForPath(L"script.py") == "python");
    CHECK(app::languageIdForPath(L"readme.md") == "markdown");
    CHECK(app::languageIdForPath(L"notes.txt") == "plaintext");
}
