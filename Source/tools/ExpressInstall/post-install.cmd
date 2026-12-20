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
set "LOCK_FILE=%VAG_ROOT%\express.lockfile"
set "STATE_FILE=%VAG_ROOT%\express-state.cfg"
set "SYSNATIVE=%SystemRoot%\System32"
if defined PROCESSOR_ARCHITEW6432 if exist "%SystemRoot%\Sysnative\cmd.exe" set "SYSNATIVE=%SystemRoot%\Sysnative"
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

rem 3) OS-reaped exclusive file lock prevents concurrent double-execution and auto-releases
rem    if the VM crashes or hard-reboots during Phase 1 DISM (never leaves a wedged lock).
if defined VAG_ROOT if exist "%VAG_ROOT%\express.lock" rmdir /s /q "%VAG_ROOT%\express.lock" >nul 2>&1
set "LOCK_ACQUIRED=0"
set "MAIN_RC=0"
2>nul (
    9>>"%LOCK_FILE%" (
        set "LOCK_ACQUIRED=1"
        call :main_locked
        set "MAIN_RC=!ERRORLEVEL!"
    )
)
if "!LOCK_ACQUIRED!"=="0" (
    call :log "Another Express Post-Install instance holds %LOCK_FILE%; skipping duplicate run."
    exit /b 0
)
if defined LOCK_FILE if exist "%LOCK_FILE%" del /f /q "%LOCK_FILE%" >nul 2>&1
exit /b !MAIN_RC!

:main_locked

rem Keep VAGExpressPostInstall registered until express-complete.txt is written at the end
rem so multi-phase Win7 SP1 update installations resume cleanly after reboot.

rem Grant Administrators (*S-1-5-32-544) and SYSTEM (*S-1-5-18) full control using Well-Known SIDs.
"%SYSNATIVE%\icacls.exe" "%VAG_ROOT%" /grant "*S-1-5-32-544:(OI)(CI)F" /grant "*S-1-5-18:(OI)(CI)F" /T /C >nul 2>&1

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

rem Load multi-phase state if resuming after a Phase 1 updates reboot.
set "PHASE=0"
set "REBOOTS=0"
set "MAX_REBOOTS=3"
if exist "%STATE_FILE%" (
    for /f "usebackq eol=# tokens=1,* delims==" %%A in ("%STATE_FILE%") do (
        if /I "%%A"=="PHASE" set /a "PHASE=%%B+0" >nul 2>&1
        if /I "%%A"=="REBOOTS" set /a "REBOOTS=%%B+0" >nul 2>&1
    )
    call :log "Resumed Express state: PHASE=!PHASE! REBOOTS=!REBOOTS! MAX_REBOOTS=!MAX_REBOOTS!"
)

rem Stage optional %MEDIA%\updates to %VAG_ROOT%\updates if not already staged locally.
set "MEDIA_UPDATES=%MEDIA%\updates"
set "UPDATES_DIR=%VAG_ROOT%\updates"
if /I not "%MEDIA_UPDATES%"=="%UPDATES_DIR%" (
    if exist "%MEDIA_UPDATES%\*.msu" (
        if not exist "%UPDATES_DIR%\*.msu" (
            call :log "Staging offline updates from %MEDIA_UPDATES% to %UPDATES_DIR%..."
            if not exist "%UPDATES_DIR%" mkdir "%UPDATES_DIR%" >nul 2>&1
            xcopy /E /I /Y "%MEDIA_UPDATES%\*" "%UPDATES_DIR%\" >>"%LOG%" 2>&1
            attrib -R "%UPDATES_DIR%\*" /S >nul 2>&1
        )
    )
)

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

