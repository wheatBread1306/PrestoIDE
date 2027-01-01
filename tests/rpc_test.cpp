#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <atomic>
#include <mutex>
#include <thread>

#include "rpc/channel.h"
#include "rpc/framing.h"

using namespace std::chrono_literals;

TEST_CASE("区切り: 組み立てはバイト数で数える") {
    CHECK(rpc::encodeFrame("{}") == "Content-Length: 2\r\n\r\n{}");
    CHECK(rpc::encodeFrame("日") == "Content-Length: 3\r\n\r\n日");
}

TEST_CASE("区切り: 1 バイトずつでも、まとめてでも切り出せる") {
    const std::string bytes = rpc::encodeFrame("{\"a\":\"日本語\"}") + rpc::encodeFrame("") + rpc::encodeFrame("[1]");
    const std::vector<std::string> expected{"{\"a\":\"日本語\"}", "", "[1]"};
    rpc::FrameDecoder one;
    std::vector<std::string> got;
    for (char c : bytes)
        for (auto& m : one.feed(std::string_view(&c, 1))) got.push_back(std::move(m));
    CHECK(got == expected);
    rpc::FrameDecoder all;
    CHECK(all.feed(bytes) == expected);
    CHECK_FALSE(all.broken());
}

TEST_CASE("区切り: ほかのヘッダと大文字小文字") {
    rpc::FrameDecoder d;
    CHECK(d.feed("Content-Type: application/vscode-jsonrpc; charset=utf-8\r\ncontent-length:  2\r\n\r\n{}") ==
          std::vector<std::string>{"{}"});
}

TEST_CASE("区切り: 壊れた入力は broken になり、以後は返さない") {
    for (const char* bad : {"Content-Length: abc\r\n\r\n{}", "Content-Type: x\r\n\r\n{}", "Content-Length: -1\r\n\r\n",
                            "Content-Length: 99999999999999999999999\r\n\r\n", "Content-Length: 900000000\r\n\r\n"}) {
        CAPTURE(bad);
        rpc::FrameDecoder d;
        CHECK(d.feed(bad).empty());
        CHECK(d.broken());
        CHECK(d.feed(rpc::encodeFrame("{}")).empty());
    }
    rpc::FrameDecoder endless;
    endless.feed(std::string(9000, 'x'));
    CHECK(endless.broken());
}

TEST_CASE("区切り: 上限を超える長さは、本文を受け取る前に大きすぎるとする。大きな答えは入る") {
    for (const std::string length : {std::to_string(rpc::FrameDecoder::kMaxBody + 1), std::string("99999999999999999999999")}) {
        rpc::FrameDecoder d;
        d.feed("Content-Length: " + length + "\r\n\r\n");
        CHECK(d.broken());
        CHECK(d.tooLarge());
    }
    rpc::FrameDecoder bad;
    bad.feed("Content-Length: abc\r\n\r\n");
    CHECK_FALSE(bad.tooLarge());
    // semantic token の大きな答えほど (16 MB) は、そのまま通る
    rpc::FrameDecoder ok;
    const std::string body(16u * 1024 * 1024, '1');
    const auto got = ok.feed(rpc::encodeFrame(body));
    REQUIRE(got.size() == 1);
    CHECK(got[0].size() == body.size());
}

TEST_CASE("大きすぎるメッセージは、理由を付けて接続を終わらせる") {
    std::string reason;
    rpc::Handlers h;
    h.onBroken = [&](std::string r) { reason = std::move(r); };
    rpc::Channel ch(rpc::Dialect::JsonRpc, [](std::string_view) { return true; }, std::move(h));
    ch.receive("Content-Length: 900000000\r\n\r\n");
    CHECK(reason.find("64 MB") != std::string::npos);
}

namespace {

// 書かれたものを溜めて、JSON に戻す
struct Wire {
    std::mutex m;
    std::string bytes;
    rpc::Channel::Write writer() {
        return [this](std::string_view b) {
            std::lock_guard lock(m);
            bytes += b;
            return true;
        };
    }
    std::vector<json::Value> take() {
        std::lock_guard lock(m);
        rpc::FrameDecoder d;
        std::vector<json::Value> out;
        for (auto& body : d.feed(bytes)) out.push_back(json::parse(body));
        bytes.clear();
        return out;
    }
};

}  // namespace

