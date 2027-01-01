# Windows XP SP3 x86 Guest Tools

XP uses the native single-GPU XPDM stack, not WDDM. The unified INF binds the
VirtIO GPU (PCI 1AF4:1050): `vagvbe.sys` is its VBE miniport, `vagdisp.dll` is
the display HAL/DDI, `xpnpt.sys` is the Neptune transport lower filter, and
`vaggl.dll` is the system OpenGL ICD with the private `vagd3d9.dll` backend.
The guest retains Microsoft's system ddraw/d3d8/d3d9/opengl32 DLLs. The four
project app-local wrappers are optional and reside outside System32. The system
ICD only loads the installed `System32\vagd3d9.dll` backend. If it is missing or
unusable, context creation fails instead of searching an application or lab
directory. The optional app-local OpenGL wrapper uses its own sibling
`d3d9.dll`.

Setup selects the unified driver only when a matching PCI device is present,
and applies display-stack post-installation only after successful binding. An
old standard VGA guest keeps its legacy display driver when the unified
package is available but no VirtIO GPU is present. The full installer can
still update the Guest Agent; the native graphics-only installer reports the
missing device.

To verify the optional DirectDraw/D3D7 wrappers' shared COM object lifetime,
build the XP probe `ddrawtest.exe` and run it against the updated package in an
isolated guest:

    ddrawtest.exe --lifetime "C:\Program Files\Virtual Aero Glass\app-local\ddraw.dll"

The probe checks canonical IUnknown identity, reciprocal QueryInterface and
both interfaces' final release paths, without changing the display mode.

## Build the XP driver package

Use a Windows WDK 7.1 (7600.16385.1) build machine and a source checkout with
its directory layout intact. A separate XP SP3 x86 VM with the WDK is suitable;
the WDK and Windows itself are not part of the Guest Tools ISO. From the repo
root in cmd.exe (use a WDK install path without spaces):

    set KIT=C:\WinDDK\7600.16385.1
    Source\drivers\xp-neptune\build-package.cmd C:\vag-xp-build

