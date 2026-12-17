// Markdown 変換・見出し ID・行対応・CSP の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "app/markdown.cpp"

#include <string>

using namespace app;

TEST_CASE("勝手に移動するタグは文字にする") {
    const std::string html = markdownToHtml("<meta http-equiv=\"refresh\" content=\"0;url=https://a.invalid/\">\n\nx <BASE href=\"https://a.invalid/\"> `<meta>`\n");
    CHECK(html.find("<meta") == std::string::npos);
    CHECK(html.find("<BASE") == std::string::npos);
    CHECK(html.find("&lt;meta http-equiv") != std::string::npos);
    CHECK(markdownToHtml("<details><summary>a</summary>b</details>").find("<details>") != std::string::npos);
}

TEST_CASE("GitHub 方言: 表、打ち消し線、チェックリスト、URL 自動リンク、BOM") {
    const std::string md =
        "\xEF\xBB\xBF"
        "# タイトル\n\n"
        "| 左 | 中央 | 右 |\n"
        "|:---|:---:|---:|\n"
        "| a | ~~削除~~ | https://example.com/path |\n\n"
        "- [x] 完了\n"
        "- [ ] 未完了\n";

    const std::string html = markdownToHtml(md);
    CHECK(html.find("<h1 id=\"タイトル\" data-line=\"0\">タイトル</h1>") != std::string::npos);
    CHECK(html.find("<table") != std::string::npos);
    CHECK(html.find("<thead>") != std::string::npos);
    CHECK(html.find("<tbody>") != std::string::npos);
    CHECK(html.find("<th align=\"left\">左</th>") != std::string::npos);
    CHECK(html.find("<th align=\"center\">中央</th>") != std::string::npos);
    CHECK(html.find("<th align=\"right\">右</th>") != std::string::npos);
    CHECK(html.find("<del>削除</del>") != std::string::npos);
    CHECK(html.find("<a href=\"https://example.com/path\">https://example.com/path</a>") != std::string::npos);
    CHECK(html.find("<input type=\"checkbox\" class=\"task-list-item-checkbox\" disabled checked>") != std::string::npos);
    CHECK(html.find("<input type=\"checkbox\" class=\"task-list-item-checkbox\" disabled>") != std::string::npos);
    // BOM が本文に漏れていないこと
    CHECK(html.find("\xEF\xBB\xBF") == std::string::npos);
}

TEST_CASE("見出し ID: GitHub 規則・日本語・重複連番") {
    const std::string md =
        "# Hello World!\n"
        "## C++ & Win32\n"
        "## 1. 日本語の見出し「テスト」\n"
        "## 日本語の見出し\n"
        "## 日本語の見出し\n"
        "### Same\n"
        "### Same\n"
        "### Same\n";

    const std::string html = markdownToHtml(md);
    CHECK(html.find("id=\"hello-world\"") != std::string::npos);
    CHECK(html.find("id=\"c--win32\"") != std::string::npos);
    CHECK(html.find("id=\"1-日本語の見出しテスト\"") != std::string::npos);
    CHECK(html.find("id=\"日本語の見出し\"") != std::string::npos);
    CHECK(html.find("id=\"日本語の見出し-1\"") != std::string::npos);
    CHECK(html.find("id=\"same\"") != std::string::npos);
    CHECK(html.find("id=\"same-1\"") != std::string::npos);
    CHECK(html.find("id=\"same-2\"") != std::string::npos);
}

TEST_CASE("行番号の対応: コードフェンス内の # を無視し、間のブロックを補間する") {
    const std::string md =
        "# First\n"          // line 0
        "\n"                 // line 1
        "para 1\n"           // line 2
        "\n"                 // line 3
        "```sh\n"            // line 4
        "# not a heading\n"  // line 5
        "## also comment\n"  // line 6
        "```\n"              // line 7
        "\n"                 // line 8
        "para 2\n"           // line 9
        "\n"                 // line 10
        "## Second\n"        // line 11
        "\n"                 // line 12
        "~~~python\n"        // line 13
        "# tilde comment\n"  // line 14
        "~~~\n"              // line 15
        "\n"                 // line 16
        "### Third\n";       // line 17

    const std::string html = markdownToHtml(md);
    CHECK(html.find("<h1 id=\"first\" data-line=\"0\">First</h1>") != std::string::npos);
    CHECK(html.find("<h2 id=\"second\" data-line=\"11\">Second</h2>") != std::string::npos);
    CHECK(html.find("<h3 id=\"third\" data-line=\"17\">Third</h3>") != std::string::npos);
    // コードブロック内の # が見出しになっていない
    CHECK(html.find("not-a-heading") == std::string::npos);
    CHECK(html.find("tilde-comment") == std::string::npos);
    // 間の段落にも data-line が付く
    CHECK(html.find("<p data-line=") != std::string::npos);
}

TEST_CASE("CSP と完全な HTML 文書") {
    const std::string csp = markdownCsp();
    CHECK(csp.find("default-src 'none'") != std::string::npos);
    CHECK(csp.find("script-src 'none'") != std::string::npos);
    CHECK(csp.find("img-src") != std::string::npos);
    CHECK(csp.find("style-src 'unsafe-inline'") != std::string::npos);
    CHECK(csp.find("frame-src 'none'") != std::string::npos);
    CHECK(csp.find("object-src 'none'") != std::string::npos);
    CHECK(csp.find("form-action 'none'") != std::string::npos);

    const std::string doc = markdownDocument("<p>hello</p>", "https://markdown.local/docs/");
    CHECK(doc.find("Content-Security-Policy") != std::string::npos);
    CHECK(doc.find("<base href=\"https://markdown.local/docs/\">") != std::string::npos);
    CHECK(doc.find("<main id=\"md-body\"><p>hello</p></main>") != std::string::npos);
    CHECK(doc.find("Segoe UI") != std::string::npos);
    CHECK(doc.find("Yu Gothic UI") != std::string::npos);
    CHECK(doc.find("Cascadia Mono") != std::string::npos);
}

TEST_CASE("jsonEscapeForScript の安全性") {
    const std::string raw = "</script>\"\\\n\r\t\xE2\x80\xA8\xE2\x80\xA9日本語";
    const std::string escaped = jsonEscapeForScript(raw);
    CHECK(escaped.front() == '"');
    CHECK(escaped.back() == '"');
    CHECK(escaped.find("</script>") == std::string::npos);
    CHECK(escaped.find("<\\/script>") != std::string::npos);
    CHECK(escaped.find("\\\"\\\\\\n\\r\\t") != std::string::npos);
    CHECK(escaped.find("\\u2028\\u2029") != std::string::npos);
    CHECK(escaped.find("日本語") != std::string::npos);
}

TEST_CASE("Markdown 拡張子の判定") {
    CHECK(isMarkdownPath(L"README.md"));
    CHECK(isMarkdownPath(L"docs/guide.MD"));
    CHECK(isMarkdownPath(L"notes.markdown"));
    CHECK_FALSE(isMarkdownPath(L"main.cpp"));
    CHECK_FALSE(isMarkdownPath(L"readme.txt"));
    CHECK_FALSE(isMarkdownPath(L"md"));
}
