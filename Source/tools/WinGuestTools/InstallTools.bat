@echo off
setlocal EnableExtensions

set "SELF=%~f0"
set "QUIET=0"
set "NORESTART=0"
set "NOWINSAT=0"
set "TLSFIX=0"
set "NOTLSFIX=0"
for %%A in (%*) do (
    if /I "%%~A"=="/quiet" set "QUIET=1"
    if /I "%%~A"=="-quiet" set "QUIET=1"
    if /I "%%~A"=="/norestart" set "NORESTART=1"
    if /I "%%~A"=="-norestart" set "NORESTART=1"
    if /I "%%~A"=="/nowinsat" set "NOWINSAT=1"
    if /I "%%~A"=="-nowinsat" set "NOWINSAT=1"
    if /I "%%~A"=="/tlsfix" set "TLSFIX=1"
    if /I "%%~A"=="-tlsfix" set "TLSFIX=1"
    if /I "%%~A"=="/notlsfix" set "NOTLSFIX=1"
    if /I "%%~A"=="-notlsfix" set "NOTLSFIX=1"
)

net session >nul 2>&1
if not errorlevel 1 goto :elevated

echo Requesting Administrator privileges...
set "ARGS="
if "%QUIET%"=="1" set "ARGS=/quiet"
if "%NORESTART%"=="1" (
    if defined ARGS (set "ARGS=%ARGS% /norestart") else (set "ARGS=/norestart")
)
if "%NOWINSAT%"=="1" (
    if defined ARGS (set "ARGS=%ARGS% /nowinsat") else (set "ARGS=/nowinsat")
)
if "%TLSFIX%"=="1" (
    if defined ARGS (set "ARGS=%ARGS% /tlsfix") else (set "ARGS=/tlsfix")
)
if "%NOTLSFIX%"=="1" (
    if defined ARGS (set "ARGS=%ARGS% /notlsfix") else (set "ARGS=/notlsfix")
)

set "ELEV_VBS=%TEMP%\vag_elevate_%RANDOM%_%RANDOM%.vbs"
> "%ELEV_VBS%" echo Set sh = CreateObject("Shell.Application")
>> "%ELEV_VBS%" echo args = ""
>> "%ELEV_VBS%" echo If WScript.Arguments.Count = 2 Then args = WScript.Arguments(1)
>> "%ELEV_VBS%" echo sh.ShellExecute WScript.Arguments(0), args, "", "runas", 1
if defined ARGS (
    cscript //nologo "%ELEV_VBS%" "%SELF%" "%ARGS%"
) else (
    cscript //nologo "%ELEV_VBS%" "%SELF%"
)
set "ELEV_RC=%errorlevel%"
del /f /q "%ELEV_VBS%" >nul 2>&1
if not "%ELEV_RC%"=="0" (
    echo ERROR: Automatic elevation failed ^(exit code %ELEV_RC%^).
    echo Please right-click InstallTools.bat and select "Run as administrator".
    if "%QUIET%"=="0" pause
)
exit /b %ELEV_RC%

:elevated
set "SCRIPT_DIR=%~dp0"
set "ROOT=%SCRIPT_DIR%"
if not exist "%ROOT%drivers\viogpu3d\viogpu3d.inf" if exist "%SCRIPT_DIR%..\drivers\viogpu3d\viogpu3d.inf" (
    for %%I in ("%SCRIPT_DIR%..") do set "ROOT=%%~fI"
)
if not "%ROOT:~-1%"=="\" set "ROOT=%ROOT%\"

set "NATIVE_PF=%ProgramFiles%"
if defined ProgramW6432 set "NATIVE_PF=%ProgramW6432%"
set "AGENT_DIR=%NATIVE_PF%\Virtual Aero Glass"
set "VAG_DATA_DIR=%ProgramData%\VirtualAeroGlass"
if not exist "%VAG_DATA_DIR%" mkdir "%VAG_DATA_DIR%" >nul 2>&1
set "INSTALL_LOG=%VAG_DATA_DIR%\install.log"
set "NEEDS_REBOOT=0"

> "%INSTALL_LOG%" echo === Virtual Aero Glass Guest Tools (InstallTools.bat) ===
>> "%INSTALL_LOG%" echo ISO Root: %ROOT%

echo ============================================================
echo   Virtual Aero Glass - Windows Guest Tools Installer
echo ============================================================
echo.

