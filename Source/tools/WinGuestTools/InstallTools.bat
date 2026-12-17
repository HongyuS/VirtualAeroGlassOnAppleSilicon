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
set "ROOT=%~dp0"
set "AGENT_DIR=%ProgramFiles%\Virtual Aero Glass"
set "NEEDS_REBOOT=0"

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
if not exist "%DRV_INF%" (
    echo ERROR: Driver INF not found for %ARCH%: %DRV_INF%
    goto :fail
)
if not exist "%AGENT_SRC%" (
    echo ERROR: Guest Agent executable not found for %ARCH%: %AGENT_SRC%
    goto :fail
)

if not exist "%ROOT%cert\WDKTestCert.cer" goto :skip_cert
echo [1/5] Installing driver test certificate...
certutil -addstore -f Root "%ROOT%cert\WDKTestCert.cer" >nul
if errorlevel 1 (
    echo ERROR: Failed to add certificate to Trusted Root store.
    goto :fail
)
certutil -addstore -f TrustedPublisher "%ROOT%cert\WDKTestCert.cer" >nul
if errorlevel 1 (
    echo ERROR: Failed to add certificate to Trusted Publishers store.
    goto :fail
)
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
    goto :fail
)
if "%TESTSIGNING_ACTIVE%"=="1" (
    echo       Test-signing mode is already active for this boot.
) else (
    echo       Test-signing mode enabled in BCD ^(reboot required before WDDM 1.1 driver loads^).
    set "NEEDS_REBOOT=1"
)

echo [3/5] Installing WDDM 1.1 Aero Glass display driver (%ARCH%)...
pnputil -i -a "%DRV_INF%"
set "PNPRC=%errorlevel%"
if "%PNPRC%"=="3010" set "NEEDS_REBOOT=1"
if not "%PNPRC%"=="0" if not "%PNPRC%"=="3010" if not "%PNPRC%"=="259" (
    echo ERROR: pnputil failed with exit code %PNPRC%.
    goto :fail
)

echo [4/5] Configuring WebClient for Shared Folders...
reg add "HKLM\SYSTEM\CurrentControlSet\Services\WebClient\Parameters" /v BasicAuthLevel /t REG_DWORD /d 2 /f >nul
reg add "HKLM\SYSTEM\CurrentControlSet\Services\WebClient\Parameters" /v FileSizeLimitInBytes /t REG_DWORD /d 4294967295 /f >nul
reg add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System" /v EnableLinkedConnections /t REG_DWORD /d 1 /f >nul
sc config WebClient start= auto >nul 2>&1
net stop WebClient >nul 2>&1
net start WebClient >nul 2>&1

echo [5/5] Installing Virtual Aero Glass Guest Agent (%ARCH%)...
if not exist "%AGENT_DIR%" mkdir "%AGENT_DIR%"
taskkill /F /IM vag-agent.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul
copy /Y "%AGENT_SRC%" "%AGENT_DIR%\vag-agent.exe" >nul
if errorlevel 1 (
    echo ERROR: Failed to copy vag-agent.exe.
    goto :fail
)

schtasks /Create /F /TN "VAGGuestAgent" /TR "\"%AGENT_DIR%\vag-agent.exe\"" /SC ONLOGON /RL LIMITED >nul
if errorlevel 1 (
    echo ERROR: Failed to register VAGGuestAgent scheduled task.
    goto :fail
)

set "VAG_DATA_DIR=%ProgramData%\VirtualAeroGlass"
if not exist "%VAG_DATA_DIR%" mkdir "%VAG_DATA_DIR%" >nul 2>&1
icacls "%VAG_DATA_DIR%" /grant *S-1-5-32-545:(OI)(CI)M /T >nul 2>&1

if exist "%ROOT%InstallTLSFix.bat" (
    copy /Y "%ROOT%InstallTLSFix.bat" "%AGENT_DIR%\InstallTLSFix.bat" >nul
)
if exist "%ROOT%certs" (
    if not exist "%AGENT_DIR%\certs" mkdir "%AGENT_DIR%\certs" >nul 2>&1
    if exist "%ROOT%certs\roots.sst" copy /Y "%ROOT%certs\roots.sst" "%AGENT_DIR%\certs\roots.sst" >nul 2>&1
    if exist "%ROOT%certs\*.cer" copy /Y "%ROOT%certs\*.cer" "%AGENT_DIR%\certs\" >nul 2>&1
    if exist "%ROOT%certs\*.crt" copy /Y "%ROOT%certs\*.crt" "%AGENT_DIR%\certs\" >nul 2>&1
)

