#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "app/discord_presence.cpp"

TEST_CASE("parseDiscordMode と discordModeName") {
    CHECK(app::parseDiscordMode("off") == app::DiscordMode::Off);
    CHECK(app::parseDiscordMode("app") == app::DiscordMode::App);
    CHECK(app::parseDiscordMode("details") == app::DiscordMode::Details);
    CHECK(app::parseDiscordMode("") == app::DiscordMode::App);
    CHECK(app::parseDiscordMode("unknown") == app::DiscordMode::App);

    CHECK(std::string_view(app::discordModeName(app::DiscordMode::Off)) == "off");
    CHECK(std::string_view(app::discordModeName(app::DiscordMode::App)) == "app");
    CHECK(std::string_view(app::discordModeName(app::DiscordMode::Details)) == "details");
}

TEST_CASE("Discord IPC フレームの組み立てと読み取り") {
    const std::string payload = R"({"v":1,"client_id":"1582344943844859907"})";
    const std::string encoded = app::encodeDiscordFrame(app::kDiscordOpHandshake, payload);
    REQUIRE(encoded.size() == 8 + payload.size());

    // op = 0 (LE)
    CHECK(static_cast<unsigned char>(encoded[0]) == 0);
    CHECK(static_cast<unsigned char>(encoded[1]) == 0);
    CHECK(static_cast<unsigned char>(encoded[2]) == 0);
    CHECK(static_cast<unsigned char>(encoded[3]) == 0);
    // length (LE)
    const uint32_t expectedLen = static_cast<uint32_t>(payload.size());
    CHECK(static_cast<unsigned char>(encoded[4]) == (expectedLen & 0xFFu));
    CHECK(static_cast<unsigned char>(encoded[5]) == ((expectedLen >> 8) & 0xFFu));
    CHECK(static_cast<unsigned char>(encoded[6]) == ((expectedLen >> 16) & 0xFFu));
    CHECK(static_cast<unsigned char>(encoded[7]) == ((expectedLen >> 24) & 0xFFu));

    app::DiscordFrame frame;
    size_t consumed = 0;
    CHECK(app::decodeDiscordFrame(encoded, frame, consumed) == app::DiscordDecodeStatus::Ok);
    CHECK(consumed == encoded.size());
    CHECK(frame.op == app::kDiscordOpHandshake);
    CHECK(frame.payload == payload);

    // 2 フレーム連結 + 日本語 UTF-8 ペイロード
    const std::string payload2 = R"({"state":"main.cpp を編集中"})";
    std::string stream = encoded + app::encodeDiscordFrame(app::kDiscordOpFrame, payload2);
    CHECK(app::decodeDiscordFrame(stream, frame, consumed) == app::DiscordDecodeStatus::Ok);
    CHECK(frame.op == app::kDiscordOpHandshake);
    stream.erase(0, consumed);
    CHECK(app::decodeDiscordFrame(stream, frame, consumed) == app::DiscordDecodeStatus::Ok);
    CHECK(frame.op == app::kDiscordOpFrame);
    CHECK(frame.payload == payload2);
    CHECK(consumed == stream.size());

    // 途中までしか届いていない場合
    CHECK(app::decodeDiscordFrame(encoded.substr(0, 4), frame, consumed) == app::DiscordDecodeStatus::Incomplete);
    CHECK(consumed == 0);
    CHECK(app::decodeDiscordFrame(encoded.substr(0, 12), frame, consumed) == app::DiscordDecodeStatus::Incomplete);
    CHECK(consumed == 0);

    // 長さが異常に大きい場合
    std::string bad(8, '\0');
    bad[4] = '\x00';
    bad[5] = '\x00';
    bad[6] = '\x20';
    bad[7] = '\x00';  // 2MB (> 1MB)
    CHECK(app::decodeDiscordFrame(bad, frame, consumed) == app::DiscordDecodeStatus::Invalid);
}

TEST_CASE("握手と SET_ACTIVITY の JSON 組み立て") {
    const json::Value hs = app::buildDiscordHandshake();
    CHECK(hs["v"].integer() == 1);
    CHECK(hs["client_id"].str() == "1582344943844859907");

    const json::Value act = app::buildDiscordActivity(app::DiscordMode::App, "proj", "main.cpp", 1700000000);
    const json::Value req = app::buildDiscordSetActivity(12345, act, 7);
    CHECK(req["cmd"].str() == "SET_ACTIVITY");
    CHECK(req["args"]["pid"].integer() == 12345);
    CHECK(req["args"]["activity"]["timestamps"]["start"].integer() == 1700000000);
    CHECK(req["nonce"].str() == "7");

    const json::Value clearReq = app::buildDiscordSetActivity(12345, json::Value(), 8);
    CHECK(clearReq["cmd"].str() == "SET_ACTIVITY");
    CHECK(clearReq["args"]["activity"].isNull());
    CHECK(clearReq["nonce"].str() == "8");
}

TEST_CASE("activity JSON の組み立て (モードごと、日本語と英語)") {
    constexpr int64_t kStart = 1765798992;

    // off
    const json::Value off = app::buildDiscordActivity(app::DiscordMode::Off, "cpp-editor", "main.cpp", kStart);
    CHECK(off.isNull());

    // app: プロジェクト名もファイル名も出さない
    const json::Value appMode = app::buildDiscordActivity(app::DiscordMode::App, "cpp-editor", "main.cpp", kStart);
    CHECK(appMode.isObject());
    // details も state も無いと Discord に表示されないので、決まった一文だけを入れる
    CHECK(appMode["details"].str() == "コードを編集中");
    CHECK(appMode.find("state") == nullptr);
    CHECK(static_cast<int64_t>(appMode["timestamps"]["start"].num()) == kStart);
    // 名前は PrestoIDE、一覧の 1 行目は名前 (0)
    CHECK(appMode["name"].str() == "PrestoIDE");
    CHECK(appMode["status_display_type"].integer() == 0);

    // details (日本語)
    core::setLanguage(core::Lang::Ja);
    {
        const json::Value full = app::buildDiscordActivity(app::DiscordMode::Details, "cpp-editor", "main.cpp", kStart);
        CHECK(full["details"].str() == "cpp-editor");
        CHECK(full["state"].str() == "main.cpp を編集中");
        CHECK(static_cast<int64_t>(full["timestamps"]["start"].num()) == kStart);

        // ファイルを開いていなければ state を出さない
        const json::Value noFile = app::buildDiscordActivity(app::DiscordMode::Details, "cpp-editor", "", kStart);
        CHECK(noFile["details"].str() == "cpp-editor");
        CHECK(noFile.find("state") == nullptr);

        // ようこそ画面では details も state も出さない
        const json::Value welcome = app::buildDiscordActivity(app::DiscordMode::Details, "", "", kStart);
        CHECK(welcome["details"].str() == "コードを編集中");
        CHECK(welcome.find("state") == nullptr);
        CHECK(static_cast<int64_t>(welcome["timestamps"]["start"].num()) == kStart);
    }

    // details (英語)
    core::setLanguage(core::Lang::En);
    {
        const json::Value fullEn = app::buildDiscordActivity(app::DiscordMode::Details, "cpp-editor", "main.cpp", kStart);
        CHECK(fullEn["details"].str() == "cpp-editor");
        CHECK(fullEn["state"].str() == "Editing main.cpp");
        CHECK(static_cast<int64_t>(fullEn["timestamps"]["start"].num()) == kStart);
    }

    core::setLanguage(core::Lang::Ja);
}