set "ARCH=x64"
if /I "%PROCESSOR_ARCHITECTURE%"=="x86" if not defined PROCESSOR_ARCHITEW6432 set "ARCH=x86"
if /I "%ARCH%"=="x86" (
    set "DRV_INF=%ROOT%drivers\viogpu3d-x86\viogpu3d.inf"
    set "AGENT_SRC=%ROOT%agent\vag-agent-x86.exe"
) else (
    set "DRV_INF=%ROOT%drivers\viogpu3d\viogpu3d.inf"
    set "AGENT_SRC=%ROOT%agent\vag-agent.exe"
)
echo Target architecture: %ARCH%
>> "%INSTALL_LOG%" echo Target architecture: %ARCH%
if not exist "%DRV_INF%" (
    echo ERROR: Driver INF not found for %ARCH%: %DRV_INF%
    >> "%INSTALL_LOG%" echo ERROR: Driver INF not found for %ARCH%: %DRV_INF%
    goto :fail
)
if not exist "%AGENT_SRC%" (
    echo ERROR: Guest Agent executable not found for %ARCH%: %AGENT_SRC%
    >> "%INSTALL_LOG%" echo ERROR: Guest Agent executable not found for %ARCH%: %AGENT_SRC%
    goto :fail
)

set "WIN_VER=unknown"
set "WIN_MAJOR="
set "WIN_MAJOR_DEC="
for /f "tokens=3" %%M in ('reg query "HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion" /v CurrentMajorVersionNumber 2^>nul ^| findstr /I "CurrentMajorVersionNumber"') do set "WIN_MAJOR=%%M"
if defined WIN_MAJOR set /a WIN_MAJOR_DEC=%WIN_MAJOR% 2>nul
if defined WIN_MAJOR_DEC set "WIN_VER=%WIN_MAJOR_DEC%.0"
if "%WIN_VER%"=="unknown" (
    for /f "tokens=3" %%V in ('reg query "HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion" /v CurrentVersion 2^>nul ^| findstr /I "CurrentVersion"') do set "WIN_VER=%%V"
)
>> "%INSTALL_LOG%" echo Detected Windows NT version: %WIN_VER%

if not exist "%ROOT%cert\WDKTestCert.cer" goto :skip_cert
echo [1/5] Installing driver test certificate...
certutil -addstore -f Root "%ROOT%cert\WDKTestCert.cer" >nul
if errorlevel 1 (
    echo ERROR: Failed to add certificate to Trusted Root store.
    >> "%INSTALL_LOG%" echo ERROR: Failed to add certificate to Trusted Root store.
    goto :fail
)
certutil -addstore -f TrustedPublisher "%ROOT%cert\WDKTestCert.cer" >nul
if errorlevel 1 (
    echo ERROR: Failed to add certificate to Trusted Publishers store.
    >> "%INSTALL_LOG%" echo ERROR: Failed to add certificate to Trusted Publishers store.
    goto :fail
)
>> "%INSTALL_LOG%" echo [OK] Installed WDKTestCert.cer
goto :after_cert

:skip_cert
echo [1/5] Skipping certificate step: cert\WDKTestCert.cer not found.

:after_cert

echo [2/5] Enabling Windows test-signing mode...
set "TESTSIGNING_ACTIVE=0"
reg query "HKLM\SYSTEM\CurrentControlSet\Control" /v SystemStartOptions 2>nul | findstr /I "TESTSIGNING" >nul
if not errorlevel 1 set "TESTSIGNING_ACTIVE=1"
bcdedit /set testsigning on >nul
if errorlevel 1 (
    echo ERROR: bcdedit /set testsigning on failed.
    >> "%INSTALL_LOG%" echo ERROR: bcdedit /set testsigning on failed.
    goto :fail
)
if "%TESTSIGNING_ACTIVE%"=="1" (
    echo       Test-signing mode is already active for this boot.
    >> "%INSTALL_LOG%" echo [OK] Test-signing already active
) else (
    echo       Test-signing mode enabled in BCD ^(reboot required before WDDM 1.1 driver loads^).
    >> "%INSTALL_LOG%" echo [OK] Test-signing enabled ^(reboot required^)
    set "NEEDS_REBOOT=1"
)

