@echo off
setlocal
echo === [1/4] Copy sources from Z:\xp-vbe to C:\vagsrc\drivers\xp-vbe ===
copy /y Z:\xp-vbe\vagdisp.c C:\vagsrc\drivers\xp-vbe\ >nul
copy /y Z:\xp-vbe\vagdd.c C:\vagsrc\drivers\xp-vbe\ >nul
copy /y Z:\xp-vbe\vagregistryhash.h C:\vagsrc\drivers\xp-vbe\ >nul
copy /y Z:\xp-vbe\vagnptring.c C:\vagsrc\drivers\xp-vbe\ >nul
copy /y Z:\xp-vbe\vagnptring.h C:\vagsrc\drivers\xp-vbe\ >nul
copy /y Z:\xp-vbe\vag_triton_bridge.h C:\vagsrc\drivers\xp-vbe\ >nul
copy /y Z:\xp-vbe\vag_triton_bridge.cpp C:\vagsrc\drivers\xp-vbe\ >nul
copy /y Z:\xp-vbe\triton_kern_compat.h C:\vagsrc\drivers\xp-vbe\ >nul
copy /y Z:\xp-vbe\build-display.cmd C:\vagsrc\drivers\xp-vbe\ >nul
if errorlevel 1 (
    echo COPY FAILED! Check Z:\xp-vbe is mounted.
    pause
    exit /b 1
)

echo === [2/4] Build vagdisp.dll ===
cd /d C:\vagsrc\drivers\xp-vbe
call build-display.cmd
if errorlevel 1 (
    echo BUILD FAILED! Driver NOT replaced.
    pause
    exit /b 1
)

echo === [3/4] Install vagdisp.dll ===
if not exist C:\WINDOWS\system32\vagdisp.bak (
    copy /y C:\WINDOWS\system32\vagdisp.dll C:\WINDOWS\system32\vagdisp.bak >nul
)
if exist C:\WINDOWS\system32\vagdisp.old del /f /q C:\WINDOWS\system32\vagdisp.old
move /y C:\WINDOWS\system32\vagdisp.dll C:\WINDOWS\system32\vagdisp.old >nul
copy /y C:\vagsrc\drivers\xp-vbe\vagdisp.dll C:\WINDOWS\system32\vagdisp.dll >nul
if errorlevel 1 (
    echo INSTALL FAILED! Restoring backup...
    move /y C:\WINDOWS\system32\vagdisp.old C:\WINDOWS\system32\vagdisp.dll >nul
    pause
    exit /b 1
)

echo === [4/4] Done! Rebooting in 3s (Ctrl+C to cancel)... ===
shutdown -r -t 3
