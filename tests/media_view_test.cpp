// 画像などのビューアの純粋な部分 (種類の判定、HTML と URL の生成、拡大縮小の計算) の単体テスト
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "app/media_view.cpp"
#include "app/web_address.cpp"

using namespace app;
namespace fs = std::filesystem;

TEST_CASE("拡張子から種類を決める") {
    CHECK(mediaKindOf(fs::path(L"a.png")) == MediaKind::Image);
    CHECK(mediaKindOf(fs::path(L"dir/A.JPG")) == MediaKind::Image);
    CHECK(mediaKindOf(fs::path(L"x.jpeg")) == MediaKind::Image);
    CHECK(mediaKindOf(fs::path(L"x.gif")) == MediaKind::Image);
    CHECK(mediaKindOf(fs::path(L"x.bmp")) == MediaKind::Image);
    CHECK(mediaKindOf(fs::path(L"x.webp")) == MediaKind::Image);
    CHECK(mediaKindOf(fs::path(L"x.SVG")) == MediaKind::Image);
    CHECK(mediaKindOf(fs::path(L"x.ico")) == MediaKind::Image);
    CHECK(mediaKindOf(fs::path(L"x.mp3")) == MediaKind::Audio);
    CHECK(mediaKindOf(fs::path(L"x.wav")) == MediaKind::Audio);
    CHECK(mediaKindOf(fs::path(L"x.mp4")) == MediaKind::Video);
    CHECK(mediaKindOf(fs::path(L"x.webm")) == MediaKind::Video);
    CHECK(mediaKindOf(fs::path(L"x.cpp")) == MediaKind::None);
    CHECK(mediaKindOf(fs::path(L"png")) == MediaKind::None);
    CHECK(mediaKindOf(fs::path(L"x.png.txt")) == MediaKind::None);
    CHECK(mediaKindOf(fs::path(L"x.画")) == MediaKind::None);
    CHECK(mediaKindOf(fs::path()) == MediaKind::None);
}

TEST_CASE("ビューアがあるのは今は画像だけ") {
    CHECK(hasMediaViewer(MediaKind::Image));
    CHECK_FALSE(hasMediaViewer(MediaKind::Audio));
    CHECK_FALSE(hasMediaViewer(MediaKind::Video));
    CHECK_FALSE(hasMediaViewer(MediaKind::None));
}

TEST_CASE("MIME") {
    CHECK(std::string(mediaMime(fs::path(L"a.PNG"))) == "image/png");
    CHECK(std::string(mediaMime(fs::path(L"a.jpg"))) == "image/jpeg");
    CHECK(std::string(mediaMime(fs::path(L"a.svg"))) == "image/svg+xml");
    CHECK(std::string(mediaMime(fs::path(L"a.ico"))) == "image/x-icon");
    CHECK(std::string(mediaMime(fs::path(L"a.bmp"))) == "image/bmp");
    CHECK(std::string(mediaMime(fs::path(L"a.mp4"))) == "video/mp4");
    CHECK(std::string(mediaMime(fs::path(L"a.mp3"))) == "audio/mpeg");
    CHECK(std::string(mediaMime(fs::path(L"a.bin"))) == "application/octet-stream");
}

TEST_CASE("HTML のエスケープ") {
    CHECK(htmlEscape("a<b>&\"'") == "a&lt;b&gt;&amp;&quot;&#39;");
    CHECK(htmlEscape("plain 日本語") == "plain 日本語");
    CHECK(htmlEscape("") == "");
}

TEST_CASE("ファイルサイズの表示") {
    CHECK(formatFileSize(0) == "0 B");
    CHECK(formatFileSize(1023) == "1023 B");
    CHECK(formatFileSize(1024) == "1.0 KB");
    CHECK(formatFileSize(1536) == "1.5 KB");
    CHECK(formatFileSize(5 * 1024 * 1024) == "5.0 MB");
    CHECK(formatFileSize(3ull * 1024 * 1024 * 1024) == "3.0 GB");
}

TEST_CASE("URL の生成") {
    CHECK(mediaUrl("media.invalid", "a.png", 7) == "https://media.invalid/a.png?v=7");
    CHECK(mediaUrl("media.invalid", "my image#1?.png", 0) == "https://media.invalid/my%20image%231%3F.png?v=0");
    CHECK(mediaUrl("media.invalid", "日本.png", 1).find("%E6%97%A5") != std::string::npos);
    CHECK(mediaUrl("media.invalid", "../x.png", 1).find("/../") == std::string::npos);
}