TEST_CASE("LSP: 順番が入れ替わっても、応答は対応する要求に届く") {
    Wire wire;
    rpc::Channel ch(rpc::Dialect::JsonRpc, wire.writer(), {});
    std::string a, b, error;
    int code = 0;
    const int64_t ia = ch.request("a", json::Value::makeObject().set("x", 1), 5s, [&](rpc::Reply r) { a = r.result.str(); });
    const int64_t ib = ch.request("b", {}, 5s, [&](rpc::Reply r) { b = r.result.str(); });
    const int64_t ic = ch.request("c", {}, 5s, [&](rpc::Reply r) { CHECK_FALSE(r.ok); error = r.error; code = r.errorCode; });
    const auto sent = wire.take();
    REQUIRE(sent.size() == 3);
    CHECK(sent[0]["jsonrpc"].str() == "2.0");
    CHECK(sent[0]["method"].str() == "a");
    CHECK(sent[0]["id"].integer() == ia);
    CHECK(sent[0]["params"]["x"].integer() == 1);
    CHECK(sent[1].find("params") == nullptr);

    auto reply = [&](int64_t id, const std::string& rest) {
        ch.receive(rpc::encodeFrame("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + "," + rest + "}"));
    };
    reply(ib, "\"result\":\"B\"");
    reply(ic, "\"error\":{\"code\":-32001,\"message\":\"だめ\"}");
    reply(ia, "\"result\":\"A\"");
    reply(ia, "\"result\":\"2 回目は無視\"");
    reply(999, "\"result\":null");
    CHECK(a == "A");
    CHECK(b == "B");
    CHECK(error == "だめ");
    CHECK(code == -32001);
}

TEST_CASE("LSP: 通知と、相手からの要求") {
    Wire wire;
    std::vector<std::string> events;
    rpc::Handlers h;
    h.onEvent = [&](const std::string& n, const json::Value& p) { events.push_back(n + ":" + p["v"].str()); };
    rpc::Channel ch(rpc::Dialect::JsonRpc, wire.writer(), h);
    ch.notify("initialized", json::Value::makeObject());
    auto sent = wire.take();
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].find("id") == nullptr);
    CHECK(sent[0]["params"].isObject());

    ch.receive(rpc::encodeFrame(R"({"jsonrpc":"2.0","method":"note","params":{"v":"x"}})"));
    ch.receive(rpc::encodeFrame(R"({"jsonrpc":"2.0","id":0,"method":"window/workDoneProgress/create","params":{"token":"t"}})"));
    ch.receive(rpc::encodeFrame(R"({"jsonrpc":"2.0","id":"文字列","method":"m"})"));
    CHECK(events == std::vector<std::string>{"note:x"});
    sent = wire.take();
    REQUIRE(sent.size() == 2);
    CHECK(sent[0]["id"].isNumber());
    CHECK(sent[0]["id"].integer(-1) == 0);
    REQUIRE(sent[0].find("result") != nullptr);
    CHECK(sent[0]["result"].isNull());
    CHECK(sent[1]["id"].str() == "文字列");
}

TEST_CASE("LSP: 取り消し") {
    Wire wire;
    rpc::Channel ch(rpc::Dialect::JsonRpc, wire.writer(), {});
    int calls = 0;
    const int64_t id = ch.request("slow", {}, 5s, [&](rpc::Reply r) { ++calls; CHECK_FALSE(r.ok); CHECK_FALSE(r.timedOut); });
    ch.cancel(id);
    ch.cancel(id);
    CHECK(calls == 1);
    const auto sent = wire.take();
    REQUIRE(sent.size() == 2);
    CHECK(sent[1]["method"].str() == "$/cancelRequest");
    CHECK(sent[1]["params"]["id"].integer() == id);
    ch.receive(rpc::encodeFrame("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"result\":1}"));
    CHECK(calls == 1);
}

TEST_CASE("DAP: 形と、失敗した応答の理由 (CodeLLDB は失敗時に command が空)") {
    Wire wire;
    std::vector<std::string> events;
    rpc::Handlers h;
    h.onEvent = [&](const std::string& n, const json::Value& b) { events.push_back(n + ":" + std::to_string(b["exitCode"].integer())); };
    rpc::Channel ch(rpc::Dialect::Dap, wire.writer(), h);
    std::string result, plain, detailed;
    ch.request("evaluate", json::Value::makeObject().set("expression", "x"), 5s, [&](rpc::Reply r) { CHECK(r.ok); result = r.result["result"].str(); });
    ch.request("threads", {}, 5s, [&](rpc::Reply r) { CHECK_FALSE(r.ok); plain = r.error; });
    ch.request("launch", {}, 5s, [&](rpc::Reply r) { CHECK_FALSE(r.ok); detailed = r.error; });
    const auto sent = wire.take();
    REQUIRE(sent.size() == 3);
    CHECK(sent[0]["type"].str() == "request");
    CHECK(sent[0]["command"].str() == "evaluate");
    CHECK(sent[0]["seq"].integer() == 1);
    CHECK(sent[0]["arguments"]["expression"].str() == "x");
    CHECK(sent[1].find("arguments") == nullptr);
    CHECK(sent[0].find("jsonrpc") == nullptr);

    ch.receive(rpc::encodeFrame(R"({"seq":9,"type":"response","request_seq":1,"success":true,"command":"evaluate","body":{"result":"42"}})"));
    ch.receive(rpc::encodeFrame(R"({"seq":10,"type":"response","request_seq":2,"success":false,"command":"","message":"動作中","show_user":false})"));
    ch.receive(rpc::encodeFrame(R"({"seq":11,"type":"response","request_seq":3,"success":false,"command":"launch","message":"短い","body":{"error":{"id":1,"format":"詳しい理由"}}})"));
    ch.receive(rpc::encodeFrame(R"({"seq":12,"type":"event","event":"exited","body":{"exitCode":7}})"));
    CHECK(result == "42");
    CHECK(plain == "動作中");
    CHECK(detailed == "詳しい理由");
    CHECK(events == std::vector<std::string>{"exited:7"});

    ch.receive(rpc::encodeFrame(R"({"seq":4,"type":"request","command":"runInTerminal","arguments":{}})"));
    const auto back = wire.take();
    REQUIRE(back.size() == 1);
    CHECK(back[0]["type"].str() == "response");
    CHECK(back[0]["request_seq"].integer() == 4);
    CHECK(back[0]["command"].str() == "runInTerminal");
    REQUIRE(back[0]["success"].isBool());
    CHECK_FALSE(back[0]["success"].truthy(true));
}