call :register_system_task "VAGClockSync" "%AGENT_DIR%\vag-agent.exe" "--apply-clock-file" "PT1M"
if errorlevel 1 (
    echo       [WARN] Could not register on-demand VAGClockSync task; automatic guest clock sync may require elevated privileges.
) else (
    echo       Registered on-demand elevated task VAGClockSync.
)

if exist "%AGENT_DIR%\InstallTLSFix.bat" (
    call :register_system_task "VAGApplyTLSFix" "%SystemRoot%\System32\cmd.exe" "BATCH:%AGENT_DIR%\InstallTLSFix.bat" "PT5M"
    if errorlevel 1 (
        echo       [WARN] Could not register on-demand VAGApplyTLSFix task; run InstallTLSFix.bat as Administrator when needed.
    ) else (
        echo       Registered on-demand elevated task VAGApplyTLSFix.
    )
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

schtasks /Run /TN "VAGGuestAgent" >nul 2>&1
if errorlevel 1 (
    start "" "%AGENT_DIR%\vag-agent.exe"
)

if "%TLSFIX%"=="1" if exist "%AGENT_DIR%\InstallTLSFix.bat" (
    echo.
    echo Applying modern HTTPS ^(TLS 1.2 + Root CA^) configuration...
    call "%AGENT_DIR%\InstallTLSFix.bat" /quiet
)

echo.
echo Installation completed successfully!
if "%NEEDS_REBOOT%"=="1" (
    echo NOTE: A reboot is required so Windows activates test-signing and loads the WDDM 1.1 driver.
)
echo NOTE: The "Test Mode" corner watermark is expected because the open-source viogpu3d driver is test-signed.
echo NOTE: After reboot, Windows 7 enables Aero Glass once Windows Experience Index runs ("winsat formal").
if "%QUIET%"=="1" goto :done
if "%NORESTART%"=="1" goto :done

if "%TLSFIX%"=="1" goto :after_tlsfix
if "%NOTLSFIX%"=="1" goto :after_tlsfix
if not exist "%AGENT_DIR%\InstallTLSFix.bat" goto :after_tlsfix
echo.
set "TLS_CHOICE=Y"
set /p "TLS_CHOICE=Enable modern HTTPS (TLS 1.2 + updated Root CAs) for Windows 7/Vista? [Y/n]: "
if /I "%TLS_CHOICE%"=="YES" set "TLS_CHOICE=Y"
if /I "%TLS_CHOICE%"=="Y" (
    call "%AGENT_DIR%\InstallTLSFix.bat" /quiet
) else (
    echo       Skipped modern HTTPS setup. You can enable it later via Settings or by running InstallTLSFix.bat.
)

:after_tlsfix

if "%NOWINSAT%"=="1" goto :after_winsat
echo.
set "WINSAT_CHOICE=Y"
set /p "WINSAT_CHOICE=Schedule one-time winsat formal after next logon to activate Aero Glass? [Y/n]: "
if /I "%WINSAT_CHOICE%"=="YES" set "WINSAT_CHOICE=Y"
if /I "%WINSAT_CHOICE%"=="Y" (
    schtasks /Create /F /TN "VAGWinSATOnce" /TR "cmd.exe /c winsat formal & schtasks /Delete /F /TN VAGWinSATOnce" /SC ONLOGON /RL HIGHEST >nul 2>&1
    if errorlevel 1 (
        echo       Could not schedule winsat automatically. After reboot, run "winsat formal" as Administrator.
    ) else (
        echo       Scheduled one-time "winsat formal" at next logon.
    )
) else (
    echo       Skipped scheduling winsat. After reboot, run "winsat formal" as Administrator ^(or click "Rate this computer" in System Properties^) if Aero Glass is not yet active.
)

:after_winsat

echo.
set "REBOOT_CHOICE=N"
set /p "REBOOT_CHOICE=Restart Windows now to activate WDDM Aero Glass? [y/N]: "
if /I "%REBOOT_CHOICE%"=="YES" set "REBOOT_CHOICE=Y"
if /I "%REBOOT_CHOICE%"=="Y" (
    shutdown /r /t 3
)

:done
exit /b 0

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
>> "%TASK_VBS%" echo targs = WScript.Arguments(2)
>> "%TASK_VBS%" echo If Left(targs, 6) = "BATCH:" Then
>> "%TASK_VBS%" echo   targs = "/c " ^& Chr(34) ^& Chr(34) ^& Mid(targs, 7) ^& Chr(34) ^& " /quiet" ^& Chr(34)
>> "%TASK_VBS%" echo End If
>> "%TASK_VBS%" echo act.Arguments = targs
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
echo Installation failed.
if "%QUIET%"=="0" pause
exit /b 1
