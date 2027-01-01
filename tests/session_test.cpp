// 会話アダプター (SessionAdapter / ClaudeSessionAdapter) の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "app/session_adapter.cpp"

#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    explicit TempDir(const wchar_t* tag) {
        path = fs::temp_directory_path() /
               (std::wstring(L"prestoide_session_") + tag + L"_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

struct ScopedEnv {
    std::wstring name;
    std::wstring prev;
    bool hadPrev = false;

    ScopedEnv(const wchar_t* n, const std::wstring& val) : name(n) {
        const DWORD need = GetEnvironmentVariableW(n, nullptr, 0);
        if (need > 0) {
            prev.resize(need);
            const DWORD got = GetEnvironmentVariableW(n, prev.data(), need);
            if (got > 0 && got < need) {
                prev.resize(got);
                hadPrev = true;
            }
        }
        SetEnvironmentVariableW(n, val.c_str());
    }

    ~ScopedEnv() {
        SetEnvironmentVariableW(name.c_str(), hadPrev ? prev.c_str() : nullptr);
    }
};

fs::path sampleJsonlPath() {
    return core::pathFromUtf8(TEST_DATA_DIR) / L"sessions" / L"sample-session.jsonl";
}

void writeText(const fs::path& p, std::string_view text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::vector<json::Value> readJsonlObjects(const fs::path& p) {
    std::vector<json::Value> out;
    std::ifstream in(p, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        out.push_back(json::parse(line));
    }
    return out;
}

bool isValidUuidV4(std::string_view s) {
    if (s.size() != 36) return false;
    if (s[8] != '-' || s[13] != '-' || s[18] != '-' || s[23] != '-') return false;
    if (s[14] != '4') return false;
    const char v = s[19];
    if (v != '8' && v != '9' && v != 'a' && v != 'b') return false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) continue;
        const char ch = s[i];
        const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        if (!hex) return false;
    }
    return true;
}

}  // namespace

TEST_CASE("claudeProjectFolderName: ドライブ文字、記号、空白、日本語の変換") {
    CHECK(app::claudeProjectFolderName(fs::path(L"C:\\work\\my.proj_1 2")) == "C--work-my-proj-1-2");
    CHECK(app::claudeProjectFolderName(fs::path(L"S:\\Documents\\Projects\\MyApp\\")) ==
          "S--Documents-Projects-MyApp");
    // 日本語 3 文字はそれぞれ '-' に置き換わる
    CHECK(app::claudeProjectFolderName(fs::path(L"D:\\dev\\日本語\\app")) == "D--dev-----app");
}

TEST_CASE("createSessionAdapter / hasSessionAdapter") {
    CHECK(app::hasSessionAdapter("claude"));
    CHECK_FALSE(app::hasSessionAdapter("codex"));
    CHECK_FALSE(app::hasSessionAdapter("shell"));
    auto adapter = app::createSessionAdapter("claude");
    REQUIRE(adapter != nullptr);
    CHECK(adapter->toolId() == "claude");
    CHECK(adapter->resumeCommand("abc-123") == "claude --resume abc-123");
    CHECK(app::createSessionAdapter("gemini") == nullptr);
}

