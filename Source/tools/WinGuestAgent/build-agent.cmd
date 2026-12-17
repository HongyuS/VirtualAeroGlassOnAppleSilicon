@echo off
setlocal enabledelayedexpansion

if defined VAG_REPO (
  set "REPO=%VAG_REPO%"
) else (
  for %%I in ("%~dp0..\..\..") do set "REPO=%%~fI"
)

set "SRC=%REPO%\Source\tools\WinGuestAgent\vag_agent.cpp"
if not "%~1"=="" (
  if /I "%~1"=="x86" (
    set "VAG_AGENT_ARCH=x86"
    set "OUTDIR=%REPO%\Source\Build\Win7-Drivers\agent"
  ) else if /I "%~1"=="x64" (
    set "VAG_AGENT_ARCH=x64"
    set "OUTDIR=%REPO%\Source\Build\Win7-Drivers\agent"
  ) else (
    set "OUTDIR=%~1"
  )
) else if defined VAG_AGENT_OUTDIR (
  set "OUTDIR=%VAG_AGENT_OUTDIR%"
) else (
  set "OUTDIR=%REPO%\Source\Build\Win7-Drivers\agent"
)
if not "%~2"=="" set "VAG_AGENT_ARCH=%~2"
if not defined VAG_AGENT_ARCH set "VAG_AGENT_ARCH=x64"
if not exist "%OUTDIR%" mkdir "%OUTDIR%"

set "HOST_ARCH=%PROCESSOR_ARCHITECTURE%"
for /f "tokens=3" %%a in ('reg query "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Environment" /v PROCESSOR_ARCHITECTURE 2^>nul') do set "HOST_ARCH=%%a"
if /I "%VAG_AGENT_ARCH%"=="x86" (
  set "VCARCH=x86"
  if /I "%HOST_ARCH%"=="ARM64" set "VCARCH=arm64_x86"
  set "OUTEXE=vag-agent-x86.exe"
) else (
  set "VCARCH=x64"
  if /I "%HOST_ARCH%"=="ARM64" set "VCARCH=arm64_amd64"
  set "OUTEXE=vag-agent.exe"
)

set "VSINSTALL="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    if not defined VSINSTALL set "VSINSTALL=%%i"
  )
)
if not defined VSINSTALL set "VSINSTALL=C:\Program Files\Microsoft Visual Studio\2022\Community"
set "VCVARS=%VSINSTALL%\VC\Auxiliary\Build\vcvarsall.bat"
if not exist "%VCVARS%" (echo error: vcvarsall.bat not found at %VCVARS% & exit /b 1)

call "%VCVARS%" %VCARCH% >nul
if errorlevel 1 exit /b 1

cl /nologo /utf-8 /std:c++17 /MT /O2 /W3 /EHsc /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0601 ^
  "%SRC%" /Fo"%TEMP%\vag_agent_%VAG_AGENT_ARCH%.obj" /Fe:"%OUTDIR%\%OUTEXE%" ^
  /link /SUBSYSTEM:WINDOWS,6.01 /OSVERSION:6.01 /OPT:REF /OPT:ICF ^
  user32.lib gdi32.lib gdiplus.lib shell32.lib advapi32.lib iphlpapi.lib ws2_32.lib winhttp.lib mpr.lib ole32.lib shlwapi.lib crypt32.lib version.lib
if errorlevel 1 exit /b 1

echo --- Imports check ---
dumpbin /imports "%OUTDIR%\%OUTEXE%" | findstr /I "\.dll"
echo AGENT_BUILD_OK
