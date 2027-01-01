@echo off
setlocal
set "OUT=%CD%"
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
cd /d "%OUT%"
cl /nologo /W3 /wd4201 /wd4005 /O1 /MT /EHsc /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%~dp0d3dlegacyprobe.cpp" /link /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\crt\i386" kernel32.lib user32.lib gdi32.lib libcmt.lib
if errorlevel 1 (
    echo D3DLEGACYPROBE BUILD FAILED
    exit /b 1
)
echo D3DLEGACYPROBE BUILD OK: d3dlegacyprobe.exe