echo [3/5] Installing WDDM 1.1 Aero Glass display driver (%ARCH%)...
pnputil -i -a "%DRV_INF%"
set "PNPRC=%errorlevel%"
if "%PNPRC%"=="3010" set "NEEDS_REBOOT=1"
if not "%PNPRC%"=="0" if not "%PNPRC%"=="3010" if not "%PNPRC%"=="259" (
    echo ERROR: pnputil failed with exit code %PNPRC%.
    >> "%INSTALL_LOG%" echo ERROR: pnputil failed with exit code %PNPRC%.
    goto :fail
)
>> "%INSTALL_LOG%" echo [OK] pnputil exit code %PNPRC%

echo [4/5] Configuring WebClient for Shared Folders...
reg add "HKLM\SYSTEM\CurrentControlSet\Services\WebClient\Parameters" /v BasicAuthLevel /t REG_DWORD /d 2 /f >nul
reg add "HKLM\SYSTEM\CurrentControlSet\Services\WebClient\Parameters" /v FileSizeLimitInBytes /t REG_DWORD /d 4294967295 /f >nul
reg add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System" /v EnableLinkedConnections /t REG_DWORD /d 1 /f >nul
sc config WebClient start= auto >nul 2>&1
net stop WebClient >nul 2>&1
net start WebClient >nul 2>&1
>> "%INSTALL_LOG%" echo [OK] Configured WebClient

echo [5/5] Installing Virtual Aero Glass Guest Agent (%ARCH%)...
if not exist "%AGENT_DIR%" mkdir "%AGENT_DIR%"
taskkill /F /IM vag-agent.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul
copy /Y "%AGENT_SRC%" "%AGENT_DIR%\vag-agent.exe" >nul
if errorlevel 1 (
    echo ERROR: Failed to copy vag-agent.exe.
    >> "%INSTALL_LOG%" echo ERROR: Failed to copy vag-agent.exe.
    goto :fail
)

icacls "%VAG_DATA_DIR%" /grant *S-1-5-32-545:(OI)(CI)M /T >nul 2>&1

set "TLS_BAT_SRC="
if exist "%SCRIPT_DIR%InstallTLSFix.bat" set "TLS_BAT_SRC=%SCRIPT_DIR%InstallTLSFix.bat"
if not defined TLS_BAT_SRC if exist "%ROOT%tools\InstallTLSFix.bat" set "TLS_BAT_SRC=%ROOT%tools\InstallTLSFix.bat"
if not defined TLS_BAT_SRC if exist "%ROOT%InstallTLSFix.bat" set "TLS_BAT_SRC=%ROOT%InstallTLSFix.bat"
if defined TLS_BAT_SRC (
    copy /Y "%TLS_BAT_SRC%" "%AGENT_DIR%\InstallTLSFix.bat" >nul
)
if exist "%ROOT%certs" (
    if not exist "%AGENT_DIR%\certs" mkdir "%AGENT_DIR%\certs" >nul 2>&1
    if exist "%ROOT%certs\roots.sst" copy /Y "%ROOT%certs\roots.sst" "%AGENT_DIR%\certs\roots.sst" >nul 2>&1
    if exist "%ROOT%certs\*.cer" copy /Y "%ROOT%certs\*.cer" "%AGENT_DIR%\certs\" >nul 2>&1
    if exist "%ROOT%certs\*.crt" copy /Y "%ROOT%certs\*.crt" "%AGENT_DIR%\certs\" >nul 2>&1
    if exist "%ROOT%certs\BUNDLE_VERSION.txt" copy /Y "%ROOT%certs\BUNDLE_VERSION.txt" "%AGENT_DIR%\certs\BUNDLE_VERSION.txt" >nul 2>&1
)

call :register_logon_task "VAGGuestAgent" "%AGENT_DIR%\vag-agent.exe" "" 0 "PT0S" 1
if errorlevel 1 (
    echo ERROR: Failed to register VAGGuestAgent scheduled task.
    >> "%INSTALL_LOG%" echo ERROR: Failed to register VAGGuestAgent scheduled task.
    goto :fail
)
echo       Registered battery-safe logon task VAGGuestAgent.
>> "%INSTALL_LOG%" echo [OK] Registered VAGGuestAgent

call :register_system_task "VAGClockSync" "%AGENT_DIR%\vag-agent.exe" "--apply-clock-file" "PT1M"
if errorlevel 1 (
    echo       [WARN] Could not register on-demand VAGClockSync task; automatic guest clock sync may require elevated privileges.
) else (
    echo       Registered on-demand elevated task VAGClockSync.
)

