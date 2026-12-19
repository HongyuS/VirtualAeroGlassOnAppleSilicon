@echo off
setlocal EnableExtensions EnableDelayedExpansion

rem Virtual Aero Glass Express Post-Install Script (Longhorn Post-Reset .. Windows 11+)
rem Pure ASCII, locale-independent (Well-Known SIDs + continuous NT build thresholds).
rem Executed from a local disk copy (%SystemDrive%\vag\express\post-install.cmd)
rem so ejecting the Express Setup ISO once vag-agent connects cannot truncate execution.

set "MEDIA=%~1"
if "%MEDIA%"=="" set "MEDIA=%~d0"
if "%MEDIA:~-1%"=="\" set "MEDIA=%MEDIA:~0,-1%"
set "SELF_DIR=%~dp0"

set "VAG_ROOT=%SystemDrive%\vag"
set "LOG_DIR=%VAG_ROOT%\logs"
set "LOG=%LOG_DIR%\express-post-install.log"
set "LOCK_DIR=%VAG_ROOT%\express.lock"
if not exist "%LOG_DIR%" mkdir "%LOG_DIR%" >nul 2>&1

rem Idempotency & elevation guards:
rem 1) If already completed, exit immediately (handles overlapping task / RunOnce triggers).
if exist "%VAG_ROOT%\express-complete.txt" (
    call :log "Express Post-Install already completed (%VAG_ROOT%\express-complete.txt exists); skipping."
    exit /b 0
)

rem 2) Require administrative/SYSTEM privileges BEFORE acquiring the lock so a UAC-filtered
rem    FirstLogonCommands caller cannot block the elevated SYSTEM scheduled task.
net session >nul 2>&1
if errorlevel 1 (
    call :log "Non-elevated token detected; deferring to elevated SYSTEM scheduled task."
    exit /b 0
)

rem 3) Atomic directory lock prevents concurrent double-execution.
mkdir "%LOCK_DIR%" >nul 2>&1
if errorlevel 1 (
    call :log "Another Express Post-Install instance holds %LOCK_DIR%; skipping duplicate run."
    exit /b 0
)

rem Remove one-shot logon task immediately so subsequent logons never re-trigger it.
schtasks /Delete /TN "VAGExpressPostInstall" /F >nul 2>&1

rem Grant Administrators (*S-1-5-32-544) and SYSTEM (*S-1-5-18) full control using Well-Known SIDs.
icacls "%VAG_ROOT%" /grant "*S-1-5-32-544:(OI)(CI)F" /grant "*S-1-5-18:(OI)(CI)F" /T /C >nul 2>&1

call :log "=== Virtual Aero Glass Express Post-Install started ==="
call :log "Script dir: %SELF_DIR%, Media root: %MEDIA%"

rem Defaults (may be overridden by local express.cfg)
set "VAG_GUEST=windows"
set "VAG_ARCH=unknown"
set "VAG_BUILD=0"
set "VAG_GUEST_TOOLS=auto"
set "VAG_WITH_HARNESS=0"
set "VAG_DEV_PROFILE=1"
set "VAG_COMPACT_OS=off"
set "VAG_CLEANUP_DISM=0"
set "VAG_AUTO_REBOOT=1"
set "NEEDS_REBOOT=0"

set "CFG_FILE=%SELF_DIR%express.cfg"
if not exist "%CFG_FILE%" set "CFG_FILE=%MEDIA%\express\express.cfg"
if exist "%CFG_FILE%" (
    for /f "usebackq eol=# tokens=1,* delims==" %%A in ("%CFG_FILE%") do (
        if not "%%A"=="" set "%%A=%%B"
    )
    call :log "Loaded express.cfg (%CFG_FILE%): guest=!VAG_GUEST! arch=!VAG_ARCH! build=!VAG_BUILD! tools=!VAG_GUEST_TOOLS! harness=!VAG_WITH_HARNESS!"
)

