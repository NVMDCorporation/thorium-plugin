; Built by package.sh with NAME, MAKER, VERSION, HOST, BUNDLE, BINARY, OUT and,
; for the other versions, PREMIERE, LIGHTROOM or CAPTUREONE.
Unicode true
SetCompressor /SOLID lzma
!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"
!include "FileFunc.nsh"
Name "${NAME}"
OutFile "${OUT}"
RequestExecutionLevel admin
ManifestDPIAware true
BrandingText "${MAKER}"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "${NAME}"
VIAddVersionKey "CompanyName" "${MAKER}"
VIAddVersionKey "FileDescription" "${NAME} Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "${MAKER}, MPL 2.0"
!ifdef LIGHTROOM | CAPTUREONE
  !define PHOTO
  !define OLD "$PROGRAMFILES64\${NAME} for Photos"     ; 0.2.16 had one app for both
!endif
!ifdef PREMIERE
  !define KEY "${NAME} for Premiere"
  !define FIND "Start Premiere Pro and look for ${NAME} in Effects, Video Effects, ${MAKER}."
!else ifdef LIGHTROOM
  !define KEY "${NAME} for Lightroom"
  !define FIND "Start Lightroom Classic, right-click a photo and choose Edit In, ${NAME}."
  !define USER "${NAME}"
!else ifdef CAPTUREONE
  !define KEY "${NAME} for Capture One"
  !define FIND "In Capture One, right-click a photo and choose Edit With, ${NAME}."
  !define USER "${NAME}"
!else
  !define KEY "${NAME}"
  !define FIND "Start DaVinci Resolve and look for ${NAME} in Effects, OpenFX."
!endif
!ifndef USER
  !define USER "${HOST}"
!endif
!define UNINST "Software\Microsoft\Windows\CurrentVersion\Uninstall\${KEY}"
!define MUI_WELCOMEPAGE_TEXT "This installs ${NAME} for ${HOST}.$\r$\n$\r$\nClose ${HOST} first, then click Install.$\r$\n$\r$\nLens names only say what a look is matched to. ${NAME} is not affiliated with or endorsed by the lens makers."
!define MUI_FINISHPAGE_TEXT "${FIND}"
!define ART "${__FILEDIR__}/../art"
!define MUI_ICON "${ART}/icon.ico"
!define MUI_UNICON "${ART}/icon.ico"
!define MUI_WELCOMEFINISHPAGE_BITMAP "${ART}/welcome.bmp"
; dark, with the orange of the icon for what matters
!define BACK "0D0B12"
!define FRONT "ECE8F2"
!define ACCENT "F07A26"
!define MUI_BGCOLOR "${BACK}"
!define MUI_TEXTCOLOR "${FRONT}"
!define MUI_INSTFILESPAGE_COLORS "${ACCENT} ${BACK}"
!define MUI_INSTFILESPAGE_PROGRESSBAR "colored"
!define MUI_CUSTOMFUNCTION_GUIINIT DarkWindow
!define MUI_CUSTOMFUNCTION_UNGUIINIT un.DarkWindow
!define MUI_PAGE_CUSTOMFUNCTION_SHOW AccentTitle
!insertmacro MUI_PAGE_WELCOME
!define MUI_PAGE_CUSTOMFUNCTION_SHOW DarkPage
!insertmacro MUI_PAGE_INSTFILES
!define MUI_PAGE_CUSTOMFUNCTION_SHOW AccentFinish
!insertmacro MUI_PAGE_FINISH
!define MUI_PAGE_CUSTOMFUNCTION_SHOW un.DarkPage
!insertmacro MUI_UNPAGE_CONFIRM
!define MUI_PAGE_CUSTOMFUNCTION_SHOW un.DarkPage
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; Windows 10 and later draw a control dark when asked by this name. Older ones
; do not know it and leave the control as it is.
!macro DarkControl PARENT ID
  GetDlgItem $0 ${PARENT} ${ID}
  ${If} $0 <> 0
    SetCtlColors $0 "${FRONT}" "${BACK}"
    System::Call 'uxtheme::SetWindowTheme(p r0, w "DarkMode_Explorer", p 0)'
  ${EndIf}
!macroend
!macro HidePart ID
  GetDlgItem $0 $HWNDPARENT ${ID}
  ShowWindow $0 ${SW_HIDE}
!macroend
; the light lines above the buttons and under the header, and the picture in it
!macro HideParts
  !insertmacro HidePart 1035
  !insertmacro HidePart 1036
  !insertmacro HidePart 1039
  !insertmacro HidePart 1045
