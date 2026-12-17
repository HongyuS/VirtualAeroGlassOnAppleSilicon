Virtual Aero Glass - Windows Guest Tools
==========================================

Double-click Setup.exe to install or upgrade Virtual Aero Glass Guest Tools
(automatically detects 64-bit and 32-bit Windows Vista / 7 / 8 / 10 / 11):

1. Driver test certificate(s) (cert\WDKTestCert.cer or cert\root + cert\publisher)
2. Windows test-signing boot policy (bcdedit /set testsigning on)
3. WDDM 1.1 Aero Glass display driver (viogpu3d.sys + neptune_umd.dll) with
   post-install PCI\VEN_1AF4&DEV_1050 binding verification
4. WebClient shared-folder configuration (auto-mount drive Z:)
5. Virtual Aero Glass Guest Agent (clipboard sync, drag-and-drop, DPI & clock
   sync, IP reporting, graceful shutdown & restart)
6. Modern HTTPS for Windows 7 / Vista (Schannel/WinHTTP TLS 1.2 + Root CAs)
7. Optional one-time Aero Glass performance assessment (winsat formal)

Unattended / command-line options:
  Setup.exe /quiet /norestart
  Setup.exe /quiet /norestart /notlsfix /nowinsat

Fallback batch scripts (command-line / troubleshooting):
  tools\InstallTools.bat [/quiet] [/norestart] [/notlsfix] [/nowinsat]
  tools\InstallTLSFix.bat [/quiet]

Installation logs:
  %ProgramData%\VirtualAeroGlass\install.log
  %SystemRoot%\inf\setupapi.dev.log (Windows SetupAPI driver installation log)