rem Detect native architecture dynamically (do not trust express.cfg blindly).
set "RUNTIME_ARCH=x64"
if /I "%PROCESSOR_ARCHITECTURE%"=="x86" if not defined PROCESSOR_ARCHITEW6432 set "RUNTIME_ARCH=x86"
if /I "%VAG_ARCH%"=="unknown" set "VAG_ARCH=%RUNTIME_ARCH%"

rem Query actual running NT build number via registry (100%% locale-independent).
set "NT_BUILD=0"
for /f "tokens=3" %%B in ('reg query "HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion" /v CurrentBuildNumber 2^>nul ^| findstr /I "CurrentBuildNumber"') do (
    set "NT_BUILD=%%B"
)
if "%NT_BUILD%"=="0" set "NT_BUILD=%VAG_BUILD%"
set /a "NT_BUILD_NUM=NT_BUILD+0" >nul 2>&1
call :log "Detected NT CurrentBuildNumber=%NT_BUILD_NUM% (arch=%RUNTIME_ARCH%)"

rem --- 1. Disk footprint & VM power ergonomics ---
call :log "Disabling hibernation and idle sleep timeouts..."
powercfg -h off >>"%LOG%" 2>&1
powercfg /change standby-timeout-ac 0 >>"%LOG%" 2>&1
powercfg /change monitor-timeout-ac 0 >>"%LOG%" 2>&1
powercfg /change disk-timeout-ac 0 >>"%LOG%" 2>&1

call :log "Disabling System Restore and capping pagefile (512-1024 MB)..."
reg add "HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\SystemRestore" /v DisableSR /t REG_DWORD /d 1 /f >>"%LOG%" 2>&1
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Memory Management" /v PagingFiles /t REG_MULTI_SZ /d "%SystemDrive%\pagefile.sys 512 1024" /f >>"%LOG%" 2>&1

rem Disable screen saver for headless / unattended sessions.
reg add "HKCU\Control Panel\Desktop" /v ScreenSaveActive /t REG_SZ /d 0 /f >>"%LOG%" 2>&1

rem --- 2. Optional development / benchmark hygiene ---
if "%VAG_DEV_PROFILE%"=="1" (
    call :log "Applying dev/test profile (disable automatic Windows Update restarts)..."
    reg add "HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate\AU" /v NoAutoUpdate /t REG_DWORD /d 1 /f >>"%LOG%" 2>&1
    reg add "HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate\AU" /v AUOptions /t REG_DWORD /d 2 /f >>"%LOG%" 2>&1
)

rem --- 3. Optional CompactOS (Win10/11+) and DISM component cleanup ---
if /I "%VAG_COMPACT_OS%"=="always" (
    if %NT_BUILD_NUM% GEQ 10240 (
        call :log "Enabling CompactOS (compact.exe /compactos:always)..."
        compact.exe /compactos:always >>"%LOG%" 2>&1
    )
)

if "%VAG_CLEANUP_DISM%"=="1" (
    if %NT_BUILD_NUM% GEQ 9600 (
        rem Win8.1 (9600), Win10, Win11+ support /ResetBase.
        call :log "Running DISM StartComponentCleanup /ResetBase (build %NT_BUILD_NUM%)..."
        dism.exe /Online /Cleanup-Image /StartComponentCleanup /ResetBase >>"%LOG%" 2>&1
    ) else if %NT_BUILD_NUM% GEQ 9200 (
        rem Win8.0 (9200) does NOT support /ResetBase (returns Error 87).
        call :log "Running DISM StartComponentCleanup without /ResetBase (Win8.0 build %NT_BUILD_NUM%)..."
        dism.exe /Online /Cleanup-Image /StartComponentCleanup >>"%LOG%" 2>&1
    ) else (
        call :log "Skipping DISM StartComponentCleanup on pre-Win8 build %NT_BUILD_NUM%"
    )
)