TEST_CASE("ClaudeSessionAdapter: 一覧・発言の並び・大文字小文字無視のフォルダー検索") {
    TempDir tmp(L"list");
    ScopedEnv env(L"CLAUDE_CONFIG_DIR", tmp.path.wstring());

    const fs::path srcWorktree = tmp.path / L"Work" / L"Demo.App";
    fs::create_directories(srcWorktree);

    // わざと小文字のフォルダー名で配置して、大文字小文字を区別せず見つかることも確かめる
    std::string folderName = app::claudeProjectFolderName(srcWorktree);
    std::string lowerName = folderName;
    for (char& ch : lowerName) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }

    const std::string sid = "11111111-1111-4111-8111-111111111111";
    const fs::path dstJsonl = tmp.path / L"projects" / core::toWide(lowerName) / core::toWide(sid + ".jsonl");
    const auto sampleBytes = core::readFile(sampleJsonlPath());
    REQUIRE(sampleBytes.has_value());
    writeText(dstJsonl, *sampleBytes);

    app::ClaudeSessionAdapter adapter;
    const auto list = adapter.listSessions(srcWorktree);
    REQUIRE(list.ok);
    REQUIRE(list.sessions.size() == 1);
    CHECK(list.sessions[0].id == sid);
    CHECK(list.sessions[0].promptCount == 3);
    CHECK(list.sessions[0].title.find("APPLE") != std::string::npos);

    const auto pr = adapter.prompts(sid);
    REQUIRE(pr.ok);
    // ツールの結果 (u-tool-1) と /rewind で外れた枝 (u-rewound) は含まれず、主の流れの 3 件だけ
    REQUIRE(pr.prompts.size() == 3);
    CHECK(pr.prompts[0].uuid == "u-1");
    CHECK(pr.prompts[0].text == "APPLE を覚えてください");
    CHECK(pr.prompts[1].uuid == "u-2");
    CHECK(pr.prompts[1].text == "BANANA も覚えてください");
    CHECK(pr.prompts[2].uuid == "u-3");
    CHECK(pr.prompts[2].text == "CHERRY を覚えてください");
}

TEST_CASE("ClaudeSessionAdapter::fork: 残る行・落ちる行・id と cwd の書き換え・元ファイル不変") {
    TempDir tmp(L"fork");
    ScopedEnv env(L"CLAUDE_CONFIG_DIR", tmp.path.wstring());

    const fs::path oldCwd = tmp.path / L"wt_old";
    const fs::path newCwd = tmp.path / L"wt_new";
    fs::create_directories(oldCwd);
    fs::create_directories(newCwd);

    const std::string sid = "11111111-1111-4111-8111-111111111111";
    const fs::path srcJsonl =
        tmp.path / L"projects" / core::toWide(app::claudeProjectFolderName(oldCwd)) / core::toWide(sid + ".jsonl");
    const auto sampleBytes = core::readFile(sampleJsonlPath());
    REQUIRE(sampleBytes.has_value());
    writeText(srcJsonl, *sampleBytes);

    app::ClaudeSessionAdapter adapter;
    const auto forkRes = adapter.fork(sid, "u-3", newCwd);
    REQUIRE(forkRes.ok);
    CHECK(isValidUuidV4(forkRes.newSessionId));
    CHECK(forkRes.newSessionId != sid);

    const fs::path expectedDst = tmp.path / L"projects" / core::toWide(app::claudeProjectFolderName(newCwd)) /
                                 core::toWide(forkRes.newSessionId + ".jsonl");
    CHECK(forkRes.newFilePath == expectedDst);
    REQUIRE(fs::is_regular_file(expectedDst));

    // 元のファイルは一切変わっていない
    const auto afterOrig = core::readFile(srcJsonl);
    REQUIRE(afterOrig.has_value());
    CHECK(*afterOrig == *sampleBytes);

    const auto objs = readJsonlObjects(expectedDst);
    std::set<std::string> uuids;
    std::set<std::string> snapshotMsgIds;
    bool hasPermMode = false;
    bool hasMode = false;
    bool hasApiRequest = false;
    bool hasLastPrompt = false;
    const std::string expectedCwdUtf8 = core::pathUtf8(fs::absolute(newCwd).lexically_normal().make_preferred());

    for (const auto& o : objs) {
        const std::string type = o["type"].str();
        if (type == "permission-mode") hasPermMode = true;
        if (type == "mode") hasMode = true;
        if (type == "api-request") hasApiRequest = true;
        if (type == "last-prompt") hasLastPrompt = true;
        if (type == "file-history-snapshot") {
            snapshotMsgIds.insert(o["messageId"].str());
        }
        if (const auto* u = o.find("uuid"); u && u->isString()) {
            uuids.insert(u->string);
        }
        if (const auto* s1 = o.find("sessionId")) {
            CHECK(s1->str() == forkRes.newSessionId);
        }
        if (const auto* s2 = o.find("session_id")) {
            CHECK(s2->str() == forkRes.newSessionId);
        }
        if (const auto* c = o.find("cwd")) {
            CHECK(c->str() == expectedCwdUtf8);
        }
    }

    // uuid を持たない設定行は残り、last-prompt は落ちる
    CHECK(hasPermMode);
    CHECK(hasMode);
    CHECK(hasApiRequest);
    CHECK_FALSE(hasLastPrompt);

    // 選んだ発言 (u-3) の親 (a-3) から根までが残り、u-3・a-4・/rewind 枝は落ちる
    CHECK(uuids.contains("sys-1"));
    CHECK(uuids.contains("u-1"));
    CHECK(uuids.contains("a-1"));
    CHECK(uuids.contains("u-tool-1"));
    CHECK(uuids.contains("att-1"));
    CHECK(uuids.contains("a-2"));
    CHECK(uuids.contains("u-2"));
    CHECK(uuids.contains("a-3"));
    CHECK_FALSE(uuids.contains("u-rewound"));
    CHECK_FALSE(uuids.contains("a-rewound"));
    CHECK_FALSE(uuids.contains("u-3"));
    CHECK_FALSE(uuids.contains("a-4"));

    // file-history-snapshot は残る発言 (u-1, u-2) だけ残り、u-3 の分は落ちる
    CHECK(snapshotMsgIds.contains("u-1"));
    CHECK(snapshotMsgIds.contains("u-2"));
    CHECK_FALSE(snapshotMsgIds.contains("u-3"));

    // 分岐後の会話から発言を読み直すと APPLE と BANANA の 2 件だけになる
    const auto forkedPrompts = adapter.prompts(forkRes.newSessionId);
    REQUIRE(forkedPrompts.ok);
    REQUIRE(forkedPrompts.prompts.size() == 2);
    CHECK(forkedPrompts.prompts[0].uuid == "u-1");
    CHECK(forkedPrompts.prompts[1].uuid == "u-2");
}

