@echo off
setlocal EnableExtensions

rem ============================================================================
rem Virtual Aero Glass - Local QA Read-Only Benchmark ISO Runner
rem LOCAL QA / BENCHMARK GATE ONLY - Do NOT publicly redistribute built ISOs.
rem Compatible with: Windows 2000 (5.0) / XP SP3 (5.1) -> Windows 11 (10.0.28000+)
rem Zero PowerShell / zero WMIC / zero hardcoded drive letters / any OS locale
rem ============================================================================

set "SUITE=%~1"
if "%SUITE%"=="" goto :usage
if /I "%SUITE%"=="-h" goto :usage
if /I "%SUITE%"=="--help" goto :usage
if /I "%SUITE%"=="/?" goto :usage
if /I "%SUITE%"=="help" goto :usage

rem Collect all remaining arguments without parenthesized blocks (safe with ')')
shift
set "EXTRA_ARGS="
:collect_args
if "%~1"=="" goto :args_done
if not defined EXTRA_ARGS goto :first_arg
set "EXTRA_ARGS=%EXTRA_ARGS% %1"
shift
goto :collect_args
:first_arg
set "EXTRA_ARGS=%1"
shift
goto :collect_args
:args_done

rem Default writable guest workspace on C: (override via env vars if needed)
if not defined VAG_BENCH_WORK_ROOT set "VAG_BENCH_WORK_ROOT=C:\vag\bench-work"
if not defined VAG_BENCH_OUT_ROOT set "VAG_BENCH_OUT_ROOT=C:\vag\bench-results"
if not defined VAG_BENCH_REC_ROOT set "VAG_BENCH_REC_ROOT=C:\vag\installed"
set "WORK_ROOT=%VAG_BENCH_WORK_ROOT%"
set "OUT_ROOT=%VAG_BENCH_OUT_ROOT%"
set "REC_ROOT=%VAG_BENCH_REC_ROOT%"

if not exist "%WORK_ROOT%" mkdir "%WORK_ROOT%"
if not exist "%OUT_ROOT%" mkdir "%OUT_ROOT%"
if not exist "%REC_ROOT%" mkdir "%REC_ROOT%"

rem Detect x64 capability (works on native x64 and WoW64; 0 on x86)
set "IS_X64=0"
if /I "%PROCESSOR_ARCHITECTURE%"=="AMD64" set "IS_X64=1"
if /I "%PROCESSOR_ARCHITEW6432%"=="AMD64" set "IS_X64=1"

rem Language-independent mklink capability probe (Vista-Win11 = 1, Win2k/XP = 0)
set "HAS_MKLINK=0"
cmd /c "mklink /?" >nul 2>&1 && set "HAS_MKLINK=1"

rem Continuous NT version detection from registry (Win2k 5.0.2195 -> Win11 10.0.28000+)
set "CV_KEY=HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion"
set "OS_MAJOR=0"
set "OS_MINOR=0"
set "OS_BUILD=0"
set "OS_BUILD_NUM=0"
set "OS_VER_NUM=0"

for /F "tokens=3" %%V in ('reg query "%CV_KEY%" /v CurrentVersion 2^>nul ^| findstr /I "REG_"') do (
  for /F "tokens=1,2 delims=." %%A in ("%%V") do (
    set "OS_MAJOR=%%A"
    set "OS_MINOR=%%B"
  )
)
for /F "tokens=3" %%V in ('reg query "%CV_KEY%" /v CurrentMajorVersionNumber 2^>nul ^| findstr /I "REG_"') do (
  set /A "OS_MAJOR=%%V" 2>nul
)
for /F "tokens=3" %%V in ('reg query "%CV_KEY%" /v CurrentMinorVersionNumber 2^>nul ^| findstr /I "REG_"') do (
  set /A "OS_MINOR=%%V" 2>nul
)
for /F "tokens=3" %%V in ('reg query "%CV_KEY%" /v CurrentBuildNumber 2^>nul ^| findstr /I "REG_"') do (
  set "OS_BUILD=%%V"
)
if "%OS_BUILD%"=="0" (
  for /F "tokens=3" %%V in ('reg query "%CV_KEY%" /v CurrentBuild 2^>nul ^| findstr /I "REG_"') do (
    set "OS_BUILD=%%V"
  )
)
set /A "OS_MAJOR=%OS_MAJOR%+0" 2>nul
set /A "OS_MINOR=%OS_MINOR%+0" 2>nul
set /A "OS_BUILD_NUM=%OS_BUILD%+0" 2>nul
set /A "OS_VER_NUM=(OS_MAJOR*100)+OS_MINOR" 2>nul

rem Discover mounted read-only benchmark ISOs by root tag files (no hardcoded E:)
set "PORT_DRV="
set "DM_DRV="
set "PCM_DRV="
if exist "%~d0\VAG_BENCH_PORTABLE.TAG" set "PORT_DRV=%~d0"
if exist "%~d0\VAG_BENCH_3DMARK.TAG" set "DM_DRV=%~d0"
if exist "%~d0\VAG_BENCH_PCMARK.TAG" set "PCM_DRV=%~d0"

for %%D in (D E F G H I J K L M N O P Q R S T U V W X Y Z) do (
  if not defined PORT_DRV if exist "%%D:\VAG_BENCH_PORTABLE.TAG" set "PORT_DRV=%%D:"
  if not defined DM_DRV if exist "%%D:\VAG_BENCH_3DMARK.TAG" set "DM_DRV=%%D:"
  if not defined PCM_DRV if exist "%%D:\VAG_BENCH_PCMARK.TAG" set "PCM_DRV=%%D:"
)

if /I "%SUITE%"=="list" goto :cmd_status
if /I "%SUITE%"=="status" goto :cmd_status

rem Tier A - Direct read-only execution
if /I "%SUITE%"=="7za" goto :run_7za
if /I "%SUITE%"=="7z" goto :run_7z
if /I "%SUITE%"=="coreinfo" goto :run_coreinfo
if /I "%SUITE%"=="coremark" goto :run_coremark
if /I "%SUITE%"=="whetstone" goto :run_whetstone
if /I "%SUITE%"=="sqlite" goto :run_sqlite
if /I "%SUITE%"=="lz4" goto :run_lz4
if /I "%SUITE%"=="zstd" goto :run_zstd
if /I "%SUITE%"=="x264" goto :run_x264
if /I "%SUITE%"=="stockfish" goto :run_stockfish
if /I "%SUITE%"=="stream" goto :run_stream
if /I "%SUITE%"=="diskspd" goto :run_diskspd_auto
if /I "%SUITE%"=="diskspd-xp" goto :run_diskspd_xp
if /I "%SUITE%"=="diskspd-v20" goto :run_diskspd_v20
if /I "%SUITE%"=="diskspd-v23" goto :run_diskspd_v23
if /I "%SUITE%"=="sdelete" goto :run_sdelete
if /I "%SUITE%"=="presentmon" goto :run_presentmon1
if /I "%SUITE%"=="presentmon1" goto :run_presentmon1
if /I "%SUITE%"=="presentmon2" goto :run_presentmon2
if /I "%SUITE%"=="vag-dxtest" goto :run_vag_dxtest
if /I "%SUITE%"=="d3dprobe" goto :run_d3dprobe
if /I "%SUITE%"=="vag-microbench" goto :run_vag_microbench
if /I "%SUITE%"=="wine-dx" goto :run_wine_dx
if /I "%SUITE%"=="dbgview" goto :run_dbgview
if /I "%SUITE%"=="dbgviewcli" goto :run_dbgviewcli
if /I "%SUITE%"=="procexp" goto :run_procexp

