Unicode true
!include "MUI2.nsh"
!include "x64.nsh"
!include "WinVer.nsh"

Name "Quesail"
OutFile "${OUTPUT_FILE}"
InstallDir "$LOCALAPPDATA\Programs\Quesail"
InstallDirRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "InstallLocation"
RequestExecutionLevel user
ManifestSupportedOS all
SetCompressor /SOLID lzma
!define MUI_ICON "${ICON_FILE}"
!define MUI_UNICON "${ICON_FILE}"

!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "SimpChinese"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "Quesail requires 64-bit Windows." /SD IDOK
    Abort
  ${EndIf}
!if "${WINDOWS_EDITION}" == "8"
  ${IfNot} ${AtLeastWin8}
!else if "${WINDOWS_EDITION}" == "10"
  ${IfNot} ${AtLeastBuild} 17763
!else if "${WINDOWS_EDITION}" == "11"
  ${IfNot} ${AtLeastWin11}
!else
  ${IfNot} ${AtLeastWin7}
!endif
    MessageBox MB_ICONSTOP "Use the Quesail package for this version of Windows." /SD IDOK
    Abort
  ${EndIf}
FunctionEnd

Section "Quesail"
  SetShellVarContext current
  SetOutPath "$INSTDIR\application"
  File /r "${PAYLOAD_DIR}\*"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateShortcut "$SMPROGRAMS\Quesail.lnk" "$INSTDIR\application\quesail.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "DisplayName" "Quesail"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "DisplayVersion" "${APP_VERSION}"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "DisplayIcon" "$INSTDIR\application\quesail.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "UninstallString" '$\"$INSTDIR\Uninstall.exe$\"'
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  Delete "$SMPROGRAMS\Quesail.lnk"
  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail"
  RMDir /r "$INSTDIR\application"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
