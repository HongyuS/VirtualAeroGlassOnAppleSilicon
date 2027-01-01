@echo off
rem Build all XPDM and optional app-local libraries from source with WDK 7.1.
rem Output must be a new directory; no dependency on C:\xpnpt or existing binaries.
setlocal
if "%~1"=="" (
    echo Usage: build-package.cmd new-output-directory
    exit /b 2
)
set "OUT=%~f1"
if exist "%OUT%" (
    echo Refusing to reuse an existing output directory: "%OUT%"
    exit /b 2
)
if not defined KIT set "KIT=C:\WinDDK\7600.16385.1"
set "SRC=%~dp0"
set "DRV=%~dp0..\xp-vbe\"
call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
if errorlevel 1 exit /b 1
mkdir "%OUT%\work" "%OUT%\driver" "%OUT%\app-local"
if errorlevel 1 exit /b 1
cd /d "%OUT%\work"
if errorlevel 1 exit /b 1
call "%DRV%build-display.cmd"
if errorlevel 1 exit /b 1
cl /nologo /c /W4 /O1 /Zl /Gz /GS /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%DRV%." /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%SRC%xpnpt.c"
if errorlevel 1 exit /b 1
link /nologo /driver /subsystem:native,5.01 /osversion:5.01 /entry:GsDriverEntry@8 /nodefaultlib /machine:x86 /release /out:xpnpt.sys xpnpt.obj vagxp-version.res /libpath:"%KIT%\lib\wxp\i386" ntoskrnl.lib hal.lib wdmsec.lib BufferOverflowK.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /Zl /Gz /GS- /DVAG_XP_CURSOR /D_X86_=1 /Di386=1 "%DRV%vagvbe.c"
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /Zl /Gz /GS- /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%DRV%." /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%DRV%vagcursor-miniport.c"
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /Zl /Gz /GS- /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%DRV%." /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%DRV%vagkernelnpt-miniport.c"
if errorlevel 1 exit /b 1
link /nologo /driver /subsystem:native,5.01 /osversion:5.01 /entry:DriverEntry@8 /nodefaultlib /machine:x86 /release /out:vagvbe.sys vagvbe.obj vagcursor-miniport.obj vagkernelnpt-miniport.obj vagxp-version.res /libpath:"%KIT%\lib\wxp\i386" videoprt.lib ntoskrnl.lib hal.lib
if errorlevel 1 exit /b 1

set "TRINC=/I "%SRC%triton9\compat" /I "%SRC%triton9" /I "%KIT%\inc\ddk" /I "%KIT%\inc\api" /I "%KIT%\inc\crt""
cl /nologo /c /TP /W2 /O1 /MT /DTR9_XP_STANDALONE /D_WIN32_WINNT=0x0501 %TRINC% "%SRC%triton9\tritonDxbc.c" "%SRC%triton9\tritonDDI9_shader.c" "%SRC%triton9\tritonDDI9_ff.c"
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%SRC%xpnpt_d3d11.c"
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /DTR9_XP_STANDALONE /D_WIN32_WINNT=0x0501 /I "%SRC%." %TRINC% "%SRC%xpd3d9.cpp"
if errorlevel 1 exit /b 1
link /nologo /dll /def:"%SRC%xpd3d9.def" /subsystem:windows,5.01 /machine:x86 /out:d3d9.dll xpd3d9.obj xpnpt_d3d11.obj tritonDxbc.obj tritonDDI9_shader.obj tritonDDI9_ff.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I "%SRC%." /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%SRC%xpd3d8.cpp"
if errorlevel 1 exit /b 1
link /nologo /dll /def:"%SRC%xpd3d8.def" /subsystem:windows,5.01 /machine:x86 /out:d3d8.dll xpd3d8.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I "%SRC%." /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%SRC%xpddraw.cpp"
if errorlevel 1 exit /b 1
link /nologo /dll /def:"%SRC%xpddraw.def" /subsystem:windows,5.01 /machine:x86 /out:ddraw.dll xpddraw.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I "%SRC%." /I"%KIT%\inc\api" /I"%KIT%\inc\crt" "%SRC%xpopengl32.cpp"
if errorlevel 1 exit /b 1
link /nologo /dll /def:"%SRC%xpopengl32.def" /subsystem:windows,5.01 /machine:x86 /out:opengl32.dll xpopengl32.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /DVAG_GL_ICD /D_WIN32_WINNT=0x0501 /I "%SRC%." /I"%KIT%\inc\api" /I"%KIT%\inc\crt" /Foxpicd.obj "%SRC%xpopengl32.cpp"
if errorlevel 1 exit /b 1
link /nologo /dll /def:"%SRC%xpicd.def" /subsystem:windows,5.01 /machine:x86 /out:vaggl.dll xpicd.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
copy /y d3d9.dll vagd3d9.dll >nul
if errorlevel 1 exit /b 1

cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\crt" "%SRC%..\..\tools\WinGuestAgent\xp-display-agent.c" /link /subsystem:windows,5.01 /osversion:5.01 /out:vagxpdisplay.exe /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" kernel32.lib user32.lib gdi32.lib shell32.lib
if errorlevel 1 exit /b 1
for %%F in (vagdisp.dll vagvbe.sys xpnpt.sys vaggl.dll vagd3d9.dll vagxpdisplay.exe) do (
    copy /y "%%F" "%OUT%\driver\" >nul
    if errorlevel 1 exit /b 1
)
copy /y "%SRC%xpnpt.inf" "%OUT%\driver\" >nul
if errorlevel 1 exit /b 1
for %%F in (d3d9.dll d3d8.dll ddraw.dll opengl32.dll) do (
    copy /y "%%F" "%OUT%\app-local\" >nul
    if errorlevel 1 exit /b 1
)
echo XP Neptune package built: "%OUT%"
exit /b 0
