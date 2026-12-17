@echo off
rem Build viogpu3d.sys (and helper EXEs) via MSBuild (Windows 11 ARM64/x64 build VM or Windows CI).
rem Usage: build-kmd.cmd <minor-version> [x64|x86]   e.g. build-kmd.cmd 58147 x86
setlocal enabledelayedexpansion
if "%~1"=="" (echo usage: build-kmd.cmd MINOR [x64^|x86] ^(e.g. 58147^) & exit /b 2)
set "MINOR=%~1"
set "ARCH=%~2"
if "%ARCH%"=="" set "ARCH=x64"

if defined VAG_REPO (
  set "REPO=%VAG_REPO%"
) else (
  for %%I in ("%~dp0..\..\..\..") do set "REPO=%%~fI"
)

if not defined VIOGPU_SRC set "VIOGPU_SRC=%REPO%\Source\Build\GPU-src\viogpu-wddm"
set "VCXPROJ=%VIOGPU_SRC%\viogpu3d\viogpu3d.vcxproj"

set "MSB="
for /f "delims=" %%i in ('where msbuild.exe 2^>nul') do if not defined MSB set "MSB=%%i"
if not defined MSB (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "!VSWHERE!" (
    for /f "usebackq delims=" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do (
      if not defined MSB set "MSB=%%i"
    )
  )
)
if not defined MSB set "MSB=C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe"
if not exist "%MSB%" (echo error: MSBuild.exe not found & exit /b 1)

set "HOST_ARCH=%PROCESSOR_ARCHITECTURE%"
for /f "tokens=3" %%a in ('reg query "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Environment" /v PROCESSOR_ARCHITECTURE 2^>nul') do set "HOST_ARCH=%%a"
set "EXTRA_PROPS="
if /I "%HOST_ARCH%"=="ARM64" set "EXTRA_PROPS=/p:SkipPackageVerification=true /p:ApiValidator_Enable=false"

if /I "%ARCH%"=="x86" (
  if not defined WDK22621_KM_X86 (
    if exist "!ProgramFiles(x86)!\Windows Kits\10\Lib\10.0.22621.0\km\x86\displib.lib" (
      set "WDK22621_KM_X86=!ProgramFiles(x86)!\Windows Kits\10\Lib\10.0.22621.0\km\x86"
    ) else if exist "!REPO!\Source\Build\CI-Win7-Work\wdk-22621\km\x86\displib.lib" (
      set "WDK22621_KM_X86=!REPO!\Source\Build\CI-Win7-Work\wdk-22621\km\x86"
    )
  )
  if not defined WDK22621_KM_X86 (
    echo error: WDK 10.0.22621.0 km\x86 libs ^(displib.lib^) not found in Windows Kits or "!REPO!\Source\Build\CI-Win7-Work\wdk-22621\km\x86". Set WDK22621_KM_X86.
    exit /b 1
  )
  if not exist "!WDK22621_KM_X86!\displib.lib" (
    echo error: WDK 22621 km\x86 libs not found at "!WDK22621_KM_X86!"
    exit /b 1
  )
  "%MSB%" "%VIOGPU_SRC%\VirtIO\VirtioLib.vcxproj" /p:Configuration="Win10 Release" /p:Platform=Win32 /p:_BUILD_MINOR_VERSION_=%MINOR% /p:TargetPlatformVersion_CO=10.0.26100.0 /v:m /nologo
  if errorlevel 1 (echo BUILD_FAILED & exit /b 1)
  "%MSB%" "%VIOGPU_SRC%\viogpuap\viogpuap.vcxproj" /p:Configuration="Win10 Release" /p:Platform=Win32 /p:_BUILD_MINOR_VERSION_=%MINOR% /v:m /nologo
  if errorlevel 1 (echo BUILD_FAILED & exit /b 1)
  "%MSB%" "%VIOGPU_SRC%\viogpusc\viogpusc.vcxproj" /p:Configuration="Win10 Release" /p:Platform=Win32 /p:_BUILD_MINOR_VERSION_=%MINOR% /v:m /nologo
  if errorlevel 1 (echo BUILD_FAILED & exit /b 1)
  "%MSB%" "%VCXPROJ%" /p:Configuration="Win10 Release" /p:Platform=Win32 /p:_BUILD_MINOR_VERSION_=%MINOR% %EXTRA_PROPS% ^
    /p:TargetPlatformVersion_CO=10.0.26100.0 /p:DDK_LIB_PATH="!WDK22621_KM_X86!\\" /p:KM_LIB_PATH="!WDK22621_KM_X86!" /p:KernelBufferOverflowLib="!WDK22621_KM_X86!\BufferOverflowK.lib" /v:m /nologo
  if errorlevel 1 (echo BUILD_FAILED & exit /b 1)
) else (
  "%MSB%" "%VCXPROJ%" /p:Configuration="Win10 Release" /p:Platform=x64 /p:_BUILD_MINOR_VERSION_=%MINOR% %EXTRA_PROPS% /v:m /nologo
  if errorlevel 1 (echo BUILD_FAILED & exit /b 1)
)
echo BUILD_OK