TEST_CASE("画像ページの HTML") {
    ImagePage p;
    p.fileName = "<img src=x onerror=alert(1)>\".png";
    p.url = "https://media.invalid/a.png?v=1";
    p.fileBytes = 2048;
    p.background = 0x1E1F22;
    p.text = 0xDFE1E5;
    p.failedText = "壊れています";
    p.fitLabel = "全体";
    const std::string html = buildImagePageHtml(p);
    CHECK(html.find("<title>&lt;img src=x onerror=alert(1)&gt;&quot;.png</title>") != std::string::npos);
    CHECK(html.find("<img src=x") == std::string::npos);  // ファイル名のタグが生では入らない
    CHECK(html.find("\\u003Cimg src=x onerror=alert(1)\\u003E\\\".png") != std::string::npos);
    CHECK(html.find("#1E1F22") != std::string::npos);
    CHECK(html.find("#DFE1E5") != std::string::npos);
    CHECK(html.find("2.0 KB") != std::string::npos);
    CHECK(html.find("load('https://media.invalid/a.png?v=1')") != std::string::npos);
    CHECK(html.find("壊れています") != std::string::npos);
    CHECK(html.find("MIN=0.0100,MAX=32.0000,STEP=1.2500") != std::string::npos);
    CHECK(html.find('%') != std::string::npos);  // "%" 表示は残る
    CHECK(html.find("%URL%") == std::string::npos);
    CHECK(html.find("%NAME%") == std::string::npos);
}

TEST_CASE("文字列の中の %URL% は差し込み後に置き換えない") {
    ImagePage p;
    p.fileName = "%URL%.png";
    p.url = "https://h/x.png";
    const std::string html = buildImagePageHtml(p);
    CHECK(html.find("textContent='%URL%.png'") != std::string::npos);
}

TEST_CASE("拡大縮小: 倍率") {
    CHECK(clampZoom(0.0001) == kMinZoom);
    CHECK(clampZoom(1000) == kMaxZoom);
    CHECK(clampZoom(2) == 2);
    CHECK(fitScale(100, 100, 400, 400) == 1.0);  // 小さい画像は拡大しない
    CHECK(fitScale(800, 400, 400, 400) == doctest::Approx(0.5));
    CHECK(fitScale(400, 800, 400, 400) == doctest::Approx(0.5));
    CHECK(fitScale(100000, 100000, 100, 100) == kMinZoom);
    CHECK(fitScale(0, 0, 100, 100) == 1.0);
    CHECK(stepZoom(1.0, 1) == doctest::Approx(kZoomStep));
    CHECK(stepZoom(1.0, -1) == doctest::Approx(1.0 / kZoomStep));
    CHECK(stepZoom(1.0, 0) == 1.0);
    CHECK(stepZoom(30.0, 5) == kMaxZoom);
    CHECK(stepZoom(0.02, -9) == kMinZoom);
}

TEST_CASE("拡大縮小: 位置") {
    const ImageView f = fitView(800, 400, 400, 400);
    CHECK(f.scale == doctest::Approx(0.5));
    CHECK(f.x == doctest::Approx(0));
    CHECK(f.y == doctest::Approx(100));  // 縦は中央

    // 小さい画像は中央に置かれ、動かせない
    ImageView small = constrainView({1.0, 50, 50}, 100, 100, 400, 300);
    CHECK(small.x == doctest::Approx(150));
    CHECK(small.y == doctest::Approx(100));

    // 大きい画像は端が領域の内側に入らない
    ImageView big = constrainView({1.0, 100, -9999}, 1000, 800, 400, 300);
    CHECK(big.x == doctest::Approx(0));
    CHECK(big.y == doctest::Approx(300 - 800));

    // カーソルの下の点が動かない
    ImageView v{1.0, -200, -100};
    const double imgX = (150 - v.x) / v.scale, imgY = (120 - v.y) / v.scale;
    ImageView z = zoomAt(v, 2.0, 150, 120, 1000, 800, 400, 300);
    CHECK(z.scale == 2.0);
    CHECK(150 == doctest::Approx(z.x + imgX * z.scale));
    CHECK(120 == doctest::Approx(z.y + imgY * z.scale));

    // 上限を超えない
    CHECK(zoomAt(v, 999, 0, 0, 1000, 800, 400, 300).scale == kMaxZoom);
}

TEST_CASE("ファイル名の ' で JavaScript の文字列が閉じない") {
    ImagePage p;
    p.fileName = "it's \\ \"q\".png";
    p.url = "https://h/it%27s.png";
    const std::string html = buildImagePageHtml(p);
    CHECK(html.find("textContent='it\\u0027s \\\\ \\\"q\\\".png'") != std::string::npos);
}