TEST_CASE("時間切れ: 1 回だけ失敗し、遅れた応答は無視する") {
    Wire wire;
    rpc::Channel ch(rpc::Dialect::JsonRpc, wire.writer(), {});
    std::atomic<int> calls = 0;
    std::atomic<bool> timedOut = false;
    const auto start = std::chrono::steady_clock::now();
    const int64_t id = ch.request("slow", {}, 100ms, [&](rpc::Reply r) { timedOut = r.timedOut && !r.ok; ++calls; });
    ch.request("long", {}, 60s, [](rpc::Reply) {});  // 長い期限が、短い期限の邪魔をしない
    while (calls == 0 && std::chrono::steady_clock::now() - start < 3s) std::this_thread::sleep_for(5ms);
    const auto took = std::chrono::steady_clock::now() - start;
    CHECK(calls == 1);
    CHECK(timedOut);
    CHECK(took >= 90ms);
    CHECK(took < 1s);
    ch.receive(rpc::encodeFrame("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"result\":1}"));
    CHECK(calls == 1);
}

TEST_CASE("閉じる・壊れる・書けない: 待っている要求は必ず終わる") {
    SUBCASE("close") {
        Wire wire;
        rpc::Channel ch(rpc::Dialect::JsonRpc, wire.writer(), {});
        int calls = 0;
        std::string reason;
        ch.request("a", {}, 60s, [&](rpc::Reply r) { ++calls; reason = r.error; CHECK_FALSE(r.ok); });
        ch.close("終わり");
        ch.close("2 回目");
        ch.request("b", {}, 60s, [&](rpc::Reply r) { ++calls; CHECK_FALSE(r.ok); });
        CHECK(calls == 2);
        CHECK(reason == "終わり");
    }
    SUBCASE("壊れた JSON") {
        Wire wire;
        int broken = 0, calls = 0;
        rpc::Handlers h;
        h.onBroken = [&](std::string) { ++broken; };
        rpc::Channel ch(rpc::Dialect::JsonRpc, wire.writer(), h);
        ch.request("a", {}, 60s, [&](rpc::Reply r) { ++calls; CHECK_FALSE(r.ok); });
        ch.receive(rpc::encodeFrame("{これは JSON ではない"));
        CHECK(broken == 1);
        CHECK(calls == 1);
    }
    SUBCASE("書けない") {
        rpc::Channel ch(rpc::Dialect::JsonRpc, [](std::string_view) { return false; }, {});
        int calls = 0;
        ch.request("a", {}, 60s, [&](rpc::Reply r) { ++calls; CHECK_FALSE(r.ok); });
        CHECK(calls == 1);
    }
    SUBCASE("破棄") {
        Wire wire;
        int calls = 0;
        {
            rpc::Channel ch(rpc::Dialect::JsonRpc, wire.writer(), {});
            ch.request("a", {}, 60s, [&](rpc::Reply) { ++calls; });
        }
        CHECK(calls == 1);
    }
}

TEST_CASE("コールバックの中から次の要求を出せる (固まらない)") {
    Wire wire;
    rpc::Channel ch(rpc::Dialect::JsonRpc, wire.writer(), {});
    int second = 0;
    ch.request("a", {}, 5s, [&](rpc::Reply) { ch.request("b", {}, 5s, [&](rpc::Reply) { ++second; }); });
    ch.receive(rpc::encodeFrame(R"({"jsonrpc":"2.0","id":1,"result":null})"));
    ch.receive(rpc::encodeFrame(R"({"jsonrpc":"2.0","id":2,"result":null})"));
    CHECK(second == 1);
}

TEST_CASE("複数のスレッドから同時に出しても、区切りが混ざらない") {
    Wire wire;
    rpc::Channel ch(rpc::Dialect::JsonRpc, wire.writer(), {});
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&] { for (int i = 0; i < 100; ++i) ch.request("m", json::Value(std::string(500, 'x')), 60s, [](rpc::Reply) {}); });
    for (auto& t : threads) t.join();
    CHECK(wire.take().size() == 800);
}
