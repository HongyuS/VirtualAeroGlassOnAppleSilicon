@echo off
rem Build in an empty directory; do not put app-local GL/D3D DLLs beside it.
setlocal
set "OUT=%CD%"
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
cd /d "%OUT%"
cl /nologo /W4 /O1 /MT /EHsc /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%~dp0glcoexist.cpp" /link /subsystem:console,5.01 /osversion:5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\crt\i386" kernel32.lib user32.lib gdi32.lib opengl32.lib libcmt.lib
exit /b %errorlevel%