TEST_CASE("ClaudeSessionAdapter: 壊れた行・知らない種類・選んだ発言なし・木切れ") {
    TempDir tmp(L"errors");
    ScopedEnv env(L"CLAUDE_CONFIG_DIR", tmp.path.wstring());

    const fs::path cwd = tmp.path / L"wt_err";
    const fs::path dstCwd = tmp.path / L"wt_err_dst";
    fs::create_directories(cwd);
    fs::create_directories(dstCwd);

    const std::string sid = "22222222-2222-4222-8222-222222222222";
    const fs::path jsonl =
        tmp.path / L"projects" / core::toWide(app::claudeProjectFolderName(cwd)) / core::toWide(sid + ".jsonl");

    // 壊れた JSON 行と知らない種類の行が混ざっていても止まらずに読める
    const std::string content =
        "{not valid json\n"
        "{\"type\":\"future-unknown-kind\",\"sessionId\":\"22222222-2222-4222-8222-222222222222\"}\n"
        "{\"type\":\"user\",\"uuid\":\"p1\",\"parentUuid\":null,\"sessionId\":\"22222222-2222-4222-8222-222222222222\",\"cwd\":\"C:\\\\a\",\"message\":{\"role\":\"user\",\"content\":\"first\"}}\n"
        "{\"type\":\"assistant\",\"uuid\":\"r1\",\"parentUuid\":\"p1\",\"sessionId\":\"22222222-2222-4222-8222-222222222222\",\"cwd\":\"C:\\\\a\",\"message\":{\"role\":\"assistant\",\"content\":\"ok\"}}\n"
        "{\"type\":\"user\",\"uuid\":\"p2\",\"parentUuid\":\"r1\",\"sessionId\":\"22222222-2222-4222-8222-222222222222\",\"cwd\":\"C:\\\\a\",\"message\":{\"role\":\"user\",\"content\":\"second\"}}\n"
        "{\"type\":\"user\",\"uuid\":\"p-broken\",\"parentUuid\":\"missing-parent\",\"sessionId\":\"22222222-2222-4222-8222-222222222222\",\"cwd\":\"C:\\\\a\",\"message\":{\"role\":\"user\",\"content\":\"orphan\"}}\n";
    writeText(jsonl, content);

    app::ClaudeSessionAdapter adapter;
    const auto pr = adapter.prompts(sid);
    REQUIRE(pr.ok);
    CHECK(pr.prompts.size() >= 1);

    // 存在しない uuid で fork -> 書かずにエラーを返す
    const auto missingRes = adapter.fork(sid, "no-such-uuid", dstCwd);
    CHECK_FALSE(missingRes.ok);
    CHECK_FALSE(missingRes.error.empty());
    CHECK_FALSE(fs::exists(tmp.path / L"projects" / core::toWide(app::claudeProjectFolderName(dstCwd))));

    // 親がつながっていないノードで fork -> 書かずにエラーを返す
    const auto brokenRes = adapter.fork(sid, "p-broken", dstCwd);
    CHECK_FALSE(brokenRes.ok);
    CHECK_FALSE(brokenRes.error.empty());
    CHECK_FALSE(fs::exists(tmp.path / L"projects" / core::toWide(app::claudeProjectFolderName(dstCwd))));

    // 正常な p2 で fork -> 壊れた行は無視され、知らない種類の行は残って成功する
    const auto okRes = adapter.fork(sid, "p2", dstCwd);
    REQUIRE(okRes.ok);
    REQUIRE(fs::is_regular_file(okRes.newFilePath));
}