rem Tier B - CWD switch / CLI redirection / multi-era auto
if /I "%SUITE%"=="cpuz" goto :run_cpuz
if /I "%SUITE%"=="gpuz" goto :run_gpuz
if /I "%SUITE%"=="y-cruncher" goto :run_ycruncher
if /I "%SUITE%"=="crystaldiskmark" goto :run_cdm_auto
if /I "%SUITE%"=="cdm6" goto :run_cdm6
if /I "%SUITE%"=="cdm9" goto :run_cdm9
if /I "%SUITE%"=="unigine" goto :run_unigine_auto
if /I "%SUITE%"=="sanctuary" goto :run_sanctuary
if /I "%SUITE%"=="tropics" goto :run_tropics
if /I "%SUITE%"=="heaven4" goto :run_heaven4
if /I "%SUITE%"=="valley1" goto :run_valley1
if /I "%SUITE%"=="superposition1" goto :run_superposition1

rem Tier C - Cinebench multi-era ladder & thin copy / mklink /D + attrib -R
if /I "%SUITE%"=="cinebench" goto :run_cinebench_auto
if /I "%SUITE%"=="cinebench2000" goto :run_cinebench2000
if /I "%SUITE%"=="cb2000" goto :run_cinebench2000
if /I "%SUITE%"=="cb115" goto :run_cb115
if /I "%SUITE%"=="cb15" goto :run_cb15
if /I "%SUITE%"=="cb20" goto :run_cb20
if /I "%SUITE%"=="cb23" goto :run_cb23
if /I "%SUITE%"=="cb24" goto :run_cb24
if /I "%SUITE%"=="cb2026" goto :run_cb2026
if /I "%SUITE%"=="superpi" goto :run_superpi
if /I "%SUITE%"=="gputest" goto :run_gputest
if /I "%SUITE%"=="furmark" goto :run_furmark

rem Tier D - Guided silent installation from 3DMark / PCMark ISOs + receipt
if /I "%SUITE%"=="3dmark2000" goto :run_3dmark
if /I "%SUITE%"=="3dmark2001" goto :run_3dmark
if /I "%SUITE%"=="3dmark03" goto :run_3dmark
if /I "%SUITE%"=="3dmark05" goto :run_3dmark
if /I "%SUITE%"=="3dmark06" goto :run_3dmark
if /I "%SUITE%"=="3dmark-vantage" goto :run_3dmark
if /I "%SUITE%"=="3dmark11" goto :run_3dmark
if /I "%SUITE%"=="pcmark2002" goto :run_pcmark
if /I "%SUITE%"=="pcmark04" goto :run_pcmark
if /I "%SUITE%"=="pcmark05" goto :run_pcmark
if /I "%SUITE%"=="pcmark-vantage" goto :run_pcmark
if /I "%SUITE%"=="pcmark7" goto :run_pcmark
if /I "%SUITE%"=="pcmark8" goto :run_pcmark

echo [ERR] Unknown suite: %SUITE%
echo Run "vag-bench-run.cmd list" to see mounted ISOs and available suites.
exit /b 1

rem ============================================================================
:usage
echo Usage: vag-bench-run.cmd ^<suite^> [extra_args...]
echo.
echo Status:
echo   list ^| status
echo Tier A (direct read-only):
echo   7za, 7z, coreinfo, coremark [st^|mt], whetstone [x87^|sse2], sqlite,
echo   lz4, zstd, x264, stockfish, stream [st^|mt],
echo   diskspd (auto) / diskspd-xp / diskspd-v20 / diskspd-v23,
echo   sdelete, presentmon / presentmon2, vag-dxtest, d3dprobe,
echo   vag-microbench, wine-dx ^<module^>, dbgview, dbgviewcli, procexp
echo Tier B (CWD/CLI redirect or guided auto-install):
echo   cpuz, gpuz, y-cruncher, crystaldiskmark (auto) / cdm6 / cdm9,
echo   unigine (auto) / sanctuary / tropics / heaven4 / valley1 / superposition1
echo Tier C (thin copy / mklink /D + attrib -R):
echo   cinebench (auto) / cinebench2000 / cb115 / cb15 / cb20 / cb23 / cb24 / cb2026,
echo   superpi, gputest, furmark
echo Tier D (guided silent install + receipt):
echo   3dmark2000, 3dmark2001, 3dmark03, 3dmark05, 3dmark06, 3dmark-vantage, 3dmark11,
echo   pcmark2002, pcmark04, pcmark05, pcmark-vantage, pcmark7, pcmark8
exit /b 0

