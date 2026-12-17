; PrestoIDE のインストーラー。管理者権限を使わず、今のユーザーの中だけに入れる。PATH は変えない
; scripts/package.ps1 から /DVERSION /DBUILD /DTOOLS /DOUT を渡して作る
Unicode true
!include "MUI2.nsh"
!include "FileFunc.nsh"
!define NAME "PrestoIDE"
!define VENDOR "wheatBread1306"
!define UNINST "Software\Microsoft\Windows\CurrentVersion\Uninstall\${VENDOR}.${NAME}"

Name "${NAME}"
OutFile "${OUT}"
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\${VENDOR}\${NAME}"
SetCompressor /SOLID lzma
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
  File "${BUILD}\${NAME}.exe"
  File "${BUILD}\probe.exe"
  SetOutPath "$INSTDIR\tools\clangd"
  File /r "${TOOLS}\clangd\*"
  SetOutPath "$INSTDIR\tools\ninja"
  File /r "${TOOLS}\ninja\*"
  SetOutPath "$INSTDIR\tools\codelldb"
  File /r "${TOOLS}\codelldb\*"
  SetOutPath "$INSTDIR\tools\cmake"
  File /r /x html /x *.qch /x man /x cmake-gui.exe "${TOOLS}\cmake\*"
  SetOutPath "$INSTDIR\licenses"
  File "${BUILD}\licenses\*"
  SetOutPath "$INSTDIR\plugins"
  File /r "${BUILD}\plugins\*"
  SetOutPath "$INSTDIR"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  CreateShortcut "$SMPROGRAMS\${NAME}.lnk" "$INSTDIR\${NAME}.exe"
  WriteRegStr HKCU "${UNINST}" "DisplayName" "${NAME}"
  WriteRegStr HKCU "${UNINST}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST}" "Publisher" "${VENDOR}"
  WriteRegStr HKCU "${UNINST}" "DisplayIcon" "$INSTDIR\${NAME}.exe"
  WriteRegStr HKCU "${UNINST}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINST}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINST}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST}" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  WriteRegDWORD HKCU "${UNINST}" "EstimatedSize" $0
SectionEnd

Section /o "デスクトップにショートカットを作る" SecDesktop
  SetShellVarContext current
  CreateShortcut "$DESKTOP\${NAME}.lnk" "$INSTDIR\${NAME}.exe"
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  Call un.waitClosed
  !insertmacro RemoveFiles
  RMDir "$INSTDIR"
  RMDir "$LOCALAPPDATA\Programs\${VENDOR}"
  Delete "$SMPROGRAMS\${NAME}.lnk"
  Delete "$DESKTOP\${NAME}.lnk"
  DeleteRegKey HKCU "${UNINST}"
  ; 設定とビルド結果 ($LOCALAPPDATA\wheatBread1306\PrestoIDE) は残す
SectionEnd

Function .onInit
  ; 置き場所は固定。/D= で別の場所を渡されても使わない
  StrCpy $INSTDIR "$LOCALAPPDATA\Programs\${VENDOR}\${NAME}"
FunctionEnd
; アイコンが変わった版を入れたとき、Explorer とタスクバーが前の絵を使い続けないように知らせる
; (SHCNE_ASSOCCHANGED。システムの設定は変えない)
Function .onInstSuccess
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
FunctionEnd
Function un.onInit
  StrCpy $INSTDIR "$LOCALAPPDATA\Programs\${VENDOR}\${NAME}"
FunctionEnd
