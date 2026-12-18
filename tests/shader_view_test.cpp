// シェーダーのプレビューと検査の純粋な部分 (ステージの判定、プレビュー用のソース、ログの読み取り、ページの HTML) の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/media_view.cpp"
#include "app/shader_view.cpp"
#include "app/web_address.cpp"

using namespace app;
namespace fs = std::filesystem;

namespace {

bool contains(const std::string& s, std::string_view needle) { return s.find(needle) != std::string::npos; }

}  // namespace

TEST_CASE("GLSL のステージ: 拡張子から") {
    CHECK(glslStageOf(fs::path(L"a.vert"), "") == "vert");
    CHECK(glslStageOf(fs::path(L"dir/A.FRAG"), "") == "frag");
    CHECK(glslStageOf(fs::path(L"a.geom"), "") == "geom");
    CHECK(glslStageOf(fs::path(L"a.comp"), "") == "comp");
    CHECK(glslStageOf(fs::path(L"a.tesc"), "") == "tesc");
    CHECK(glslStageOf(fs::path(L"a.tese"), "") == "tese");
    CHECK(glslStageOf(fs::path(L"a.txt"), "").empty());
    CHECK(glslStageOf(fs::path(L"a"), "").empty());
}

TEST_CASE("GLSL のステージ: .glsl は二重の拡張子、pragma、既定の順") {
    CHECK(glslStageOf(fs::path(L"a.vert.glsl"), "") == "vert");
    CHECK(glslStageOf(fs::path(L"a.comp.glsl"), "#pragma shader_stage(fragment)") == "comp");
    CHECK(glslStageOf(fs::path(L"a.glsl"), "#version 450\n#pragma shader_stage(vertex)\nvoid main(){}") == "vert");
    CHECK(glslStageOf(fs::path(L"a.glsl"), "#pragma shader_stage( compute )") == "comp");
    CHECK(glslStageOf(fs::path(L"a.glsl"), "#pragma shader_stage(geometry)") == "geom");
    CHECK(glslStageOf(fs::path(L"a.glsl"), "#pragma shader_stage(tesscontrol)") == "tesc");
    CHECK(glslStageOf(fs::path(L"a.glsl"), "#pragma shader_stage(tesseval)") == "tese");
    CHECK(glslStageOf(fs::path(L"a.glsl"), "// #pragma shader_stage(vertex)\n") == "frag");  // コメントの中は見ない
    CHECK(glslStageOf(fs::path(L"a.glsl"), "void main(){}") == "frag");
}

TEST_CASE("プレビューできるのはフラグメントシェーダーだけ") {
    CHECK(isGlslPreviewable(fs::path(L"a.frag"), ""));
    CHECK(isGlslPreviewable(fs::path(L"a.glsl"), "void main(){}"));
    CHECK(isGlslPreviewable(fs::path(L"a.frag.glsl"), ""));
    CHECK_FALSE(isGlslPreviewable(fs::path(L"a.vert"), ""));
    CHECK_FALSE(isGlslPreviewable(fs::path(L"a.comp"), ""));
    CHECK_FALSE(isGlslPreviewable(fs::path(L"a.glsl"), "#pragma shader_stage(vertex)"));
    CHECK_FALSE(isGlslPreviewable(fs::path(L"a.txt"), ""));
}

TEST_CASE("main も mainImage も無いファイルは検査しない") {
    CHECK(isGlslCheckable("void main() { }"));
    CHECK(isGlslCheckable("void mainImage(out vec4 c, in vec2 p) { c = vec4(1.0); }"));
    CHECK_FALSE(isGlslCheckable("float f(float x) { return x; }"));
    CHECK_FALSE(isGlslCheckable("// void main() {}\nfloat f();"));
    CHECK_FALSE(isGlslCheckable("/* void main() { } */"));
}