rem ============================================================================
:cmd_status
echo [VAG-Bench] Environment:
echo   OS=NT %OS_MAJOR%.%OS_MINOR%.%OS_BUILD_NUM% ^(VER=%OS_VER_NUM%^)  IS_X64=%IS_X64%  HAS_MKLINK=%HAS_MKLINK%
echo   WORK_ROOT=%WORK_ROOT%
echo   OUT_ROOT=%OUT_ROOT%
echo   REC_ROOT=%REC_ROOT%
if defined PORT_DRV (
  echo   PORTABLE_ISO=%PORT_DRV% ^(VAG_BENCH_PORTABLE.TAG^)
) else (
  echo   PORTABLE_ISO=NOT_MOUNTED
)
if defined DM_DRV (
  echo   3DMARK_ISO=%DM_DRV% ^(VAG_BENCH_3DMARK.TAG^)
) else (
  echo   3DMARK_ISO=NOT_MOUNTED
)
if defined PCM_DRV (
  echo   PCMARK_ISO=%PCM_DRV% ^(VAG_BENCH_PCMARK.TAG^)
) else (
  echo   PCMARK_ISO=NOT_MOUNTED
)
if not defined PORT_DRV exit /b 0
echo.
echo [VAG-Bench] Portable ISO tools on %PORT_DRV% ^(filtered for NT %OS_MAJOR%.%OS_MINOR%.%OS_BUILD_NUM% / x64=%IS_X64%^):
call :check_dual "7za"             "%PORT_DRV%\cpu\7zip\extra\x86\7za.exe" "%PORT_DRV%\cpu\7zip\extra\x64\7za.exe" 2195
call :check_dual "7z"              "%PORT_DRV%\cpu\7zip\cli\x86\7z.exe" "%PORT_DRV%\cpu\7zip\cli\x64\7z.exe" 2195
call :check_dual "coreinfo"        "%PORT_DRV%\cpu\coreinfo\Coreinfo.exe" "%PORT_DRV%\cpu\coreinfo\Coreinfo64.exe" 6000
call :check_dual "coremark"        "%PORT_DRV%\cpu\coremark\coremark_mt_x86.exe" "%PORT_DRV%\cpu\coremark\coremark_mt_x64.exe" 2600
call :check_dual "whetstone"       "%PORT_DRV%\cpu\whetstone\whetstone_x86_sse2.exe" "%PORT_DRV%\cpu\whetstone\whetstone_x64.exe" 2600
call :check_dual "sqlite"          "%PORT_DRV%\cpu\sqlite\sqlite_speedtest1_x86.exe" "%PORT_DRV%\cpu\sqlite\sqlite_speedtest1_x64.exe" 2600
call :check_dual "lz4"             "%PORT_DRV%\cpu\compression\lz4\x86\lz4.exe" "%PORT_DRV%\cpu\compression\lz4\x64\lz4.exe" 2600
call :check_dual "zstd"            "%PORT_DRV%\cpu\compression\zstd\x86\zstd.exe" "%PORT_DRV%\cpu\compression\zstd\x64\zstd.exe" 2600
call :check_dual "x264"            "%PORT_DRV%\cpu\x264\x264_x86.exe" "%PORT_DRV%\cpu\x264\x264_x64.exe" 6000
call :check_x64  "stockfish"       "%PORT_DRV%\cpu\stockfish\stockfish-x86-64-universal.exe" "%PORT_DRV%\cpu\stockfish\stockfish-avx2.exe" 3790
call :check_dual "stream"          "%PORT_DRV%\mem\stream\stream_mt_x86.exe" "%PORT_DRV%\mem\stream\stream_mt_x64.exe" 2600
call :check_dual "diskspd-xp"      "%PORT_DRV%\disk\crystaldiskmark\v6\CdmResource\diskspd\diskspd32.exe" "%PORT_DRV%\disk\crystaldiskmark\v6\CdmResource\diskspd\diskspd64.exe" 2600
call :check_dual "diskspd-v20"     "%PORT_DRV%\disk\diskspd\v2.0.21a\x86\diskspd.exe" "%PORT_DRV%\disk\diskspd\v2.0.21a\x64\diskspd.exe" 7600
call :check_x64  "diskspd-v23"     "%PORT_DRV%\disk\diskspd\v2.3\x64\diskspd.exe" "" 10240
call :check_dual "cdm6"            "%PORT_DRV%\disk\crystaldiskmark\v6\DiskMark32.exe" "%PORT_DRV%\disk\crystaldiskmark\v6\DiskMark64.exe" 2600
call :check_dual "cdm9"            "%PORT_DRV%\disk\crystaldiskmark\v9\DiskMark32.exe" "%PORT_DRV%\disk\crystaldiskmark\v9\DiskMark64.exe" 10240
call :check_dual "sdelete"         "%PORT_DRV%\disk\sdelete\sdelete.exe" "%PORT_DRV%\disk\sdelete\sdelete64.exe" 6000
call :check_dual "presentmon"      "%PORT_DRV%\gpu\presentmon\v1.10.0\PresentMon-1.10.0-x86.exe" "%PORT_DRV%\gpu\presentmon\v1.10.0\PresentMon-1.10.0-x64.exe" 7600
call :check_x64  "presentmon2"     "%PORT_DRV%\gpu\presentmon\v2.6.1\PresentMon-2.6.1-x64.exe" "" 10240
call :check_dual "vag-dxtest"      "%PORT_DRV%\gpu\vag_dxtest\vag_dxtest_x86.exe" "%PORT_DRV%\gpu\vag_dxtest\vag_dxtest_x64.exe" 2600
call :check_dual "d3dprobe"        "%PORT_DRV%\gpu\d3dprobe\d3dprobe_x86.exe" "%PORT_DRV%\gpu\d3dprobe\d3dprobe.exe" 2600
call :check_dual "vag-microbench"  "%PORT_DRV%\gpu\vag_microbench\vag_win7_bench_x86.exe" "%PORT_DRV%\gpu\vag_microbench\vag_win7_bench_x64.exe" 2600
call :check_dual "wine-dx"         "%PORT_DRV%\gpu\wine_dx\d3d9_test_x86.exe" "%PORT_DRV%\gpu\wine_dx\d3d9_test_x64.exe" 2600
call :check_dual "dbgview"         "%PORT_DRV%\diag\dbgview\Dbgview.exe" "%PORT_DRV%\diag\dbgview\dbgview64.exe" 6000
call :check_dual "procexp"         "%PORT_DRV%\diag\procexp\procexp.exe" "%PORT_DRV%\diag\procexp\procexp64.exe" 6000
call :check_dual "cpuz"            "%PORT_DRV%\diag\cpuz\cpuz_x32.exe" "%PORT_DRV%\diag\cpuz\cpuz_x64.exe" 2600
call :check_dual "gpuz"            "%PORT_DRV%\diag\gpuz\GPU-Z.exe" "%PORT_DRV%\diag\gpuz\GPU-Z.exe" 6000
call :check_x64  "y-cruncher"      "%PORT_DRV%\cpu\y_cruncher\y-cruncher.exe" "" 6000
call :check_dual "superpi"         "%PORT_DRV%\cpu\superpi\super_pi_mod.exe" "%PORT_DRV%\cpu\superpi\super_pi_mod.exe" 2195
call :check_dual "cinebench2000"   "%PORT_DRV%\cpu\cinebench\2000\Cinebench 2000.exe" "%PORT_DRV%\cpu\cinebench\2000\Cinebench 2000.exe" 2195
call :check_dual "cb115"           "%PORT_DRV%\cpu\cinebench\r115\CINEBENCH Windows 32 Bit.exe" "%PORT_DRV%\cpu\cinebench\r115\CINEBENCH Windows 64 Bit.exe" 2600
call :check_x64  "cb15"            "%PORT_DRV%\cpu\cinebench\r15\CINEBENCH Windows 64 Bit.exe" "" 6000
call :check_x64  "cb20"            "%PORT_DRV%\cpu\cinebench\r20\Cinebench.exe" "" 7600
call :check_x64  "cb23"            "%PORT_DRV%\cpu\cinebench\r23\Cinebench.exe" "" 10240
call :check_x64  "cb24"            "%PORT_DRV%\cpu\cinebench\2024\Cinebench.exe" "" 19041
call :check_x64  "cb2026"          "%PORT_DRV%\cpu\cinebench\2026\Cinebench.exe" "" 19041
call :check_uni  "sanctuary"       "%PORT_DRV%\gpu\unigine\sanctuary" "bin\Sanctuary.exe" "Unigine_Sanctuary*.msi" 2600 0
call :check_uni  "tropics"         "%PORT_DRV%\gpu\unigine\tropics" "bin\Tropics.exe" "Unigine_Tropics*.msi" 2600 0
call :check_uni  "heaven4"         "%PORT_DRV%\gpu\unigine\heaven4" "bin\browser_x86.exe" "Unigine_Heaven*.exe" 6000 0
call :check_uni  "valley1"         "%PORT_DRV%\gpu\unigine\valley1" "bin\browser_x86.exe" "Unigine_Valley*.exe" 6000 0
call :check_uni  "superposition1"  "%PORT_DRV%\gpu\unigine\superposition1" "bin\superposition_cli.exe" "Unigine_Superposition*.exe" 7600 1
call :check_dual "gputest"         "%PORT_DRV%\gpu\gputest\GpuTest.exe" "%PORT_DRV%\gpu\gputest\GpuTest.exe" 2600
call :check_dual "furmark"         "%PORT_DRV%\gpu\furmark\FurMark.exe" "%PORT_DRV%\gpu\furmark\FurMark.exe" 2600
exit /b 0

:check_dual
set "T_NAME=%~1"
set "T_86=%~2"
set "T_64=%~3"
set "T_MIN=%~4"
set "H86=0"
set "H64=0"
if exist "%T_86%" set "H86=1"
if exist "%T_64%" set "H64=1"
if "%H86%"=="0" if "%H64%"=="0" (
  echo   [MISSING]            %T_NAME%
  exit /b 0
)
if %OS_BUILD_NUM% LSS %T_MIN% (
  echo   [OS_TOO_OLD ^<%T_MIN%]  %T_NAME%
  exit /b 0
)
if "%H86%"=="1" if "%H64%"=="1" (
  echo   [READY x86+x64]      %T_NAME%
  exit /b 0
)
if "%H64%"=="1" (
  if "%IS_X64%"=="1" (
    echo   [READY x64]          %T_NAME%
  ) else (
    echo   [X64_ONLY]           %T_NAME%
  )
  exit /b 0
)
echo   [READY x86]          %T_NAME%
exit /b 0

:check_x64
set "T_NAME=%~1"
set "T_A=%~2"
set "T_B=%~3"
set "T_MIN=%~4"
set "FOUND=0"
if not "%T_A%"=="" if exist "%T_A%" set "FOUND=1"
if not "%T_B%"=="" if exist "%T_B%" set "FOUND=1"
if "%FOUND%"=="0" (
  echo   [MISSING]            %T_NAME%
  exit /b 0
)
if not "%IS_X64%"=="1" (
  echo   [X64_ONLY]           %T_NAME%
  exit /b 0
)
if %OS_BUILD_NUM% LSS %T_MIN% (
  echo   [OS_TOO_OLD ^<%T_MIN%]  %T_NAME%
  exit /b 0
)
echo   [READY x64]          %T_NAME%
exit /b 0

