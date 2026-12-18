<div align="center">
  <img src="res/prestoide.svg" alt="PrestoIDE" width="96" height="96">
  <h1>PrestoIDE</h1>
  <p><a href="README.md">English</a> | 日本語</p>
</div>

**Win32 を直接叩いて作った、軽くて速い** Windows 用の IDE です。  
C/C++ を中心に、ほかの言語もプラグインで開発できます。C/C++ だけのプロジェクトはもちろん、C/C++ を組み込んだ複数言語のプロジェクトで力を発揮します。  
本体は **C++20 / Win32** のネイティブアプリで、JVM もブラウザエンジンも使いません。

```text
PrestoIDE.exe [フォルダかファイル]
```

> 別のウィンドウが開いている状態でもようこそ画面から始めたい場合は、`--new-window` を指定します。

![C++ と Node.js のプロジェクト。JavaScript、C++、動いている迷路アプリを並べて表示している](docs/images/EmscriptenAndNode.png)

## PrestoIDE の特徴

- **高速・軽量**: 軽さのために、UI フレームワークを挟まず Win32 で直接作っています。起動 200ms 以内（実測中央値 約 100ms）・本体メモリ 50MB 以内（実測 約 14〜24MB）を目標にしています。
- **C/C++ がすぐ動く**: 設定は不要です。MSVC と LLVM (`clang-cl`) を自動検出し、同梱の CMake と Ninja で構成・ビルドします（`PATH` は変更しません）。`CMakeLists.txt` のないフォルダでも単独の `.cpp` をビルド・実行できます。
- **複数言語のプロジェクトを1つのウィンドウで**: JavaScript / TypeScript と Python のプラグインを同梱しています。CMake のターゲットと、プラグインが見つけたターゲットが同じ一覧に並びます。
- **本体を重くせずに広げられる**: プラグインは別プロセスで動き、使うときに起動します。
- **必要なツールを同梱**: CMake、Ninja、`clangd`、`CodeLLDB` を同梱しているため、別途用意するのは MSVC だけです。

## 主な機能

### C++ の編集と解析 (`clangd` + Scintilla)
- 補完、定義へ移動、参照の検索、名前の変更、ドキュメントの整形
- `clang-tidy` の診断と修正候補 (`Alt+Enter`)
- `auto` 変数やラムダの戻り値型を文字の隣に表示する CLion 風の型ヒント
- 選択箇所の一致ハイライト、診断・Git 変更の目印をまとめた右端のスクロールバー、ファイル種別ごとのアイコンと色分け

### ビルド・実行・デバッグ (`CodeLLDB`)
- 6 つの自動ビルド構成（`Dev` / `Release` / `RelWithDebInfo` × `MSVC` / `LLVM`）、および `CMakePresets.json` への対応
- ブレークポイント、ステップ実行、コールスタック、変数、レジスタ、逆アセンブル表示、命令単位のステップ
- **アセンブリ表示 (`Alt+2`)**: Release ビルドのアセンブリをソース行と対応付けて右に並べて表示（デバッグ停止中は逆アセンブルを表示）

![C++ のソースの右に Release のアセンブリを並べ、対応する行を色分けしている](docs/images/Assembly.png)

![デバッガーがブレーク命令で止まり、ソースの右に逆アセンブルを表示している](docs/images/Debugger.png)

### ワークスペースと内蔵ツール
- **エディターグループ分割**: タブのドラッグ＆ドロップによる並べ替え、グループ間移動、上下左右への画面分割
- **内蔵ターミナル**: ConPTY + `libvterm` によるターミナル。URL やファイルパス（`file.cpp:12` や `docs/file.md`）を `Ctrl+クリック` で開けます
- **Git 連携**: 変更一覧、差分表示、コミット、履歴グラフ（閲覧）、未プッシュのコミット一覧と push
- **全文検索・Markdown ビューワ・組み込みブラウザ**: プロジェクト横断検索、WebView2 によるスクロール連動の Markdown ビューワと組み込みブラウザ（Emscripten `.html` ターゲットの実行など）
- **プロジェクトテンプレート**: 同梱プリセット 3 種（コンソール、Win32 GUI、WebAssembly/Emscripten）と `{{name}}` 展開付きの自作テンプレート
- **日本語 / 英語 UI 切り替え**: メニュー（「≡」→「表示」→「表示言語を変更…」）から切り替え可能

### AI 連携・エージェント・プラグイン
- **内蔵 MCP サーバー (`PrestoIDE.exe --mcp`)**: Claude Code lock ファイルおよび名前付きパイプ経由で、選択範囲・診断・ファイル操作・`openDiff` 差分タブを提供
- **エージェントワークスペース**: タスクごとの `git worktree` と内蔵ターミナルを並列管理し、入力待ちバッジ表示、読み取り専用の差分比較、`--no-ff` マージ、Claude Code の会話の途中からの分岐に対応
- **別プロセスプラグイン SDK (`sdk/presto_plugin.h`)**: stdio JSON-RPC で動作し、エディタータブへ自分のウィンドウを埋め込み可能。同梱の **DSP スコープ** プラグイン（`sdk/presto_dsp.h`）を含む
- **同梱 Web プラグイン (JavaScript / TypeScript)**: `plugin.json` で言語・デバッガー・ターゲットを追加可能。`tsgo` LSP（JS / TS / JSX / TSX）、`js-debug` によるデバッグ、`package.json` のターゲット検出、`.astro` / `.vue` / `.svelte` の構文ハイライトに対応
- **Discord Rich Presence**: オフ / アプリ名のみ / プロジェクトとファイル名の 3 段階で表示設定可能

## インストール