!macroend
!macro DarkFunctions UN
Function ${UN}DarkWindow
  System::Call 'uxtheme::#135(i 2)'                         ; dark menus and boxes
  System::Call 'uxtheme::#133(p $HWNDPARENT, i 1)'
  System::Call 'dwmapi::DwmSetWindowAttribute(p $HWNDPARENT, i 20, *i 1, i 4)'      ; dark title bar
  SetCtlColors $HWNDPARENT "${FRONT}" "${BACK}"
  !insertmacro DarkControl $HWNDPARENT 1
  !insertmacro DarkControl $HWNDPARENT 2
  !insertmacro DarkControl $HWNDPARENT 3
  !insertmacro DarkControl $HWNDPARENT 1028
  !insertmacro DarkControl $HWNDPARENT 1256
  GetDlgItem $0 $HWNDPARENT 1037
  SetCtlColors $0 "${ACCENT}" "${BACK}"
FunctionEnd
Function ${UN}DarkPage
  !insertmacro HideParts
  FindWindow $1 "#32770" "" $HWNDPARENT
  SetCtlColors $1 "${FRONT}" "${BACK}"
  !insertmacro DarkControl $1 1000
  !insertmacro DarkControl $1 1006
  !insertmacro DarkControl $1 1016
  !insertmacro DarkControl $1 1027
  !insertmacro DarkControl $1 1029
  GetDlgItem $0 $1 1004
  ${If} $0 <> 0
    System::Call 'uxtheme::SetWindowTheme(p r0, w " ", w " ")'       ; the themed bar ignores its color
    SendMessage $0 0x409 0 0x267AF0                                    ; bar, as blue green red
    SendMessage $0 0x2001 0 0x2C2026                                   ; behind it
  ${EndIf}
FunctionEnd
!macroend
!insertmacro DarkFunctions ""
!insertmacro DarkFunctions "un."
Function AccentTitle
  !insertmacro HideParts
  SetCtlColors $mui.WelcomePage.Title "${ACCENT}" "${BACK}"
FunctionEnd
Function AccentFinish
  !insertmacro HideParts
  SetCtlColors $mui.FinishPage.Title "${ACCENT}" "${BACK}"
FunctionEnd

!macro FreeToReplace
  ; a plugin that is in use cannot be replaced
  retry:
  IfFileExists "$INSTDIR\${BINARY}" 0 free
  ClearErrors
  FileOpen $0 "$INSTDIR\${BINARY}" a
  IfErrors 0 closeit
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Please close ${USER}, then click Retry." /SD IDCANCEL IDRETRY retry
    Abort
  closeit:
  FileClose $0
  free:
!macroend

!macro FindFolder
  !ifdef PREMIERE
    ; every Adobe video app shares one folder, and Premiere notes where it is
    StrCpy $INSTDIR ""
    StrCpy $0 0
    ${Do}
      EnumRegKey $1 HKLM "Software\Adobe\Premiere Pro" $0
      ${If} $1 == ""
        ${Break}
      ${EndIf}
      ReadRegStr $2 HKLM "Software\Adobe\Premiere Pro\$1" "CommonPluginInstallPath"
      ${If} $2 != ""
      ${AndIf} ${FileExists} "$2\*.*"
        StrCpy $INSTDIR $2
      ${EndIf}
      IntOp $0 $0 + 1
    ${Loop}
    ${If} $INSTDIR == ""
      StrCpy $INSTDIR "$PROGRAMFILES64\Adobe\Common\Plug-ins\7.0\MediaCore"
    ${EndIf}
    ; the noted folder can end in one or two backslashes
    ${Do}
      StrCpy $1 $INSTDIR 1 -1
      ${If} $1 != "\"
        ${Break}
      ${EndIf}
      StrCpy $INSTDIR $INSTDIR -1
    ${Loop}
    StrCpy $INSTDIR "$INSTDIR\${NAME}"
  !else ifdef PHOTO
    StrCpy $INSTDIR "$PROGRAMFILES64\${KEY}\${NAME}"
  !else
    StrCpy $INSTDIR "$COMMONFILES64\OFX\Plugins\${NAME}.ofx.bundle"
  !endif
!macroend

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "${NAME} needs 64-bit Windows." /SD IDOK
    Abort
  ${EndIf}
  SetRegView 64
  !insertmacro FindFolder
FunctionEnd
Function un.onInit
  SetRegView 64
  !ifdef PREMIERE
    ReadRegStr $INSTDIR HKLM "${UNINST}" "InstallLocation"
    ${If} $INSTDIR == ""
      Abort
    ${EndIf}
  !else
    !insertmacro FindFolder
  !endif
FunctionEnd