:check_uni
set "T_NAME=%~1"
set "T_DIR=%~2"
set "T_BIN=%~3"
set "T_GLOB=%~4"
set "T_MIN=%~5"
set "T_REQ64=%~6"
set "U_MODE="
if exist "%T_DIR%\%T_BIN%" set "U_MODE=portable"
if not defined U_MODE (
  for %%F in ("%T_DIR%\%T_GLOB%") do if exist "%%~fF" set "U_MODE=installer"
)
if not defined U_MODE (
  echo   [MISSING]            %T_NAME%
  exit /b 0
)
if "%T_REQ64%"=="1" if not "%IS_X64%"=="1" (
  echo   [X64_ONLY]           %T_NAME%
  exit /b 0
)
if %OS_BUILD_NUM% LSS %T_MIN% (
  echo   [OS_TOO_OLD ^<%T_MIN%]  %T_NAME%
  exit /b 0
)
echo   [READY %U_MODE%]     %T_NAME%
exit /b 0

rem ============================================================================
rem Shared Error & Copy Helpers (strict exit codes, zero swallowed xcopy errors)
rem ============================================================================

:need_portable
echo [ERR] VAG-Bench-Portable.iso is not mounted ^(VAG_BENCH_PORTABLE.TAG not found on D:-Z:^).
exit /b 2

:err_missing_bin
echo [ERR] Required binary not found on ISO: %BIN%
echo       See catalog.json / README.txt for drop-in instructions.
exit /b 3

:err_need_x64
echo [ERR] %SUITE% requires 64-bit Windows ^(detected IS_X64=%IS_X64%^).
exit /b 4

:err_os_too_old
echo [ERR] %SUITE% requires Windows NT build ^>= %REQ_BUILD% ^(detected NT %OS_MAJOR%.%OS_MINOR%.%OS_BUILD_NUM%^).
exit /b 4

:copy_tree_ro
set "C_SRC=%~1"
set "C_DST=%~2"
if not exist "%C_DST%" mkdir "%C_DST%"
xcopy /E /I /Y "%C_SRC%" "%C_DST%" >nul
if errorlevel 1 (
  echo [ERR] xcopy failed from "%C_SRC%" to "%C_DST%" ^(check free disk space / permissions^).
  exit /b 5
)
attrib -R "%C_DST%\*.*" /S /D >nul 2>&1
exit /b 0

rem ============================================================================
rem Tier A - Direct Read-Only Execution
rem ============================================================================

:run_7za
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\cpu\7zip\extra\x86\7za.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\cpu\7zip\extra\x64\7za.exe" set "BIN=%PORT_DRV%\cpu\7zip\extra\x64\7za.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" b
exit /b %ERRORLEVEL%

:run_7z
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\cpu\7zip\cli\x86\7z.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\cpu\7zip\cli\x64\7z.exe" set "BIN=%PORT_DRV%\cpu\7zip\cli\x64\7z.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" b
exit /b %ERRORLEVEL%

:run_coreinfo
if not defined PORT_DRV goto :need_portable
set "BIN="
if %OS_BUILD_NUM% LSS 6000 (
  if exist "%PORT_DRV%\cpu\coreinfo\legacy_xp\Coreinfo.exe" set "BIN=%PORT_DRV%\cpu\coreinfo\legacy_xp\Coreinfo.exe"
  if not defined BIN (
    set "REQ_BUILD=6000"
    goto :err_os_too_old
  )
) else (
  set "BIN=%PORT_DRV%\cpu\coreinfo\Coreinfo.exe"
  if "%IS_X64%"=="1" if exist "%PORT_DRV%\cpu\coreinfo\Coreinfo64.exe" set "BIN=%PORT_DRV%\cpu\coreinfo\Coreinfo64.exe"
)
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_sysint_extra
"%BIN%" -accepteula -nobanner
exit /b %ERRORLEVEL%

:run_coremark
if not defined PORT_DRV goto :need_portable
set "CM_MODE=mt"
if /I "%EXTRA_ARGS%"=="st" set "CM_MODE=st"
set "BIN=%PORT_DRV%\cpu\coremark\coremark_%CM_MODE%_x86.exe"
if "%IS_X64%"=="1" if %OS_BUILD_NUM% GEQ 7600 if exist "%PORT_DRV%\cpu\coremark\coremark_%CM_MODE%_x64.exe" set "BIN=%PORT_DRV%\cpu\coremark\coremark_%CM_MODE%_x64.exe"
if not exist "%BIN%" goto :err_missing_bin
"%BIN%"
exit /b %ERRORLEVEL%

:run_whetstone
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\cpu\whetstone\whetstone_x86_sse2.exe"
if /I "%EXTRA_ARGS%"=="x87" set "BIN=%PORT_DRV%\cpu\whetstone\whetstone_x86_x87.exe"
if /I not "%EXTRA_ARGS%"=="x87" if "%IS_X64%"=="1" if %OS_BUILD_NUM% GEQ 7600 if exist "%PORT_DRV%\cpu\whetstone\whetstone_x64.exe" set "BIN=%PORT_DRV%\cpu\whetstone\whetstone_x64.exe"
if not exist "%BIN%" goto :err_missing_bin
"%BIN%"
exit /b %ERRORLEVEL%

:run_sqlite
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\cpu\sqlite\sqlite_speedtest1_x86.exe"
if "%IS_X64%"=="1" if %OS_BUILD_NUM% GEQ 7600 if exist "%PORT_DRV%\cpu\sqlite\sqlite_speedtest1_x64.exe" set "BIN=%PORT_DRV%\cpu\sqlite\sqlite_speedtest1_x64.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\sqlite"
if not exist "%W%" mkdir "%W%"
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" "%W%\speedtest.db"
set "RC=%ERRORLEVEL%"
if exist "%W%\speedtest.db" del /F /Q "%W%\speedtest.db" >nul 2>&1
exit /b %RC%

:run_lz4
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\cpu\compression\lz4\x86\lz4.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\cpu\compression\lz4\x64\lz4.exe" set "BIN=%PORT_DRV%\cpu\compression\lz4\x64\lz4.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" -b1 -e3 -i3
exit /b %ERRORLEVEL%

:run_zstd
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\cpu\compression\zstd\x86\zstd.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\cpu\compression\zstd\x64\zstd.exe" set "BIN=%PORT_DRV%\cpu\compression\zstd\x64\zstd.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" -b1 -e5 -i3
exit /b %ERRORLEVEL%

:run_x264
if not defined PORT_DRV goto :need_portable
set "REQ_BUILD=6000"
if %OS_BUILD_NUM% LSS 6000 goto :err_os_too_old
set "BIN=%PORT_DRV%\cpu\x264\x264_x86.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\cpu\x264\x264_x64.exe" set "BIN=%PORT_DRV%\cpu\x264\x264_x64.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" --version
exit /b %ERRORLEVEL%

:run_stockfish
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=3790"
if %OS_BUILD_NUM% LSS 3790 goto :err_os_too_old
set "BIN=%PORT_DRV%\cpu\stockfish\stockfish-x86-64-universal.exe"
if not exist "%BIN%" set "BIN=%PORT_DRV%\cpu\stockfish\stockfish-avx2.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" bench
exit /b %ERRORLEVEL%

:run_stream
if not defined PORT_DRV goto :need_portable
set "ST_MODE=mt"
if /I "%EXTRA_ARGS%"=="st" set "ST_MODE=st"
set "BIN=%PORT_DRV%\mem\stream\stream_%ST_MODE%_x86.exe"
if "%IS_X64%"=="1" if %OS_BUILD_NUM% GEQ 7600 if exist "%PORT_DRV%\mem\stream\stream_%ST_MODE%_x64.exe" set "BIN=%PORT_DRV%\mem\stream\stream_%ST_MODE%_x64.exe"
if not exist "%BIN%" goto :err_missing_bin
"%BIN%"
exit /b %ERRORLEVEL%

:run_diskspd_auto
if not defined PORT_DRV goto :need_portable
if %OS_BUILD_NUM% LSS 7600 goto :run_diskspd_xp
goto :run_diskspd_v20

:run_diskspd_xp
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\disk\crystaldiskmark\v6\CdmResource\diskspd\diskspd32.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\disk\crystaldiskmark\v6\CdmResource\diskspd\diskspd64.exe" set "BIN=%PORT_DRV%\disk\crystaldiskmark\v6\CdmResource\diskspd\diskspd64.exe"
if not exist "%BIN%" goto :err_missing_bin
goto :exec_diskspd

