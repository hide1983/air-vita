; AirVita for Windows: setup program (NSIS 3, Unicode)
; Built by build.ps1:  makensis /DVERSION=1.07 /DSTAGE=<folder> /DOUTFILE=<setup.exe> setup.nsi
; <folder> holds AirVitaAssistant.exe, AirVita.vpk, airvita_pad.bin, esptool\, LICENSE.txt
; Installs for the current user only (no administrator rights needed).

Unicode true
!include "MUI2.nsh"

!ifndef VERSION
  !define VERSION "1.07"
!endif
!ifndef STAGE
  !define STAGE "stage"
!endif
!ifndef OUTFILE
  !define OUTFILE "AirVita-${VERSION}-Windows-Setup.exe"
!endif

!define APPNAME "AirVita"
!define EXE "AirVitaAssistant.exe"
!define UNINSTKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\AirVita"

Name "${APPNAME} ${VERSION}"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\AirVita"
InstallDirRegKey HKCU "Software\AirVita" "InstallDir"
RequestExecutionLevel user
SetCompressor /SOLID lzma
BrandingText "AirVita ${VERSION} · github.com/hide1983/air-vita"

VIProductVersion "${VERSION}.0.0"
VIAddVersionKey /LANG=0 "ProductName" "AirVita"
VIAddVersionKey /LANG=0 "FileDescription" "AirVita ${VERSION} Setup"
VIAddVersionKey /LANG=0 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "LegalCopyright" "GPL-3.0"
VIAddVersionKey /LANG=0 "CompanyName" "hide1983"

!define MUI_ICON "AirVita.ico"
!define MUI_UNICON "AirVita.ico"
!define MUI_ABORTWARNING
!define MUI_LANGDLL_ALLLANGUAGES
!define MUI_FINISHPAGE_RUN "$INSTDIR\${EXE}"
!define MUI_FINISHPAGE_LINK "buymeacoffee.com/hide1983"
!define MUI_FINISHPAGE_LINK_LOCATION "https://buymeacoffee.com/hide1983"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${STAGE}\LICENSE.txt"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "French"
!insertmacro MUI_LANGUAGE "English"

LangString ShortcutName ${LANG_FRENCH} "Assistant AirVita"
LangString ShortcutName ${LANG_ENGLISH} "AirVita Assistant"
LangString StillRunning ${LANG_FRENCH} "L'assistant AirVita est ouvert : ferme-le, puis clique sur Réessayer."
LangString StillRunning ${LANG_ENGLISH} "The AirVita Assistant is open: close it, then click Retry."

Function .onInit
  !insertmacro MUI_LANGDLL_DISPLAY
FunctionEnd

Function un.onInit
  !insertmacro MUI_UNGETLANGUAGE
FunctionEnd

Section "AirVita" SecMain
  SectionIn RO
  SetOutPath "$INSTDIR"
  ; an open assistant keeps its .exe locked
retry:
  ClearErrors
  Delete "$INSTDIR\${EXE}"
  IfErrors 0 +3
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "$(StillRunning)" IDRETRY retry
    Abort
  RMDir /r "$INSTDIR\esptool"

  File "${STAGE}\${EXE}"
  File "${STAGE}\AirVita.vpk"
  File "${STAGE}\airvita_pad.bin"
  File "${STAGE}\LICENSE.txt"
  File "${STAGE}\README.txt"
  SetOutPath "$INSTDIR\esptool"
  File /r "${STAGE}\esptool\*.*"
  SetOutPath "$INSTDIR"

  CreateShortcut "$SMPROGRAMS\$(ShortcutName).lnk" "$INSTDIR\${EXE}"
  CreateShortcut "$DESKTOP\$(ShortcutName).lnk" "$INSTDIR\${EXE}"
  WriteUninstaller "$INSTDIR\Uninstall.exe"

  WriteRegStr HKCU "Software\AirVita" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTKEY}" "DisplayName" "AirVita ${VERSION}"
  WriteRegStr HKCU "${UNINSTKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTKEY}" "Publisher" "hide1983"
  WriteRegStr HKCU "${UNINSTKEY}" "URLInfoAbout" "https://github.com/hide1983/air-vita"
  WriteRegStr HKCU "${UNINSTKEY}" "DisplayIcon" "$INSTDIR\${EXE}"
  WriteRegStr HKCU "${UNINSTKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegDWORD HKCU "${UNINSTKEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTKEY}" "NoRepair" 1
SectionEnd

Section "Uninstall"
  Delete "$SMPROGRAMS\Assistant AirVita.lnk"
  Delete "$SMPROGRAMS\AirVita Assistant.lnk"
  Delete "$DESKTOP\Assistant AirVita.lnk"
  Delete "$DESKTOP\AirVita Assistant.lnk"
  Delete "$INSTDIR\${EXE}"
  Delete "$INSTDIR\AirVita.vpk"
  Delete "$INSTDIR\airvita_pad.bin"
  Delete "$INSTDIR\LICENSE.txt"
  Delete "$INSTDIR\README.txt"
  RMDir /r "$INSTDIR\esptool"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  ; the assistant's remembered fields (%APPDATA%\AirVita) and the Vita are left alone
  DeleteRegKey HKCU "${UNINSTKEY}"
  DeleteRegKey HKCU "Software\AirVita"
SectionEnd
