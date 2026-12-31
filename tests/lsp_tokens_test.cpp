// 意味の色分けの要求を、この exe 自身が演じる言語サーバー (--fake-lsp) で確かめる
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest.h>

#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

#include "core/json.h"
#include "data/protocol/support.h"
#include "lsp/client.h"

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

// mode: "full" = 全体の要求に対応、"range" = 範囲の要求だけ、"none" = 色分けなし。位置は UTF-16 (positionEncoding を返さない)。
// 全体の要求には、mode に関係なく答える (クライアントが送らないことを確かめるため)
int fakeServer(std::string_view mode) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    bool knowsTypes = false;  // gopls などと同じく、クライアントが知らせた種類がなければ何も返さない
    for (;;) {
        size_t length = 0;
        std::string header;
        for (int c; (c = std::getchar()) != EOF;) {
            header += static_cast<char>(c);
            if (header.ends_with("\r\n\r\n")) break;
        }
        const size_t at = header.find("Content-Length:");
        if (at == std::string::npos) return 0;
        length = std::stoul(header.substr(at + 15));
        std::string body(length, '\0');
        if (std::fread(body.data(), 1, length, stdin) != length) return 0;
        const json::Value message = json::parse(body);
        const std::string method = message["method"].str();
        if (method == "exit") return 0;
        const json::Value* id = message.find("id");
        if (!id) continue;
        json::Value result;
        if (method == "initialize") {
            knowsTypes = !message["params"]["capabilities"]["textDocument"]["semanticTokens"]["tokenTypes"].array.empty();
            json::Value capabilities = json::Value::makeObject();
            if (mode != "none") {
                capabilities = json::parse(R"({"semanticTokensProvider":{"legend":{"tokenTypes":["variable","function"],"tokenModifiers":[]}}})");
                json::Value provider = capabilities["semanticTokensProvider"];
                provider.set(mode == "full" ? "full" : "range", true);
                capabilities.set("semanticTokensProvider", std::move(provider));
            }
            result = json::Value::makeObject().set("capabilities", std::move(capabilities));
        } else if (method == "textDocument/semanticTokens/full" && knowsTypes) {
            // 2 行目の "値" (UTF-16 で 3 から 1 単位) と "f𠮷" (7 から 3 単位)
            result = json::parse(R"({"data":[1,3,1,0,0, 0,4,3,1,0]})");
        }
        const std::string reply = json::dump(json::Value::makeObject().set("jsonrpc", "2.0").set("id", *id).set("result", std::move(result)));
        std::printf("Content-Length: %zu\r\n\r\n", reply.size());
        std::fwrite(reply.data(), 1, reply.size(), stdout);
        std::fflush(stdout);
    }
}

struct Fixture {
    fs::path dir = support::workDir(L"lsp_tokens");
    fs::path file = dir / "a.txt";
    core::EventQueue queue;
    std::unique_ptr<lsp::Client> client;

    void start(const wchar_t* mode) {
        wchar_t self[MAX_PATH]{};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        lsp::Options o;
        o.exe = self;
        o.args = {L"--fake-lsp", mode};
        o.root = dir;
        client = std::make_unique<lsp::Client>(std::move(o), queue.poster(), lsp::Events{});
        client->open(file, "// 一行目\r\nあい 値 + f𠮷();\r\n", "fake");
    }
    std::vector<lsp::SemanticToken> tokens() {
        std::optional<std::vector<lsp::SemanticToken>> got;
        client->semanticTokens(file, [&](std::vector<lsp::SemanticToken> t) { got = std::move(t); });
        REQUIRE(queue.runUntil([&] { return got.has_value(); }, 30s));
        return std::move(*got);
    }
};

}  // namespace

TEST_CASE_FIXTURE(Fixture, "UTF-16 の位置はバイトになる (初期化の前に頼んでよい)") {
    start(L"full");
    for (int i = 0; i < 2; ++i) {  // 起動前に溜めた要求と、起動後の要求
        const auto t = tokens();
        REQUIRE(t.size() == 2);
        CHECK(t[0].line == 1);
        CHECK(t[0].col == 7);  // "あい " は 7 バイト
        CHECK(t[0].length == 3);
        CHECK(t[0].type == "variable");
        CHECK(t[1].col == 13);
        CHECK(t[1].length == 5);  // "f𠮷"
        CHECK(t[1].type == "function");
        CHECK(client->supports(lsp::Feature::SemanticTokens));
    }
}

TEST_CASE_FIXTURE(Fixture, "色分けのないサーバーには頼まない") {
    for (const wchar_t* mode : {L"none", L"range"}) {
        start(mode);
        CHECK(tokens().empty());  // 起動前に溜めた要求
        CHECK_FALSE(client->supports(lsp::Feature::SemanticTokens));
        CHECK(tokens().empty());
    }
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--fake-lsp") return fakeServer(argv[2]);
    doctest::Context context(argc, argv);
    return context.run();
}