:run_diskspd_v20
if not defined PORT_DRV goto :need_portable
set "REQ_BUILD=7600"
if %OS_BUILD_NUM% LSS 7600 goto :err_os_too_old
set "BIN=%PORT_DRV%\disk\diskspd\v2.0.21a\x86\diskspd.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\disk\diskspd\v2.0.21a\x64\diskspd.exe" set "BIN=%PORT_DRV%\disk\diskspd\v2.0.21a\x64\diskspd.exe"
if not exist "%BIN%" goto :err_missing_bin
goto :exec_diskspd

:run_diskspd_v23
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=10240"
if %OS_BUILD_NUM% LSS 10240 goto :err_os_too_old
set "BIN=%PORT_DRV%\disk\diskspd\v2.3\x64\diskspd.exe"
if not exist "%BIN%" goto :err_missing_bin
goto :exec_diskspd

:exec_diskspd
set "W=%WORK_ROOT%\diskspd"
if not exist "%W%" mkdir "%W%"
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" -c128M -d15 -W3 -t4 -o8 -b4K -r -Sh -L "%W%\io_test.dat"
set "RC=%ERRORLEVEL%"
if exist "%W%\io_test.dat" del /F /Q "%W%\io_test.dat" >nul 2>&1
exit /b %RC%

:run_sdelete
if not defined PORT_DRV goto :need_portable
set "BIN="
if %OS_BUILD_NUM% LSS 6000 (
  if exist "%PORT_DRV%\disk\sdelete\legacy_xp\sdelete.exe" set "BIN=%PORT_DRV%\disk\sdelete\legacy_xp\sdelete.exe"
  if not defined BIN (
    set "REQ_BUILD=6000"
    goto :err_os_too_old
  )
) else (
  set "BIN=%PORT_DRV%\disk\sdelete\sdelete.exe"
  if "%IS_X64%"=="1" if exist "%PORT_DRV%\disk\sdelete\sdelete64.exe" set "BIN=%PORT_DRV%\disk\sdelete\sdelete64.exe"
)
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_sysint_extra
"%BIN%" -accepteula -z C:
exit /b %ERRORLEVEL%

:run_presentmon1
if not defined PORT_DRV goto :need_portable
set "REQ_BUILD=7600"
if %OS_BUILD_NUM% LSS 7600 goto :err_os_too_old
set "BIN=%PORT_DRV%\gpu\presentmon\v1.10.0\PresentMon-1.10.0-x86.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\gpu\presentmon\v1.10.0\PresentMon-1.10.0-x64.exe" set "BIN=%PORT_DRV%\gpu\presentmon\v1.10.0\PresentMon-1.10.0-x64.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" -output_file "%OUT_ROOT%\presentmon.csv" -timed 10 -terminate_after_timed
exit /b %ERRORLEVEL%

:run_presentmon2
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=10240"
if %OS_BUILD_NUM% LSS 10240 goto :err_os_too_old
set "BIN=%PORT_DRV%\gpu\presentmon\v2.6.1\PresentMon-2.6.1-x64.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" --output_file "%OUT_ROOT%\presentmon2.csv" --timed 10 --terminate_after_timed
exit /b %ERRORLEVEL%

:run_vag_dxtest
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\gpu\vag_dxtest\vag_dxtest_x86.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\gpu\vag_dxtest\vag_dxtest_x64.exe" set "BIN=%PORT_DRV%\gpu\vag_dxtest\vag_dxtest_x64.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%OUT_ROOT%\vag_dxtest"
if not exist "%W%" mkdir "%W%"
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%" --out-dir "%W%" --json "%W%\dxtest.json"
exit /b %ERRORLEVEL%

:run_d3dprobe
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\gpu\d3dprobe\d3dprobe_x86.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\gpu\d3dprobe\d3dprobe.exe" set "BIN=%PORT_DRV%\gpu\d3dprobe\d3dprobe.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%"
exit /b %ERRORLEVEL%

:run_vag_microbench
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\gpu\vag_microbench\vag_win7_bench_x86.exe"
if "%IS_X64%"=="1" if %OS_BUILD_NUM% GEQ 7600 if exist "%PORT_DRV%\gpu\vag_microbench\vag_win7_bench_x64.exe" set "BIN=%PORT_DRV%\gpu\vag_microbench\vag_win7_bench_x64.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_bin_extra
"%BIN%"
exit /b %ERRORLEVEL%

:run_wine_dx
if not defined PORT_DRV goto :need_portable
set "WINE_MOD="
set "WINE_ARGS="
if defined EXTRA_ARGS call :parse_wine_args %EXTRA_ARGS%
if not defined WINE_MOD set "WINE_MOD=d3d9"
set "ARCH_SFX=x86"
if "%IS_X64%"=="1" set "ARCH_SFX=x64"
if /I "%WINE_MOD%"=="d3d8" set "ARCH_SFX=x86"
set "BIN=%PORT_DRV%\gpu\wine_dx\%WINE_MOD%_test_%ARCH_SFX%.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined WINE_ARGS goto :run_wine_dx_custom
"%BIN%"
exit /b %ERRORLEVEL%
:run_wine_dx_custom
"%BIN%" %WINE_ARGS%
exit /b %ERRORLEVEL%

:parse_wine_args
set "WINE_MOD=%~1"
shift
:parse_wine_loop
if "%~1"=="" exit /b 0
if not defined WINE_ARGS goto :parse_wine_first
set "WINE_ARGS=%WINE_ARGS% %1"
shift
goto :parse_wine_loop
:parse_wine_first
set "WINE_ARGS=%1"
shift
goto :parse_wine_loop

:run_dbgview
if not defined PORT_DRV goto :need_portable
set "BIN="
if %OS_BUILD_NUM% LSS 6000 (
  if exist "%PORT_DRV%\diag\dbgview\legacy_xp\Dbgview.exe" set "BIN=%PORT_DRV%\diag\dbgview\legacy_xp\Dbgview.exe"
  if not defined BIN (
    set "REQ_BUILD=6000"
    goto :err_os_too_old
  )
) else (
  set "BIN=%PORT_DRV%\diag\dbgview\Dbgview.exe"
  if "%IS_X64%"=="1" if exist "%PORT_DRV%\diag\dbgview\dbgview64.exe" set "BIN=%PORT_DRV%\diag\dbgview\dbgview64.exe"
)
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_sysint_slash_extra
"%BIN%" /accepteula
exit /b %ERRORLEVEL%

:run_dbgviewcli
if not defined PORT_DRV goto :need_portable
set "REQ_BUILD=6000"
if %OS_BUILD_NUM% LSS 6000 goto :err_os_too_old
set "BIN=%PORT_DRV%\diag\dbgview\dbgviewcli.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\diag\dbgview\dbgviewcli64.exe" set "BIN=%PORT_DRV%\diag\dbgview\dbgviewcli64.exe"
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_dbgviewcli_extra
"%BIN%" --accepteula -l "%OUT_ROOT%\dbgview.log"
exit /b %ERRORLEVEL%
:run_dbgviewcli_extra
"%BIN%" --accepteula %EXTRA_ARGS%
exit /b %ERRORLEVEL%

:run_procexp
if not defined PORT_DRV goto :need_portable
set "BIN="
if %OS_BUILD_NUM% LSS 6000 (
  if exist "%PORT_DRV%\diag\procexp\legacy_xp\procexp.exe" set "BIN=%PORT_DRV%\diag\procexp\legacy_xp\procexp.exe"
  if not defined BIN (
    set "REQ_BUILD=6000"
    goto :err_os_too_old
  )
) else (
  set "BIN=%PORT_DRV%\diag\procexp\procexp.exe"
  if "%IS_X64%"=="1" if exist "%PORT_DRV%\diag\procexp\procexp64.exe" set "BIN=%PORT_DRV%\diag\procexp\procexp64.exe"
)
if not exist "%BIN%" goto :err_missing_bin
if defined EXTRA_ARGS goto :run_sysint_extra
"%BIN%" -accepteula
exit /b %ERRORLEVEL%

