# 開発用ビルド。同梱の CMake / Ninja と、検出した MSVC を使う (PATH は変えない)
#   pwsh -File scripts/build.ps1 [-Config Release|Debug] [-Dir build] [-Target 名前] [-Test 正規表現] [-TestHooks ON|OFF]
# -TestHooks: GUI の確認が使うテスト用の窓口。いつも値を渡すので、前に OFF にしたフォルダーでも ON に戻る
param([string]$Config = 'Release', [string]$Dir = 'build', [string]$Target = '', [string]$Test = '', [int]$Retry = 1, [ValidateSet('ON', 'OFF')][string]$TestHooks = 'ON')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
# tools/ は Git に入らないので、worktree では本体のものを使う
$tools = Join-Path $root 'tools'
if (-not (Test-Path (Join-Path $tools 'cmake'))) {
  $common = git -C $root rev-parse --path-format=absolute --git-common-dir
  $tools = Join-Path (Split-Path $common) 'tools'
}
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'MSVC が見つかりません' }
$env:PATH = "$(Split-Path $vswhere);$env:PATH"
$env:VSLANG = '1033'
cmd /s /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
  if ($_ -match '^([^=]+)=(.*)$') { Set-Item -LiteralPath "env:$($Matches[1])" -Value $Matches[2] }
}
$env:PATH = "$tools\cmake\bin;$tools\ninja;$env:PATH"
$out = Join-Path $root $Dir
cmake -S $root -B $out -G Ninja "-DCMAKE_BUILD_TYPE=$Config" "-DPRESTO_TEST_HOOKS=$TestHooks" | Select-Object -Last 3
if ($LASTEXITCODE) { exit 1 }
$a = @('--build', $out); if ($Target) { $a += @('--target') + $Target.Split(',') }
cmake @a
if ($LASTEXITCODE) { exit 1 }
# -Retry 2 で、落ちたテストを 1 回だけ流し直す (インストーラーを作るとき。ビルド直後は PC が重く、時間で区切る確認が揺れる)
if ($Test) { ctest --test-dir $out -R $Test --output-on-failure --timeout 300 --repeat "until-pass:$Retry"; exit $LASTEXITCODE }
