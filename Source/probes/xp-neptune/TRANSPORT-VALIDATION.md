# XP Neptune session and IOCTL validation

Each open of the public XP transport now owns one independent context and
blob table via its file object. Mapping IOCTLs are restricted to the opening
process. Allocation of aperture offsets and transport commands remain
serialized on the device, including native XPDM contexts. Cleanup removes only
the closing file's resources. The control-device owner is detached under the
same endpoint lock used by dispatch, before the filter is deleted; old file
handles do not keep using a removed adapter.

The display miniport wraps the device-control dispatch that VideoPort
installed, and rejects user-originating requests for the private Neptune,
cursor, and display-sync commands before their origin is lost in a video
request packet. The normal VideoPort handler still receives all other device
controls. The kernel Neptune endpoint separately requires a kernel IRP and
checks live native context ownership and request lengths.

A matching XP VIM host negotiates the ability to detach a fullscreen scanout
and restore the VGA surface without resetting the transport.
On older hosts, fullscreen scanout remains exclusive while active: the driver
only grants it with no other live contexts, falls back to readback if other
contexts are already live, and retains the previous reset-on-close behavior
for that solitary scanout. Windowed OpenGL coexistence does not require the new
host capability.

## Test on XP SP3 x86

1. Build `build-glcoexist.cmd` and `../../drivers/xp-vbe/build-d3d9eventprobe.cmd`
   into an empty directory on the guest, without app-local GL or Direct3D DLLs.
2. Run `glcoexist.exe C:\path\to\d3d9eventprobe.exe`. Both WGL processes must
   load the installed System32 ICD, produce exact alternating pixels while
   the native D3D9 probe passes, and keep rendering after closing the first
   WGL process. Run twice to check cleanup and reopening.
3. Verify native D3D9, cursor and adaptive display on the matching build.
   Confirm a user-originating private miniport request is rejected before
   dispatch; use only a read-only ping on a test guest, if its display
   device can be opened from the test process. Do not run debug writes.
4. Verify fullscreen OpenGL on the matching host while a second windowed
   OpenGL process is active. On fullscreen exit, the desktop must reappear
   and the other process must continue rendering. On the old host, expect
   readback while both contexts are live.
5. Reboot the guest after exercising both paths. Check startup, installer
   update, normal shutdown and reboot, and 128 MiB DxDiag reporting.