:run_bin_extra
"%BIN%" %EXTRA_ARGS%
exit /b %ERRORLEVEL%

:run_sysint_extra
"%BIN%" -accepteula %EXTRA_ARGS%
exit /b %ERRORLEVEL%

:run_sysint_slash_extra
"%BIN%" /accepteula %EXTRA_ARGS%
exit /b %ERRORLEVEL%

rem ============================================================================
rem Tier B - CWD Switch, CLI Path Redirection & Multi-Era Auto Routing
rem ============================================================================

:run_cpuz
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\diag\cpuz\cpuz_x32.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\diag\cpuz\cpuz_x64.exe" set "BIN=%PORT_DRV%\diag\cpuz\cpuz_x64.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\cpuz"
if not exist "%W%" mkdir "%W%"
pushd "%W%"
if defined EXTRA_ARGS goto :run_cpuz_custom
"%BIN%" -txt="%OUT_ROOT%\cpuz_report"
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
:run_cpuz_custom
"%BIN%" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_gpuz
if not defined PORT_DRV goto :need_portable
set "REQ_BUILD=6000"
if %OS_BUILD_NUM% LSS 6000 goto :err_os_too_old
set "BIN=%PORT_DRV%\diag\gpuz\GPU-Z.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\gpuz"
if not exist "%W%" mkdir "%W%"
pushd "%W%"
if defined EXTRA_ARGS goto :run_gpuz_custom
"%BIN%" -dump "%OUT_ROOT%\gpuz_report.xml"
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
:run_gpuz_custom
"%BIN%" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_ycruncher
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=6000"
if %OS_BUILD_NUM% LSS 6000 goto :err_os_too_old
set "BIN=%PORT_DRV%\cpu\y_cruncher\y-cruncher.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\y_cruncher"
if not exist "%W%" mkdir "%W%"
pushd "%W%"
if defined EXTRA_ARGS goto :run_yc_custom
"%BIN%" skip-warnings bench 25m -o "%W%"
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
:run_yc_custom
"%BIN%" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_cdm_auto
if not defined PORT_DRV goto :need_portable
if %OS_BUILD_NUM% GEQ 10240 (
  if exist "%PORT_DRV%\disk\crystaldiskmark\v9\DiskMark64.exe" goto :run_cdm9
  if exist "%PORT_DRV%\disk\crystaldiskmark\v9\DiskMark32.exe" goto :run_cdm9
)
goto :run_cdm6

:run_cdm6
if not defined PORT_DRV goto :need_portable
set "BIN=%PORT_DRV%\disk\crystaldiskmark\v6\DiskMark32.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\disk\crystaldiskmark\v6\DiskMark64.exe" set "BIN=%PORT_DRV%\disk\crystaldiskmark\v6\DiskMark64.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\crystaldiskmark_v6"
if not exist "%W%" mkdir "%W%"
pushd "%W%"
"%BIN%" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_cdm9
if not defined PORT_DRV goto :need_portable
set "REQ_BUILD=10240"
if %OS_BUILD_NUM% LSS 10240 goto :err_os_too_old
set "BIN=%PORT_DRV%\disk\crystaldiskmark\v9\DiskMark32.exe"
if "%IS_X64%"=="1" if exist "%PORT_DRV%\disk\crystaldiskmark\v9\DiskMark64.exe" set "BIN=%PORT_DRV%\disk\crystaldiskmark\v9\DiskMark64.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\crystaldiskmark_v9"
if not exist "%W%" mkdir "%W%"
pushd "%W%"
"%BIN%" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_unigine_auto
if not defined PORT_DRV goto :need_portable
if %OS_BUILD_NUM% LSS 6000 goto :run_tropics
if "%IS_X64%"=="1" if %OS_BUILD_NUM% GEQ 7600 (
  if exist "%PORT_DRV%\gpu\unigine\heaven4\Unigine_Heaven-4.0.exe" goto :run_heaven4
  if exist "%PORT_DRV%\gpu\unigine\heaven4\bin\browser_x86.exe" goto :run_heaven4
)
goto :run_heaven4

:run_sanctuary
if not defined PORT_DRV goto :need_portable
call :run_unigine_msi "sanctuary" "Sanctuary" "Sanctuary.exe" "Unigine_Sanctuary*.msi"
exit /b %ERRORLEVEL%

:run_tropics
if not defined PORT_DRV goto :need_portable
call :run_unigine_msi "tropics" "Tropics" "Tropics.exe" "Unigine_Tropics*.msi"
exit /b %ERRORLEVEL%

:run_heaven4
if not defined PORT_DRV goto :need_portable
set "REQ_BUILD=6000"
if %OS_BUILD_NUM% LSS 6000 goto :err_os_too_old
call :run_unigine_inno "heaven4" "Heaven" "browser_x86.exe" "Unigine_Heaven*.exe"
exit /b %ERRORLEVEL%

:run_valley1
if not defined PORT_DRV goto :need_portable
set "REQ_BUILD=6000"
if %OS_BUILD_NUM% LSS 6000 goto :err_os_too_old
call :run_unigine_inno "valley1" "Valley" "browser_x86.exe" "Unigine_Valley*.exe"
exit /b %ERRORLEVEL%

:run_superposition1
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=7600"
if %OS_BUILD_NUM% LSS 7600 goto :err_os_too_old
set "U_SRC=%PORT_DRV%\gpu\unigine\superposition1"
if exist "%U_SRC%\bin\superposition_cli.exe" goto :superpos_portable
set "U_INST="
for %%F in ("%U_SRC%\Unigine_Superposition*.exe") do if not defined U_INST set "U_INST=%%~fF"
if not defined U_INST (
  set "BIN=%U_SRC%\bin\superposition_cli.exe"
  goto :err_missing_bin
)
set "U_DIR=%WORK_ROOT%\unigine\superposition1"
if not exist "%REC_ROOT%\unigine_superposition1.receipt" (
  echo [Unigine] Installing Superposition silently to %U_DIR% ...
  "%U_INST%" /VERYSILENT /NORESTART /SUPPRESSMSGBOXES /DIR="%U_DIR%"
  if errorlevel 1 exit /b %ERRORLEVEL%
  > "%REC_ROOT%\unigine_superposition1.receipt" echo dir=%U_DIR%
)
if not exist "%U_DIR%\bin\superposition_cli.exe" (
  echo [OK] Unigine Superposition installed ^(receipt: %REC_ROOT%\unigine_superposition1.receipt^).
  exit /b 0
)
pushd "%U_DIR%\bin"
superposition_cli.exe -data_path "../data/" -log_txt "%OUT_ROOT%\superposition1.log" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:superpos_portable
set "W=%WORK_ROOT%\superposition1"
if not exist "%W%" mkdir "%W%"
if not exist "%W%\bin" mkdir "%W%\bin"
if not exist "%W%\bin\superposition_cli.exe" (
  call :copy_tree_ro "%U_SRC%\bin" "%W%\bin" || exit /b 5
)
if "%HAS_MKLINK%"=="1" goto :superpos_link
:superpos_direct
pushd "%W%\bin"
superposition_cli.exe -data_path "%U_SRC%\data" -log_txt "%OUT_ROOT%\superposition1.log" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
:superpos_link
if exist "%W%\data" rmdir "%W%\data" >nul 2>&1
set "LINK_OK=1"
if exist "%U_SRC%\data" (
  mklink /D "%W%\data" "%U_SRC%\data" >nul 2>&1 || set "LINK_OK=0"
)
if not "%LINK_OK%"=="1" (
  echo [WARN] mklink /D failed ^(run elevated^); using direct ISO -data_path.
  goto :superpos_direct
)
pushd "%W%\bin"
superposition_cli.exe -data_path "../data/" -log_txt "%OUT_ROOT%\superposition1.log" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_unigine_inno
set "U_ID=%~1"
set "U_PROJ=%~2"
set "U_EXE=%~3"
set "U_GLOB=%~4"
set "U_SRC=%PORT_DRV%\gpu\unigine\%U_ID%"
set "W=%WORK_ROOT%\unigine\%U_ID%"
if not exist "%W%" mkdir "%W%"
if exist "%U_SRC%\bin\%U_EXE%" (
  pushd "%U_SRC%\bin"
  "%U_EXE%" -data_path "../data/" -project_name "%U_PROJ%" -engine_config "%W%\%U_ID%.cfg" -engine_log "%W%\log.html" %EXTRA_ARGS%
  set "RC=%ERRORLEVEL%"
  popd
  exit /b %RC%
)
set "U_INST="
for %%F in ("%U_SRC%\%U_GLOB%") do if not defined U_INST set "U_INST=%%~fF"
if not defined U_INST (
  set "BIN=%U_SRC%\bin\%U_EXE%"
  goto :err_missing_bin
)
if not exist "%REC_ROOT%\unigine_%U_ID%.receipt" (
  echo [Unigine] Installing %U_PROJ% silently to %W% ...
  "%U_INST%" /VERYSILENT /NORESTART /SUPPRESSMSGBOXES /DIR="%W%"
  if errorlevel 1 exit /b %ERRORLEVEL%
  > "%REC_ROOT%\unigine_%U_ID%.receipt" echo dir=%W%
)
if exist "%W%\bin\%U_EXE%" (
  pushd "%W%\bin"
  "%U_EXE%" -data_path "../data/" -project_name "%U_PROJ%" -engine_config "%W%\%U_ID%.cfg" -engine_log "%W%\log.html" %EXTRA_ARGS%
  set "RC=%ERRORLEVEL%"
  popd
  exit /b %RC%
)
echo [OK] Unigine %U_PROJ% installed ^(receipt: %REC_ROOT%\unigine_%U_ID%.receipt^).
exit /b 0

