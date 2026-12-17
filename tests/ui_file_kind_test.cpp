// ファイルの種類・アイコン・色 (file_kind) の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
#if __has_include("ui/file_kind.cpp")
#include "ui/file_kind.cpp"

using ui::FileKind;

TEST_CASE("拡張子と名前から種類を決める") {
    CHECK(ui::fileKindOf("main.cpp") == FileKind::Cpp);
    CHECK(ui::fileKindOf("SRC/FOO.CXX") == FileKind::Cpp);
    CHECK(ui::fileKindOf("header.h") == FileKind::CppHeader);
    CHECK(ui::fileKindOf("types.HPP") == FileKind::CppHeader);
    CHECK(ui::fileKindOf("legacy.c") == FileKind::C);
    CHECK(ui::fileKindOf("CMakeLists.txt") == FileKind::Cmake);
    CHECK(ui::fileKindOf("cmake/deps.cmake") == FileKind::Cmake);
    CHECK(ui::fileKindOf("README.md") == FileKind::Markdown);
    CHECK(ui::fileKindOf("CMakePresets.json") == FileKind::Json);
    CHECK(ui::fileKindOf("check.py") == FileKind::Python);
    CHECK(ui::fileKindOf("app.js") == FileKind::Js);
    CHECK(ui::fileKindOf("index.tsx") == FileKind::Ts);
    CHECK(ui::fileKindOf("page.html") == FileKind::Html);
    CHECK(ui::fileKindOf("style.scss") == FileKind::Css);
    CHECK(ui::fileKindOf("build.ps1") == FileKind::Shell);
    CHECK(ui::fileKindOf("run.sh") == FileKind::Shell);
    CHECK(ui::fileKindOf("logo.png") == FileKind::Image);
    CHECK(ui::fileKindOf("bgm.wav") == FileKind::Audio);
    CHECK(ui::fileKindOf(".gitignore") == FileKind::Git);
    CHECK(ui::fileKindOf("notes.txt") == FileKind::Text);
    CHECK(ui::fileKindOf("Makefile") == FileKind::Other);
    CHECK(ui::fileKindOf("archive.bin") == FileKind::Other);
}

TEST_CASE("ID と色の上書き・既定への復元") {
    ui::clearCustomFileKindColors();
    CHECK(ui::fileKindFromId("cpp") == FileKind::Cpp);
    CHECK(ui::fileKindFromId("cpp_header") == FileKind::CppHeader);
    CHECK_FALSE(ui::fileKindFromId("unknown").has_value());

    const ui::Color def = ui::fileKindColor(FileKind::Cpp);
    CHECK_FALSE(ui::hasCustomFileKindColor(FileKind::Cpp));

    const auto parsed = ui::parseHexColor("#ff3366");
    REQUIRE(parsed.has_value());
    CHECK(ui::formatHexColor(*parsed) == "#ff3366");
    CHECK_FALSE(ui::parseHexColor("ff3366").has_value());
    CHECK_FALSE(ui::parseHexColor("#12345").has_value());
    CHECK_FALSE(ui::parseHexColor("#gggggg").has_value());

    ui::setCustomFileKindColor(FileKind::Cpp, *parsed);
    CHECK(ui::hasCustomFileKindColor(FileKind::Cpp));
    CHECK(ui::fileKindColor(FileKind::Cpp) == *parsed);

    ui::resetCustomFileKindColor(FileKind::Cpp);
    CHECK_FALSE(ui::hasCustomFileKindColor(FileKind::Cpp));
    CHECK(ui::fileKindColor(FileKind::Cpp) == def);
}
#else
TEST_CASE("未実装") { FAIL("ui/file_kind.cpp がない"); }
#endif
