// 画像・音声・動画ビューアの共通の部品 (純粋関数)。拡張子での種類の判定、画像ページの HTML、拡大縮小の計算。
// 音声・動画は種類だけ見分け、ビューアは hasMediaViewer() が true になったものだけが使う
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace app {

enum class MediaKind { None, Image, Audio, Video };

// 拡張子 (大文字小文字を区別しない) から種類を決める。メディアでなければ None
MediaKind mediaKindOf(const std::filesystem::path& path);
// その種類のビューアがあるか (今は画像だけ)
bool hasMediaViewer(MediaKind kind);
// 仮想ホストが返す Content-Type。知らない拡張子は application/octet-stream
const char* mediaMime(const std::filesystem::path& path);

// HTML の本文と属性に入れられる形にする (& < > " ')
std::string htmlEscape(std::string_view text);
// "532 B" "1.5 KB" "12.3 MB" のように、1024 単位で短く書く
std::string formatFileSize(uint64_t bytes);

// ---- 拡大縮小の計算 (画像ページの JavaScript も同じ式) ----
inline constexpr double kMinZoom = 0.01;
inline constexpr double kMaxZoom = 32.0;
inline constexpr double kZoomStep = 1.25;  // ホイール 1 ノッチ (+/- キー 1 回) の倍率

struct ImageView {
    double scale = 1.0;
    double x = 0.0, y = 0.0;  // 画像の左上の、表示領域の中での位置 (px)
};

double clampZoom(double zoom);
// 窓に収める倍率。大きい画像だけ縮め、小さい画像は拡大しない
double fitScale(double imageW, double imageH, double viewW, double viewH);
// 今の倍率から steps ノッチ (正で拡大) 動かした倍率
double stepZoom(double zoom, double steps);
// 画像が表示領域より小さい方向は中央、大きい方向は端が領域の内側に入らない範囲に収める
ImageView constrainView(ImageView v, double imageW, double imageH, double viewW, double viewH);
// 表示領域の (cx, cy) の下にある点を動かさずに倍率を変える
ImageView zoomAt(ImageView v, double newScale, double cx, double cy, double imageW, double imageH, double viewW, double viewH);
// 窓に収めて中央に置く
ImageView fitView(double imageW, double imageH, double viewW, double viewH);

// 仮想ホスト上のファイルの URL。fileName は UTF-8 のファイル名 1 つ。version はキャッシュを避けるための数 (更新時刻など)
std::string mediaUrl(std::string_view host, std::string_view fileName, uint64_t version);

struct ImagePage {
    std::string fileName;  // 表示用 (そのまま入れてよい。中でエスケープする)
    std::string url;       // 画像の URL (仮想ホスト)
    uint64_t fileBytes = 0;
    // 色は 0xRRGGBB
    uint32_t background = 0, panel = 0, text = 0, dim = 0, border = 0, accent = 0;
    // 見せる文言 (呼び出し側が翻訳して渡す)
    std::string failedText, fitLabel, actualLabel, zoomInLabel, zoomOutLabel;
};
// 画像 1 枚のページ。window.PrestoMedia に reload(url, sizeText) と state() などを生やす
std::string buildImagePageHtml(const ImagePage& page);

}  // namespace app