:run_unigine_msi
set "U_ID=%~1"
set "U_PROJ=%~2"
set "U_EXE=%~3"
set "U_GLOB=%~4"
set "U_SRC=%PORT_DRV%\gpu\unigine\%U_ID%"
set "W=%WORK_ROOT%\unigine\%U_ID%"
if not exist "%W%" mkdir "%W%"
if exist "%U_SRC%\bin\%U_EXE%" (
  pushd "%U_SRC%\bin"
  "%U_EXE%" -data_path "../data/" -project_name "%U_PROJ%" -engine_config "%W%\%U_ID%.cfg" -engine_log "%W%\log.html" %EXTRA_ARGS%
  set "RC=%ERRORLEVEL%"
  popd
  exit /b %RC%
)
set "U_MSI="
for %%F in ("%U_SRC%\%U_GLOB%") do if not defined U_MSI set "U_MSI=%%~fF"
if not defined U_MSI (
  set "BIN=%U_SRC%\%U_GLOB%"
  goto :err_missing_bin
)
if not exist "%REC_ROOT%\unigine_%U_ID%.receipt" (
  echo [Unigine] Installing %U_PROJ% MSI silently ...
  msiexec /i "%U_MSI%" /qn /norestart
  if errorlevel 1 exit /b %ERRORLEVEL%
  > "%REC_ROOT%\unigine_%U_ID%.receipt" echo msi=%U_MSI%
)
echo [OK] Unigine %U_PROJ% installed ^(receipt: %REC_ROOT%\unigine_%U_ID%.receipt^).
exit /b 0

rem ============================================================================
rem Tier C - Cinebench Multi-Era Ladder & Thin Copy / mklink /D + attrib -R
rem ============================================================================

:run_cinebench_auto
if not defined PORT_DRV goto :need_portable
if "%IS_X64%"=="1" if %OS_BUILD_NUM% GEQ 10240 (
  if exist "%PORT_DRV%\cpu\cinebench\r23\Cinebench.exe" goto :run_cb23
  if exist "%PORT_DRV%\cpu\cinebench\2026\Cinebench.exe" goto :run_cb2026
  if exist "%PORT_DRV%\cpu\cinebench\2024\Cinebench.exe" goto :run_cb24
  if exist "%PORT_DRV%\cpu\cinebench\r20\Cinebench.exe" goto :run_cb20
)
if "%IS_X64%"=="1" if %OS_BUILD_NUM% GEQ 6000 (
  if exist "%PORT_DRV%\cpu\cinebench\r15\CINEBENCH Windows 64 Bit.exe" goto :run_cb15
)
if exist "%PORT_DRV%\cpu\cinebench\r115\CINEBENCH Windows 32 Bit.exe" goto :run_cb115
goto :run_cinebench2000

:run_cinebench2000
if not defined PORT_DRV goto :need_portable
set "SRC=%PORT_DRV%\cpu\cinebench\2000"
set "BIN=%SRC%\Cinebench 2000.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\cinebench_2000"
if not exist "%W%\Cinebench 2000.exe" (
  call :copy_tree_ro "%SRC%" "%W%" || exit /b 5
)
pushd "%W%"
"Cinebench 2000.exe" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_cb115
if not defined PORT_DRV goto :need_portable
set "SRC=%PORT_DRV%\cpu\cinebench\r115"
set "EXE_NAME=CINEBENCH Windows 32 Bit.exe"
if "%IS_X64%"=="1" if exist "%SRC%\CINEBENCH Windows 64 Bit.exe" set "EXE_NAME=CINEBENCH Windows 64 Bit.exe"
set "BIN=%SRC%\%EXE_NAME%"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\cb115"
call :stage_cb_legacy "%SRC%" "%W%" "%EXE_NAME%" || exit /b 5
pushd "%W%"
if defined EXTRA_ARGS goto :run_cb115_custom
"%EXE_NAME%" -cb_cpux > "%OUT_ROOT%\cb115_cpux.log" 2>&1
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
:run_cb115_custom
"%EXE_NAME%" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_cb15
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=6000"
if %OS_BUILD_NUM% LSS 6000 goto :err_os_too_old
set "SRC=%PORT_DRV%\cpu\cinebench\r15"
set "EXE_NAME=CINEBENCH Windows 64 Bit.exe"
set "BIN=%SRC%\%EXE_NAME%"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\cb15"
call :stage_cb_legacy "%SRC%" "%W%" "%EXE_NAME%" || exit /b 5
pushd "%W%"
if defined EXTRA_ARGS goto :run_cb15_custom
"%EXE_NAME%" -cb_cpux > "%OUT_ROOT%\cb15_cpux.log" 2>&1
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
:run_cb15_custom
"%EXE_NAME%" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_cb20
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=7600"
if %OS_BUILD_NUM% LSS 7600 goto :err_os_too_old
call :exec_cb_modern "cb20" "%PORT_DRV%\cpu\cinebench\r20"
exit /b %ERRORLEVEL%

:run_cb23
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=10240"
if %OS_BUILD_NUM% LSS 10240 goto :err_os_too_old
call :exec_cb_modern "cb23" "%PORT_DRV%\cpu\cinebench\r23"
exit /b %ERRORLEVEL%

:run_cb24
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=19041"
if %OS_BUILD_NUM% LSS 19041 goto :err_os_too_old
call :exec_cb_modern "cb24" "%PORT_DRV%\cpu\cinebench\2024"
exit /b %ERRORLEVEL%

:run_cb2026
if not defined PORT_DRV goto :need_portable
if not "%IS_X64%"=="1" goto :err_need_x64
set "REQ_BUILD=19041"
if %OS_BUILD_NUM% LSS 19041 goto :err_os_too_old
call :exec_cb_modern "cb2026" "%PORT_DRV%\cpu\cinebench\2026"
exit /b %ERRORLEVEL%

