Virtual Aero Glass - Windows Guest Tools
==========================================

Windows XP SP3 x86 with VirtIO Neptune 3D (no Test Mode required):
Use the installer opened by AutoRun. To launch it manually, run SetupFull.exe
if present, or Setup.exe on standard media. Restart after installation. This installs
the native XPDM display miniport and HAL, Neptune transport, native DirectDraw
and Direct3D (original API through Direct3D 9), and the system OpenGL ICD
without enabling Windows Test Mode. Targeted tests cover the DirectX 2/3 and
5/6 interfaces, Direct3D 7/8/9, and OpenGL 1.1-1.5.
Existing Standard VGA Windows XP SP3 VMs can switch to Neptune 3D (or back to
Standard VGA 2D) in Virtual Aero Glass Settings -> Graphics, then restart
Windows and run Setup.exe to install the matching driver.
Normal applications use Windows' existing system DirectX and OpenGL DLLs.
For optional application-local compatibility testing only, copy the four DLLs
from %ProgramFiles%\Virtual Aero Glass\app-local beside the application's EXE.
Do not replace the Windows system DLLs. XP display-only Setup returns 3010
(reboot required); /quiet /norestart works for unattended installation.
XP installation log: %TEMP%\VAG-XP-Display.log.
The full installer updates the normal COM2 Guest Agent and installs the native
display package. Aero and TLS 1.2 are disabled on XP. DxDiag reports the driver
version and the configured Neptune shared-memory aperture, not the physical
VGA framebuffer size.
The XP display companion starts after sign-in and uses an independent COM3
link with the updated Virtual Aero Glass host to resize the guest desktop at
1x to the window.

On Vista and later, Setup.exe delegates to the full Guest Tools installer:

Double-click Setup.exe to install or upgrade Virtual Aero Glass Guest Tools
(automatically detects 64-bit and 32-bit Windows Vista / 7 / 8 / 8.1 / 10 / 11):

Driver Modes:
- Standard (Microsoft-Signed) (64-bit Windows 11, Build 22000+, default on Win11):
  Installs Microsoft WHCP-signed VirtIO 3D GPU (viogpu3d.sys v100.6.101.58000)
  and VirtIO-FS (viofs.sys v100.103.104.30200) drivers with UEFI Secure Boot
  compatibility and no Windows Test Mode watermark.
  * Additional user-mode graphics drivers: keeps Microsoft WHCP viogpu3d.sys
    and D3D10/11/12 slots 1-3 untouched while staging Virtual Aero Glass's
    user-mode ICDs under %ProgramFiles%\Virtual Aero Glass\umd\ for standard
    desktop apps without enabling kernel Test Mode:
    - D3D8/D3D9/D3D9Ex (slot 0): vag_d3d9_umd{,_x86}.dll
    - Vulkan 1.4 (x64 & x86, DXGI WSI): vag_vulkan_virtio{,_x86}.dll
    - OpenGL (x64 & x86, GLon12 / softpipe): gl64/gl86\vag_gallium_wgl*.dll
      with co-located Microsoft-signed dxil.dll
  * Trade-offs vs. High Performance (Test Mode): CIG/UWP processes use WHCP
    D3D10/11/12 and may fall back to GDI 1.1 for OpenGL; heavy DX11 workloads
    run faster in High Performance (Test Mode); D3D12 reports UMA=TRUE under
    Apple D3DMetal.
- High Performance (Test Mode) (Windows Vista / 7 / 8 / 8.1 / 10, and optional on Win11):
  1. Driver test certificate(s) (cert\WDKTestCert.cer or cert\root + cert\publisher)
  2. Windows test-signing boot policy (bcdedit /set testsigning on; requires
     UEFI Secure Boot disabled)
  3. Test-signed WDDM Aero Glass / 3D display driver (viogpu3d.sys + neptune_umd.dll)
     with full D3D8-D3D12, OpenGL (OpenGLOn12 / Zink / softpipe), and x64+x86
     Vulkan support, plus post-install PCI\VEN_1AF4&DEV_1050 binding verification

Shared Guest Components:
- High-speed VirtIO-FS Shared Folders (viofs.sys + VirtioFsSvc + WinFsp Core
  on Windows 7 SP1 / 8 / 8.1 / 10 / 11, with automatic WebClient WebDAV
  fallback on Windows XP / Vista / Win7 RTM or before KB4474419)
- Virtual Aero Glass Guest Agent (clipboard sync, drag-and-drop, DPI & clock
  sync, IP reporting, graceful shutdown & restart, driver track switcher,
  offline update helper)
- Modern HTTPS for Windows 7 / Vista (Schannel/WinHTTP TLS 1.2 + Root CAs)
- Optional one-time Aero Glass performance assessment (winsat formal)

Unattended / command-line options:
  Setup.exe /quiet /norestart
  Setup.exe /quiet /norestart /notlsfix /nowinsat
  Setup.exe /quiet /norestart /driver-track:signed   (Windows 11 x64 only)
  Setup.exe /quiet /norestart /driver-track:custom

Fallback batch scripts (command-line / troubleshooting):
  tools\InstallTools.bat [/quiet] [/norestart] [/notlsfix] [/nowinsat] [/driver-track:auto|signed|custom]
  tools\InstallTLSFix.bat [/quiet]

Installation logs:
  %ProgramData%\VirtualAeroGlass\install.log
  %SystemRoot%\inf\setupapi.dev.log (Windows SetupAPI driver installation log)

Third-Party Notices & Attributions
----------------------------------
Full license texts for redistributed open-source drivers are included in LICENSES\.
Virtual Aero Glass is not affiliated with or endorsed by Red Hat, Inc.,
Turing Software, LLC, UTM, Microsoft Corporation, or Apple Inc.

WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos
  https://github.com/winfsp/winfsp
  Distributed as an unmodified official binary installer (redist\winfsp-*.msi)
  under the GNU General Public License v3 with the WinFsp FLOSS License
  Exception.

VirtIO-GPU WDDM 3D Driver (viogpu3d.sys, vgpusrv.exe, viogpuap.exe)
  utmapp/viogpu-wddm (BSD-2-Clause; Copyright Red Hat, Inc. and contributors;
  see LICENSES\viogpu-wddm-LICENSE.txt). The unmodified Microsoft WHCP-signed
  Windows 11 x64 driver package (drivers\wddm-signed-x64, v100.6.101.58000) is
  redistributed from the official utmapp/viogpu-wddm v0.6 release published and
  EV-signed by Turing Software, LLC (UTM).

Mesa Neptune / Triton / Venus User-Mode Drivers (neptune_umd*.dll, vulkan_virtio*.dll, libgallium_wgl*.dll)
  utmapp/mesa (MIT License; see LICENSES\Mesa-LICENSE.txt). Windows 10/11
  OpenGLOn12 packages stage unmodified Microsoft-signed Windows SDK dxil.dll
  with Microsoft's original Authenticode signature intact.

VirtIO-FS Guest Driver & Service (viofs.sys, virtiofs.exe)
  virtio-win/kvm-guest-drivers-windows (BSD-3-Clause; Copyright Red Hat, Inc.
  and contributors; see LICENSES\virtio-win-LICENSE.txt). The unmodified
  Microsoft WHQL-signed Windows 11 x64 driver (drivers\viofs-signed-x64,
  v100.103.104.30200) is redistributed from Fedora virtio-win 0.1.302-1
  published by Red Hat, Inc.

