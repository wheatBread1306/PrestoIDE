# 同梱ツール (CMake / Ninja / clangd / CodeLLDB / WebView2 SDK / TypeScript 7 の tsc.exe / vscode-js-debug / ty / Ruff / debugpy / glslang / wgsl-analyzer / csharp-ls / netcoredbg / Delve / gopls / ZLS / DXC / JDT.LS / java-debug / NSIS) を公式配布元から版固定で取得し、SHA-256 を照合して tools/ に展開する。
# PATH やシステム設定は変えない。 pwsh -File scripts/fetch-tools.ps1
param([string]$Only = '')
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'
$root = Split-Path $PSScriptRoot; $tools = Join-Path $root 'tools'; $dl = Join-Path $tools '.download'
New-Item -ItemType Directory -Force $dl | Out-Null
$items = @(
  @{ name='cmake'; file='cmake-4.5.1-windows-x86_64.zip'; sha='bfe6eadb245dc8213e0d3feea316b520cb2aae92f5667ffd76059ba6b05c430c'; url='https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-windows-x86_64.zip' }
  @{ name='ninja'; file='ninja-win.zip'; sha='07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65'; url='https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip' }
  @{ name='clangd'; file='clangd-windows-23.1.0.zip'; sha='23412a240756a162e7b98a282f36aa2a23a88db5ce16a0cbc4fef7253768c810'; url='https://github.com/clangd/clangd/releases/download/23.1.0/clangd-windows-23.1.0.zip' }
  @{ name='codelldb'; file='codelldb-win32-x64.zip'; sha='a916e509308dac817732f63ca604a8b93ed29cd16f38a2fa9f0b64ed58e8f51a'; url='https://github.com/vadimcn/codelldb/releases/download/v1.12.3/codelldb-win32-x64.vsix' }
  @{ name='webview2'; file='microsoft.web.webview2.1.0.4402.50.zip'; sha='ce932a5fc2e49a050839434eec3d31f8ff0b7cb8e2ffcc79cb541b256f4b1f2b'; url='https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4402.50/microsoft.web.webview2.1.0.4402.50.nupkg' }
  @{ name='tsgo'; file='typescript-win32-x64-7.0.2.tgz'; sha='61fc4e141d2bc687db580e71bbfa63b9c209f0310645d82ca1b457eb3a24fd19'; url='https://registry.npmjs.org/@typescript/typescript-win32-x64/-/typescript-win32-x64-7.0.2.tgz' }
  @{ name='js-debug'; file='js-debug-dap-v1.151.0.tar.gz'; sha='e106f4b93e28240a6d02587709c9b243b866f0fa4a2db3fc44d6e7f69bef27d4'; url='https://github.com/microsoft/vscode-js-debug/releases/download/v1.151.0/js-debug-dap-v1.151.0.tar.gz' }
  @{ name='ty'; file='ty-x86_64-pc-windows-msvc-1.4.0.zip'; sha='978f7b9323fca20230151fd412d38a385222dc17c7c643552f6c8be4a583359f'; url='https://github.com/astral-sh/ty/releases/download/1.4.0/ty-x86_64-pc-windows-msvc.zip' }
  @{ name='ruff'; file='ruff-x86_64-pc-windows-msvc-0.17.7.zip'; sha='e19951c2aaa3df1a94259d2f56e02e3e7eeffa4d275c094b559d1adf9dd0d7a1'; url='https://github.com/astral-sh/ruff/releases/download/0.17.7/ruff-x86_64-pc-windows-msvc.zip' }
  @{ name='debugpy'; file='debugpy-1.8.22-py2.py3-none-any.whl'; sha='a9e9d3550e15ca479c59333e90845029190531f0cacfedab3b815a57bd913947'; url='https://files.pythonhosted.org/packages/56/3d/c7dc9f35bc9e22cdb53679f844bee40fd5cff871862f60595869a433400d/debugpy-1.8.22-py2.py3-none-any.whl' }
  @{ name='glslang'; file='glslang-16.7.0-windows-x86_64-release.zip'; sha='33ac52645145fe2f31f4d7bd451d9b5b8843a38d43efb8945aab49cc9fe28ae1'; url='https://github.com/KhronosGroup/glslang/releases/download/16.7.0/glslang-16.7.0-windows-x86_64-release.zip' }
  @{ name='wgsl-analyzer'; file='wgsl-analyzer-x86_64-pc-windows-msvc-2026-11-02.zip'; sha='95052fcac2b6448780ee6e1543cacfcc56e7e0817bcdb50b79c1a22c317fc2fb'; url='https://github.com/wgsl-analyzer/wgsl-analyzer/releases/download/2026-11-02/wgsl-analyzer-x86_64-pc-windows-msvc.zip' }
  @{ name='csharp-ls'; file='csharp-ls.0.28.0.nupkg'; sha='8f815e4f22674106a8244beba07e4b4b062e31528e404aa8489312effb8c0e0c'; url='https://api.nuget.org/v3-flatcontainer/csharp-ls/0.28.0/csharp-ls.0.28.0.nupkg' }
  @{ name='netcoredbg'; file='netcoredbg-win64-3.2.0-1092.zip'; sha='3c410a45fa502415203a94fcb88654af65bf8e3dac158a5527a722e7a6b9274a'; url='https://github.com/Samsung/netcoredbg/releases/download/3.2.0-1092/netcoredbg-win64.zip' }
  @{ name='delve'; file='dlv_1.28.0_windows_amd64.zip'; sha='d08e8555482175234a65e0f43a680045827037082cf3e5619e6e665d2120ed14'; url='https://github.com/go-delve/delve/releases/download/v1.28.0/dlv_1.28.0_windows_amd64.zip' }
  @{ name='zls'; file='zls-x86_64-windows-0.17.1.zip'; sha='4944ca5a49d77f9728ed3e30eb052e91e102daab4f70c8a2399e12fabe86533f'; url='https://github.com/zigtools/zls/releases/download/0.17.1/zls-x86_64-windows.zip' }
  @{ name='dxc'; file='dxc_2026_11_26.zip'; sha='c3a3a2ae487b80907671eb2b141749a875fe316f50de228d1bf20eb96374f113'; url='https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.10.2611/dxc_2026_11_26.zip' }
  @{ name='jdtls'; file='jdt-language-server-1.61.0-202609031315.tar.gz'; sha='338e7e73d61836651ba2453919a0d34fa763eb4e7c03342092309bffb8934c64'; url='https://download.eclipse.org/jdtls/milestones/1.61.0/jdt-language-server-1.61.0-202609031315.tar.gz' }  # 1.62 からは Java 25 が要る
  @{ name='java-debug'; as='com.microsoft.java.debug.plugin.jar'; file='com.microsoft.java.debug.plugin-0.53.1.jar'; sha='4f4778d452a6a0665536f43ce4e32403a24be6593336b80dc85a322912859e24'; url='https://repo1.maven.org/maven2/com/microsoft/java/com.microsoft.java.debug.plugin/0.53.1/com.microsoft.java.debug.plugin-0.53.1.jar' }
  # インストーラーを作るためだけに使う (同梱しない)。SHA-256 は SourceForge の公開値と Homebrew の makensis の定義の両方と一致
  @{ name='nsis'; file='nsis-3.13.zip'; sha='ba63dffc4410ee89193e1cb5a41989991bd77c61068da17e3156d136b7b0b3d8'; url='https://downloads.sourceforge.net/project/nsis/NSIS%203/3.13/nsis-3.13.zip' }
  @{ name='go'; file='go1.27.5.windows-amd64.zip'; sha='d32fac0b088b92c35df5c230fd5e8a71f3b68c5196c5c53dd349cbcb989e1847'; url='https://go.dev/dl/go1.27.5.windows-amd64.zip' }  # gopls を作るためだけに使う (同梱しない)
)
foreach ($i in $items) {
  if ($Only -and $i.name -ne $Only) { continue }
  $f = Join-Path $dl $i.file
  if (-not (Test-Path -LiteralPath $f)) { curl.exe -fL --retry 3 -sS -o $f $i.url; if ($LASTEXITCODE) { throw "download failed: $($i.name)" } }
  $h = (Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash.ToLower()
  if ($h -ne $i.sha) { throw "SHA-256 mismatch: $($i.file) $h" }
  $dst = Join-Path $tools $i.name
  if (Test-Path $dst) { Write-Host "$($i.name): exists"; continue }
  if ($i.as) { New-Item -ItemType Directory $dst | Out-Null; Copy-Item -LiteralPath $f (Join-Path $dst $i.as); Write-Host "$($i.name): ok"; continue }  # 展開せずに使う
  $tmp = "$dst.tmp"; if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
  New-Item -ItemType Directory $tmp | Out-Null
  & "$env:SystemRoot\System32\tar.exe" -xf $f -C $tmp
  if ($LASTEXITCODE) { throw "extract failed: $($i.name)" }
  $kids = @(Get-ChildItem $tmp)
  if ($kids.Count -eq 1 -and $kids[0].PSIsContainer) { Move-Item $kids[0].FullName $dst; Remove-Item $tmp } else { Move-Item $tmp $dst }
  Write-Host "$($i.name): ok"
}
# gopls は公式のビルド済みがないので、上の Go で版を固定してソースから作る (中身は Go のチェックサム データベース sum.golang.org で照合される)
$goplsVersion = 'v0.25.0'
if (-not $Only -or $Only -eq 'gopls') {
  $dst = Join-Path $tools 'gopls'
  if (Test-Path $dst) { Write-Host 'gopls: exists' }
  else {
    $go = Join-Path $tools 'go/bin/go.exe'
    if (-not (Test-Path $go)) { throw 'gopls を作るには Go が要ります: pwsh -File scripts/fetch-tools.ps1 -Only go' }
    $tmp = "$dst.tmp"; if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    $keep = @{}
    $vars = @{ GOROOT=(Join-Path $tools 'go'); GOBIN=$tmp; GOPATH=(Join-Path $dl 'gopath'); GOCACHE=(Join-Path $dl 'gocache'); GOENV='off'; GOTOOLCHAIN='local'
      GOFLAGS='-modcacherw'; GOPROXY='https://proxy.golang.org'; GOSUMDB='sum.golang.org'; GONOSUMDB=''; GONOSUMCHECK=''; GOPRIVATE=''; GOOS='windows'; GOARCH='amd64'; CGO_ENABLED='0' }
    foreach ($k in $vars.Keys) { $keep[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $vars[$k]) }
    try { & $go install -trimpath '-ldflags=-s -w' "golang.org/x/tools/gopls@$goplsVersion"; if ($LASTEXITCODE) { throw 'build failed: gopls' } }
    finally { foreach ($k in $keep.Keys) { [Environment]::SetEnvironmentVariable($k, $keep[$k]) } }
    Move-Item $tmp $dst
    Write-Host 'gopls: ok'
  }
}
