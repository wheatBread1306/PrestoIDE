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

TEST_CASE("ビューアがあるのは画像・音声・動画") {
    CHECK(hasMediaViewer(MediaKind::Image));
    CHECK(hasMediaViewer(MediaKind::Audio));
    CHECK(hasMediaViewer(MediaKind::Video));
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

TEST_CASE("経過時間の書き方") {
    CHECK(formatMediaTime(0) == "0:00");
    CHECK(formatMediaTime(7.9) == "0:07");
    CHECK(formatMediaTime(65) == "1:05");
    CHECK(formatMediaTime(3599) == "59:59");
    CHECK(formatMediaTime(3600) == "1:00:00");
    CHECK(formatMediaTime(3723) == "1:02:03");
    CHECK(formatMediaTime(-5) == "0:00");
    CHECK(formatMediaTime(std::nan("")) == "0:00");
    CHECK(formatMediaTime(HUGE_VAL) == "0:00");
}

TEST_CASE("音声ページの HTML") {
    AudioPage p;
    p.fileName = "a<b>&\"'\\x.mp3";
    p.url = "https://media.prestoide.invalid/a.mp3?v=1";
    p.fileBytes = 2048;
    p.background = 0x1E1F22;
    p.accent = 0x3574F0;
    p.failedText = "壊れ'て\"います";
    p.playLabel = "Play";
    const std::string html = buildAudioPageHtml(p);
    CHECK(html.find("<audio") != std::string::npos);
    CHECK(html.find("preload=\"metadata\"") != std::string::npos);
    CHECK(html.find("autoplay") == std::string::npos);
    CHECK(html.find("<title>a&lt;b&gt;&amp;&quot;&#39;\\x.mp3</title>") != std::string::npos);
    CHECK(html.find("a\\u003Cb\\u003E\\u0026\\\"\\u0027\\\\x.mp3") != std::string::npos);  // JS の文字列としてエスケープ済み
    CHECK(html.find("<b>") == std::string::npos);
    CHECK(html.find("#1E1F22") != std::string::npos);
    CHECK(html.find("#3574F0") != std::string::npos);
    CHECK(html.find("2.0 KB") != std::string::npos);
    CHECK(html.find("PrestoMedia") != std::string::npos);
    CHECK(html.find("%URL%") == std::string::npos);
    CHECK(html.find("%FAILED%") == std::string::npos);
    CHECK(html.find("%PLAY%") == std::string::npos);
    CHECK(html.find("壊れ\\u0027て\\\"います") != std::string::npos);
}

TEST_CASE("動画ページの HTML") {
    VideoPage p;
    p.fileName = "v<i>&\"'\\d.mp4";
    p.url = "https://media.prestoide.invalid/v.mp4?v=1";
    p.fileBytes = 3 * 1024 * 1024;
    p.background = 0x1E1F22;
    p.accent = 0x3574F0;
    p.failedText = "壊れ'て\"います";
    p.unsupportedText = "対応外";
    p.noVideoText = "映像なし";
    p.fullscreenLabel = "Full";
    const std::string html = buildVideoPageHtml(p);
    CHECK(html.find("<video") != std::string::npos);
    CHECK(html.find("preload=\"metadata\"") != std::string::npos);
    CHECK(html.find("autoplay") == std::string::npos);
    CHECK(html.find("<title>v&lt;i&gt;&amp;&quot;&#39;\\d.mp4</title>") != std::string::npos);
    CHECK(html.find("v\\u003Ci\\u003E\\u0026\\\"\\u0027\\\\d.mp4") != std::string::npos);
    CHECK(html.find("<i>") == std::string::npos);
    CHECK(html.find("3.0 MB") != std::string::npos);
    CHECK(html.find("#3574F0") != std::string::npos);
    CHECK(html.find("requestFullscreen") != std::string::npos);
    CHECK(html.find("videoWidth") != std::string::npos);
    CHECK(html.find("PrestoMedia") != std::string::npos);
    for (const char* leftover : {"%URL%", "%FAILED%", "%UNSUPPORTED%", "%NOVIDEO%", "%FULLSCREEN%", "%SPEED%", "%EXTRA%", "%FSIZE%", "%NAME%", "%BG%", "%ACCENT%"})
        CHECK(html.find(leftover) == std::string::npos);
    CHECK(html.find("壊れ\\u0027て\\\"います") != std::string::npos);
    CHECK(html.find("対応外") != std::string::npos);
    // 音声ページには動画の部品が入らない
    AudioPage a;
    a.fileName = "x.mp3";
    CHECK(buildAudioPageHtml(a).find("requestFullscreen") == std::string::npos);
}

TEST_CASE("Range の読み取り") {
    ByteRange r;
    CHECK(parseByteRange("", 100, r) == RangeKind::None);
    CHECK(parseByteRange("items=0-5", 100, r) == RangeKind::None);
    CHECK(parseByteRange("bytes=0-1,5-6", 100, r) == RangeKind::None);
    CHECK(parseByteRange("bytes=abc", 100, r) == RangeKind::None);
    CHECK(parseByteRange("bytes=x-5", 100, r) == RangeKind::None);
    CHECK(parseByteRange("bytes=9-3", 100, r) == RangeKind::None);

    REQUIRE(parseByteRange("bytes=0-99", 100, r) == RangeKind::Satisfiable);
    CHECK(r.first == 0);
    CHECK(r.last == 99);
    REQUIRE(parseByteRange("bytes=10-", 100, r) == RangeKind::Satisfiable);
    CHECK(r.first == 10);
    CHECK(r.last == 99);
    REQUIRE(parseByteRange("bytes=50-5000", 100, r) == RangeKind::Satisfiable);  // 末尾に丸める
    CHECK(r.last == 99);
    REQUIRE(parseByteRange("bytes=-30", 100, r) == RangeKind::Satisfiable);
    CHECK(r.first == 70);
    CHECK(r.last == 99);
    REQUIRE(parseByteRange("bytes=-500", 100, r) == RangeKind::Satisfiable);
    CHECK(r.first == 0);
    CHECK(r.last == 99);
    REQUIRE(parseByteRange("  bytes=5-5 ", 100, r) == RangeKind::Satisfiable);
    CHECK(r.first == 5);
    CHECK(r.last == 5);

    CHECK(parseByteRange("bytes=100-", 100, r) == RangeKind::Unsatisfiable);
    CHECK(parseByteRange("bytes=500-600", 100, r) == RangeKind::Unsatisfiable);
    CHECK(parseByteRange("bytes=-0", 100, r) == RangeKind::Unsatisfiable);
    CHECK(parseByteRange("bytes=0-", 0, r) == RangeKind::Unsatisfiable);
    CHECK(parseByteRange("bytes=99999999999999999999-", 100, r) == RangeKind::None);  // 桁あふれは無視
}
