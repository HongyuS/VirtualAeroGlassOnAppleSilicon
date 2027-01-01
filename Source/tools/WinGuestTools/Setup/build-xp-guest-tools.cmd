@echo off
rem Build and separately test-sign the XP package using its own local certificate.
rem Private signing keys stay in the Windows build machine's CurrentUser store.
setlocal
if "%~1"=="" (
    echo Usage: build-xp-guest-tools.cmd new-output-directory
    exit /b 2
)
set "OUT=%~f1"
if exist "%OUT%" (
    echo Refusing to reuse an existing output directory: "%OUT%"
    exit /b 2
)
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
set "WDK7_PATH=%KIT%"
set "SRC=%~dp0..\..\..\drivers\xp-neptune\"
call "%SRC%build-package.cmd" "%OUT%\build"
if errorlevel 1 exit /b 1
call "%~dp0build-setup-xp.cmd" "%OUT%"
if errorlevel 1 exit /b 1
set "PKG=%OUT%\xp-x86"
mkdir "%PKG%\app-local"
if errorlevel 1 exit /b 1
for %%F in (vagdisp.dll vagvbe.sys xpnpt.sys xpnpt.inf vaggl.dll vagd3d9.dll vagxpdisplay.exe) do (
    copy /y "%OUT%\build\driver\%%F" "%PKG%\" >nul
    if errorlevel 1 exit /b 1
)
for %%F in (d3d9.dll d3d8.dll ddraw.dll opengl32.dll) do (
    copy /y "%OUT%\build\app-local\%%F" "%PKG%\app-local\" >nul
    if errorlevel 1 exit /b 1
)
set "SIGN=%KIT%\bin\x86\signtool.exe"
if not exist "%SIGN%" set "SIGN=%KIT%\bin\selfsign\signtool.exe"
set "CN=Virtual Aero Glass XP Test Driver %RANDOM%-%RANDOM%"
"%KIT%\bin\x86\makecert.exe" -r -n "CN=%CN%" -ss My -sr CurrentUser -a sha1 -sky signature -eku 1.3.6.1.5.5.7.3.3 "%OUT%\xpnpt.cer"
if errorlevel 1 exit /b 1
for %%F in (vagdisp.dll vagvbe.sys xpnpt.sys vaggl.dll vagd3d9.dll vagxpdisplay.exe app-local\d3d9.dll app-local\d3d8.dll app-local\ddraw.dll app-local\opengl32.dll) do (
    "%SIGN%" sign /s My /n "%CN%" "%PKG%\%%F"
    if errorlevel 1 exit /b 1
)
"%KIT%\bin\selfsign\Inf2Cat.exe" /os:XP_X86 /driver:"%PKG%" /verbose
if errorlevel 1 exit /b 1
if not exist "%PKG%\xpnpt.cat" exit /b 1
"%SIGN%" sign /s My /n "%CN%" "%PKG%\xpnpt.cat"
if errorlevel 1 exit /b 1
echo XP Guest Tools signed package: "%PKG%"
exit /b 0