rem --- 3b. Vista SP2 (6002) & Win7 SP1 (7601) 2-Phase Single-Reboot Offline Updates Pipeline ---
rem Phase 1: expand Windows*.cab (explicitly skipping WSUSSCAN.cab) + DISM /Add-Package (Win7)
rem          or start "" /wait pkgmgr.exe /ip /m:<cab> /quiet /norestart (Vista SP2, no dism.exe);
rem          then in the SAME boot pre-import driver test certs, enable TESTSIGNING,
rem          pre-install display driver (viogpu3d + viofs on Win7, vista-<arch> viogpu3d on Vista),
rem          write Schannel TLS 1.2 keys, and trigger ONE reboot.
rem Phase 2: after reboot (updates + TESTSIGNING + drivers all active),
rem          InstallTools.bat finishes Guest Tools (plus WinFsp + VirtioFsSvc on Win7 SP1).
set "IS_OFFLINE_UPDATES_OS=0"
if %NT_BUILD_NUM% EQU 7601 set "IS_OFFLINE_UPDATES_OS=1"
if %NT_BUILD_NUM% EQU 6002 set "IS_OFFLINE_UPDATES_OS=1"
if "%IS_OFFLINE_UPDATES_OS%"=="1" if exist "%UPDATES_DIR%\*.msu" (
    if !PHASE! LSS 2 if !REBOOTS! LSS !MAX_REBOOTS! (
        call :log "=== Express Phase 1: Installing offline updates for NT build %NT_BUILD_NUM% (%UPDATES_DIR%) ==="
        set "NEED_INTERIM_REBOOT=0"
        set "MSU_LIST=%TEMP%\vag_msu_list_%RANDOM%_%RANDOM%.txt"
        dir /b /on "%UPDATES_DIR%\*.msu" > "!MSU_LIST!" 2>nul
        for /f "usebackq delims=" %%U in ("!MSU_LIST!") do (
            if "!NEED_INTERIM_REBOOT!"=="0" (
                call :install_single_msu "%UPDATES_DIR%\%%U"
                if "!ERRORLEVEL!"=="2" set "NEED_INTERIM_REBOOT=1"
            )
        )
        if defined MSU_LIST if exist "!MSU_LIST!" del /f /q "!MSU_LIST!" >nul 2>&1

        set "NEXT_PHASE=2"
        if "!NEED_INTERIM_REBOOT!"=="1" (
            set "NEXT_PHASE=1"
            call :log "Phase 1 requires interim SSU reboot before continuing remaining updates."
        ) else (
            call :log "Phase 1 updates applied; pre-staging driver cert, TESTSIGNING, display/storage drivers, and TLS 1.2 before single reboot..."
            call :stage_tools_local
            call :prestage_win7_drivers_and_tls
        )

        set /a "NEXT_REBOOTS=REBOOTS+1"
        (
            echo PHASE=!NEXT_PHASE!
            echo REBOOTS=!NEXT_REBOOTS!
        ) > "%STATE_FILE%"
        call :log "=== Express Phase 1 finished (NEXT_PHASE=!NEXT_PHASE! REBOOTS=!NEXT_REBOOTS!); scheduling reboot ==="
        if "%VAG_AUTO_REBOOT%"=="1" if not "%VAG_IN_SETUPCOMPLETE%"=="1" (
            "%SYSNATIVE%\shutdown.exe" /r /t 5 /c "Virtual Aero Glass Express Install - applying Windows updates" >>"%LOG%" 2>&1
        )
        exit /b 0
    )
    if !REBOOTS! GEQ !MAX_REBOOTS! (
        call :log "[WARN] Reached MAX_REBOOTS (!MAX_REBOOTS!); proceeding directly to Phase 2 Guest Tools installation."
    ) else (
        call :log "=== Express Phase 2: Resuming after offline updates reboot (build %NT_BUILD_NUM%) ==="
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

set "TOOLS_DIR=%VAG_ROOT%\tools"
call :stage_tools_local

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
set "IS_VISTA_WDDM=0"
set "IS_WIN7_WDDM=0"
if /I "%VAG_GUEST_TOOLS%"=="nodriver" (
    set "DRIVER_FLAG=/nodriver"
) else if %NT_BUILD_NUM% LSS 6000 (
    set "DRIVER_FLAG=/nodriver"
) else if %NT_BUILD_NUM% LSS 7000 (
    if not exist "%TOOLS_DIR%\drivers\vista-%RUNTIME_ARCH%\viogpu3d.inf" (
        call :log "Vista WDDM 1.0 driver package (drivers\vista-%RUNTIME_ARCH%\viogpu3d.inf) not present; using /nodriver."
        set "DRIVER_FLAG=/nodriver"
    ) else (
        set "IS_VISTA_WDDM=1"
    )
) else if %NT_BUILD_NUM% LSS 7850 (
    set "IS_WIN7_WDDM=1"
) else if %NT_BUILD_NUM% LSS 10240 (
    if not exist "%TOOLS_DIR%\drivers\wddm-win8-%RUNTIME_ARCH%\viogpu3d.inf" (
        call :log "Win8 WDDM driver package (drivers\wddm-win8-%RUNTIME_ARCH%\viogpu3d.inf) not present for build %NT_BUILD_NUM%; using /nodriver."
        set "DRIVER_FLAG=/nodriver"
    )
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
    if "%IS_WIN7_WDDM%"=="1" if "%DRIVER_FLAG%"=="" if !PHASE! LSS 2 set "NEEDS_REBOOT=1"
    if "%IS_VISTA_WDDM%"=="1" if "%DRIVER_FLAG%"=="" if !PHASE! LSS 2 set "NEEDS_REBOOT=1"
)

:after_tools

rem Clean up staged .msu payloads and multi-phase state after completion to reclaim ~65 MiB.
if defined UPDATES_DIR if exist "%UPDATES_DIR%" rmdir /s /q "%UPDATES_DIR%" >nul 2>&1
if defined STATE_FILE if exist "%STATE_FILE%" del /f /q "%STATE_FILE%" >nul 2>&1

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

"%SYSNATIVE%\schtasks.exe" /Delete /TN "VAGExpressPostInstall" /F >nul 2>&1

call :log "=== Express Post-Install finished (NEEDS_REBOOT=%NEEDS_REBOOT%) ==="

if "%NEEDS_REBOOT%"=="1" if "%VAG_AUTO_REBOOT%"=="1" if not "%VAG_IN_SETUPCOMPLETE%"=="1" (
    call :log "Scheduling final reboot in 5 seconds..."
    "%SYSNATIVE%\shutdown.exe" /r /t 5 /c "Virtual Aero Glass Express Install complete" >>"%LOG%" 2>&1
)

exit /b 0

:install_single_msu
setlocal EnableDelayedExpansion
set "MSU_PATH=%~1"
set "MSU_NAME=%~nx1"
set "CAB_TMP=%TEMP%\vag_cab_%RANDOM%_%RANDOM%"
if defined CAB_TMP if exist "!CAB_TMP!" rmdir /s /q "!CAB_TMP!" >nul 2>&1
mkdir "!CAB_TMP!" >nul 2>&1
call :log "Expanding !MSU_NAME! via expand.exe..."
"%SYSNATIVE%\expand.exe" -F:Windows*.cab "!MSU_PATH!" "!CAB_TMP!" >>"%LOG%" 2>&1
set "EXP_RC=!ERRORLEVEL!"
if not "!EXP_RC!"=="0" (
    call :log "[WARN] expand.exe failed for !MSU_NAME! (rc=!EXP_RC!)"
    if defined CAB_TMP if exist "!CAB_TMP!" rmdir /s /q "!CAB_TMP!" >nul 2>&1
    endlocal & exit /b 1
)
set "RES_CODE=0"
for %%C in ("!CAB_TMP!\*.cab") do (
    if /I not "%%~nxC"=="WSUSSCAN.cab" (
        if exist "%SYSNATIVE%\dism.exe" (
            call :log "Installing CAB via DISM: %%~nxC"
            "%SYSNATIVE%\dism.exe" /Online /Add-Package /PackagePath:"%%~fC" /Quiet /NoRestart >>"%LOG%" 2>&1
            set "DRC=!ERRORLEVEL!"
            call :log "DISM exit code for %%~nxC: !DRC!"
        ) else (
            call :log "Installing CAB via pkgmgr: %%~nxC"
            start "" /wait "%SYSNATIVE%\pkgmgr.exe" /ip /m:"%%~fC" /quiet /norestart
            set "DRC=!ERRORLEVEL!"
            call :log "pkgmgr exit code for %%~nxC: !DRC!"
        )
        if "!DRC!"=="-2146498525" set "RES_CODE=2"
        if "!DRC!"=="2148468771" set "RES_CODE=2"
    )
)
if defined CAB_TMP if exist "!CAB_TMP!" rmdir /s /q "!CAB_TMP!" >nul 2>&1
endlocal & exit /b %RES_CODE%

:stage_tools_local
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
exit /b 0

:prestage_win7_drivers_and_tls
if /I "%VAG_GUEST_TOOLS%"=="skip" exit /b 0
if /I "%VAG_GUEST_TOOLS%"=="nodriver" goto :prestage_tls_only
set "CERT_BASE=%VAG_ROOT%\tools\cert"
if exist "%CERT_BASE%\root\*.cer" (
    for %%C in ("%CERT_BASE%\root\*.cer") do "%SYSNATIVE%\certutil.exe" -addstore -f Root "%%~fC" >>"%LOG%" 2>&1
    for %%C in ("%CERT_BASE%\ca\*.cer") do "%SYSNATIVE%\certutil.exe" -addstore -f CA "%%~fC" >>"%LOG%" 2>&1
    for %%C in ("%CERT_BASE%\publisher\*.cer") do "%SYSNATIVE%\certutil.exe" -addstore -f TrustedPublisher "%%~fC" >>"%LOG%" 2>&1
) else if exist "%CERT_BASE%\*.cer" (
    for %%C in ("%CERT_BASE%\*.cer") do (
        "%SYSNATIVE%\certutil.exe" -addstore -f Root "%%~fC" >>"%LOG%" 2>&1
        "%SYSNATIVE%\certutil.exe" -addstore -f TrustedPublisher "%%~fC" >>"%LOG%" 2>&1
    )
)
"%SYSNATIVE%\bcdedit.exe" /set testsigning on >>"%LOG%" 2>&1
if %NT_BUILD_NUM% EQU 6002 (
    set "GPU_INF=%VAG_ROOT%\tools\drivers\vista-%RUNTIME_ARCH%\viogpu3d.inf"
    set "VIOFS_INF="
) else (
    set "GPU_INF=%VAG_ROOT%\tools\drivers\viogpu3d\viogpu3d.inf"
    if /I "%RUNTIME_ARCH%"=="x86" set "GPU_INF=%VAG_ROOT%\tools\drivers\viogpu3d-x86\viogpu3d.inf"
    set "VIOFS_INF=%VAG_ROOT%\tools\drivers\viofs-win7-%RUNTIME_ARCH%\viofs.inf"
)
if defined GPU_INF if exist "%GPU_INF%" "%SYSNATIVE%\pnputil.exe" -i -a "%GPU_INF%" >>"%LOG%" 2>&1
if defined VIOFS_INF if exist "%VIOFS_INF%" "%SYSNATIVE%\pnputil.exe" -i -a "%VIOFS_INF%" >>"%LOG%" 2>&1
:prestage_tls_only
set "P_REG64="
if %NT_BUILD_NUM% GEQ 7000 if /I "%RUNTIME_ARCH%"=="x64" set "P_REG64=/reg:64"
"%SYSNATIVE%\reg.exe" add "HKLM\SYSTEM\CurrentControlSet\Control\SecurityProviders\SCHANNEL\Protocols\TLS 1.1\Client" /v DisabledByDefault /t REG_DWORD /d 0 /f %P_REG64% >>"%LOG%" 2>&1
"%SYSNATIVE%\reg.exe" add "HKLM\SYSTEM\CurrentControlSet\Control\SecurityProviders\SCHANNEL\Protocols\TLS 1.1\Client" /v Enabled /t REG_DWORD /d 1 /f %P_REG64% >>"%LOG%" 2>&1
"%SYSNATIVE%\reg.exe" add "HKLM\SYSTEM\CurrentControlSet\Control\SecurityProviders\SCHANNEL\Protocols\TLS 1.2\Client" /v DisabledByDefault /t REG_DWORD /d 0 /f %P_REG64% >>"%LOG%" 2>&1
"%SYSNATIVE%\reg.exe" add "HKLM\SYSTEM\CurrentControlSet\Control\SecurityProviders\SCHANNEL\Protocols\TLS 1.2\Client" /v Enabled /t REG_DWORD /d 1 /f %P_REG64% >>"%LOG%" 2>&1
"%SYSNATIVE%\reg.exe" add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Internet Settings\WinHttp" /v DefaultSecureProtocols /t REG_DWORD /d 2688 /f %P_REG64% >>"%LOG%" 2>&1
"%SYSNATIVE%\reg.exe" add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Internet Settings" /v SecureProtocols /t REG_DWORD /d 2688 /f %P_REG64% >>"%LOG%" 2>&1
if /I "%RUNTIME_ARCH%"=="x64" (
    "%SYSNATIVE%\reg.exe" add "HKLM\SOFTWARE\Wow6432Node\Microsoft\Windows\CurrentVersion\Internet Settings\WinHttp" /v DefaultSecureProtocols /t REG_DWORD /d 2688 /f %P_REG64% >>"%LOG%" 2>&1
    "%SYSNATIVE%\reg.exe" add "HKLM\SOFTWARE\Wow6432Node\Microsoft\Windows\CurrentVersion\Internet Settings" /v SecureProtocols /t REG_DWORD /d 2688 /f %P_REG64% >>"%LOG%" 2>&1
)
exit /b 0

:log
setlocal EnableDelayedExpansion
set "LOG_MSG=%~1"
echo [%DATE% %TIME%] !LOG_MSG!>>"%LOG%"
endlocal
exit /b 0