:exec_cb_modern
set "CB_TAG=%~1"
set "SRC=%~2"
set "BIN=%SRC%\Cinebench.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\%CB_TAG%"
call :stage_cb_modern "%SRC%" "%W%" || exit /b 5
pushd "%W%"
if defined EXTRA_ARGS goto :exec_cb_modern_custom
"Cinebench.exe" g_CinebenchCpuXTest=true g_PrefsPath="%W%\prefs" > "%OUT_ROOT%\%CB_TAG%_cpux.log" 2>&1
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
:exec_cb_modern_custom
"Cinebench.exe" g_PrefsPath="%W%\prefs" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:stage_cb_modern
set "S_DIR=%~1"
set "D_DIR=%~2"
if not exist "%D_DIR%" mkdir "%D_DIR%"
if not exist "%D_DIR%\cb_ranking" mkdir "%D_DIR%\cb_ranking"
if not exist "%D_DIR%\prefs" mkdir "%D_DIR%\prefs"
if "%HAS_MKLINK%"=="1" goto :stage_cb_modern_link
:stage_cb_modern_copy
if not exist "%D_DIR%\Cinebench.exe" (
  call :copy_tree_ro "%S_DIR%" "%D_DIR%" || exit /b 5
)
exit /b 0
:stage_cb_modern_link
xcopy /I /Y "%S_DIR%\*.exe" "%D_DIR%" >nul 2>&1
if errorlevel 1 goto :stage_cb_modern_copy
xcopy /I /Y "%S_DIR%\*.dll" "%D_DIR%" >nul 2>&1
attrib -R "%D_DIR%\*.*" >nul 2>&1
set "LINK_OK=1"
for %%L in (resource corelibs Redshift library help licenses bin plugins) do (
  if exist "%D_DIR%\%%L" rmdir "%D_DIR%\%%L" >nul 2>&1
  if exist "%S_DIR%\%%L" (
    mklink /D "%D_DIR%\%%L" "%S_DIR%\%%L" >nul 2>&1 || set "LINK_OK=0"
  )
)
if "%LINK_OK%"=="1" exit /b 0
echo [WARN] mklink /D failed ^(run elevated for zero-copy symlinks^); falling back to local copy.
for %%L in (resource corelibs Redshift library help licenses bin plugins) do (
  if exist "%D_DIR%\%%L" rmdir "%D_DIR%\%%L" >nul 2>&1
)
if exist "%D_DIR%\Cinebench.exe" del /F /Q "%D_DIR%\Cinebench.exe" >nul 2>&1
goto :stage_cb_modern_copy

:stage_cb_legacy
set "S_DIR=%~1"
set "D_DIR=%~2"
set "EX_FILE=%~3"
if not exist "%D_DIR%" mkdir "%D_DIR%"
if not exist "%D_DIR%\cb_ranking" mkdir "%D_DIR%\cb_ranking"
if "%HAS_MKLINK%"=="1" goto :stage_cb_legacy_link
:stage_cb_legacy_copy
if not exist "%D_DIR%\%EX_FILE%" (
  call :copy_tree_ro "%S_DIR%" "%D_DIR%" || exit /b 5
)
exit /b 0
:stage_cb_legacy_link
xcopy /I /Y "%S_DIR%\*.exe" "%D_DIR%" >nul 2>&1
if errorlevel 1 goto :stage_cb_legacy_copy
xcopy /I /Y "%S_DIR%\*.dll" "%D_DIR%" >nul 2>&1
attrib -R "%D_DIR%\*.*" >nul 2>&1
set "LINK_OK=1"
for %%L in (resource plugins) do (
  if exist "%D_DIR%\%%L" rmdir "%D_DIR%\%%L" >nul 2>&1
  if exist "%S_DIR%\%%L" (
    mklink /D "%D_DIR%\%%L" "%S_DIR%\%%L" >nul 2>&1 || set "LINK_OK=0"
  )
)
if "%LINK_OK%"=="1" exit /b 0
echo [WARN] mklink /D failed ^(run elevated for zero-copy symlinks^); falling back to local copy.
for %%L in (resource plugins) do (
  if exist "%D_DIR%\%%L" rmdir "%D_DIR%\%%L" >nul 2>&1
)
if exist "%D_DIR%\%EX_FILE%" del /F /Q "%D_DIR%\%EX_FILE%" >nul 2>&1
goto :stage_cb_legacy_copy

:run_superpi
if not defined PORT_DRV goto :need_portable
set "SRC=%PORT_DRV%\cpu\superpi"
set "BIN=%SRC%\super_pi_mod.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\superpi"
if not exist "%W%\super_pi_mod.exe" (
  call :copy_tree_ro "%SRC%" "%W%" || exit /b 5
)
pushd "%W%"
"super_pi_mod.exe" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_gputest
if not defined PORT_DRV goto :need_portable
set "SRC=%PORT_DRV%\gpu\gputest"
set "BIN=%SRC%\GpuTest.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\gputest"
if not exist "%W%\GpuTest.exe" (
  call :copy_tree_ro "%SRC%" "%W%" || exit /b 5
)
pushd "%W%"
if defined EXTRA_ARGS goto :run_gputest_custom
"GpuTest.exe" /test=fur /width=1280 /height=720 /benchmark /no_scorebox
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
:run_gputest_custom
"GpuTest.exe" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

:run_furmark
if not defined PORT_DRV goto :need_portable
set "SRC=%PORT_DRV%\gpu\furmark"
set "BIN=%SRC%\FurMark.exe"
if not exist "%BIN%" goto :err_missing_bin
set "W=%WORK_ROOT%\furmark"
if not exist "%W%\FurMark.exe" (
  call :copy_tree_ro "%SRC%" "%W%" || exit /b 5
)
pushd "%W%"
if defined EXTRA_ARGS goto :run_furmark_custom
"FurMark.exe" /nogui /width=1280 /height=720 /run_mode=1 /log_score
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
:run_furmark_custom
"FurMark.exe" %EXTRA_ARGS%
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%

rem ============================================================================
rem Tier D - Guided Silent Installation from 3DMark / PCMark ISOs + Receipt
rem ============================================================================

:run_3dmark
if /I "%SUITE%"=="3dmark-vantage" if %OS_BUILD_NUM% LSS 6000 (
  set "REQ_BUILD=6000"
  goto :err_os_too_old
)
if /I "%SUITE%"=="3dmark11" if %OS_BUILD_NUM% LSS 6002 (
  set "REQ_BUILD=6002"
  goto :err_os_too_old
)
if exist "%REC_ROOT%\%SUITE%.receipt" (
  echo [OK] %SUITE% already installed ^(receipt: %REC_ROOT%\%SUITE%.receipt^).
  type "%REC_ROOT%\%SUITE%.receipt"
  exit /b 0
)
if not defined DM_DRV (
  echo [ERR] VAG-Bench-3DMark.iso is not mounted ^(VAG_BENCH_3DMARK.TAG not found^).
  exit /b 2
)
set "BIN=%DM_DRV%\install-suite.cmd"
if not exist "%BIN%" goto :err_missing_bin
call "%BIN%" "%SUITE%" %EXTRA_ARGS%
exit /b %ERRORLEVEL%

:run_pcmark
if /I "%SUITE%"=="pcmark-vantage" if %OS_BUILD_NUM% LSS 6000 (
  set "REQ_BUILD=6000"
  goto :err_os_too_old
)
if /I "%SUITE%"=="pcmark7" if %OS_BUILD_NUM% LSS 7600 (
  set "REQ_BUILD=7600"
  goto :err_os_too_old
)
if /I "%SUITE%"=="pcmark8" if %OS_BUILD_NUM% LSS 7600 (
  set "REQ_BUILD=7600"
  goto :err_os_too_old
)
if exist "%REC_ROOT%\%SUITE%.receipt" (
  echo [OK] %SUITE% already installed ^(receipt: %REC_ROOT%\%SUITE%.receipt^).
  type "%REC_ROOT%\%SUITE%.receipt"
  exit /b 0
)
if not defined PCM_DRV (
  echo [ERR] VAG-Bench-PCMark.iso is not mounted ^(VAG_BENCH_PCMARK.TAG not found^).
  exit /b 2
)
set "BIN=%PCM_DRV%\install-suite.cmd"
if not exist "%BIN%" goto :err_missing_bin
call "%BIN%" "%SUITE%" %EXTRA_ARGS%
exit /b %ERRORLEVEL%
