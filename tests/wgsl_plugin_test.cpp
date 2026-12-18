// 同梱プラグイン wgsl の定義 (plugins/wgsl/plugin.json) の単体テスト。読み込みと、拡張子から WGSL と判定されること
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

fs::path manifestPath() { return fs::path(__FILE__).parent_path().parent_path() / L"plugins" / L"wgsl" / L"plugin.json"; }

}  // namespace

TEST_CASE("同梱プラグイン wgsl の定義") {
    REQUIRE(fs::exists(manifestPath()));
    project::Problem prob;
    const auto m = loadPluginManifest(manifestPath(), &prob);
    REQUIRE_MESSAGE(m.has_value(), prob.title);
    CHECK(m->name == "wgsl");

    REQUIRE(m->languages.size() == 1);
    const editor::LanguageSpec& lang = m->languages[0];
    CHECK(lang.id == "wgsl");
    CHECK(lang.kind == editor::Language::Cpp);
    REQUIRE(lang.extensions.size() == 1);
    CHECK(lang.extensions[0] == L".wgsl");

    // 色が付く語: キーワード、型 (vec2f や mat4x4<f32> の mat4x4 など)、属性、アドレス空間、組み込み関数
    REQUIRE(lang.keywords.size() == 1);
    const auto words = wordsOf(lang.keywords[0]);
    const std::set<std::string> set(words.begin(), words.end());
    CHECK(set.size() == words.size());  // 重複がない
    for (const char* w : {"fn", "let", "var", "const", "override", "struct", "return", "discard", "continuing", "const_assert",
                          "f32", "u32", "vec2f", "vec4f", "vec3u", "mat4x4", "mat4x4f", "array", "atomic", "ptr", "sampler",
                          "texture_2d", "texture_storage_2d", "texture_depth_2d",
                          "vertex", "fragment", "compute", "builtin", "location", "group", "binding", "workgroup_size",
                          "uniform", "storage", "private", "workgroup", "read_write", "vertex_index", "global_invocation_id",
                          "smoothstep", "mix", "textureSample", "textureStore", "workgroupBarrier", "atomicAdd", "dpdx", "arrayLength"}) {
        CHECK_MESSAGE(set.count(w) == 1, w);
    }
    // 変数名によく使う語は色を付けない
    for (const char* w : {"size", "id", "index", "position", "read", "write", "color", "uv", "input", "output"}) CHECK_MESSAGE(set.count(w) == 0, w);

    REQUIRE(m->languageServers.size() == 1);
    CHECK(m->languageServers[0].languages == std::vector<std::string>{"wgsl"});
    REQUIRE(m->languageServers[0].command.size() == 1);
    CHECK(m->languageServers[0].command[0] == "{plugin}/bin/wgsl-analyzer.exe");
}

TEST_CASE("同梱プラグイン wgsl を重ねると、.wgsl が wgsl として認識される") {
    const auto m = loadPluginManifest(manifestPath());
    REQUIRE(m.has_value());
    editor::setPluginLanguages(m->languages);
    for (const wchar_t* name : {L"a.wgsl", L"dir/shader.wgsl", L"A.WGSL"}) {
        CHECK_MESSAGE(editor::languageIdOf(fs::path(name)) == "wgsl", core::toUtf8(name));
        CHECK(editor::languageOf(fs::path(name)) == editor::Language::Cpp);
    }
    CHECK(editor::languageIdOf(fs::path(L"a.cpp")) == "cpp");
    CHECK(editor::languageIdOf(fs::path(L"a.frag")) != "wgsl");
    const editor::LanguageSpec& spec = editor::languageSpecOf(fs::path(L"x.wgsl"));
    REQUIRE(spec.keywords.size() == 1);
    CHECK(spec.keywords[0].find("smoothstep") != std::string::npos);
    editor::setPluginLanguages({});
}
