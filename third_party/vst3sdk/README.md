# VST3 SDK（DSP スコープの VST3 ホストと、テスト用プラグイン用）

- ライセンス: MIT（SDK 本体と下の 3 つのリポジトリの `LICENSE.txt` で確認。各フォルダーに `LICENSE.txt` を写してある）
- 版: steinbergmedia/vst3sdk のタグ `v3.8.1_build_84`（commit `3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96`）
- このタグが指すサブモジュールの commit から、GitHub のアーカイブ（`https://codeload.github.com/steinbergmedia/<repo>/zip/<commit>`）を取り、必要なファイルだけを写した。変更はしていない

| 写した先 | 取得元の repo と commit | zip の SHA-256 |
|---|---|---|
| `pluginterfaces/`（`base`、`gui`、`vst`、`test`。全部） | vst3_pluginterfaces `4f547e8e102b47de4a8b8aaf343c73b700786372` | `6c7ee5e567e9c84f22a5bd037bbd58e3dc922e985e4ab27b583e7dacaef51409` |
| `base/`（`source` の fobject、fstring、fbuffer、fdebug、fstreamer、updatehandler、timer、baseiids とヘッダー、`thread`） | vst3_base `fcf9da0bd27a16f7f03773a3a39822f28f5c8477` | `29301f89dac70b52da100c2724f1726da207f17f808333ebe23eff1919f0d4e7` |
| `public.sdk/`（下の範囲） | vst3_public_sdk `586dc5e6c8012c3e4b01c79389375cbe96bdb1da` | `374eec252b3879256f673bbd6ae8eb9c2776f9b2c1bc18b110a77e96e5650421` |
| （タグそのもの。LICENSE の確認だけに使った） | vst3sdk `3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96` | `e2fd5208213c9fedba3e6d38e34d9194bc9f4bba04cc15bd47692d4ddad4c850` |

## 写した範囲（約 1.2 MB、154 ファイル）

- `pluginterfaces/`: 68 ファイル、536 KB
- `base/`: 25 ファイル、321 KB
- `public.sdk/source/`: 61 ファイル、350 KB
  - `vst/hosting/`: `hostclasses`、`parameterchanges`、`pluginterfacesupport`（ホストが使う。IHostApplication、IPlugInterfaceSupport、IParameterChanges の実装）
  - `vst/utility/`: `stringconvert` ほか、ヘッダーだけのもの
  - `vst/`: `vstaudioeffect`、`vstcomponent`、`vstcomponentbase`、`vstbus`、`vsteditcontroller`、`vstparameters`、`vstinitiids`（テスト用プラグインを作るのに要る。ホストは `vstinitiids` だけ使う）
  - `main/`: `dllmain`、`pluginfactory`、`moduleinit`（テスト用プラグインの入口）
  - `common/`: `pluginview`、`memorystream`、`commoniids`、`commonstringconvert`、`threadchecker`

## 使い方

- CMake の `vst3sdk_base`（インターフェースと基底クラス）、`vst3sdk_host`（`dsp_scope.exe` に静的に入る）、`vst3sdk_plugin`（テスト用プラグイン `tests/dsp_fixtures/vst3_gain` だけ）。SDK 付属の CMake は使わない
- このフォルダーのソースだけ警告を切る（`/w`）。自作の部分は `/W4 /WX` のまま
- ホストに入れるのは、SDK のホスト用の `Module` や `PlugProvider` ではなく、自作の読み込み（`plugins/dsp-scope/vst3_processor.h`）。DLL を一時フォルダーへ写して読み、呼び出しを SEH で守るため
- 更新するときは、タグを決め、上の 3 つのサブモジュールの commit を引き直し、zip の SHA-256 とここの表を直す
