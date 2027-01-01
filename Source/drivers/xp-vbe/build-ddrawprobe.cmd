@echo off
setlocal
set "OUT=%CD%"
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
if errorlevel 1 exit /b 1
cd /d "%OUT%"
cl /nologo /O1 /EHsc /I"%~dp0." /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%~dp0ddrawprobe.cpp" /link /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\crt\i386" kernel32.lib user32.lib gdi32.lib libcmt.lib /out:ddrawprobe.exe
if errorlevel 1 (
    echo DDRAWPROBE BUILD FAILED
    exit /b 1
)
echo DDRAWPROBE BUILD OK: ddrawprobe.exe
exit /b 0
