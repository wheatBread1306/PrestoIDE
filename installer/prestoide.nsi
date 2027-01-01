; PrestoIDE のインストーラー。管理者権限を使わず、今のユーザーの中だけに入れる。PATH は変えない
; scripts/package.ps1 から /DVERSION /DBUILD /DAPP /DTOOLS /DOUT を渡して作る (APP は、テスト用の窓口を外した PrestoIDE.exe のフォルダー)
Unicode true
!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"
!include "Sections.nsh"
!define NAME "PrestoIDE"
!define VENDOR "wheatBread1306"
; ID: インストール先、ショートカット、登録の名前。/DID=PrestoIDE-Test で、使っている PrestoIDE に触れずに試せる
!ifndef ID
  !define ID "${NAME}"
!endif
!define UNINST "Software\Microsoft\Windows\CurrentVersion\Uninstall\${VENDOR}.${ID}"

Name "${ID}"
OutFile "${OUT}"
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\${VENDOR}\${ID}"
; /DFAST: 動きを試すとき用。大きいが、すぐ作れる
!ifdef FAST
  SetCompressor zlib
!else
  SetCompressor /SOLID lzma
  SetCompressorDictSize 128  ; 既定の 8 より約 15MB 小さくなる。入れるときに、この分のメモリを使う
!endif
BrandingText "${NAME} ${VERSION}"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "${NAME}"
VIAddVersionKey "FileDescription" "${NAME} インストーラー"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "${VENDOR}"

!define MUI_ICON "..\res\prestoide.ico"
!define MUI_UNICON "..\res\prestoide.ico"
!define MUI_FINISHPAGE_RUN "$INSTDIR\${NAME}.exe"
!define MUI_FINISHPAGE_RUN_TEXT "${NAME} を起動する"
!define MUI_COMPONENTSPAGE_SMALLDESC  ; 説明を下に置いて、一覧を広くする
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "Japanese"

; 開いている間は exe を書き換えられない。勝手に終わらせず、閉じてもらう
!macro WaitClosed un
Function ${un}waitClosed
  again:
  IfFileExists "$INSTDIR\${NAME}.exe" 0 done
  ClearErrors
  FileOpen $0 "$INSTDIR\${NAME}.exe" a
  IfErrors busy
  FileClose $0
  Goto done
  busy:
  MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "${NAME} が開いています。保存して閉じてから「再試行」を押してください。" /SD IDCANCEL IDRETRY again
  SetErrorLevel 2
  Abort "${NAME} が開いているため中止しました"
  done:
FunctionEnd
!macroend
!insertmacro WaitClosed ""
!insertmacro WaitClosed "un."

; 自分が置いたものだけを消す
!macro RemoveFiles
  Delete "$INSTDIR\${NAME}.exe"
  Delete "$INSTDIR\probe.exe"
  Delete "$INSTDIR\uninstall.exe"
  RMDir /r "$INSTDIR\tools"
  RMDir /r "$INSTDIR\licenses"
  RMDir /r "$INSTDIR\plugins"
!macroend

Section "${NAME} 本体と道具" SecMain
  SectionIn RO
  SetShellVarContext current
  Call waitClosed
  !insertmacro RemoveFiles
  SetOverwrite on
  SetOutPath "$INSTDIR"
  File "${APP}\${NAME}.exe"
  File "${BUILD}\probe.exe"
  SetOutPath "$INSTDIR\tools\clangd"
  File /r /x clang_rt.* "${TOOLS}\clangd\*"  ; clang_rt はプログラムに組み込むもので、clangd は使わない
  SetOutPath "$INSTDIR\tools\ninja"
  File /r "${TOOLS}\ninja\*"
  SetOutPath "$INSTDIR\tools\codelldb"
  File /r "${TOOLS}\codelldb\*"
  SetOutPath "$INSTDIR\tools\cmake"
  File /r /x html /x *.qch /x man /x cmake-gui.exe "${TOOLS}\cmake\*"
  SetOutPath "$INSTDIR\licenses"
  File "${BUILD}\licenses\*"
  SetOutPath "$INSTDIR"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  CreateShortcut "$SMPROGRAMS\${ID}.lnk" "$INSTDIR\${NAME}.exe"
  WriteRegStr HKCU "${UNINST}" "DisplayName" "${ID}"
  WriteRegStr HKCU "${UNINST}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST}" "Publisher" "${VENDOR}"
  WriteRegStr HKCU "${UNINST}" "DisplayIcon" "$INSTDIR\${NAME}.exe"
  WriteRegStr HKCU "${UNINST}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINST}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINST}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST}" "NoRepair" 1
SectionEnd

