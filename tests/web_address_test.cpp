// 組み込みブラウザのアドレス解決と URL 許可判定の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/web_address.cpp"

using namespace app;

TEST_CASE("アドレス欄の URL 解決") {
    CHECK(resolveWebAddress("localhost:8000") == "http://localhost:8000");
    CHECK(resolveWebAddress("localhost") == "http://localhost");
    CHECK(resolveWebAddress("localhost:8000/app?x=1") == "http://localhost:8000/app?x=1");
    CHECK(resolveWebAddress("127.0.0.1:8080") == "http://127.0.0.1:8080");
    CHECK(resolveWebAddress("127.0.0.1") == "http://127.0.0.1");
    CHECK(resolveWebAddress("192.168.1.10:3000/test") == "http://192.168.1.10:3000/test");
    CHECK(resolveWebAddress("[::1]:8000") == "http://[::1]:8000");
    CHECK(resolveWebAddress("[::1]") == "http://[::1]");

    CHECK(resolveWebAddress("example.com") == "https://example.com");
    CHECK(resolveWebAddress("en.cppreference.com/w/cpp") == "https://en.cppreference.com/w/cpp");
    CHECK(resolveWebAddress("example.com:8443/path") == "https://example.com:8443/path");

    CHECK(resolveWebAddress("http://example.com/a") == "http://example.com/a");
    CHECK(resolveWebAddress("HTTPS://Example.com/A") == "https://Example.com/A");
    CHECK(resolveWebAddress("  https://localhost:5173/  ") == "https://localhost:5173/");
    CHECK(resolveWebAddress("about:blank") == "about:blank");
    CHECK(resolveWebAddress("ABOUT:BLANK") == "about:blank");
}

TEST_CASE("アドレス欄の検索語") {
    CHECK(resolveWebAddress("cppreference") == "https://duckduckgo.com/?q=cppreference");
    CHECK(resolveWebAddress("std vector") == "https://duckduckgo.com/?q=std+vector");
    CHECK(resolveWebAddress("std::vector") == "https://duckduckgo.com/?q=std%3A%3Avector");
    CHECK(resolveWebAddress("hello world.com") == "https://duckduckgo.com/?q=hello+world.com");
    CHECK(resolveWebAddress("C++ 20") == "https://duckduckgo.com/?q=C%2B%2B+20");
}

TEST_CASE("禁止スキームと空入力の拒否") {
    CHECK_FALSE(resolveWebAddress(""));
    CHECK_FALSE(resolveWebAddress("   "));
    CHECK_FALSE(resolveWebAddress("file:///C:/Windows/win.ini"));
    CHECK_FALSE(resolveWebAddress("file:a.txt"));
    CHECK_FALSE(resolveWebAddress("javascript:alert(1)"));
    CHECK_FALSE(resolveWebAddress("JAVASCRIPT:void(0)"));
    CHECK_FALSE(resolveWebAddress("ms-settings:display"));
    CHECK_FALSE(resolveWebAddress("ms-edge:about"));
    CHECK_FALSE(resolveWebAddress("edge://settings"));
    CHECK_FALSE(resolveWebAddress("data:text/html,<h1>x</h1>"));
    CHECK_FALSE(resolveWebAddress("about:version"));
    CHECK_FALSE(resolveWebAddress("ftp://example.com/file"));
    CHECK_FALSE(resolveWebAddress("http://"));
}

TEST_CASE("ナビゲーション許可とホスト抽出") {
    CHECK(isAllowedNavigationUrl("http://localhost:8000/"));
    CHECK(isAllowedNavigationUrl("https://app.prestoide.invalid/index.html"));
    CHECK(isAllowedNavigationUrl("HTTPS://example.com"));
    CHECK(isAllowedNavigationUrl("about:blank"));
    CHECK_FALSE(isAllowedNavigationUrl("file:///C:/a.html"));
    CHECK_FALSE(isAllowedNavigationUrl("javascript:alert(1)"));
    CHECK_FALSE(isAllowedNavigationUrl("ms-settings:display"));
    CHECK_FALSE(isAllowedNavigationUrl("edge://settings"));
    CHECK_FALSE(isAllowedNavigationUrl("data:text/html,hi"));
    CHECK_FALSE(isAllowedNavigationUrl(""));

    CHECK(urlHost("https://app.prestoide.invalid/index.html") == "app.prestoide.invalid");
    CHECK(urlHost("http://LOCALHOST:8000/a") == "localhost");
    CHECK(urlHost("https://app.prestoide.invalid:1@evil.invalid/") == "evil.invalid");
    CHECK(urlHost("http://[::1]:8000/a") == "[::1]");
    CHECK(urlHost("about:blank").empty());
    CHECK(urlHost("file:///C:/a.html").empty());

    CHECK(percentEncodePathSegment("hello world.html") == "hello%20world.html");
}
