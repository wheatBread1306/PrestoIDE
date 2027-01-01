# インストーラーを作る: dist/PrestoIDE-Setup-<版>.exe
#   pwsh -File scripts/package.ps1 [-Dir build] [-NoTest] [-Nsis makensis.exe]     版は res/prestoide.rc の FileVersion
# 配る PrestoIDE.exe は、テスト用の窓口を外して別のフォルダー (<Dir>-pkg) で作る。<Dir> は窓口ありのまま残る
param([string]$Dir = 'build', [switch]$NoTest, [string]$Nsis = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$build = Join-Path $root $Dir; $tools = Join-Path $root 'tools'; $dist = Join-Path $root 'dist'
# tools/ は Git に入らないので、worktree では本体のものを使う (build.ps1 と同じ)
if (-not (Test-Path (Join-Path $tools 'cmake'))) {
  $common = git -C $root rev-parse --path-format=absolute --git-common-dir
  $tools = Join-Path (Split-Path $common) 'tools'
}
# -Nsis を指定したら、それだけを使う (GitHub のリリースは、版を固定した tools/nsis を指定する)
if ($Nsis) { if (-not (Test-Path -LiteralPath $Nsis)) { throw "NSIS がありません: $Nsis" } }
else {
  $Nsis = @((Join-Path $tools 'nsis\makensis.exe'), "${env:ProgramFiles(x86)}\NSIS\makensis.exe", "$env:ProgramFiles\NSIS\makensis.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
  if (-not $Nsis) { throw 'NSIS (makensis.exe) が見つかりません' }
}
Write-Host "NSIS $(& $Nsis /VERSION): $Nsis"
if ((Get-Content -Raw (Join-Path $root 'res/prestoide.rc')) -notmatch '"FileVersion", "([\d.]+)"') { throw '版が読めません' }
$version = $Matches[1]
# -NoTest: ビルドだけ (GitHub のリリース用。テストは手元で流す)
$t = if ($NoTest) { @() } else { @('-Test', '.', '-Retry', '2') }
& pwsh -NoProfile -File (Join-Path $PSScriptRoot 'build.ps1') -Dir $Dir @t
if ($LASTEXITCODE) { throw 'ビルドかテストに失敗しました' }
$app = "$build-pkg"
& pwsh -NoProfile -File (Join-Path $PSScriptRoot 'build.ps1') -Dir "$Dir-pkg" -Target PrestoIDE -TestHooks OFF
if ($LASTEXITCODE) { throw '配る PrestoIDE.exe のビルドに失敗しました' }
$lic = Join-Path $build 'licenses'; New-Item -ItemType Directory -Force $lic, $dist | Out-Null
foreach ($p in @(@('scintilla','License.txt'), @('lexilla','License.txt'), @('libvterm','LICENSE'), @('md4c','LICENSE.md'), @('seti','LICENSE.md'), @('vst3sdk','public.sdk/LICENSE.txt'))) {
  Copy-Item (Join-Path $root "third_party/$($p[0])/$($p[1])") (Join-Path $lic "$($p[0]).txt") -Force
}
Copy-Item (Join-Path $tools 'webview2/LICENSE.txt') (Join-Path $lic 'webview2.txt') -Force
Copy-Item (Join-Path $tools 'clangd/LICENSE.TXT') (Join-Path $lic 'llvm (clangd, lldb).txt') -Force
$dspPlugin = Join-Path $build 'plugins/dsp-scope'
New-Item -ItemType Directory -Force (Join-Path $dspPlugin 'bin'), (Join-Path $dspPlugin 'sdk') | Out-Null
Copy-Item (Join-Path $build 'dsp_scope.exe') (Join-Path $dspPlugin 'bin/plugin-dsp-scope.exe') -Force
Copy-Item (Join-Path $root 'plugins/dsp-scope/plugin.json') (Join-Path $dspPlugin 'plugin.json') -Force
Copy-Item (Join-Path $root 'sdk/presto_dsp.h') (Join-Path $dspPlugin 'sdk/presto_dsp.h') -Force
# 同梱プラグイン web: plugins/web に、TypeScript 7 の tsc.exe (言語サーバー) と vscode-js-debug (デバッガー) を足す
$webPlugin = Join-Path $build 'plugins/web'
if (Test-Path $webPlugin) { Remove-Item -Recurse -Force $webPlugin }
New-Item -ItemType Directory -Force (Join-Path $webPlugin 'tsgo/lib') | Out-Null
Copy-Item (Join-Path $root 'plugins/web/*') $webPlugin -Recurse -Force -Exclude CMakeLists.txt, *.cpp
New-Item -ItemType Directory -Force (Join-Path $webPlugin 'bin') | Out-Null
Copy-Item (Join-Path $build 'node-launch.exe') (Join-Path $webPlugin 'bin/node-launch.exe') -Force
Copy-Item (Join-Path $tools 'tsgo/lib/*') (Join-Path $webPlugin 'tsgo/lib') -Force
Copy-Item (Join-Path $tools 'tsgo/LICENSE'), (Join-Path $tools 'tsgo/NOTICE.txt') (Join-Path $webPlugin 'tsgo') -Force
Copy-Item (Join-Path $tools 'js-debug') (Join-Path $webPlugin 'js-debug') -Recurse -Force
Copy-Item (Join-Path $tools 'tsgo/LICENSE') (Join-Path $lic 'typescript.txt') -Force
Copy-Item (Join-Path $tools 'js-debug/LICENSE') (Join-Path $lic 'vscode-js-debug.txt') -Force
# 同梱プラグイン python: ty (言語サーバー)、Ruff (実行の対象 ruff check / ruff format)、debugpy (デバッガー。python-launch.exe が見つけた Python で動く)
$pyPlugin = Join-Path $build 'plugins/python'
if (Test-Path $pyPlugin) { Remove-Item -Recurse -Force $pyPlugin }
New-Item -ItemType Directory -Force (Join-Path $pyPlugin 'bin') | Out-Null
Get-ChildItem (Join-Path $root 'plugins/python') | Where-Object { $_.Name -notin 'licenses', 'CMakeLists.txt' -and $_.Extension -ne '.cpp' } | Copy-Item -Destination $pyPlugin -Recurse -Force
Copy-Item (Join-Path $build 'python-launch.exe') (Join-Path $pyPlugin 'bin/python-launch.exe') -Force
Copy-Item (Join-Path $tools 'ty/ty.exe'), (Join-Path $tools 'ruff/ruff.exe') (Join-Path $pyPlugin 'bin') -Force
Copy-Item (Join-Path $tools 'debugpy') (Join-Path $pyPlugin 'lib') -Recurse -Force
Copy-Item (Join-Path $root 'plugins/python/licenses/ty.txt') (Join-Path $lic 'ty.txt') -Force
Copy-Item (Join-Path $root 'plugins/python/licenses/ruff.txt') (Join-Path $lic 'ruff.txt') -Force
Copy-Item (Join-Path $tools 'debugpy/debugpy-1.8.22.dist-info/licenses/LICENSE') (Join-Path $lic 'debugpy.txt') -Force
Copy-Item (Join-Path $tools 'debugpy/debugpy/ThirdPartyNotices.txt') (Join-Path $lic 'debugpy-ThirdPartyNotices.txt') -Force
# 同梱プラグイン glsl: glsl-check.exe (言語サーバー) と glslang
$glslPlugin = Join-Path $build 'plugins/glsl'
if (Test-Path $glslPlugin) { Remove-Item -Recurse -Force $glslPlugin }
New-Item -ItemType Directory -Force (Join-Path $glslPlugin 'bin') | Out-Null
Copy-Item (Join-Path $root 'plugins/glsl/plugin.json') $glslPlugin -Force
Copy-Item (Join-Path $root 'plugins/glsl/preview') $glslPlugin -Recurse -Force
Copy-Item (Join-Path $root 'sdk/preview/shader_player.*') (Join-Path $glslPlugin 'preview') -Force
Copy-Item (Join-Path $build 'glsl-check.exe') (Join-Path $glslPlugin 'bin') -Force
Copy-Item (Join-Path $tools 'glslang/bin/glslang.exe') (Join-Path $glslPlugin 'bin') -Force
Copy-Item (Join-Path $root 'plugins/glsl/licenses/glslang.txt') (Join-Path $lic 'glslang.txt') -Force
# 同梱プラグイン wgsl: wgsl-analyzer (言語サーバー。診断は naga の検査を含む)
$wgslPlugin = Join-Path $build 'plugins/wgsl'
if (Test-Path $wgslPlugin) { Remove-Item -Recurse -Force $wgslPlugin }
New-Item -ItemType Directory -Force (Join-Path $wgslPlugin 'bin') | Out-Null
Get-ChildItem (Join-Path $root 'plugins/wgsl') | Where-Object Name -ne 'licenses' | Copy-Item -Destination $wgslPlugin -Recurse -Force
Copy-Item (Join-Path $root 'sdk/preview/shader_player.*') (Join-Path $wgslPlugin 'preview') -Force
Copy-Item (Join-Path $tools 'wgsl-analyzer/wgsl-analyzer.exe') (Join-Path $wgslPlugin 'bin') -Force
Copy-Item (Join-Path $root 'plugins/wgsl/licenses/wgsl-analyzer.txt') (Join-Path $lic 'wgsl-analyzer.txt') -Force
# 同梱プラグイン csharp: csharp-ls (言語サーバー)、netcoredbg (デバッガー)、csharp-launch.exe (.NET を探して起動)、csharp-targets.exe (実行の対象)
$csPlugin = Join-Path $build 'plugins/csharp'
if (Test-Path $csPlugin) { Remove-Item -Recurse -Force $csPlugin }
New-Item -ItemType Directory -Force (Join-Path $csPlugin 'bin') | Out-Null
Copy-Item (Join-Path $root 'plugins/csharp/plugin.json') $csPlugin -Force
Copy-Item (Join-Path $build 'csharp-launch.exe'), (Join-Path $build 'csharp-targets.exe') (Join-Path $csPlugin 'bin') -Force
Copy-Item (Join-Path $tools 'csharp-ls/tools/net10.0/any') (Join-Path $csPlugin 'bin/csharp-ls') -Recurse -Force
Copy-Item (Join-Path $tools 'netcoredbg') (Join-Path $csPlugin 'bin/netcoredbg') -Recurse -Force
Copy-Item (Join-Path $root 'plugins/csharp/licenses/csharp-ls.txt') (Join-Path $lic 'csharp-ls.txt') -Force
Copy-Item (Join-Path $root 'plugins/csharp/licenses/netcoredbg.txt') (Join-Path $lic 'netcoredbg.txt') -Force
# 同梱プラグイン go: gopls (言語サーバー)、dlv (デバッガー)、go-launch.exe (Go を探して起動)、go-targets.exe (実行の対象)
$goPlugin = Join-Path $build 'plugins/go'
if (Test-Path $goPlugin) { Remove-Item -Recurse -Force $goPlugin }
New-Item -ItemType Directory -Force (Join-Path $goPlugin 'bin') | Out-Null
Copy-Item (Join-Path $root 'plugins/go/plugin.json') $goPlugin -Force
Copy-Item (Join-Path $build 'go-launch.exe'), (Join-Path $build 'go-targets.exe'), (Join-Path $tools 'gopls/gopls.exe'), (Join-Path $tools 'delve/dlv.exe') (Join-Path $goPlugin 'bin') -Force
Copy-Item (Join-Path $root 'plugins/go/licenses/gopls.txt'), (Join-Path $root 'plugins/go/licenses/delve.txt') $lic -Force
# 同梱プラグイン zig: zls (言語サーバー)、zig-launch.exe (Zig を探して起動)、zig-targets.exe (実行の対象)。デバッガーは本体の tools/codelldb を使う
$zigPlugin = Join-Path $build 'plugins/zig'
if (Test-Path $zigPlugin) { Remove-Item -Recurse -Force $zigPlugin }
New-Item -ItemType Directory -Force (Join-Path $zigPlugin 'bin') | Out-Null
Copy-Item (Join-Path $root 'plugins/zig/plugin.json') $zigPlugin -Force
Copy-Item (Join-Path $build 'zig-launch.exe'), (Join-Path $build 'zig-targets.exe'), (Join-Path $tools 'zls/zls.exe') (Join-Path $zigPlugin 'bin') -Force
Copy-Item (Join-Path $root 'plugins/zig/licenses/zls.txt') $lic -Force
# 同梱プラグイン hlsl: hlsl-check.exe (言語サーバー) と、それが動かす DXC。dxil.dll は署名のためのもので、検査には要らないので入れない
$hlslPlugin = Join-Path $build 'plugins/hlsl'
if (Test-Path $hlslPlugin) { Remove-Item -Recurse -Force $hlslPlugin }
New-Item -ItemType Directory -Force (Join-Path $hlslPlugin 'bin') | Out-Null
Copy-Item (Join-Path $root 'plugins/hlsl/plugin.json') $hlslPlugin -Force
Copy-Item (Join-Path $build 'hlsl-check.exe'), (Join-Path $tools 'dxc/bin/x64/dxc.exe'), (Join-Path $tools 'dxc/bin/x64/dxcompiler.dll') (Join-Path $hlslPlugin 'bin') -Force
Copy-Item (Join-Path $root 'plugins/hlsl/licenses/dxc.txt') $lic -Force
# 同梱プラグイン java: JDT.LS (言語サーバー)、java-debug (JDT.LS の中で動くデバッガー)、java-bridge.exe (両方を IDE につなぐ)、java-launch.exe、java-targets.exe。JDK は同梱しない
$javaPlugin = Join-Path $build 'plugins/java'
if (Test-Path $javaPlugin) { Remove-Item -Recurse -Force $javaPlugin }
New-Item -ItemType Directory -Force (Join-Path $javaPlugin 'bin'), (Join-Path $javaPlugin 'jdtls') | Out-Null
Copy-Item (Join-Path $root 'plugins/java/plugin.json'), (Join-Path $root 'plugins/java/presto.gradle') $javaPlugin -Force
Copy-Item (Join-Path $build 'java-bridge.exe'), (Join-Path $build 'java-launch.exe'), (Join-Path $build 'java-targets.exe') (Join-Path $javaPlugin 'bin') -Force
Copy-Item (Join-Path $tools 'jdtls/plugins'), (Join-Path $tools 'jdtls/config_win') (Join-Path $javaPlugin 'jdtls') -Recurse -Force
Copy-Item (Join-Path $tools 'java-debug') $javaPlugin -Recurse -Force
Copy-Item (Join-Path $root 'plugins/java/licenses/jdtls.txt'), (Join-Path $root 'plugins/java/licenses/java-debug.txt') $lic -Force
# 同梱プラグイン kotlin: 構文の色分けだけ (ビルドは java プラグインの Gradle の対象を使う)
$kotlinPlugin = Join-Path $build 'plugins/kotlin'
if (Test-Path $kotlinPlugin) { Remove-Item -Recurse -Force $kotlinPlugin }
New-Item -ItemType Directory -Force $kotlinPlugin | Out-Null
Copy-Item (Join-Path $root 'plugins/kotlin/plugin.json') $kotlinPlugin -Force
# 同梱プラグイン vtune: presto-vtune.exe (Intel VTune Profiler は同梱しない。インストール済みのものを探して使う)
$vtunePlugin = Join-Path $build 'plugins/vtune'
if (Test-Path $vtunePlugin) { Remove-Item -Recurse -Force $vtunePlugin }
New-Item -ItemType Directory -Force (Join-Path $vtunePlugin 'bin') | Out-Null
Copy-Item (Join-Path $root 'plugins/vtune/plugin.json') $vtunePlugin -Force
Copy-Item (Join-Path $build 'presto-vtune.exe') (Join-Path $vtunePlugin 'bin') -Force
Copy-Item (Join-Path $root 'plugins/vtune/web') $vtunePlugin -Recurse -Force
Copy-Item (Join-Path $root 'plugins/vtune/licenses/htm.txt') (Join-Path $lic 'htm.txt') -Force
Copy-Item (Join-Path $root 'plugins/vtune/licenses/preact.txt') (Join-Path $lic 'preact.txt') -Force
# インストーラーの項目に入れ忘れたプラグインがあれば止める (足したら、installer/prestoide.nsi の Section と EachPlugin に書く)
$nsi = Get-Content -Raw (Join-Path $root 'installer/prestoide.nsi')
foreach ($p in (Get-ChildItem (Join-Path $build 'plugins') -Directory).Name) {
  if ($nsi -notmatch "!insertmacro (Plugin|Files) `"$([regex]::Escape($p))`"") { throw "installer/prestoide.nsi に $p の項目がありません" }
}
$out = Join-Path $dist "PrestoIDE-Setup-$version.exe"
& $Nsis /V2 /INPUTCHARSET UTF8 "/DVERSION=$version" "/DBUILD=$build" "/DAPP=$app" "/DTOOLS=$tools" "/DOUT=$out" (Join-Path $root 'installer/prestoide.nsi')
if ($LASTEXITCODE) { throw 'インストーラーを作れませんでした' }
Get-Item $out | Select-Object FullName, @{n='MB';e={[math]::Round($_.Length/1MB)}} | Format-List