; ---- 選べるプラグイン ----
; 前の版のファイルは SecMain がすべて消すので、選ばなかったものは残らない。
; build/plugins にあるのにここにないものがあれば、scripts/package.ps1 が止める
!macro Files dir
  SetOutPath "$INSTDIR\plugins\${dir}"
  File /r /x *.pdb "${BUILD}\plugins\${dir}\*"
!macroend
!macro Plugin dir title
  Section "${title}" Sec_${dir}
    !insertmacro Files "${dir}"
  SectionEnd
!macroend

SectionGroup "言語" GrpLanguages
  !insertmacro Plugin "python" "Python"
  !insertmacro Plugin "csharp" "C#"
  Section "Java / Kotlin" Sec_java  ; Kotlin のビルドは java プラグインの対象を使う
    !insertmacro Files "java"
    !insertmacro Files "kotlin"
  SectionEnd
  !insertmacro Plugin "go" "Go"
  !insertmacro Plugin "web" "JavaScript / TypeScript"
  !insertmacro Plugin "zig" "Zig"
SectionGroupEnd
SectionGroup "シェーダー" GrpShaders
  !insertmacro Plugin "hlsl" "HLSL"
  !insertmacro Plugin "wgsl" "WGSL"
  !insertmacro Plugin "glsl" "GLSL"
SectionGroupEnd
SectionGroup "音声と計測" GrpTools
  !insertmacro Plugin "dsp-scope" "DSP スコープ"
  !insertmacro Plugin "vtune" "Intel VTune との連携"
SectionGroupEnd

; 選択を覚えて、次に入れるときの初めの状態にする。覚えていないもの (初めて、0.8.0 以前から、後の版で増えたもの) は選んだ状態で出す
!macro EachPlugin do
  !insertmacro ${do} "python"
  !insertmacro ${do} "csharp"
  !insertmacro ${do} "java"
  !insertmacro ${do} "go"
  !insertmacro ${do} "web"
  !insertmacro ${do} "zig"
  !insertmacro ${do} "hlsl"
  !insertmacro ${do} "wgsl"
  !insertmacro ${do} "glsl"
  !insertmacro ${do} "dsp-scope"
  !insertmacro ${do} "vtune"
!macroend
!macro Remember dir
  SectionGetFlags ${Sec_${dir}} $0
  IntOp $0 $0 & ${SF_SELECTED}
  WriteRegDWORD HKCU "${UNINST}" "Plugin.${dir}" $0
!macroend
!macro Restore dir
  ClearErrors
  ReadRegDWORD $0 HKCU "${UNINST}" "Plugin.${dir}"
  ${IfNot} ${Errors}
  ${AndIf} $0 = 0
    !insertmacro UnselectSection ${Sec_${dir}}
  ${EndIf}
!macroend

Section "-仕上げ"
  !insertmacro EachPlugin Remember
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  WriteRegDWORD HKCU "${UNINST}" "EstimatedSize" $0
SectionEnd

Section /o "デスクトップにショートカットを作る" SecDesktop
  SetShellVarContext current
  CreateShortcut "$DESKTOP\${ID}.lnk" "$INSTDIR\${NAME}.exe"
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  Call un.waitClosed
  !insertmacro RemoveFiles
  RMDir "$INSTDIR"
  RMDir "$LOCALAPPDATA\Programs\${VENDOR}"
  Delete "$SMPROGRAMS\${ID}.lnk"
  Delete "$DESKTOP\${ID}.lnk"
  DeleteRegKey HKCU "${UNINST}"
  ; 設定とビルド結果 ($LOCALAPPDATA\wheatBread1306\PrestoIDE) は残す
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} "エディター本体と、C / C++ の道具 (CMake、Ninja、clangd、CodeLLDB)"
  !insertmacro MUI_DESCRIPTION_TEXT ${GrpLanguages} "使う言語だけを選べます。後から変えるときは、このインストーラーをもう一度実行してください"
  !insertmacro MUI_DESCRIPTION_TEXT ${GrpShaders} "シェーダーの色分けとエラー表示"
  !insertmacro MUI_DESCRIPTION_TEXT ${GrpTools} "音声処理の測定と、プログラムの計測"
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Function .onInit
  ; 置き場所は固定。/D= で別の場所を渡されても使わない
  StrCpy $INSTDIR "$LOCALAPPDATA\Programs\${VENDOR}\${ID}"
  !insertmacro EachPlugin Restore
FunctionEnd
; アイコンが変わった版を入れたとき、Explorer とタスクバーが前の絵を使い続けないように知らせる
; (SHCNE_ASSOCCHANGED。システムの設定は変えない)
Function .onInstSuccess
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
FunctionEnd
Function un.onInit
  StrCpy $INSTDIR "$LOCALAPPDATA\Programs\${VENDOR}\${ID}"
FunctionEnd
