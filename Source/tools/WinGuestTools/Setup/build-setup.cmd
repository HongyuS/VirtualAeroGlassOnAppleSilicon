@echo off
setlocal enabledelayedexpansion

if defined VAG_REPO (
  set "REPO=%VAG_REPO%"
) else (
  for %%I in ("%~dp0..\..\..\..") do set "REPO=%%~fI"
)

set "SETUP_DIR=%REPO%\Source\tools\WinGuestTools\Setup"
if not "%~1"=="" (
  set "OUTDIR=%~1"
) else if defined VAG_SETUP_OUTDIR (
  set "OUTDIR=%VAG_SETUP_OUTDIR%"
) else (
  set "OUTDIR=%REPO%\Source\Build\Win7-Drivers\agent"
)
if not exist "%OUTDIR%" mkdir "%OUTDIR%"

set "HOST_ARCH=%PROCESSOR_ARCHITECTURE%"
for /f "tokens=3" %%a in ('reg query "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Environment" /v PROCESSOR_ARCHITECTURE 2^>nul') do set "HOST_ARCH=%%a"
set "VCARCH=x86"
if /I "%HOST_ARCH%"=="ARM64" set "VCARCH=arm64_x86"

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

set "RES_FILE=%TEMP%\vag_setup_x86.res"
set "OBJ_FILE=%TEMP%\vag_setup_x86.obj"
set "OUT_EXE=%OUTDIR%\Setup.exe"

rc /nologo /fo "%RES_FILE%" "%SETUP_DIR%\setup.rc"
if errorlevel 1 exit /b 1

cl /nologo /utf-8 /std:c++17 /MT /O2 /W3 /EHsc /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0600 ^
  "%SETUP_DIR%\setup.cpp" "%RES_FILE%" /Fo"%OBJ_FILE%" /Fe:"%OUT_EXE%" ^
  /link /SUBSYSTEM:WINDOWS,6.00 /OSVERSION:6.00 /MANIFEST:NO /OPT:REF /OPT:ICF ^
  user32.lib gdi32.lib comctl32.lib shell32.lib advapi32.lib ole32.lib oleaut32.lib taskschd.lib uuid.lib crypt32.lib version.lib shlwapi.lib setupapi.lib cfgmgr32.lib
if errorlevel 1 exit /b 1

echo --- Imports check ---
dumpbin /imports "%OUT_EXE%" | findstr /I "\.dll"
dumpbin /imports "%OUT_EXE%" | findstr /I "VCRUNTIME UCRTBASE api-ms-win-crt MSVCP" >nul
if not errorlevel 1 (
  echo error: non-static CRT dependency detected in %OUT_EXE%
  exit /b 1
)
echo SETUP_BUILD_OK
exit /b 0
