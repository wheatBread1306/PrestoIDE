// 言語の実行環境（node、python など）を探して、そのまま起動する小さな実行ファイルの共通部分。
// 実行環境の探し方は言語ごとに違うので、本体（src/）は知らない。プラグインがこの実行ファイルを同梱して、
// plugin.json の command からこれを呼ぶ。
//
// 使い方:
//   launcher <引数...>            実行環境を探し、その引数で起動する（node-launch なら node <引数...>）
//   launcher --run <プログラム> <引数...>
//                                 実行環境の場所を PATH に足して、そのプログラムを起動する（npm.cmd など、
//                                 実行環境を中で呼ぶ道具用）
// 標準入出力はそのまま子に渡し（中継しない）、終わるまで待って、子の終了コードを返す。
// 子は自分と同じ Job に入る（本体が落ちたら一緒に消える）。
#pragma once
#include <string>

namespace launcher {

struct Runtime {
    // 実行ファイルの絶対パス。見つからなければ空。env の PATH は呼ぶ前の状態
    std::wstring (*find)();
    // 見つからないときに stderr へ出す文（UTF-8、末尾の改行なし）。足りないものと直し方を書く
    const char* missing;
    // true なら、実行環境のあるフォルダーを PATH の先頭に足す（PATH に同じ名前の別物があっても、見つけたものを使わせる。
    // Python の Microsoft Store の python.exe や、別の版の python.exe がある場合）。false なら、PATH になければ最後に足す
    bool prependPath = false;
};

// PATH だけを探して path 上の name（例 L"node.exe"）の絶対パスを返す。なければ空
std::wstring findOnPath(const wchar_t* name);

// 環境変数の値。なければ空
std::wstring envVar(const wchar_t* name);

int run(const Runtime& rt, int argc, wchar_t** argv);

}  // namespace launcher
