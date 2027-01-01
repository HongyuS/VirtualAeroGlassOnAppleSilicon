# XPDM windowed Present and CPU scanout synchronization

Windows XP's GDI layered-window repaint and windowed Direct3D Present are
not an atomic desktop composition transaction. A host that samples the
CPU primary while the old menu is cleared but before GDI restores it can
publish a complete but transient menu-less frame. This is separate from
native D3D9 EVENT completion, FVF decoding and BAR4 readback performance.

The optional XPS1 extension is advertised on the XP-only QEMU extended
VGA register block (BAR2, +0x608 capability and +0x60c notification).
The miniport accepts the versioned capability before the display driver
registers GDI screen-write hooks. Primary D3D presentation copies and
GDI CopyBits, BitBlt and AlphaBlend signal begin/end via a private
miniport IOCTL. A mode teardown resets host state. These are notifications,
not guest sleep, GPU fences, or an API that indicates global desktop
composition completion.

Only the VIM CPU framebuffer publisher consumes the hints. The host
coalesces a short write burst, checks the generation before publishing its
immutable frame, and considers GDI-before-Present ordering before deciding
that the burst has settled. The 4 ms quiet interval is based on observed
guest redraw timing; the deadline permits at most one additional nominal
sample interval relative to the previous CPU frame. The independent
cursor path and accelerated scanout are not held. Guest operations are
counted by class, and an unmatched active writer may time out after 50 ms
and fail open while quarantining outstanding operations. Their counts
are retained, and gating resumes only after both operation classes drain.
Lost ends or a depth overflow remain fail-open until mode reset. Normal
host scheduling stalls with no active writer do not trip this watchdog.

This is a bounded scanout coalescing mitigation, not a guarantee of
atomic XP desktop composition or of physical refresh rate. It does not
detect menus by pixel contents, special-case browsers, change the guest
GPU event query contract, or disable hardware composition. A host or
guest without XPS1 continues using the previous path. Set
`VIM_XP_WRITE_SYNC=0` in the host environment before launching a VM to
disable capability negotiation for diagnostics.

## Native XP acceptance run (M1 Air, signed 0x11452 / 0.6.0.10)

Matched guest and packaged Release runtime, default ANGLE hardware path:
36 successful menu opens (18 at 60 Hz and 18 at simulated 120 Hz),
including the offline Maqa Blog snapshot and new-tab page, 0 disappearing
menu frames in 5,368 actual VIM shared-frame publications. Hover and
intentional close remained visible. 120 Hz is simulated publisher cadence
on a 60 Hz physical panel. Three active-write timeouts during cold site
loading all drained and recovered; no timeout occurred during the menu
stress. A host/receiver scheduling stall also occurred independently of
active sync during one 120 Hz series. This does not establish atomic
composition under all guest workloads.

Mixed pairs: old 0.6.0.9 guest/new runtime reproduce 6/6 opens affected
(13/578 frames), and new 0.6.0.10 guest/old BAR4 runtime reproduce 6/6
(11/577 frames); neither negotiates XPS1. Both start and display normally.
The matched pair and old-runtime/new-guest pair passed native D3D9 EVENT,
surface upload and clipped Present, DirectDraw 7/7, D3D legacy, D3D7/8,
SM2 immediate/fullscreen flip/bump, and OpenGL 10/10 tests.
