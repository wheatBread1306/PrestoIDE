// 同梱プラグイン glsl の定義 (plugins/glsl/plugin.json) の単体テスト。読み込みと、拡張子から GLSL と判定されること
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <algorithm>
#include <set>

#include "app/plugin_manifest.cpp"
#include "app/project_template.cpp"
#include "editor/file_text.cpp"

using namespace app;
namespace fs = std::filesystem;

namespace {

std::vector<std::string> wordsOf(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == ' ') ++i;
        size_t j = i;
        while (j < s.size() && s[j] != ' ') ++j;
        if (j > i) out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

}  // namespace

TEST_CASE("同梱プラグイン glsl の定義") {
    const fs::path manifest = fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"glsl" / L"plugin.json";
    REQUIRE(fs::exists(manifest));
    project::Problem prob;
    const auto m = loadPluginManifest(manifest, &prob);
    REQUIRE_MESSAGE(m.has_value(), prob.title);
    CHECK(m->name == "glsl");

    REQUIRE(m->languages.size() == 1);
    const editor::LanguageSpec& lang = m->languages[0];
    CHECK(lang.id == "glsl");
    CHECK(lang.kind == editor::Language::Cpp);
    for (const wchar_t* ext : {L".vert", L".frag", L".geom", L".comp", L".tesc", L".tese", L".glsl"}) {
        CHECK_MESSAGE(std::ranges::find(lang.extensions, std::wstring(ext)) != lang.extensions.end(), "拡張子がない");
    }

    // 色が付く語: 型、修飾子、組み込み関数、組み込み変数、プリプロセッサではなく本体のキーワード
    REQUIRE(lang.keywords.size() == 1);
    const auto words = wordsOf(lang.keywords[0]);
    const std::set<std::string> set(words.begin(), words.end());
    CHECK(set.size() == words.size());  // 重複がない
    for (const char* w : {"vec3", "mat4", "sampler2D", "uint", "uniform", "layout", "flat", "highp", "discard", "smoothstep", "mix",
                          "texelFetch", "gl_Position", "gl_FragCoord", "gl_GlobalInvocationID", "imageStore", "barrier"}) {
        CHECK_MESSAGE(set.count(w) == 1, w);
    }
    // 変数名によく使う語は色を付けない
    for (const char* w : {"location", "binding", "index", "offset", "set", "input", "output"}) CHECK_MESSAGE(set.count(w) == 0, w);

    REQUIRE(m->languageServers.size() == 1);
    CHECK(m->languageServers[0].languages == std::vector<std::string>{"glsl"});
    REQUIRE(m->languageServers[0].command.size() == 1);
    CHECK(m->languageServers[0].command[0] == "{plugin}/bin/glsl_analyzer.exe");
}

TEST_CASE("同梱プラグイン glsl を重ねると、.frag などが glsl として認識される") {
    const fs::path manifest = fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"glsl" / L"plugin.json";
    const auto m = loadPluginManifest(manifest);
    REQUIRE(m.has_value());
    editor::setPluginLanguages(m->languages);
    for (const wchar_t* name : {L"a.vert", L"a.frag", L"a.geom", L"a.comp", L"a.tesc", L"a.tese", L"a.glsl", L"A.FRAG"}) {
        CHECK_MESSAGE(editor::languageIdOf(fs::path(name)) == "glsl", core::toUtf8(name));
        CHECK(editor::languageOf(fs::path(name)) == editor::Language::Cpp);
    }
    CHECK(editor::languageIdOf(fs::path(L"a.cpp")) == "cpp");
    const editor::LanguageSpec& spec = editor::languageSpecOf(fs::path(L"x.frag"));
    REQUIRE(spec.keywords.size() == 1);
    CHECK(spec.keywords[0].find("smoothstep") != std::string::npos);
    editor::setPluginLanguages({});
}