TEST_CASE("プレビューのソース: #version が無い void main は 300 es と精度を補い、行番号を保つ") {
    const ShaderSource s = composeGlslPreview("out vec4 c;\nvoid main() {\n  c = vec4(1.0);\n}\n");
    CHECK(s.mode == ShaderMode::Main);
    CHECK(s.esVersion == 300);
    CHECK(s.version.empty());
    CHECK(s.userLines == 4);
    CHECK(s.text.starts_with("#version 300 es\n"));
    CHECK(contains(s.text, "precision highp float;"));
    // #line 1 の次の行が、利用者の 1 行目
    CHECK(contains(s.text, "#line 1\nout vec4 c;\nvoid main() {\n"));
}

TEST_CASE("プレビューのソース: 利用者の #version は先頭へ動かし、元の位置を空行にする") {
    const std::string user = "// header\n#version 300 es\nprecision mediump float;\nout vec4 c;\nvoid main(){ c = vec4(1.0); }\n";
    const ShaderSource s = composeGlslPreview(user);
    CHECK(s.version == "#version 300 es");
    CHECK(s.esVersion == 300);
    CHECK(s.text.starts_with("#version 300 es\n#line 1\n// header\n\nprecision mediump float;\n"));
    CHECK(s.userLines == 5);
    // 精度の宣言は補わない (#extension を妨げない)
    CHECK_FALSE(contains(s.text, "precision highp"));
}

TEST_CASE("プレビューのソース: #version 100 と、WebGL2 で通らない #version") {
    CHECK(composeGlslPreview("#version 100\nprecision mediump float;\nvoid main(){ gl_FragColor = vec4(1.0); }").esVersion == 100);
    const ShaderSource desktop = composeGlslPreview("#version 450\nlayout(location=0) out vec4 c;\nvoid main(){ c = vec4(1.0); }");
    CHECK(desktop.esVersion == 0);
    CHECK(desktop.text.starts_with("#version 450\n"));
    CHECK(composeGlslPreview("#version 300 es // note\nvoid main(){}").version == "#version 300 es");
    CHECK(composeGlslPreview("/* a\n b */\n#version 300 es\nvoid main(){}").version == "#version 300 es");
    CHECK(composeGlslPreview("float x;\n#version 300 es\nvoid main(){}").version.empty());  // 先頭でない #version は #version として扱わない
}

TEST_CASE("プレビューのソース: Shadertoy 形式 mainImage") {
    const std::string user = "void mainImage(out vec4 fragColor, in vec2 fragCoord) {\n  fragColor = vec4(fragCoord / iResolution.xy, 0.0, 1.0);\n}";
    const ShaderSource s = composeGlslPreview(user);
    CHECK(s.mode == ShaderMode::MainImage);
    CHECK(s.esVersion == 300);
    CHECK(s.userLines == 3);
    CHECK(s.text.starts_with("#version 300 es\n"));
    CHECK(contains(s.text, "uniform vec3 iResolution;"));
    CHECK(contains(s.text, "uniform float iTime;"));
    CHECK(contains(s.text, "uniform vec4 iMouse;"));
    CHECK(contains(s.text, "uniform int iFrame;"));
    CHECK(contains(s.text, "#line 1\nvoid mainImage("));
    CHECK(contains(s.text, "mainImage(prestoColor, gl_FragCoord.xy);"));
    // 末尾に改行が無くても、補う main は別の行から始まる
    CHECK(contains(s.text, "}\nvoid main() {"));
}

TEST_CASE("プレビューのソース: main があれば、コメントの mainImage は無視する") {
    CHECK(composeGlslPreview("// mainImage(\nvoid main(){}").mode == ShaderMode::Main);
    CHECK(composeGlslPreview("void mainImage(out vec4 c, in vec2 p){}\nvoid main(){}").mode == ShaderMode::Main);
    CHECK(composeGlslPreview("").userLines == 0);
    CHECK(composeGlslPreview("a\n").userLines == 1);
    CHECK(composeGlslPreview("a\nb").userLines == 2);
}

TEST_CASE("コンパイラの出力: glslang") {
    const std::string log =
        "stdin\n"
        "ERROR: stdin:5: 'undefinedThing' : undeclared identifier \n"
        "WARNING: stdin:3: 'x' : unused\n"
        "ERROR: stdin:5: '' : compilation terminated \n"
        "ERROR: 2 compilation errors.  No code generated.\n"
        "\n"
        "SPIR-V is not generated for failed compile or link\n";
    const auto list = parseShaderLog(log);
    REQUIRE(list.size() == 2);  // "compilation terminated" は直前のエラーの繰り返しなので捨てる
    CHECK(list[0].line == 5);
    CHECK(list[0].error);
    CHECK(list[0].text == "'undefinedThing' : undeclared identifier");
    CHECK(list[1].line == 3);
    CHECK_FALSE(list[1].error);
}

