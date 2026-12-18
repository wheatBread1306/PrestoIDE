// 機能の一覧。それぞれ feature_*.cpp に入り、互いを直接は知らない。
// U1 が中身のないものを全部置き、各タスクが自分のファイルだけを書き換える
#pragma once
#include <memory>

#include "app/shell.h"

namespace app {

// 作られた時点ではウィンドウはまだ出ていない。重いこと (プロセス、ファイルの走査) は projectOpened まで始めない。
// 作る順は下の並びのとおり。破棄は逆順で、project() より先
class Feature {
public:
    virtual ~Feature() = default;
    virtual bool canQuit() { return true; }  // false なら閉じるのをやめる (実行中の確認など)
};

std::unique_ptr<Feature> makeBuildFeature(Shell& shell);   // U3: 構成、ビルド、実行、ターミナル、足りないもの
std::unique_ptr<Feature> makeCodeFeature(Shell& shell);    // U2: clangd、補完、問題の一覧
std::unique_ptr<Feature> makeAsmFeature(Shell& shell);     // U4: アセンブリ
std::unique_ptr<Feature> makeDebugFeature(Shell& shell);   // U5: デバッグ
std::unique_ptr<Feature> makeSearchFeature(Shell& shell);   // U6: 全文検索、参照、リネーム、整形
std::unique_ptr<Feature> makeGitFeature(Shell& shell);      // U7: Git
std::unique_ptr<Feature> makeBrowserFeature(Shell& shell);  // U11: 組み込みブラウザ
std::unique_ptr<Feature> makeMarkdownFeature(Shell& shell);  // U12: Markdown プレビュー
std::unique_ptr<Feature> makeMediaFeature(Shell& shell);     // 画像などのビューア (エディターのタブ)
std::unique_ptr<Feature> makeShaderFeature(Shell& shell);    // シェーダーのプレビューと検査 (glslang)
std::unique_ptr<Feature> makeAiFeature(Shell& shell);        // AI 連携 (MCP サーバー・差分タブ・道具への登録)
std::unique_ptr<Feature> makePluginFeature(Shell& shell);    // プラグイン (別プロセス・タブ埋め込み)
std::unique_ptr<Feature> makeAgentsFeature(Shell& shell);    // エージェントワークスペース (worktree・並列ターミナル・差分/取り込み)

}  // namespace app