rem --- 4. Stage & run optional Harness BEFORE Guest Tools starts vag-agent ---
if "%VAG_WITH_HARNESS%"=="1" (
    set "MEDIA_HARNESS=%MEDIA%\harness"
    set "HARNESS_DIR=%VAG_ROOT%\harness"
    if /I not "!MEDIA_HARNESS!"=="!HARNESS_DIR!" (
        if exist "!MEDIA_HARNESS!\install-harness.cmd" (
            call :log "Staging harness directory from !MEDIA_HARNESS! to !HARNESS_DIR!..."
            if not exist "!HARNESS_DIR!" mkdir "!HARNESS_DIR!" >nul 2>&1
            xcopy /E /I /Y "!MEDIA_HARNESS!\*" "!HARNESS_DIR!" >>"%LOG%" 2>&1
            attrib -R "!HARNESS_DIR!\*" /S >nul 2>&1
        )
    )
    if exist "!HARNESS_DIR!\install-harness.cmd" (
        call :log "Invoking staged harness installer: !HARNESS_DIR!\install-harness.cmd"
        call "!HARNESS_DIR!\install-harness.cmd" "!HARNESS_DIR!" >>"%LOG%" 2>&1
        call :log "Harness installer exited with rc=!ERRORLEVEL!"
    )
)

rem --- 5. Stage & install Guest Tools locally (continuous NT build driver routing) ---
rem Copy %MEDIA%\tools to %VAG_ROOT%\tools first (unless already staged during specialize)
rem so InstallTools.bat NEVER reads from optical media while executing.
set "TOOLS_RC=0"
if /I "%VAG_GUEST_TOOLS%"=="skip" (
    call :log "Guest Tools installation skipped by configuration."
    goto :after_tools
)

set "MEDIA_TOOLS=%MEDIA%\tools"
set "TOOLS_DIR=%VAG_ROOT%\tools"
if /I not "%MEDIA_TOOLS%"=="%TOOLS_DIR%" (
    if exist "%MEDIA_TOOLS%\InstallTools.bat" (
        call :log "Staging Guest Tools from %MEDIA_TOOLS% to %TOOLS_DIR%..."
        if not exist "%TOOLS_DIR%" mkdir "%TOOLS_DIR%" >nul 2>&1
        xcopy /E /I /Y "%MEDIA_TOOLS%\*" "%TOOLS_DIR%" >>"%LOG%" 2>&1
        attrib -R "%TOOLS_DIR%\*" /S >nul 2>&1
    ) else if exist "%MEDIA_TOOLS%\tools\InstallTools.bat" (
        call :log "Staging Guest Tools from %MEDIA_TOOLS% to %TOOLS_DIR%..."
        if not exist "%TOOLS_DIR%" mkdir "%TOOLS_DIR%" >nul 2>&1
        xcopy /E /I /Y "%MEDIA_TOOLS%\*" "%TOOLS_DIR%" >>"%LOG%" 2>&1
        attrib -R "%TOOLS_DIR%\*" /S >nul 2>&1
    )
)

set "TOOLS_BAT=%TOOLS_DIR%\InstallTools.bat"
if not exist "%TOOLS_BAT%" (
    if exist "%TOOLS_DIR%\tools\InstallTools.bat" set "TOOLS_BAT=%TOOLS_DIR%\tools\InstallTools.bat"
)

if not exist "%TOOLS_BAT%" (
    call :log "Staged Guest Tools installer missing under %TOOLS_DIR%; skipping."
    goto :after_tools
)

rem Continuous NT build routing (zero marketing-name whitelists):
rem   < 6000       : Longhorn post-reset -> /nodriver
rem   6000 .. 6999 : Vista / Server 2008 -> require drivers\vista-<arch>\viogpu3d.inf
rem   7000 .. 7849 : Win7 WDDM 1.1       -> default bundled viogpu3d driver
rem   >= 7850      : Win8 DP..Win11+     -> require drivers\wddm-modern-<arch>\viogpu3d.inf
set "DRIVER_FLAG="
set "IS_WIN7_WDDM=0"
if /I "%VAG_GUEST_TOOLS%"=="nodriver" (
    set "DRIVER_FLAG=/nodriver"
) else if %NT_BUILD_NUM% LSS 6000 (
    set "DRIVER_FLAG=/nodriver"
) else if %NT_BUILD_NUM% LSS 7000 (
    if not exist "%TOOLS_DIR%\drivers\vista-%RUNTIME_ARCH%\viogpu3d.inf" (
        call :log "Vista WDDM 1.0 driver package (drivers\vista-%RUNTIME_ARCH%\viogpu3d.inf) not present; using /nodriver."
        set "DRIVER_FLAG=/nodriver"
    )
) else if %NT_BUILD_NUM% LSS 7850 (
    set "IS_WIN7_WDDM=1"
) else (
    if not exist "%TOOLS_DIR%\drivers\wddm-modern-%RUNTIME_ARCH%\viogpu3d.inf" (
        call :log "Modern WDDM driver package (drivers\wddm-modern-%RUNTIME_ARCH%\viogpu3d.inf) not present for build %NT_BUILD_NUM%; using /nodriver."
        set "DRIVER_FLAG=/nodriver"
    )
)

