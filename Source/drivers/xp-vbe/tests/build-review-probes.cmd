@echo off
setlocal
set "OUT=%CD%"
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
if errorlevel 1 exit /b 1
cd /d "%OUT%"
set "TR9DIR=%~dp0..\..\xp-neptune\triton9"
cl /nologo /TP /W2 /O1 /MT /DTR9_XP_STANDALONE /D_WIN32_WINNT=0x0501 /I"%TR9DIR%\compat" /I"%TR9DIR%" /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%TR9DIR%\tritonDxbc.c" "%TR9DIR%\tritonDDI9_shader.c" "%~dp0triton-bounds.cpp" /link /out:triton-bounds.exe /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\crt\i386" kernel32.lib libcmt.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%~dp0escape-availability.c" /link /out:escape-availability.exe /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\crt\i386" kernel32.lib user32.lib gdi32.lib libcmt.lib
exit /b %errorlevel%
