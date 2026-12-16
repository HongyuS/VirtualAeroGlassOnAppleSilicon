@echo off
setlocal EnableExtensions

set "SELF=%~f0"
set "QUIET=0"
for %%A in (%*) do (
    if /I "%%~A"=="/quiet" set "QUIET=1"
    if /I "%%~A"=="-quiet" set "QUIET=1"
)

net session >nul 2>&1
if not errorlevel 1 goto :elevated

if "%QUIET%"=="1" (
    echo ERROR: Administrator privileges are required to run InstallTLSFix.bat in /quiet mode.
    exit /b 1
)

echo Requesting Administrator privileges...
set "ELEV_VBS=%TEMP%\vag_tls_elev_%RANDOM%_%RANDOM%.vbs"
> "%ELEV_VBS%" echo Set sh = CreateObject("Shell.Application")
>> "%ELEV_VBS%" echo sh.ShellExecute WScript.Arguments(0), "", "", "runas", 1
cscript //nologo "%ELEV_VBS%" "%SELF%"
set "ELEV_RC=%errorlevel%"
del /f /q "%ELEV_VBS%" >nul 2>&1
if not "%ELEV_RC%"=="0" (
    echo ERROR: Automatic elevation failed ^(exit code %ELEV_RC%^).
    echo Please right-click InstallTLSFix.bat and select "Run as administrator".
    pause
)
exit /b %ELEV_RC%

:elevated
set "ROOT=%~dp0"
set "WIN_VER=unknown"
for /f "tokens=3" %%V in ('reg query "HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion" /v CurrentVersion 2^>nul ^| findstr /I "CurrentVersion"') do set "WIN_VER=%%V"

echo ============================================================
echo   Virtual Aero Glass - Modern HTTPS ^(TLS 1.2 + Root CA^) Fix
echo ============================================================
echo Detected Windows NT version: %WIN_VER%
echo.

echo [1/4] Enabling Schannel TLS 1.1 and TLS 1.2 client protocols...
reg add "HKLM\SYSTEM\CurrentControlSet\Control\SecurityProviders\SCHANNEL\Protocols\TLS 1.1\Client" /v DisabledByDefault /t REG_DWORD /d 0 /f >nul
if errorlevel 1 goto :fail
reg add "HKLM\SYSTEM\CurrentControlSet\Control\SecurityProviders\SCHANNEL\Protocols\TLS 1.1\Client" /v Enabled /t REG_DWORD /d 1 /f >nul
if errorlevel 1 goto :fail
reg add "HKLM\SYSTEM\CurrentControlSet\Control\SecurityProviders\SCHANNEL\Protocols\TLS 1.2\Client" /v DisabledByDefault /t REG_DWORD /d 0 /f >nul
if errorlevel 1 goto :fail
reg add "HKLM\SYSTEM\CurrentControlSet\Control\SecurityProviders\SCHANNEL\Protocols\TLS 1.2\Client" /v Enabled /t REG_DWORD /d 1 /f >nul
if errorlevel 1 goto :fail

echo [2/4] Enabling TLS 1.1 and TLS 1.2 in WinHTTP and Internet Settings ^(0xA80^)...
reg add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Internet Settings\WinHttp" /v DefaultSecureProtocols /t REG_DWORD /d 2688 /f >nul
if errorlevel 1 goto :fail
reg add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Internet Settings" /v SecureProtocols /t REG_DWORD /d 2688 /f >nul
if errorlevel 1 goto :fail
if exist "%SystemRoot%\SysWOW64" (
    reg add "HKLM\SOFTWARE\Wow6432Node\Microsoft\Windows\CurrentVersion\Internet Settings\WinHttp" /v DefaultSecureProtocols /t REG_DWORD /d 2688 /f >nul
    reg add "HKLM\SOFTWARE\Wow6432Node\Microsoft\Windows\CurrentVersion\Internet Settings" /v SecureProtocols /t REG_DWORD /d 2688 /f >nul
)
reg add "HKCU\Software\Microsoft\Windows\CurrentVersion\Internet Settings" /v SecureProtocols /t REG_DWORD /d 2688 /f >nul 2>&1

echo [3/4] Checking Windows TLS 1.2 prerequisite update status...
set "WINHTTP_VER="
set "VER_VBS=%TEMP%\vag_ver_%RANDOM%_%RANDOM%.vbs"
> "%VER_VBS%" echo Set fso = CreateObject("Scripting.FileSystemObject")
>> "%VER_VBS%" echo If fso.FileExists(WScript.Arguments(0)) Then WScript.Echo fso.GetFileVersion(WScript.Arguments(0))
for /f "usebackq delims=" %%I in (`cscript //nologo "%VER_VBS%" "%SystemRoot%\System32\winhttp.dll" 2^>nul`) do set "WINHTTP_VER=%%I"
del /f /q "%VER_VBS%" >nul 2>&1
if defined WINHTTP_VER echo       winhttp.dll version: %WINHTTP_VER%