Section
  !insertmacro FreeToReplace
  !ifdef PHOTO
    old:
    ${If} ${FileExists} "${OLD}\Uninstall.exe"
      ExecWait '"${OLD}\Uninstall.exe" /S _?=${OLD}'
      ${If} ${FileExists} "${OLD}\${NAME}\${BINARY}"
        MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Please close ${NAME}, then click Retry." /SD IDCANCEL IDRETRY old
        Abort
      ${EndIf}
      Delete "${OLD}\Uninstall.exe"
      RMDir "${OLD}"
    ${EndIf}
  !endif
  RMDir /r "$INSTDIR"
  SetOutPath "$INSTDIR"
  File /r "${BUNDLE}/*"
  SetOutPath "$PROGRAMFILES64\${KEY}"
  WriteUninstaller "$PROGRAMFILES64\${KEY}\Uninstall.exe"
  WriteRegStr HKLM "${UNINST}" "DisplayName" "${NAME} for ${HOST}"
  WriteRegStr HKLM "${UNINST}" "DisplayIcon" "$PROGRAMFILES64\${KEY}\Uninstall.exe"
  WriteRegStr HKLM "${UNINST}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINST}" "Publisher" "${MAKER}"
  WriteRegStr HKLM "${UNINST}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${UNINST}" "UninstallString" '"$PROGRAMFILES64\${KEY}\Uninstall.exe"'
  WriteRegDWORD HKLM "${UNINST}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINST}" "NoRepair" 1
  !ifdef PHOTO
    CreateShortcut "$SMPROGRAMS\${KEY}.lnk" "$INSTDIR\${BINARY}"
  !endif
  !ifdef CAPTUREONE
    ; Capture One offers the programs that say they open photos, as Open With in Windows does
    !define CLASSES "Software\Classes"
    WriteRegStr HKLM "${CLASSES}\${NAME}.Photo" "" "Photo"
    WriteRegStr HKLM "${CLASSES}\${NAME}.Photo\shell\open\command" "" '"$INSTDIR\${BINARY}" "%1"'
    WriteRegStr HKLM "${CLASSES}\Applications\${BINARY}" "FriendlyAppName" "${NAME}"
    WriteRegStr HKLM "${CLASSES}\Applications\${BINARY}\shell\open\command" "" '"$INSTDIR\${BINARY}" "%1"'
    !macro Opens END
      WriteRegStr HKLM "${CLASSES}\Applications\${BINARY}\SupportedTypes" "${END}" ""
      WriteRegStr HKLM "${CLASSES}\${END}\OpenWithProgids" "${NAME}.Photo" ""
      WriteRegStr HKLM "Software\${MAKER}\${NAME}\Capabilities\FileAssociations" "${END}" "${NAME}.Photo"
    !macroend
    !insertmacro Opens ".tif"
    !insertmacro Opens ".tiff"
    !insertmacro Opens ".jpg"
    !insertmacro Opens ".jpeg"
    !insertmacro Opens ".png"
    WriteRegStr HKLM "Software\${MAKER}\${NAME}\Capabilities" "ApplicationName" "${NAME}"
    WriteRegStr HKLM "Software\${MAKER}\${NAME}\Capabilities" "ApplicationDescription" "Vintage lens looks for photos"
    WriteRegStr HKLM "Software\RegisteredApplications" "${NAME}" "Software\${MAKER}\${NAME}\Capabilities"
    ${RefreshShellIcons}
  !endif
  !ifdef LIGHTROOM
    nsExec::Exec '"$INSTDIR\${BINARY}" --setup'        ; Lightroom's Edit In menu
    Pop $0
  !endif
SectionEnd
Section "Uninstall"
  !insertmacro FreeToReplace
  !ifdef LIGHTROOM
    nsExec::Exec '"$INSTDIR\${BINARY}" --remove'
    Pop $0
  !endif
  !ifdef PHOTO
    Delete "$SMPROGRAMS\${KEY}.lnk"
  !endif
  !ifdef CAPTUREONE
    DeleteRegKey HKLM "${CLASSES}\${NAME}.Photo"
    DeleteRegKey HKLM "${CLASSES}\Applications\${BINARY}"
    DeleteRegValue HKLM "${CLASSES}\.tif\OpenWithProgids" "${NAME}.Photo"
    DeleteRegValue HKLM "${CLASSES}\.tiff\OpenWithProgids" "${NAME}.Photo"
    DeleteRegValue HKLM "${CLASSES}\.jpg\OpenWithProgids" "${NAME}.Photo"
    DeleteRegValue HKLM "${CLASSES}\.jpeg\OpenWithProgids" "${NAME}.Photo"
    DeleteRegValue HKLM "${CLASSES}\.png\OpenWithProgids" "${NAME}.Photo"
    DeleteRegValue HKLM "Software\RegisteredApplications" "${NAME}"
    DeleteRegKey HKLM "Software\${MAKER}\${NAME}"
    DeleteRegKey /ifempty HKLM "Software\${MAKER}"
    ${RefreshShellIcons}
  !endif
  RMDir /r "$INSTDIR"
  Delete "$PROGRAMFILES64\${KEY}\Uninstall.exe"
  RMDir "$PROGRAMFILES64\${KEY}"
  DeleteRegKey HKLM "${UNINST}"
SectionEnd
