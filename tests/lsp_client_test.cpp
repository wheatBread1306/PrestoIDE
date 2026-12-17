// 実物の clangd で確かめる。要るもの: tools/clangd と MSVC
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <map>
#include <optional>

#include "core/json.h"
#include "data/protocol/support.h"
#include "lsp/client.h"
#include "lsp/convert.h"

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

struct Fixture {
    fs::path dir = support::workDir(L"lsp");
    fs::path mainFile = dir / "main.cpp";
    std::string text;
    core::EventQueue queue;
    std::map<std::wstring, std::vector<lsp::Diagnostic>> diagnostics;
    std::map<std::wstring, int> published;
    std::vector<std::string> exits;
    std::unique_ptr<lsp::Client> client;

    Fixture() {
        json::Value db = json::Value::makeArray();
        for (const char* name : {"main.cpp", "shape.cpp", "shape.h"}) {
            fs::copy_file(support::dataFile("lsp") / name, dir / name);
            if (std::string_view(name).ends_with(".h")) continue;
            json::Value args = json::Value::makeArray();
            for (const std::string& a : {core::pathUtf8(support::clExe()), std::string("/nologo"), std::string("/TP"), std::string("/utf-8"),
                                         std::string("/std:c++20"), std::string("/EHsc"), std::string("/W4"), std::string("/c"), core::pathUtf8(dir / name)})
                args.push(a);
            db.push(json::Value::makeObject().set("directory", core::pathUtf8(dir)).set("file", core::pathUtf8(dir / name)).set("arguments", args));
        }
        fs::create_directories(dir / "build");
        support::writeText(dir / "build/compile_commands.json", json::dump(db));
        text = support::readText(mainFile);
    }
    ~Fixture() { client.reset(); }

    void start(fs::path clangd = {}) {
        lsp::Options o;
        o.clangd = std::move(clangd);
        o.root = dir;
        o.compileCommandsDir = dir / "build";
        o.env = support::vcEnvironment();
        lsp::Events e;
        e.onDiagnostics = [this](fs::path f, std::vector<lsp::Diagnostic> d) {
            diagnostics[core::pathKey(f)] = std::move(d);
            ++published[core::pathKey(f)];
        };
        e.onExit = [this](std::string reason) { exits.push_back(std::move(reason)); };
        client = std::make_unique<lsp::Client>(std::move(o), queue.poster(), std::move(e));
    }
    const std::vector<lsp::Diagnostic>& diags(const fs::path& f, int atLeast = 1) {
        REQUIRE(queue.runUntil([&] { return published[core::pathKey(f)] >= atLeast; }, 30s));
        return diagnostics[core::pathKey(f)];
    }
    // "/*@名前*/" の直後 (バイト単位)
    lsp::Pos at(const std::string& tag) const {
        const std::string mark = "/*@" + tag + "*/";
        const size_t i = text.find(mark);
        REQUIRE(i != std::string::npos);
        return posOf(i + mark.size());
    }
    lsp::Pos posOf(size_t offset) const {
        const std::string before = text.substr(0, offset);
        const size_t nl = before.rfind('\n');
        return {static_cast<int>(std::count(before.begin(), before.end(), '\n')),
                static_cast<int>(nl == std::string::npos ? before.size() : before.size() - nl - 1)};
    }
    // コールバックが 1 回だけ呼ばれるのを待つ
    template <class T, class F>
    T wait(F&& call) {
        std::optional<T> got;
        int calls = 0;
        call([&](T v) { got = std::move(v); ++calls; });
        REQUIRE(queue.runUntil([&] { return got.has_value(); }, 30s));
        CHECK(calls == 1);
        return std::move(*got);
    }
};

const lsp::Diagnostic* findCode(const std::vector<lsp::Diagnostic>& list, std::string_view code) {
    for (const auto& d : list)
        if (d.code == code) return &d;
    return nullptr;
}

bool sameEdit(const lsp::TextEdit& e, lsp::Pos start, lsp::Pos end, const std::string& text) {
    return e.range.start.line == start.line && e.range.start.col == start.col && e.range.end.line == end.line &&
           e.range.end.col == end.col && e.text == text;
}

}  // namespace

