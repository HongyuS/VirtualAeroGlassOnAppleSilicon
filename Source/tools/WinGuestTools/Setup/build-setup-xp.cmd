@echo off
setlocal
if not defined WDK7_PATH set "WDK7_PATH=C:\WinDDK\7600.16385.1"
if "%~1"=="" (
    echo Usage: build-setup-xp.cmd output-directory
    exit /b 2
)
set "OUT=%~f1"
set "SRC=%~dp0"
if not exist "%OUT%" mkdir "%OUT%"
if not defined DDKBUILDENV call "%WDK7_PATH%\bin\setenv.bat" %WDK7_PATH% fre x86 WXP
if errorlevel 1 exit /b 1

pushd "%SRC%"
rc /fo "%OUT%\setup-xp.res" setup.rc
if errorlevel 1 (
    popd
    exit /b 1
)
cl /nologo /O2 /MT /W4 /D_CRT_SECURE_NO_WARNINGS /I"%WDK7_PATH%\inc\crt" ^
    /Fo"%OUT%\setup-xp.obj" setup-xp.c "%OUT%\setup-xp.res" /link ^
    /out:"%OUT%\setup-xp.exe" /subsystem:windows,5.01 /osversion:5.01 ^
    /libpath:"%WDK7_PATH%\lib\wxp\i386" /libpath:"%WDK7_PATH%\lib\Crt\i386" ^
    kernel32.lib user32.lib shell32.lib shlwapi.lib newdev.lib setupapi.lib crypt32.lib advapi32.lib
if errorlevel 1 (
    popd
    exit /b 1
)
cl /nologo /O2 /MT /W4 /D_CRT_SECURE_NO_WARNINGS /I"%WDK7_PATH%\inc\crt" ^
    /Fo"%OUT%\setup-full-xp.obj" setup-full-xp.c "%OUT%\setup-xp.res" /link ^
    /out:"%OUT%\setup-full-xp.exe" /subsystem:windows,5.01 /osversion:5.01 ^
    /libpath:"%WDK7_PATH%\lib\wxp\i386" /libpath:"%WDK7_PATH%\lib\Crt\i386" ^
    kernel32.lib user32.lib shell32.lib shlwapi.lib gdi32.lib
set "BUILD_RESULT=%errorlevel%"
popd
exit /b %BUILD_RESULT%
