# Third-Party Software Notices and Licenses

Virtual Aero Glass (`Virtual Aero Glass.app`, `vag-agent.exe`, `Setup.exe`, and host tooling) is licensed under the **MIT License** (see [LICENSE](LICENSE)). The application packages and interoperates with the following open-source projects, each governed by its respective license:

---

## WinFsp (Windows File System Proxy)

> **WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos**  
> Source & releases: <https://github.com/winfsp/winfsp>

- **License**: GNU General Public License v3.0 with the [WinFsp FLOSS License Exception](https://github.com/winfsp/winfsp/blob/master/License.txt)
- **Usage & Compliance**:
  - `VirtualAeroGlassTools.iso` redistributes the **unmodified official signed WinFsp v2.2 MSI** (`winfsp-2.2.26323.msi`), verified by pinned SHA-256 at build time.
  - Guest `virtiofs.exe` (BSD-3-Clause, OSI-approved) dynamically links against `winfsp-x64.dll` / `winfsp-x86.dll` under the WinFsp FLOSS License Exception.
  - Distributed release artifacts (`VirtualAeroGlass.dmg`, `VirtualAeroGlass.zip`, and `VirtualAeroGlassTools.iso`) strictly contain **no** proprietary Microsoft `.msu` or `.cab` update binaries.

---

## virtio-win (`kvm-guest-drivers-windows`)

- **Source**: <https://github.com/virtio-win/kvm-guest-drivers-windows>
- **License**: BSD-3-Clause
- **Usage**: Windows guest VirtIO-FS kernel driver (`viofs.sys`) and resident service (`virtiofs.exe`) built from pinned upstream source with Virtual Aero Glass patches (`Source/vendor/patches/kvm-guest-drivers-viofs-win7.patch`), plus WDDM graphics (`viogpu3d.sys`).

---

## QEMU

- **Source**: <https://gitlab.com/qemu-project/qemu>
- **License**: GNU General Public License v2.0 (or later)
- **Usage**: Vendored out-of-process emulator (`qemu-system-x86_64`, `qemu-img`) including the in-process macOS `virtio-fs-pci` device (`Source/vendor/qemu/hw/virtio/virtio-fs*.{c,h}`). Communicates with the MIT-licensed macOS host app solely over QMP and Unix domain sockets.

---

## DXMT Neptune

- **Source**: <https://github.com/HongyuS/dxmt> (fork of [3Shain/dxmt](https://github.com/3Shain/dxmt) and [utmapp/dxmt](https://github.com/utmapp/dxmt))
- **License**: GNU Lesser General Public License v2.1 (or later)
- **Usage**: Native Apple Silicon Metal 3.x D3D11/DXGI graphics backend (`libdxmt-native.dylib`).

---

## virglrenderer, Mesa Triton, libepoxy, ANGLE

- **virglrenderer**: <https://gitlab.freedesktop.org/virgl/virglrenderer> (MIT)
- **Mesa**: <https://gitlab.freedesktop.org/mesa/mesa> (MIT)
- **libepoxy**: <https://github.com/anholt/libepoxy> (MIT)
- **ANGLE**: <https://chromium.googlesource.com/angle/angle> (BSD-3-Clause)

---

## YY-Thunks

- **Source**: <https://github.com/Chuyu-Team/YY-Thunks>
- **License**: MIT
- **Usage**: Windows 7 SP1 ABI compatibility thunks for statically linked guest user-mode binaries.

---

## Proprietary Third-Party Software Non-Redistribution Boundaries

1. **Microsoft Windows Updates (`.msu`/`.cab`)**: Virtual Aero Glass **never** commits, bundles, or redistributes Microsoft Windows update packages. `Source/support/windows-updates-catalog.json` stores public catalog metadata only; users' Macs download verified `.msu` files directly from official Microsoft Update Catalog HTTPS servers into their local `UpdatesCache/` for local VM setup.
2. **Apple D3DMetal**: Apple's `D3DMetal.framework` is proprietary Apple software and is never committed, bundled, or automatically downloaded. Built-in open-source DXMT Neptune is always the default.