The destination must **not** already exist. This builds the display DDI with
native Triton shaders, miniports, system ICD, private backend, `vagxpdisplay.exe`
companion, and four optional app-local libraries from source into `driver\` and
`app-local\`. Intermediate objects and maps stay in `work\`. The same command is
called automatically by `Source/scripts/build-win7-drivers.ps1`, which requires
WDK 7.1 (`-Wdk7Path` / `WDK7_PATH`, provisionable via
`Source/scripts/ensure-wdk71.ps1`) or a prebuilt `-XpNeptunePackageDir` and
fails closed if unavailable. The main Windows build pipeline applies its own
signing and versioning.

For a separate signed XP package and XP-compatible Setup front end:

    Source\tools\WinGuestTools\Setup\build-xp-guest-tools.cmd C:\vag-xp-guest-tools

Again, use a new output directory. This invokes the same clean driver build,
compiles `setup-xp.exe` and `setup-full-xp.exe`, and signs every PE and a fresh `xpnpt.cat` with a
locally created test-signing certificate (SHA-1, for XP). The private key stays
in the build account's certificate store. Transfer the `xp-x86\` folder and
`setup-xp.exe`, `setup-full-xp.exe` to the machine assembling the ISO. A public DER cert also
appears as `xpnpt.cer`; the ISO builder extracts the same signer from the
catalog. Do not transfer the private key, object files, WDK, Windows binaries
or build tools to the ISO. Inf2Cat warns about names such as app-local
d3d8.dll: these are locally compiled project implementations, not Windows
redistributable binaries, and are not installed by the INF.

## Build the combined Guest Tools ISO on macOS

Use an existing complete signed Vista/7/8/modern driver + agent manifest from
`build-win7-drivers.ps1` (same signing chain for the non-XP packages). The
normal ISO build remains available unchanged when the XP override is absent.
To use a separately signed XP package, explicitly pass the new artifact:

    python3 Source/scripts/build-win7-guest-tools-iso.py \
        --build-manifest /path/to/build-manifest.json \
        --drivers-xp-x86 /path/to/xp-x86 \
        --xp-setup /path/to/setup-xp.exe \
        --xp-full-setup /path/to/setup-full-xp.exe \
        --root-certs /path/to/cert-bundle \
        --output Source/Build/Win7-Drivers/VirtualAeroGlassTools.iso

The ISO builder validates catalog certificate chains and PE architectures,
subsystem versions, imports, exports and required files before packaging. It
stages the separately signed XP catalog's public signer only under
`drivers/xp-x86/xpnpt.cer`, and preserves the original full installer as
`SetupFull.exe`. The new `Setup.exe` routes XP SP3 x86 to the native XP
display-only installer and delegates other Windows versions to SetupFull.
With `--xp-full-setup`, `SetupFull.exe` is the XP native full front end,
combined driver + agent setup, and the original full installer is
`SetupCore.exe`; on Vista+ it is forwarded unchanged. Aero and TLS
assessment options are disabled in the XP front end. AutoRun launches
`SetupFull.exe` on separately signed XP media so the normal install or
update includes the COM2 Guest Agent.
The ISO contains VERSION.txt and SHA256SUMS.txt.

For a local app build, pass the resulting ISO via `build-app --guest-tools-iso`
or set `VIM_GUEST_TOOLS_ISO` to its absolute path. An already bundled old
Guest Tools ISO takes precedence over the default output directory; don't
modify an existing signed application bundle in place.

## Install and verify

New Windows XP SP3 x86 VMs enable Neptune 3D acceleration automatically with no
Test Mode required. Owners of existing Standard VGA XP SP3 VMs can switch to
Neptune 3D (or back to Standard VGA 2D) in **Settings → Graphics**, reboot
Windows, and run Guest Tools **`Setup.exe`**.

Attach the ISO to an XP SP3 x86 guest configured for the VirtIO Neptune GPU,
and use AutoRun or launch the full installer as administrator. On separately
signed XP media, run `SetupFull.exe`; on standard media, run `Setup.exe`.
For unattended installation, pass `/quiet /norestart` to the full installer.
Exit code 3010 means installation succeeded and Windows needs a restart.
The XP installer log is `%TEMP%\VAG-XP-Display.log`. It imports the local
package's test certificate, binds the GPU through SetupAPI and configures the
native display and OpenGL ICD paths. Do not replace Windows system API DLLs.
On Vista or newer the original full Setup is invoked.

Check DirectDraw and Direct3D in DxDiag. Run the native D3D7/8/9 probes and
`d3dlegacyprobe.exe` under `Source/drivers/xp-vbe`. The legacy probe covers
the original Direct3D interface and the DirectX 5/6 COM interfaces. For
OpenGL, run `Source/probes/xp-neptune/gltest.cpp` and OpenGL Extensions Viewer
1.1–1.5.
See [native DirectX validation](../../drivers/xp-vbe/DX-PATH-VALIDATION.md).
These are verified selected paths, not a claim of complete API conformance.
OpenGL 2.x is not supported; Advanced Pixel Shader in 3DMark2001 SE remains
an open application-level issue. The XP native backend targets DXMT/Metal.


## XP automatic window resolution and memory

The native driver has two reserved custom display mode slots, never
replacing the current slot, and a narrow ExtEscape to register requested
modes. Width is rounded down to an 8-pixel VGA alignment and modes remain
bounded by the physical LFB; the configured virtual graphics shared memory
window is reported separately to DxDiag. The companion vagxpdisplay.exe
is installed outside System32 and started at each interactive sign-in via
the VAGXpDisplayAgent Run value. No change to the existing COM2 Guest Agent
or its clipboard/shared-folder services. Only XP SP3 x86 Neptune guests
receive a local COM3 QEMU socket on the new host app. The companion speaks
newline-delimited JSON (query-status/hello, ping/pong, set-display-mode and
display-mode-result with the same id, actual width/height/bpp and fallback).
The host coalesces requests, waits for matching result, applies 1x resolution
rather than scaling, and keeps the nearest supported mode when an oversized
request cannot fit the physical LFB. Old guest packages fall back to the
normal COM2 agent's supported modes until the helper is installed.

### Display refresh

XP Neptune defaults to automatic refresh for newly configured guests. The Mac
uses the active fixed display mode (or stable nominal adaptive-display rate),
24–240 Hz; unknown screens fall back to 60 Hz. An explicit preference is
limited to that physical screen's nominal rate. Existing configurations can
select **Auto** in Graphics settings. The COM3 companion registers the requested
nominal refresh and size with the XPDM driver, then reads the actual Windows
mode back. This is not a physical VBE vblank signal or an FPS limit. Both 60 Hz
actual panel and synthetic 120 Hz guest modes are distinct from a real high-rate
panel test. A matching QEMU runtime advertises host-only live refresh support;
with an older runtime the boot cadence is retained until restart, avoiding an
unsupported XP VirtIO display configuration interrupt.