call :register_system_task "VAGApplyTLSFix" "%AGENT_DIR%\vag-agent.exe" "--apply-tls-fix" "PT5M"
if errorlevel 1 (
    echo       [WARN] Could not register on-demand VAGApplyTLSFix task; run Setup.exe or InstallTLSFix.bat as Administrator when needed.
) else (
    echo       Registered on-demand elevated task VAGApplyTLSFix.
)

sc query VAGPreLogonDPI >nul 2>&1
if errorlevel 1 (
    sc create VAGPreLogonDPI binPath= "\"%AGENT_DIR%\vag-agent.exe\" --dpi-service" start= auto group= "Event Log" DisplayName= "Virtual Aero Glass Pre-Logon DPI Sync" >nul 2>&1
) else (
    sc stop VAGPreLogonDPI >nul 2>&1
    sc config VAGPreLogonDPI binPath= "\"%AGENT_DIR%\vag-agent.exe\" --dpi-service" start= auto group= "Event Log" DisplayName= "Virtual Aero Glass Pre-Logon DPI Sync" >nul 2>&1
)
if errorlevel 1 (
    echo       [WARN] Could not register VAGPreLogonDPI boot service; pre-logon DPI sync will fall back to interactive agent.
) else (
    echo       Registered early-boot service VAGPreLogonDPI.
)

set "IS_LEGACY_TLS_OS=0"
if "%WIN_VER%"=="6.0" set "IS_LEGACY_TLS_OS=1"
if "%WIN_VER%"=="6.1" set "IS_LEGACY_TLS_OS=1"

if "%TLSFIX%"=="1" if "%IS_LEGACY_TLS_OS%"=="1" (
    echo.
    echo Applying modern HTTPS ^(TLS 1.2 + Root CA^) configuration...
    "%AGENT_DIR%\vag-agent.exe" --apply-tls-fix
    reg query "HKLM\SOFTWARE\VirtualAeroGlass\Session" /v TLSRebootPending >nul 2>&1
    if not errorlevel 1 set "NEEDS_REBOOT=1"
    >> "%INSTALL_LOG%" echo [OK] Applied Modern HTTPS configuration
)

echo.
echo Installation completed successfully!
if "%NEEDS_REBOOT%"=="1" (
    echo NOTE: A reboot is required so Windows activates test-signing and loads the WDDM 1.1 driver.
)
echo NOTE: The "Test Mode" corner watermark is expected because the open-source viogpu3d driver is test-signed.
echo NOTE: After reboot, Windows 7 enables Aero Glass once Windows Experience Index runs ("winsat formal").
if "%QUIET%"=="1" goto :launch_agent
if "%NORESTART%"=="1" goto :launch_agent

if "%TLSFIX%"=="1" goto :after_tlsfix
if "%NOTLSFIX%"=="1" goto :after_tlsfix
if "%IS_LEGACY_TLS_OS%"=="0" goto :after_tlsfix
echo.
set "TLS_CHOICE=Y"
set /p "TLS_CHOICE=Enable modern HTTPS (TLS 1.2 + updated Root CAs) for Windows 7/Vista? [Y/n]: "
if /I "%TLS_CHOICE%"=="YES" set "TLS_CHOICE=Y"
if /I "%TLS_CHOICE%"=="Y" (
    "%AGENT_DIR%\vag-agent.exe" --apply-tls-fix
    reg query "HKLM\SOFTWARE\VirtualAeroGlass\Session" /v TLSRebootPending >nul 2>&1
    if not errorlevel 1 set "NEEDS_REBOOT=1"
    >> "%INSTALL_LOG%" echo [OK] Applied Modern HTTPS configuration
) else (
    echo       Skipped modern HTTPS setup. You can enable it later via Settings or by running tools\InstallTLSFix.bat.
)

:after_tlsfix

if "%NOWINSAT%"=="1" goto :after_winsat
if "%IS_LEGACY_TLS_OS%"=="0" goto :after_winsat
if exist "%WINDIR%\Performance\WinSAT\DataStore\*Formal.Assessment*.xml" (
    echo.
    echo Existing WinSAT Aero performance rating detected; skipping winsat scheduling.
    goto :after_winsat
)
echo.
set "WINSAT_CHOICE=Y"
set /p "WINSAT_CHOICE=Schedule one-time winsat formal after next logon to activate Aero Glass? [Y/n]: "
if /I "%WINSAT_CHOICE%"=="YES" set "WINSAT_CHOICE=Y"
if /I "%WINSAT_CHOICE%"=="Y" (
    call :register_logon_task "VAGWinSATOnce" "%SystemRoot%\System32\cmd.exe" "/c schtasks /Delete /F /TN VAGWinSATOnce & winsat formal" 1 "PT30M" 0
    if errorlevel 1 (
        echo       Could not schedule winsat automatically. After reboot, run "winsat formal" as Administrator.
    ) else (
        echo       Scheduled one-time battery-safe "winsat formal" at next logon.
        >> "%INSTALL_LOG%" echo [OK] Scheduled VAGWinSATOnce
    )
) else (
    echo       Skipped scheduling winsat. After reboot, run "winsat formal" as Administrator ^(or click "Rate this computer" in System Properties^) if Aero Glass is not yet active.
)

