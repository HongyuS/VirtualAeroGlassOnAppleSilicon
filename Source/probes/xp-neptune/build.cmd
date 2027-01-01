@echo off
setlocal
set "KIT=C:\WinDDK\7600.16385.1"
if not exist C:\xpnpt mkdir C:\xpnpt
if not exist C:\xpnpt\triton9 mkdir C:\xpnpt\triton9
if not exist C:\xpnpt\triton9\compat mkdir C:\xpnpt\triton9\compat
set "PROD=%~dp0..\..\drivers\xp-neptune\"
if exist "%~dp0xpnpt.c" set "PROD=%~dp0"
copy /y "%PROD%xpnpt.*" C:\xpnpt\ >nul
set "DISPLAY_SOURCE=%~dp0..\..\drivers\xp-vbe\"
if exist "%~dp0..\xp-vbe\build-display.cmd" set "DISPLAY_SOURCE=%~dp0..\xp-vbe\"
if exist "%~dp0build-display.cmd" set "DISPLAY_SOURCE=%~dp0"
copy /y "%DISPLAY_SOURCE%vagdisp.c" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagdd.c" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagregistryhash.h" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagnptring.h" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagnptring.c" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagshaders.h" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%build-display.cmd" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagxp-version.rc" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagdisplaymode.h" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vag_triton_bridge.cpp" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vag_triton_bridge.h" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%triton_kern_compat.h" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagcursor.h" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagcursor-miniport.c" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagkernelnpt.h" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
copy /y "%DISPLAY_SOURCE%vagkernelnpt-miniport.c" C:\xpnpt\ >nul
if errorlevel 1 exit /b 1
if exist "%~dp0..\..\drivers\xp-vbe\vagvbe.c" copy /y "%~dp0..\..\drivers\xp-vbe\vagvbe.c" C:\xpnpt\ >nul
if exist "%~dp0..\..\drivers\xp-vbe\videoprt_min.h" copy /y "%~dp0..\..\drivers\xp-vbe\videoprt_min.h" C:\xpnpt\ >nul
if exist "%~dp0..\xp-vbe\vagvbe.c" copy /y "%~dp0..\xp-vbe\vagvbe.c" C:\xpnpt\ >nul
if exist "%~dp0..\xp-vbe\videoprt_min.h" copy /y "%~dp0..\xp-vbe\videoprt_min.h" C:\xpnpt\ >nul
if exist "%~dp0vagvbe.c" copy /y "%~dp0vagvbe.c" C:\xpnpt\ >nul
if exist "%~dp0videoprt_min.h" copy /y "%~dp0videoprt_min.h" C:\xpnpt\ >nul
copy /y "%PROD%xpnpt_ioctl.h" C:\xpnpt\ >nul
copy /y "%PROD%xpnpt_d3d11.*" C:\xpnpt\ >nul
copy /y "%PROD%xpd3d9.*" C:\xpnpt\ >nul
copy /y "%~dp0d3d9test.cpp" C:\xpnpt\ >nul
copy /y "%PROD%xpd3d8.*" C:\xpnpt\ >nul
copy /y "%~dp0d3d8test.cpp" C:\xpnpt\ >nul
copy /y "%PROD%d3d8_min.h" C:\xpnpt\ >nul
copy /y "%PROD%xpddraw.*" C:\xpnpt\ >nul
copy /y "%~dp0ddrawtest.cpp" C:\xpnpt\ >nul
copy /y "%PROD%ddraw7_min.h" C:\xpnpt\ >nul
copy /y "%PROD%xpopengl32.*" C:\xpnpt\ >nul
copy /y "%PROD%xpicd.def" C:\xpnpt\ >nul
copy /y "%PROD%xpgl_icd_table.h" C:\xpnpt\ >nul
copy /y "%~dp0gltest.cpp" C:\xpnpt\ >nul
copy /y "%~dp0wglgears.cpp" C:\xpnpt\ >nul
copy /y "%~dp0lab.c" C:\xpnpt\ >nul
copy /y "%~dp0xptri.c" C:\xpnpt\ >nul
copy /y "%PROD%triton9\*.*" C:\xpnpt\triton9\ >nul
copy /y "%PROD%triton9\compat\*.*" C:\xpnpt\triton9\compat\ >nul
if not defined DDKBUILDENV call "%KIT%\bin\setenv.bat" %KIT% fre x86 WXP
if errorlevel 1 exit /b 1
cd /d C:\xpnpt
call build-display.cmd
if errorlevel 1 exit /b 1
cl /nologo /c /W4 /O1 /Zl /Gz /GS /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpnpt.c
if errorlevel 1 exit /b 1
link /nologo /driver /subsystem:native,5.01 /osversion:5.01 /entry:GsDriverEntry@8 /nodefaultlib /machine:x86 /release /out:xpnpt.sys xpnpt.obj /libpath:"%KIT%\lib\wxp\i386" ntoskrnl.lib hal.lib wdmsec.lib BufferOverflowK.lib
if errorlevel 1 exit /b 1
if exist vagvbe.c (
    cl /nologo /c /W3 /O1 /Zl /Gz /GS- /DVAG_XP_CURSOR /D_X86_=1 /Di386=1 vagvbe.c
    if errorlevel 1 exit /b 1
    cl /nologo /c /W3 /O1 /Zl /Gz /GS- /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" vagcursor-miniport.c
    if errorlevel 1 exit /b 1
    cl /nologo /c /W3 /O1 /Zl /Gz /GS- /D_X86_=1 /Di386=1 /DWINVER=0x0501 /D_WIN32_WINNT=0x0501 /DNTDDI_VERSION=0x05010000 /I"%KIT%\inc\ddk" /I"%KIT%\inc\api" /I"%KIT%\inc\crt" vagkernelnpt-miniport.c
    if errorlevel 1 exit /b 1
    link /nologo /driver /subsystem:native,5.01 /osversion:5.01 /entry:DriverEntry@8 /nodefaultlib /machine:x86 /release /out:vagvbe.sys vagvbe.obj vagcursor-miniport.obj vagkernelnpt-miniport.obj /libpath:"%KIT%\lib\wxp\i386" videoprt.lib ntoskrnl.lib hal.lib
    if errorlevel 1 exit /b 1
)
cl /nologo /W3 /O1 /MT /I"%KIT%\inc\crt" /D_WIN32_WINNT=0x0501 lab.c /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" setupapi.lib newdev.lib advapi32.lib user32.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /I"%KIT%\inc\crt" /D_WIN32_WINNT=0x0501 xptri.c /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib
if errorlevel 1 exit /b 1
set "TRINC=/I C:\xpnpt\triton9\compat /I C:\xpnpt\triton9 /I "%KIT%\inc\ddk" /I "%KIT%\inc\api" /I "%KIT%\inc\crt""
cl /nologo /c /TP /W2 /O1 /MT /DTR9_XP_STANDALONE /D_WIN32_WINNT=0x0501 %TRINC% triton9\tritonDxbc.c triton9\tritonDDI9_shader.c triton9\tritonDDI9_ff.c
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpnpt_d3d11.c
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /DTR9_XP_STANDALONE /D_WIN32_WINNT=0x0501 /I C:\xpnpt %TRINC% xpd3d9.cpp
if errorlevel 1 exit /b 1
link /nologo /dll /def:xpd3d9.def /subsystem:windows,5.01 /machine:x86 /out:d3d9.dll xpd3d9.obj xpnpt_d3d11.obj tritonDxbc.obj tritonDDI9_shader.obj tritonDDI9_ff.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I"%KIT%\inc\api" /I"%KIT%\inc\crt" d3d9test.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpd3d8.cpp
if errorlevel 1 exit /b 1
link /nologo /dll /def:xpd3d8.def /subsystem:windows,5.01 /machine:x86 /out:d3d8.dll xpd3d8.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" d3d8test.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpddraw.cpp
if errorlevel 1 exit /b 1
link /nologo /dll /def:xpddraw.def /subsystem:windows,5.01 /machine:x86 /out:ddraw.dll xpddraw.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" ddrawtest.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" xpopengl32.cpp
if errorlevel 1 exit /b 1
link /nologo /dll /def:xpopengl32.def /subsystem:windows,5.01 /machine:x86 /out:opengl32.dll xpopengl32.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
cl /nologo /c /W3 /O1 /MT /DVAG_GL_ICD /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" /Foxpicd.obj xpopengl32.cpp
if errorlevel 1 exit /b 1
link /nologo /dll /def:xpicd.def /subsystem:windows,5.01 /machine:x86 /out:vaggl.dll xpicd.obj /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib uuid.lib libcmt.lib oldnames.lib
if errorlevel 1 exit /b 1
copy /y d3d9.dll vagd3d9.dll >nul
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" gltest.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib opengl32.lib
if errorlevel 1 exit /b 1
cl /nologo /W3 /O1 /MT /D_WIN32_WINNT=0x0501 /I C:\xpnpt /I"%KIT%\inc\api" /I"%KIT%\inc\crt" wglgears.cpp /link /subsystem:console,5.01 /libpath:"%KIT%\lib\wxp\i386" /libpath:"%KIT%\lib\Crt\i386" user32.lib gdi32.lib kernel32.lib opengl32.lib
if errorlevel 1 exit /b 1
set "XP_PACKAGE=C:\xpnpt\package"
if not exist "%XP_PACKAGE%\driver" mkdir "%XP_PACKAGE%\driver"
if not exist "%XP_PACKAGE%\app-local" mkdir "%XP_PACKAGE%\app-local"
for %%F in (vagdisp.dll vagvbe.sys xpnpt.sys xpnpt.inf lab.exe vaggl.dll vagd3d9.dll) do (
    copy /y "%%F" "%XP_PACKAGE%\driver\" >nul
    if errorlevel 1 exit /b 1
)
for %%F in (d3d9.dll d3d8.dll ddraw.dll opengl32.dll) do (
    copy /y "%%F" "%XP_PACKAGE%\app-local\" >nul
    if errorlevel 1 exit /b 1
)
(
    echo Virtual Aero Glass for Windows XP SP3 x86 on VirtIO-VGA-GL
    echo.
    echo Run driver\lab.exe install as administrator and reboot once.
    echo vagdisp.dll, vagvbe.sys, and xpnpt.sys activate together after that reboot.
    echo Run driver\lab.exe abi to verify the live transport ABI.
    echo Run driver\lab.exe restore-display and reboot to restore framebuf.dll.
    echo Copy the four DLLs from app-local next to a game's executable to enable Neptune 3D.
    echo The 3D DLLs are application-local. Install them with the game's executable.
) > "%XP_PACKAGE%\README.txt"
echo XP Neptune driver and application-local 3D package built in %XP_PACKAGE%