TEST_CASE_FIXTURE(Fixture, "エラー・clang-tidy の警告・自動修正") {
    start();
    client->open(mainFile, text);  // 初期化が済む前に頼んでよい
    const auto list = diags(mainFile);
    const lsp::Diagnostic* typo = findCode(list, "undeclared_var_use_suggest");
    REQUIRE(typo);
    CHECK(typo->severity == lsp::Severity::Error);
    CHECK(typo->source == "clang");
    const lsp::Pos p = at("typo");
    CHECK(typo->range.start.line == p.line);
    CHECK(typo->range.start.col == p.col);
    CHECK(typo->range.end.col == p.col + 4);
    CHECK(typo->message.find("totl") != std::string::npos);

    // .clang-tidy が無くても、clangd 内蔵の控えめな項目が動く
    const lsp::Diagnostic* tidy = findCode(list, "bugprone-integer-division");
    REQUIRE(tidy);
    CHECK(tidy->source == "clang-tidy");
    CHECK(tidy->severity == lsp::Severity::Warning);

    const auto actions = wait<std::vector<lsp::CodeAction>>([&](auto cb) { client->codeActions(mainFile, typo->range, {*typo}, cb); });
    REQUIRE(actions.size() == 1);  // edit を持たない tweak (リファクタリング) は含めない
    CHECK(actions[0].title == "change 'totl' to 'total'");
    CHECK(actions[0].preferred);
    REQUIRE(actions[0].edits.size() == 1);
    CHECK(core::samePath(actions[0].edits[0].file, mainFile));
    REQUIRE(actions[0].edits[0].edits.size() == 1);
    CHECK(sameEdit(actions[0].edits[0].edits[0], p, {p.line, p.col + 4}, "total"));

    const lsp::Diagnostic* raii = findCode(list, "bugprone-unused-raii");
    REQUIRE(raii);
    const auto fixes = wait<std::vector<lsp::CodeAction>>([&](auto cb) { client->codeActions(mainFile, raii->range, {*raii}, cb); });
    REQUIRE_FALSE(fixes.empty());
    CHECK_FALSE(fixes[0].edits.empty());

    // 直すと消える
    text.replace(text.find("totl"), 4, "total");
    const int before = published[core::pathKey(mainFile)];
    client->change(mainFile, text);
    CHECK_FALSE(findCode(diags(mainFile, before + 1), "undeclared_var_use_suggest"));
    CHECK(exits.empty());
}

TEST_CASE_FIXTURE(Fixture, "プロジェクトの .clang-tidy があれば従う") {
    support::writeText(dir / ".clang-tidy", "Checks: \"-*,modernize-use-nullptr\"\n");
    start();
    client->open(mainFile, text);
    const auto list = diags(mainFile);
    const lsp::Diagnostic* d = findCode(list, "modernize-use-nullptr");
    REQUIRE(d);
    CHECK(d->range.start.line == at("null").line);
    CHECK(d->range.start.col == at("null").col);
    CHECK_FALSE(findCode(list, "bugprone-integer-division"));
}

TEST_CASE_FIXTURE(Fixture, "補完") {
    start();
    client->open(mainFile, text);
    diags(mainFile);
    lsp::Pos p = at("member");
    p.col += static_cast<int>(std::string("words.").size());
    auto list = wait<lsp::CompletionList>([&](auto cb) { client->completion(mainFile, p, '.', cb); });
    REQUIRE_FALSE(list.items.empty());
    const auto it = std::find_if(list.items.begin(), list.items.end(), [](const auto& i) { return i.filterText == "push_back"; });
    REQUIRE(it != list.items.end());
    CHECK(it->edit.text == "push_back");
    CHECK(it->edit.range.start.line == p.line);
    CHECK(it->edit.range.start.col == p.col);
    CHECK(it->kind == 2);
    for (const auto& i : list.items) {
        CHECK_FALSE(i.label.empty());
        CHECK(i.label.front() != ' ');
        CHECK(i.edit.text.find('$') == std::string::npos);
    }

    // 打ちかけの文字は edit の範囲に入る。日本語の後ろでもバイト単位
    const std::string typed = "    /* 日本語 */ sca";
    const size_t line = text.find("    total += /*@typo*/totl;");
    text.replace(line, std::string("    total += /*@typo*/totl;").size(), typed);
    client->change(mainFile, text);
    const lsp::Pos q = posOf(line + typed.size());
    list = wait<lsp::CompletionList>([&](auto cb) { client->completion(mainFile, q, '\0', cb); });
    const auto scale = std::find_if(list.items.begin(), list.items.end(), [](const auto& i) { return i.filterText == "scale"; });
    REQUIRE(scale != list.items.end());
    CHECK(sameEdit(scale->edit, {q.line, q.col - 3}, q, "scale"));
}

