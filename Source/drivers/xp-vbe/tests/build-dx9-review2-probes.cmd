@echo off
setlocal EnableExtensions
set "OUT=%CD%"
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
if errorlevel 1 exit /b 1
cd /d "%OUT%"
for %%s in (d3d9-memory-probe d3d9-mode-restore-probe) do (
    cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%~dp0%%s.cpp" /link /out:%%s.exe /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\crt\i386" kernel32.lib user32.lib gdi32.lib
    if errorlevel 1 exit /b 1
)
exit /b 0
