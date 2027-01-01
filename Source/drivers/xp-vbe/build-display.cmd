@echo off
setlocal EnableExtensions
set "VAG_OUTPUT=%CD%"
rem Never enable lab escapes from an inherited environment variable.
set "VAG_ESCAPE_FLAGS="
if /I "%~1"=="/lab" (
    echo LAB-ONLY build: privileged debug escapes enabled. Do not package.
    set "VAG_ESCAPE_FLAGS=/DVAG_XP_LAB_ESCAPES=1"
) else if not "%~1"=="" (
    echo Usage: build-display.cmd [/lab]
    exit /b 2
)
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
if not defined DDKBUILDENV (
    call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
    if errorlevel 1 exit /b 1
)
cd /d "%VAG_OUTPUT%" || exit /b 1
cl /nologo /c /W4 /wd4201 /wd4005 /O1 /Zl /Gz /GS- /Oi %VAG_ESCAPE_FLAGS% /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%~dp0vagdisp.c" "%~dp0vagdd.c" "%~dp0vagnptring.c"
if errorlevel 1 exit /b 1
set "TR9DIR=%~dp0..\xp-neptune\triton9"
if exist "%~dp0triton9\tritonDDI9.h" set "TR9DIR=%~dp0triton9"
set "TR9INC=/I"%TR9DIR%\compat" /I"%TR9DIR%" /I"%~dp0." /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt""
cl /nologo /c /TP /W2 /wd4201 /wd4005 /O1 /Zl /Gz /GS- /GR- /EHs-c- /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /DTR9_XP_STANDALONE /DVAG_KERNEL_TRITON /FI"%~dp0triton_kern_compat.h" %TR9INC% "%TR9DIR%\tritonDxbc.c" "%TR9DIR%\tritonDDI9_shader.c" "%~dp0vag_triton_bridge.cpp"
if errorlevel 1 exit /b 1
rc /fo vagxp-version.res "%~dp0vagxp-version.rc"
if errorlevel 1 exit /b 1
link /nologo /dll /entry:DrvEnableDriver@12 /subsystem:native,5.01 /osversion:5.01 /nodefaultlib /machine:x86 /release /map:vagdisp.map /export:DrvEnableDriver=_DrvEnableDriver@12 /out:vagdisp.dll vagdisp.obj vagdd.obj vagnptring.obj tritonDxbc.obj tritonDDI9_shader.obj vag_triton_bridge.obj vagxp-version.res /libpath:"%KIT%\lib\wxp\i386" win32k.lib
if errorlevel 1 (
    echo BUILD FAILED
    exit /b 1
)
echo BUILD OK: vagdisp.dll
dir vagdisp.dll
exit /b 0