TEST_CASE("会話 ID: ファイル名や再開のコマンドに使えないものは断る") {
    CHECK(app::isSafeSessionId("0b1c2d3e-1111-4222-8333-444455556666"));
    CHECK(app::isSafeSessionId("sess_1"));
    for (const char* bad : {"", "-x", "--help", "a b", "a;calc", "a|b", "$(x)", "a\nb", "..", "..\\x", "a/b", "a\"b"}) {
        CHECK_FALSE_MESSAGE(app::isSafeSessionId(bad), bad);
    }
    CHECK_FALSE(app::isSafeSessionId(std::string(129, 'a')));
    app::ClaudeSessionAdapter adapter;
    CHECK(adapter.resumeCommand("abc-1") == "claude --resume abc-1");
    CHECK(adapter.resumeCommand("abc; calc").empty());
}

TEST_CASE("表示する文: 端末の制御文字と、文字の向きを変える記号を落とす") {
    CHECK(app::truncateSessionText("a\x1b]0;t\x07" "b") == "a]0;tb");
    CHECK(app::truncateSessionText("a\xC2\x9B" "b\xE2\x80\xAE" "c\xE2\x81\xA6" "d\x7f") == "abcd");
    CHECK(app::truncateSessionText("日本語\n  text") == "日本語 text");
}

TEST_CASE("ClaudeSessionAdapter: 怪しい名前のファイルは並べず、フォルダーの外を指す ID は開かない。長すぎる行は飛ばす") {
    const fs::path base = fs::temp_directory_path() / (L"presto_session_limits_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path projects = base / L"projects";
    const fs::path cwd = L"C:\\work\\limits";
    const fs::path dir = projects / app::claudeProjectFolderName(cwd);
    fs::create_directories(dir);
    const std::string line = R"({"type":"user","uuid":"u1","parentUuid":null,"message":{"role":"user","content":"hello"}})";
    for (const wchar_t* name : {L"good.jsonl", L"bad;calc.jsonl", L"-flag.jsonl"}) {
        std::ofstream f(dir / name, std::ios::binary);
        f << line << "\n";
    }
    {
        std::ofstream f(dir / L"long.jsonl", std::ios::binary);
        f << std::string(33u * 1024u * 1024u, 'x') << "\n" << std::string(200000, ' ') << line << "\n";
        std::ofstream(projects / L"outside.jsonl", std::ios::binary) << line << "\n";
    }
    app::ClaudeSessionAdapter adapter(projects);
    const auto list = adapter.listSessions(cwd);
    REQUIRE(list.sessions.size() == 2);
    for (const auto& s : list.sessions) {
        CHECK((s.id == "good" || s.id == "long"));
        CHECK(s.promptCount == 1);
        CHECK(s.title == "hello");
    }
    CHECK(adapter.prompts("long").prompts.size() == 1);
    CHECK_FALSE(adapter.prompts("..\\outside").ok);
    CHECK_FALSE(adapter.fork("..\\outside", "u1", cwd).ok);
    fs::remove_all(base, ec);
}