TEST_CASE("コンパイラの出力: ANGLE (WebGL) の形、重複、行の無いエラー") {
    const auto list = parseShaderLog("ERROR: 0:7: 'foo' : undeclared identifier\r\nERROR: 0:7: 'foo' : undeclared identifier\r\n"
                                     "ERROR: Linking fragment stage: Missing entry point: Each stage requires one entry point\r\n");
    REQUIRE(list.size() == 2);
    CHECK(list[0].line == 7);
    CHECK(list[1].line == 1);
    CHECK(contains(list[1].text, "Missing entry point"));
    CHECK(parseShaderLog("").empty());
    CHECK(parseShaderLog("nothing to see\n").empty());
    CHECK(parseShaderLog("ERROR: 0:0: 'x' : bad")[0].line == 1);  // 行 0 は 1 行目に寄せる
}

TEST_CASE("setSource のスクリプトは文字列を壊さず閉じる") {
    ShaderSource s;
    s.text = "a\"b'c\\d\n<script></script>&\r\n";
    s.userLines = 3;
    s.mode = ShaderMode::MainImage;
    s.esVersion = 300;
    const std::string js = shaderSetSourceScript(s);
    CHECK(js.starts_with("PrestoShader.setSource(\""));
    CHECK(js.ends_with("\",3,\"mainImage\",300)"));
    CHECK_FALSE(contains(js, "<"));
    CHECK_FALSE(contains(js, "\n"));
    CHECK_FALSE(contains(js, "'"));
    CHECK(contains(js, "a\\\"b\\u0027c\\\\d\\n"));
}

TEST_CASE("プレビューのページ: エスケープと必要な部品") {
    ShaderPage p;
    p.fileName = "a<b>&\"'.frag";
    p.noticeText = "WebGL2 <b>notice</b> & more";
    p.unsupportedText = "no gl '\"</script>";
    p.errorTitle = "Compile error";
    p.wrapperLabel = "(wrapper)";
    p.playLabel = "Play";
    p.pauseLabel = "Pause";
    p.resetLabel = "Reset time";
    p.versionHint = "use 300 es";
    p.background = 0x1E1F22;
    p.error = 0xF75464;
    const std::string html = buildShaderPageHtml(p);
    CHECK(html.starts_with("<!DOCTYPE html>"));
    CHECK(contains(html, "a&lt;b&gt;&amp;&quot;&#39;.frag"));
    CHECK_FALSE(contains(html, "a<b>"));
    CHECK(contains(html, "WebGL2 &lt;b&gt;notice&lt;/b&gt; &amp; more"));
    CHECK_FALSE(contains(html, "<b>notice"));
    CHECK(contains(html, "no gl \\u0027\\\"\\u003C/script\\u003E"));  // スクリプトの中では閉じない形
    CHECK(contains(html, "background:#1E1F22"));
    CHECK(contains(html, "window.PrestoShader="));
    CHECK(contains(html, "getContext('webgl2'"));
    CHECK(contains(html, "setSource:function"));
    CHECK(contains(html, "iResolution"));
    CHECK(contains(html, "iTime"));
    CHECK(contains(html, "iMouse"));
    CHECK(contains(html, "iFrame"));
    CHECK(contains(html, "id=\"errors\""));
    CHECK(contains(html, "id=\"status\""));
    CHECK(contains(html, "id=\"bPlay\""));
    CHECK(contains(html, "id=\"bReset\""));
    CHECK_FALSE(contains(html, "%L_"));
    CHECK_FALSE(contains(html, "%BG%"));
    CHECK_FALSE(contains(html, "%NOTICE%"));
    // </script> は 1 回だけ (ページの最後)
    CHECK(html.find("</script>") == html.rfind("</script>"));
}

