@echo off
setlocal
set "OUT=%CD%"
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
if errorlevel 1 exit /b 1
cd /d "%OUT%"
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I"%~dp0..\..\drivers\xp-neptune" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%~dp0agp-shared-probe.c" /Feagpsharedprobe.exe /link /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\crt\i386" user32.lib kernel32.lib libcmt.lib
exit /b %ERRORLEVEL%