[GitHub Releases](https://github.com/wheatBread1306/PrestoIDE/releases/latest) から `PrestoIDE-Setup-<バージョン>.exe` をダウンロードして実行します。自分でインストーラーを作る場合は、下の「ソースからのビルド」の手順で `dist/` に作成できます。

インストーラーはコード署名していないため、Windows SmartScreen の警告が出ることがあります。

- 管理者権限は不要で、`%LOCALAPPDATA%\Programs\wheatBread1306\PrestoIDE` にインストールされます（`PATH` は変更しません）。
- **CMake**、**Ninja**、**clangd**、**CodeLLDB**、**TypeScript**（`tsgo`）、**vscode-js-debug**、**ty**、**Ruff**、**debugpy** はインストーラーに同梱されています。
- **別途必要なもの**: C++ コンパイラ（**Visual Studio Build Tools** / MSVC）をインストールしてください。

## 主なショートカットキー

| キー | 動作 |
|---|---|
| `Ctrl+F9` / `Shift+F10` / `Shift+F9` | ビルド / 実行 / デバッグ |
| `F8` / `F7` / `Shift+F8` / `F9` / `Ctrl+F2` | 次の行 / 中へ入る / 外へ出る / 続行 / 停止 |
| `Alt+2` | アセンブリ（Release）を右に並べる（デバッグ停止中は逆アセンブル） |
| `Alt+F12` | ターミナル |
| `Ctrl+B` / `F10` | 定義へ移動 / ヘッダとソースの切り替え |
| `Shift+F6` / `Alt+F7` | 名前の変更 / 参照の検索 |
| `Ctrl+Shift+F` / `Ctrl+Alt+L` | 全文検索 / 整形 |
| `Alt+Enter` | 警告やエラーの修正候補 |
| `Alt+1` | ファイルツリー |
| `Ctrl+J` | ボトムパネルの開閉 |
| `Ctrl+S` | すべて保存 |

すべての機能は左上の「≡」メニューからも実行できます。

## コマンドライン (`probe`)

素早い確認や AI エージェント向けの CLI ツールです。

```text
probe errors <フォルダ>                         エラーと警告だけを短く返す
probe build  <フォルダ> [ターゲット]            プロジェクトまたはターゲットをビルド
probe run    <フォルダ> <ターゲット>            ターゲットを実行
probe asm    <フォルダ> <ソース>                対応付き Release アセンブリを生成
probe debug  <フォルダ> <ターゲット> <ソース:行> 指定行までデバッグ実行
```

> `--lang ja|en` で出力言語を切り替えられます。

## ソースからのビルド

必要な環境: Windows 10/11、**MSVC（Visual Studio Build Tools）**、PowerShell（`pwsh`）、およびインストーラー作成時は **NSIS**。

```powershell
pwsh -File scripts/fetch-tools.ps1      # CMake / Ninja / clangd / CodeLLDB / WebView2 SDK を取得
pwsh -File scripts/build.ps1            # build/ に Release ビルド
pwsh -File scripts/build.ps1 -Test .    # ctest を実行
pwsh -File scripts/package.ps1          # dist/ にインストーラーを作成（NSIS が必要）
```

## 構成

- `src/core`, `src/project`, `src/rpc` — 基本ユーティリティ、プロセス管理、CMake / ツールチェーン検出、JSON-RPC
- `src/lsp`, `src/dap`, `src/asm` — `clangd` 連携、`CodeLLDB` 連携、アセンブリ生成と行対応付け
- `src/terminal`, `src/mcp` — ConPTY + `libvterm` ターミナル、MCP サーバー
- `src/ui`, `src/editor`, `src/app` — Win32 UI 部品、Scintilla エディター、画面・各機能
- `src/probe` — コマンドライン版 `probe`
- `sdk/`, `samples/` — プラグイン SDK（`presto_plugin.h`, `presto_dsp.h`）と見本プラグイン
- `third_party/` — 同梱のコア依存ライブラリ

## サードパーティのライブラリとツール

`PrestoIDE` 本体に組み込まれるライブラリ:

| 名前 | バージョン | ライセンス |
|---|---|---|
| Scintilla | 5.7.0 | HPND 系 |
| Lexilla | 5.6.0 | HPND 系 |
| libvterm | 0.3.3 | MIT |
| md4c | 0.6.0 | MIT |
| Seti UI のフォント | `2d6c5e6` | MIT |
| WebView2 SDK | 1.0.4402.50 | BSD 系 |
| VST3 SDK（DSP Scope プラグイン） | 3.8.1 (build 84) | MIT |
| doctest（テストのみ） | 2.5.3 | MIT |

`scripts/fetch-tools.ps1` で取得し、インストーラーに同梱するツール:

| 名前 | バージョン | ライセンス |
|---|---|---|
| CMake | 4.5.1 | BSD-3-Clause |
| Ninja | 1.13.2 | Apache-2.0 |
| clangd | 23.1.0 | Apache-2.0（LLVM 例外付き） |
| CodeLLDB | 1.12.3 | MIT |
| TypeScript (`tsgo`) | 7.0.2 | Apache-2.0 |
| vscode-js-debug | 1.151.0 | MIT |
| ty | 1.4.0 | MIT |
| Ruff | 0.17.7 | MIT |
| debugpy | 1.8.22 | MIT |
| glslang | 16.7.0 | BSD-3-Clause ほか（`licenses/glslang.txt` を参照） |
| wgsl-analyzer | 2026-11-02 | MIT または Apache-2.0（`licenses/wgsl-analyzer.txt` を参照） |
| csharp-ls | 0.28.0 | MIT（`licenses/csharp-ls.txt` を参照） |
| netcoredbg | 3.2.0-1092 | MIT（`licenses/netcoredbg.txt` を参照） |

## ライセンス

[MIT License](LICENSE) © 2026 wheatBread1306
