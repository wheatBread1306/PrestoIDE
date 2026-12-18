// シェーダーのプレビューと検査の共通の部品 (純粋関数)。ステージの判定、プレビュー用のソースの組み立て、
// glslang の出力の読み取り、プレビューページの HTML。WGSL も、ページ・ユニフォーム・操作・エラー表示・状態の行をそのまま使う。
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace app {

enum class ShaderLang { Glsl, Wgsl };

// ---- GLSL のステージ ----

// "vert" "frag" "geom" "comp" "tesc" "tese" のどれか。決められなければ空。
// 拡張子 (.frag) → ".frag.glsl" のような二重の拡張子 → `#pragma shader_stage(fragment)` の順。
// .glsl だけで指定もなければ "frag" (プレビューと検査の既定)。.glsl 以外の知らない拡張子は空
std::string glslStageOf(const std::filesystem::path& path, std::string_view text);
// プレビューできるファイルか (GLSL のフラグメントシェーダー: .frag と、ステージが frag の .glsl)
bool isGlslPreviewable(const std::filesystem::path& path, std::string_view text);
// glslang に検査させる価値があるか (main か mainImage が無い .glsl は、他のファイルから読まれる部品なので検査しない)
bool isGlslCheckable(std::string_view text);

// ---- プレビュー用のソース ----

enum class ShaderMode {
    Main,       // 利用者が void main() を書く。#version などは利用者のもの (無ければ #version 300 es と精度だけ足す)
    MainImage,  // Shadertoy 形式 void mainImage(out vec4 fragColor, in vec2 fragCoord)。ユニフォームと出力は足す
};

struct ShaderSource {
    std::string text;       // WebGL2 (または glslang) に渡す全文
    ShaderMode mode = ShaderMode::Main;
    int esVersion = 300;    // 300 (#version 300 es) か 100 (#version 100)。それ以外の #version は 0 (WebGL2 では通らない)
    std::string version;    // 利用者が書いた #version の行 (空なら足した)
    int userLines = 0;      // 利用者のソースの行数
};
// `#line 1` で利用者の 1 行目を 1 行目に戻すので、コンパイラが返す行番号はそのままエディターの行番号になる。
// 利用者の #version の行は、先頭に動かして元の位置を空行にする (行数は変わらない)
ShaderSource composeGlslPreview(std::string_view user);

// ---- コンパイラの出力 ----

struct ShaderMessage {
    int line = 1;         // 1 始まり。分からなければ 1
    bool error = true;    // false なら警告
    std::string text;     // "'foo' : undeclared identifier"
};
// glslang と WebGL (ANGLE) の "ERROR: <ファイル>:<行>: <文>" / "WARNING: ..." を読む。件数の要約の行は捨て、"compilation terminated" の繰り返しと同じ内容は捨てる
std::vector<ShaderMessage> parseShaderLog(std::string_view log);

// ---- プレビューのページ ----

struct ShaderPage {
    std::string fileName;       // 表示用 (そのまま入れてよい。中でエスケープする)
    ShaderLang lang = ShaderLang::Glsl;
    // 色は 0xRRGGBB
    uint32_t background = 0, panel = 0, text = 0, dim = 0, border = 0, accent = 0, error = 0, warning = 0;
    // 見せる文言 (呼び出し側が翻訳して渡す)
    std::string noticeText;      // GLSL ES (WebGL2) と デスクトップ GLSL の違い
    std::string unsupportedText; // WebGL2 が使えない
    std::string errorTitle, wrapperLabel, playLabel, pauseLabel, resetLabel, versionHint;
};
// プレビュー 1 枚のページ。window.PrestoShader に setSource(text, userLines, mode, esVersion) / pause() / play() / resetTime() / state() / pixel(x, y) を生やす。
// state() は JSON の文字列 (ok, error, errors, time, frame, paused, fps, width, height, mode, backend, compiles ...)。
// 開いたらすぐ動く。ソースは setSource で渡す (ページに埋め込まない)
std::string buildShaderPageHtml(const ShaderPage& page);

// JavaScript に渡す PrestoShader.setSource(...) の式
std::string shaderSetSourceScript(const ShaderSource& src);

}  // namespace app