set "KB_PRESENT=0"
if "%WIN_VER%"=="6.1" goto :check_win7
if "%WIN_VER%"=="6.0" goto :check_vista
echo       [OK] Non-6.0/6.1 Windows version detected; registry settings applied.
goto :after_kb_check

:check_win7
reg query "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Component Based Servicing\Packages" 2>nul | findstr /I "KB3140245 KB3125574" >nul
if not errorlevel 1 set "KB_PRESENT=1"
if "%KB_PRESENT%"=="0" if defined WINHTTP_VER (
    for /f "tokens=4 delims=." %%R in ("%WINHTTP_VER%") do (
        if %%R GEQ 23375 set "KB_PRESENT=1"
    )
)
if "%KB_PRESENT%"=="1" (
    echo       [OK] Windows 7 TLS 1.2 WinHTTP update ^(KB3140245 or superseding rollup^) detected.
) else (
    echo       [NOTE] KB3140245 was not detected ^(winhttp.dll %WINHTTP_VER%^).
    echo              Registry keys were applied, but WinHTTP default TLS 1.2 on Windows 7 SP1
    echo              also requires Microsoft update KB3140245 ^(available from Microsoft Update Catalog^).
)
goto :after_kb_check

:check_vista
reg query "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Component Based Servicing\Packages" 2>nul | findstr /I "KB4019276" >nul
if not errorlevel 1 set "KB_PRESENT=1"
if "%KB_PRESENT%"=="0" if defined WINHTTP_VER (
    for /f "tokens=4 delims=." %%R in ("%WINHTTP_VER%") do (
        if %%R GEQ 24088 set "KB_PRESENT=1"
    )
)
if "%KB_PRESENT%"=="1" (
    echo       [OK] Windows Vista / Server 2008 TLS 1.2 update ^(KB4019276^) detected.
) else (
    echo       [NOTE] KB4019276 was not detected.
    echo              Windows Vista SP2 requires KB4019276 ^(Server 2008 SP2 TLS 1.2 update^) in addition
    echo              to these registry keys for native Schannel TLS 1.2 support.
)

:after_kb_check

echo [4/4] Importing bundled Root CA certificates ^(if present^)...
set "CERTS_IMPORTED=0"
set "CERTS_FAILED=0"
if exist "%ROOT%certs\roots.sst" (
    echo       Importing certs\roots.sst into Trusted Root Certification Authorities...
    certutil -addstore -f Root "%ROOT%certs\roots.sst" >nul 2>&1
    if errorlevel 1 (
        echo       [WARN] certutil returned an error while importing certs\roots.sst.
        set /a CERTS_FAILED+=1
    ) else (
        set /a CERTS_IMPORTED+=1
    )
)
if exist "%ROOT%certs\*.cer" (
    for %%C in ("%ROOT%certs\*.cer") do (
        certutil -addstore -f Root "%%~fC" >nul 2>&1
        if errorlevel 1 (
            set /a CERTS_FAILED+=1
        ) else (
            set /a CERTS_IMPORTED+=1
        )
    )
)
if exist "%ROOT%certs\*.crt" (
    for %%C in ("%ROOT%certs\*.crt") do (
        certutil -addstore -f Root "%%~fC" >nul 2>&1
        if errorlevel 1 (
            set /a CERTS_FAILED+=1
        ) else (
            set /a CERTS_IMPORTED+=1
        )
    )
)
if "%CERTS_IMPORTED%"=="0" if "%CERTS_FAILED%"=="0" (
    echo       No bundled Root CA files found in "%ROOT%certs\".
) else (
    echo       Imported %CERTS_IMPORTED% Root CA bundle^(s^)/certificate^(s^) ^(failed: %CERTS_FAILED%^).
)

if defined ProgramData (
    if not exist "%ProgramData%\VirtualAeroGlass" mkdir "%ProgramData%\VirtualAeroGlass" >nul 2>&1
    > "%ProgramData%\VirtualAeroGlass\tls_fix.done" echo OK
)

echo.
echo Modern HTTPS ^(TLS 1.2 + Root CA^) configuration completed!
echo NOTE: Restart Windows so Schannel activates TLS 1.2 system-wide.
if "%QUIET%"=="0" pause
exit /b 0

:fail
if defined ProgramData (
    if not exist "%ProgramData%\VirtualAeroGlass" mkdir "%ProgramData%\VirtualAeroGlass" >nul 2>&1
    > "%ProgramData%\VirtualAeroGlass\tls_fix.done" echo FAIL
)
echo.
echo ERROR: Failed to update TLS 1.2 registry settings.
if "%QUIET%"=="0" pause
exit /b 1