set "HARNESS_FLAG="
if "%VAG_WITH_HARNESS%"=="1" set "HARNESS_FLAG=/enable-dev-harness"

set "TLS_FLAG="
if %NT_BUILD_NUM% LEQ 7601 set "TLS_FLAG=/tlsfix"

call :log "Invoking Guest Tools: %TOOLS_BAT% /quiet /norestart %TLS_FLAG% %DRIVER_FLAG% %HARNESS_FLAG%"
call "%TOOLS_BAT%" /quiet /norestart %TLS_FLAG% %DRIVER_FLAG% %HARNESS_FLAG% >>"%LOG%" 2>&1
set "TOOLS_RC=!ERRORLEVEL!"
call :log "Guest Tools exited with rc=!TOOLS_RC!"
if "!TOOLS_RC!"=="3010" set "NEEDS_REBOOT=1"
if "!TOOLS_RC!"=="0" (
    if "%IS_WIN7_WDDM%"=="1" if "%DRIVER_FLAG%"=="" set "NEEDS_REBOOT=1"
)

:after_tools

rem --- 6. Completion sentinel & registry marker (100%% local disk, no optical media dependency) ---
reg add "HKLM\SOFTWARE\VirtualAeroGlass\ExpressInstall" /v Completed /t REG_DWORD /d 1 /f >>"%LOG%" 2>&1
reg add "HKLM\SOFTWARE\VirtualAeroGlass\ExpressInstall" /v Guest /t REG_SZ /d "%VAG_GUEST%" /f >>"%LOG%" 2>&1
reg add "HKLM\SOFTWARE\VirtualAeroGlass\ExpressInstall" /v Build /t REG_SZ /d "%NT_BUILD_NUM%" /f >>"%LOG%" 2>&1
reg add "HKLM\SOFTWARE\VirtualAeroGlass\ExpressInstall" /v ToolsExitCode /t REG_DWORD /d %TOOLS_RC% /f >>"%LOG%" 2>&1

(
    echo Completed=1
    echo Guest=%VAG_GUEST%
    echo Arch=%RUNTIME_ARCH%
    echo Build=%NT_BUILD_NUM%
    echo ToolsExitCode=%TOOLS_RC%
    echo NeedsReboot=%NEEDS_REBOOT%
) > "%VAG_ROOT%\express-complete.txt"

schtasks /Delete /TN "VAGExpressPostInstall" /F >nul 2>&1
rmdir /s /q "%LOCK_DIR%" >nul 2>&1

call :log "=== Express Post-Install finished (NEEDS_REBOOT=%NEEDS_REBOOT%) ==="

if "%NEEDS_REBOOT%"=="1" if "%VAG_AUTO_REBOOT%"=="1" if not "%VAG_IN_SETUPCOMPLETE%"=="1" (
    call :log "Scheduling final reboot in 5 seconds..."
    shutdown /r /t 5 /c "Virtual Aero Glass Express Install complete" >>"%LOG%" 2>&1
)

exit /b 0

:log
setlocal EnableDelayedExpansion
set "LOG_MSG=%~1"
echo [%DATE% %TIME%] !LOG_MSG!>>"%LOG%"
endlocal
exit /b 0