:after_winsat

:launch_agent
schtasks /Run /TN "VAGGuestAgent" >nul 2>&1
if errorlevel 1 (
    start "" "%AGENT_DIR%\vag-agent.exe"
)
>> "%INSTALL_LOG%" echo [OK] Launched VAGGuestAgent
>> "%INSTALL_LOG%" echo === Completed ^(NEEDS_REBOOT=%NEEDS_REBOOT%^) ===

if "%QUIET%"=="1" goto :done
if "%NORESTART%"=="1" goto :done

echo.
if "%NEEDS_REBOOT%"=="1" (
    set "REBOOT_CHOICE=Y"
    set /p "REBOOT_CHOICE=Restart Windows now to activate WDDM Aero Glass? [Y/n]: "
) else (
    set "REBOOT_CHOICE=N"
    set /p "REBOOT_CHOICE=Restart Windows now? [y/N]: "
)
if /I "%REBOOT_CHOICE%"=="YES" set "REBOOT_CHOICE=Y"
if /I "%REBOOT_CHOICE%"=="Y" (
    shutdown /r /t 3
)

:done
if "%NEEDS_REBOOT%"=="1" exit /b 3010
exit /b 0

:register_logon_task
setlocal
set "TNAME=%~1"
set "TEXE=%~2"
set "TARGS=%~3"
set "TRUNLEVEL=%~4"
set "TLIMIT=%~5"
set "TALLUSERS=%~6"
set "TASK_VBS=%TEMP%\vag_logon_task_%RANDOM%_%RANDOM%.vbs"
> "%TASK_VBS%" echo On Error Resume Next
>> "%TASK_VBS%" echo Set svc = CreateObject("Schedule.Service")
>> "%TASK_VBS%" echo svc.Connect
>> "%TASK_VBS%" echo If Err.Number ^<^> 0 Then WScript.Quit 1
>> "%TASK_VBS%" echo Set folder = svc.GetFolder("\")
>> "%TASK_VBS%" echo Set td = svc.NewTask(0)
>> "%TASK_VBS%" echo td.RegistrationInfo.Author = "Virtual Aero Glass"
>> "%TASK_VBS%" echo Set trig = td.Triggers.Create(9)
>> "%TASK_VBS%" echo trig.Enabled = True
>> "%TASK_VBS%" echo td.Principal.RunLevel = CLng(WScript.Arguments(3))
>> "%TASK_VBS%" echo td.Settings.Enabled = True
>> "%TASK_VBS%" echo td.Settings.AllowDemandStart = True
>> "%TASK_VBS%" echo td.Settings.DisallowStartIfOnBatteries = False
>> "%TASK_VBS%" echo td.Settings.StopIfGoingOnBatteries = False
>> "%TASK_VBS%" echo td.Settings.ExecutionTimeLimit = WScript.Arguments(4)
>> "%TASK_VBS%" echo td.Settings.MultipleInstances = 2
>> "%TASK_VBS%" echo Set act = td.Actions.Create(0)
>> "%TASK_VBS%" echo act.Path = WScript.Arguments(1)
>> "%TASK_VBS%" echo If Len(WScript.Arguments(2)) ^> 0 Then act.Arguments = WScript.Arguments(2)
>> "%TASK_VBS%" echo Err.Clear
>> "%TASK_VBS%" echo If WScript.Arguments(5) = "1" Then
>> "%TASK_VBS%" echo   td.Principal.GroupId = "S-1-5-4"
>> "%TASK_VBS%" echo   td.Principal.LogonType = 4
>> "%TASK_VBS%" echo   folder.RegisterTaskDefinition WScript.Arguments(0), td, 6, "S-1-5-4", Empty, 4
>> "%TASK_VBS%" echo Else
>> "%TASK_VBS%" echo   Err.Raise 1
>> "%TASK_VBS%" echo End If
>> "%TASK_VBS%" echo If Err.Number ^<^> 0 Then
>> "%TASK_VBS%" echo   Err.Clear
>> "%TASK_VBS%" echo   Set net = CreateObject("WScript.Network")
>> "%TASK_VBS%" echo   uid = net.UserDomain ^& "\" ^& net.UserName
>> "%TASK_VBS%" echo   td.Principal.GroupId = ""
>> "%TASK_VBS%" echo   td.Principal.UserId = uid
>> "%TASK_VBS%" echo   td.Principal.LogonType = 3
>> "%TASK_VBS%" echo   folder.RegisterTaskDefinition WScript.Arguments(0), td, 6, uid, Empty, 3
>> "%TASK_VBS%" echo   If Err.Number ^<^> 0 Then WScript.Quit 2
>> "%TASK_VBS%" echo End If
>> "%TASK_VBS%" echo WScript.Quit 0
cscript //nologo "%TASK_VBS%" "%TNAME%" "%TEXE%" "%TARGS%" "%TRUNLEVEL%" "%TLIMIT%" "%TALLUSERS%" >nul 2>&1
set "TASK_RC=%errorlevel%"
del /f /q "%TASK_VBS%" >nul 2>&1
endlocal & exit /b %TASK_RC%

:register_system_task
setlocal
set "TNAME=%~1"
set "TEXE=%~2"
set "TARGS=%~3"
set "TLIMIT=%~4"
set "TASK_VBS=%TEMP%\vag_task_%RANDOM%_%RANDOM%.vbs"
> "%TASK_VBS%" echo On Error Resume Next
>> "%TASK_VBS%" echo Set svc = CreateObject("Schedule.Service")
>> "%TASK_VBS%" echo svc.Connect
>> "%TASK_VBS%" echo If Err.Number ^<^> 0 Then WScript.Quit 1
>> "%TASK_VBS%" echo Set folder = svc.GetFolder("\")
>> "%TASK_VBS%" echo Set td = svc.NewTask(0)
>> "%TASK_VBS%" echo td.RegistrationInfo.Author = "Virtual Aero Glass"
>> "%TASK_VBS%" echo td.Principal.UserId = "S-1-5-18"
>> "%TASK_VBS%" echo td.Principal.LogonType = 5
>> "%TASK_VBS%" echo td.Principal.RunLevel = 1
>> "%TASK_VBS%" echo td.Settings.Enabled = True
>> "%TASK_VBS%" echo td.Settings.AllowDemandStart = True
>> "%TASK_VBS%" echo td.Settings.DisallowStartIfOnBatteries = False
>> "%TASK_VBS%" echo td.Settings.StopIfGoingOnBatteries = False
>> "%TASK_VBS%" echo td.Settings.ExecutionTimeLimit = WScript.Arguments(3)
>> "%TASK_VBS%" echo Set act = td.Actions.Create(0)
>> "%TASK_VBS%" echo act.Path = WScript.Arguments(1)
>> "%TASK_VBS%" echo act.Arguments = WScript.Arguments(2)
>> "%TASK_VBS%" echo sddl = "D:(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;AU)"
>> "%TASK_VBS%" echo Err.Clear
>> "%TASK_VBS%" echo Set regTask = folder.RegisterTaskDefinition(WScript.Arguments(0), td, 6, "S-1-5-18", Empty, 5, sddl)
>> "%TASK_VBS%" echo If Err.Number ^<^> 0 Then
>> "%TASK_VBS%" echo   Err.Clear
>> "%TASK_VBS%" echo   Set regTask = folder.RegisterTaskDefinition(WScript.Arguments(0), td, 6, "S-1-5-18", Empty, 5)
>> "%TASK_VBS%" echo   If Err.Number ^<^> 0 Then WScript.Quit 2
>> "%TASK_VBS%" echo   regTask.SetSecurityDescriptor sddl, 0
>> "%TASK_VBS%" echo End If
>> "%TASK_VBS%" echo WScript.Quit 0
cscript //nologo "%TASK_VBS%" "%TNAME%" "%TEXE%" "%TARGS%" "%TLIMIT%" >nul 2>&1
set "TASK_RC=%errorlevel%"
del /f /q "%TASK_VBS%" >nul 2>&1
endlocal & exit /b %TASK_RC%

:fail
echo.
echo Installation failed. See %INSTALL_LOG% for details.
if "%QUIET%"=="0" pause
exit /b 1