TEST_CASE_FIXTURE(Fixture, "移動・説明・引数・参照・名前の変更") {
    start();
    CHECK_FALSE(client->supports(lsp::Feature::Definition));
    client->open(mainFile, text);
    client->open(dir / "shape.cpp", support::readText(dir / "shape.cpp"));
    diags(mainFile);
    diags(dir / "shape.cpp");
    CHECK(client->supports(lsp::Feature::Definition));
    CHECK(client->supports(lsp::Feature::SwitchSourceHeader));
    const lsp::Pos call = at("call");

    const auto defs = wait<std::vector<lsp::Location>>([&](auto cb) { client->definition(mainFile, call, cb); });
    REQUIRE(defs.size() == 1);
    CHECK((core::samePath(defs[0].file, dir / "shape.cpp") || core::samePath(defs[0].file, dir / "shape.h")));
    const auto jp = wait<std::vector<lsp::Location>>([&](auto cb) { client->definition(mainFile, at("jp"), cb); });
    REQUIRE(jp.size() == 1);
    CHECK(core::samePath(jp[0].file, mainFile));
    CHECK(jp[0].range.start.line == at("jp").line);
    CHECK(jp[0].range.start.col == 16);

    const auto hover = wait<std::string>([&](auto cb) { client->hover(mainFile, call, cb); });
    CHECK(hover.find("int scale(int value, int factor)") != std::string::npos);

    const auto help = wait<lsp::SignatureHelp>([&](auto cb) { client->signatureHelp(mainFile, at("arg"), cb); });
    REQUIRE(help.activeStart >= 0);
    REQUIRE(help.activeEnd > help.activeStart);
    CHECK(help.label.substr(help.activeStart, help.activeEnd - help.activeStart) == "int factor");

    // shape.h は裏の索引ができてから加わる。優先度が低いので、混んだ PC では数十秒かかる
    std::vector<lsp::Location> refs;
    for (const auto limit = std::chrono::steady_clock::now() + 90s; refs.size() < 3 && std::chrono::steady_clock::now() < limit;) {
        refs = wait<std::vector<lsp::Location>>([&](auto cb) { client->references(mainFile, call, cb); });
        if (refs.size() < 3) queue.runUntil([] { return false; }, 100ms);
    }
    CHECK(refs.size() == 3);

    std::string error;
    std::vector<lsp::FileEdit> edits;
    int calls = 0;
    client->rename(mainFile, call, "grow", [&](std::vector<lsp::FileEdit> e, std::string err) { edits = std::move(e); error = std::move(err); ++calls; });
    REQUIRE(queue.runUntil([&] { return calls == 1; }, 30s));
    CHECK(error.empty());
    CHECK(edits.size() == 3);
    client->rename(mainFile, call, "int", [&](std::vector<lsp::FileEdit> e, std::string err) { edits = std::move(e); error = std::move(err); ++calls; });
    REQUIRE(queue.runUntil([&] { return calls == 2; }, 30s));
    CHECK(edits.empty());
    CHECK(error.find("keyword") != std::string::npos);

    const auto header = wait<fs::path>([&](auto cb) { client->switchSourceHeader(dir / "shape.cpp", cb); });
    CHECK(core::samePath(header, dir / "shape.h"));
}

TEST_CASE_FIXTURE(Fixture, "色分けと整形") {
    start();
    client->open(mainFile, text);
    diags(mainFile);
    const auto tokens = wait<std::vector<lsp::SemanticToken>>([&](auto cb) { client->semanticTokens(mainFile, cb); });
    const lsp::Pos call = at("call");
    const auto scale = std::find_if(tokens.begin(), tokens.end(), [&](const auto& t) { return t.line == call.line && t.col == call.col; });
    REQUIRE(scale != tokens.end());
    CHECK(scale->length == 5);
    CHECK(scale->type == "function");
    CHECK_FALSE(scale->declaration);
    const lsp::Pos jp = at("jp");
    CHECK(std::any_of(tokens.begin(), tokens.end(), [&](const auto& t) { return t.line == jp.line && t.col == jp.col && t.type == "variable"; }));
    CHECK(std::any_of(tokens.begin(), tokens.end(), [&](const auto& t) { return t.line == 4 && t.col == 4 && t.declaration; }));

    const auto edits = wait<std::vector<lsp::TextEdit>>([&](auto cb) { client->format(mainFile, cb); });
    CHECK_FALSE(edits.empty());
}

