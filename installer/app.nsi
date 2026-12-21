; Rare Replay installer: per user, no administrator rights, silent with /S.
; Built by build.ps1, then wrapped in the shared Rare window by rare-launcher/tools/wrap.ps1 at release.
Unicode true
!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "FileFunc.nsh"

!define PRODUCT "Rare Replay"
!define EXE "RareReplay.exe"
!define GUARD "RareReplayGuard.exe"
!define REG_NAME "RareReplay"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${REG_NAME}"
!define RUN_KEY "Software\Microsoft\Windows\CurrentVersion\Run"

Name "${PRODUCT}"
OutFile "${OUTPUT}"
InstallDir "$LOCALAPPDATA\Programs\${PRODUCT}"
InstallDirRegKey HKCU "${UNINSTALL_KEY}" "InstallLocation"
RequestExecutionLevel user
ManifestDPIAware true
VIProductVersion "${VERSION}.0"
VIAddVersionKey "LegalCopyright" "RARE"
VIAddVersionKey "ProductName" "${PRODUCT}"
VIAddVersionKey "FileDescription" "${PRODUCT} Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"

Var Reopen
Var FirstInstall
Var GuardWasRunning

!define MUI_ICON "..\src\RareReplay.ico"
!define MUI_UNICON "..\src\RareReplay.ico"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "French"

!macro WaitForExit pid
    System::Call 'kernel32::OpenProcess(i 0x100000, i 0, i ${pid}) p .r2'
    ${If} $2 P<> 0
        System::Call 'kernel32::WaitForSingleObject(p r2, i 15000) i .r3'
        System::Call 'kernel32::CloseHandle(p r2)'
        ${If} $3 != 0
            SetErrorLevel 1
            Abort
        ${EndIf}
    ${EndIf}
!macroend

; The window holds Local\RareReplay while it is open.
!macro RequireClosed
    System::Call 'kernel32::OpenMutexW(i 0x100000, i 0, w "Local\${REG_NAME}") p .r0'
    ${If} $0 P<> 0
        System::Call 'kernel32::CloseHandle(p r0)'
        SetErrorLevel 1
        IfSilent +2
        MessageBox MB_ICONEXCLAMATION|MB_OK "Ferme la fenêtre Rare Replay, puis réessaie."
        Abort
    ${EndIf}
!macroend

; Asks the guard to stop through its quit event, then waits for its mutex to go.
; The first version of the guard had no quit event: it is closed by name as a last resort.
!macro StopGuard
    StrCpy $GuardWasRunning "0"
    System::Call 'kernel32::OpenMutexW(i 0x100000, i 0, w "Local\RareReplayGuard") p .r0'
    ${If} $0 P<> 0
        System::Call 'kernel32::CloseHandle(p r0)'
        StrCpy $GuardWasRunning "1"
        System::Call 'kernel32::OpenEventW(i 0x2, i 0, w "Local\RareReplayGuard.Quit") p .r0'
        ${If} $0 P<> 0
            System::Call 'kernel32::SetEvent(p r0)'
            System::Call 'kernel32::CloseHandle(p r0)'
        ${Else}
            nsExec::Exec '"$SYSDIR\taskkill.exe" /F /IM ${GUARD}'
            Pop $0
        ${EndIf}
        StrCpy $4 0
        ${Do}
            Sleep 100
            System::Call 'kernel32::OpenMutexW(i 0x100000, i 0, w "Local\RareReplayGuard") p .r0'
            ${If} $0 P= 0
                ${Break}
            ${EndIf}
            System::Call 'kernel32::CloseHandle(p r0)'
            IntOp $4 $4 + 1
            ${If} $4 > 50
                SetErrorLevel 1
                Abort
            ${EndIf}
        ${Loop}
    ${EndIf}
!macroend

Function .onInit
    StrCpy $Reopen "0"
    ReadRegStr $FirstInstall HKCU "${UNINSTALL_KEY}" "InstallLocation"
    ${GetParameters} $0
    ClearErrors
    ${GetOptions} $0 "/UPDATEPID=" $1
    IfErrors ready
    StrCpy $Reopen "1"
    !insertmacro WaitForExit r1
ready:
    !insertmacro RequireClosed
FunctionEnd

Function un.onInit
    ${GetParameters} $0
    ClearErrors
    ${GetOptions} $0 "/WAITPID=" $1
    IfErrors ready
    !insertmacro WaitForExit r1
ready:
    !insertmacro RequireClosed
FunctionEnd

Section
    !insertmacro RequireClosed
    !insertmacro StopGuard
    SetShellVarContext current
    SetOutPath "$INSTDIR"
    Delete "$INSTDIR\Setup.exe"          ; left by the first, hand-made installer
    File "${PAYLOAD}\${EXE}"
    File "${PAYLOAD}\${GUARD}"
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    CreateShortcut "$SMPROGRAMS\${PRODUCT}.lnk" "$INSTDIR\${EXE}" "" "$INSTDIR\${EXE}" 0
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "${PRODUCT}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "RARE"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\${EXE}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '$\"$INSTDIR\Uninstall.exe$\"'
    WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '$\"$INSTDIR\Uninstall.exe$\" /S'
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
    ; Starts with Windows on the first install; an update keeps the person's choice.
    ${If} $FirstInstall == ""
        WriteRegStr HKCU "${RUN_KEY}" "${REG_NAME}" '$\"$INSTDIR\${GUARD}$\"'
    ${EndIf}
    ReadRegStr $0 HKCU "${RUN_KEY}" "${REG_NAME}"
    ${If} $0 != ""
        WriteRegStr HKCU "${RUN_KEY}" "${REG_NAME}" '$\"$INSTDIR\${GUARD}$\"'
    ${EndIf}
    ${If} $0 != ""
    ${OrIf} $GuardWasRunning == "1"
        Exec '"$INSTDIR\${GUARD}"'
    ${EndIf}
SectionEnd

Function .onInstSuccess
    ${If} $Reopen == "1"
        Exec '"$INSTDIR\${EXE}"'
    ${EndIf}
FunctionEnd

Section "Uninstall"
    !insertmacro RequireClosed
    !insertmacro StopGuard
    SetShellVarContext current
    Delete "$SMPROGRAMS\${PRODUCT}.lnk"
    Delete "$DESKTOP\${PRODUCT}.lnk"
    Delete "$INSTDIR\${EXE}"
    Delete "$INSTDIR\${GUARD}"
    Delete "$INSTDIR\RareReplayGuard.log"
    Delete "$INSTDIR\Setup.exe"
    Delete "$INSTDIR\Uninstall.exe"
    DeleteRegValue HKCU "${RUN_KEY}" "${REG_NAME}"
    DeleteRegKey HKCU "${UNINSTALL_KEY}"
    RMDir "$INSTDIR"
SectionEnd