TEST_CASE("inlayHint の解析") {
    const auto parsed = lsp::detail::parseInlayHints(json::parse(R"([
        {"position": {"line": 2, "character": 10}, "label": ": int", "kind": 1},
        {"position": {"line": 3, "character": 20}, "label": [{"value": "-> "}, {"value": "double"}], "kind": 1},
        {"position": {"line": 4, "character": 5}, "label": "arg:", "kind": 2},
        {"position": {"line": 5, "character": 5}, "label": ": void"},
        {"position": {"line": 6, "character": 5}, "label": "", "kind": 1},
        {"position": {"line": -1, "character": 0}, "label": ": int", "kind": 1}
    ])"));
    REQUIRE(parsed.size() == 2);
    CHECK(parsed[0].pos.line == 2);
    CHECK(parsed[0].pos.col == 10);
    CHECK(parsed[0].label == ": int");
    CHECK(parsed[1].pos.line == 3);
    CHECK(parsed[1].pos.col == 20);
    CHECK(parsed[1].label == "-> double");
    CHECK(lsp::detail::parseInlayHints(json::Value()).empty());
}

TEST_CASE_FIXTURE(Fixture, "clangd の型ヒント (auto とラムダ)") {
    text += "\nint hintSample() {\n"
            "    /* 日本語 */ auto num = 42;\n"
            "    auto fn = [](int x) { return x * 2; };\n"
            "    return num + fn(1);\n"
            "}\n";
    start();
    client->open(mainFile, text);
    diags(mainFile);
    const int lines = static_cast<int>(std::count(text.begin(), text.end(), '\n')) + 1;
    const auto hints = wait<std::vector<lsp::InlayHint>>([&](auto cb) {
        client->inlayHints(mainFile, {{0, 0}, {lines, 0}}, cb);
    });
    const lsp::Pos numEnd = posOf(text.find("auto num") + std::string("auto num").size());
    const lsp::Pos lambdaEnd = posOf(text.find("[](int x)") + std::string("[](int x)").size());
    const auto hasNum = std::any_of(hints.begin(), hints.end(), [&](const lsp::InlayHint& h) {
        return h.pos.line == numEnd.line && h.pos.col == numEnd.col && h.label.find("int") != std::string::npos;
    });
    const auto hasLambda = std::any_of(hints.begin(), hints.end(), [&](const lsp::InlayHint& h) {
        return h.pos.line == lambdaEnd.line && h.pos.col == lambdaEnd.col && h.label.find("int") != std::string::npos;
    });
    CHECK(hasNum);
    CHECK(hasLambda);
}

TEST_CASE_FIXTURE(Fixture, "起動できないときも、すべての要求に空の結果が返る") {
    start(dir / "ありません.exe");
    client->open(mainFile, text);
    const auto list = wait<lsp::CompletionList>([&](auto cb) { client->completion(mainFile, {0, 0}, '\0', cb); });
    CHECK(list.items.empty());
    REQUIRE(queue.runUntil([&] { return !exits.empty(); }, 10s));
    CHECK(exits.size() == 1);
    CHECK_FALSE(exits[0].empty());
    const auto refs = wait<std::vector<lsp::Location>>([&](auto cb) { client->references(mainFile, {0, 0}, cb); });
    CHECK(refs.empty());
}

TEST_CASE_FIXTURE(Fixture, "破棄はすぐ終わり、その後は何も呼ばれない") {
    start();
    client->open(mainFile, text);
    bool called = false;
    client->completion(mainFile, at("call"), '\0', [&](lsp::CompletionList) { called = true; });
    SUBCASE("起動の途中") {}
    SUBCASE("動いている途中") { diags(mainFile); client->references(mainFile, at("call"), [&](auto) { called = true; }); called = false; }
    const int before = published[core::pathKey(mainFile)];
    const auto t = std::chrono::steady_clock::now();
    client.reset();
    CHECK(std::chrono::steady_clock::now() - t < 600ms);  // 目標は 300ms。混んだ環境のための余裕
    queue.runUntil([] { return false; }, 300ms);
    CHECK_FALSE(called);
    CHECK(published[core::pathKey(mainFile)] == before);
    CHECK(exits.empty());
}
