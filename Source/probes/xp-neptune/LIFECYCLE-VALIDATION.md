# XPDM lifecycle validation (guest XP SP3 x86)

Use an isolated copy-on-write guest. Install the matched host/guest package,
restart, verify the adapter and system DLL versions, and build probes with WDK
7.1 in a clean directory **without** app-local replacement D3D/GL libraries.

## Required benign tests

- Build `build-lifecycleprobe.cmd`, run `lifecycleprobe.exe`. The program creates
  two processes, each owning two HAL D3D9 devices on separate threads. Each
  device repeatedly creates, draws a colored triangle using DrawPrimitiveUP,
  samples exact inside/outside pixels, presents, resets to a different
  backbuffer width, and destroys. Default: 4 cycles x 4 devices x 4 readbacks
  = 64 checks. Run several repeats; a device failure, timeout, software device,
  wrong pixel, or hang is a failed run. More cycles (1–50) can be requested.
- Build `build-glcoexist.cmd` and run
  `glcoexist.exe C:\path\to\lifecycleprobe.exe`. Both system OpenGL ICD workers
  must stay live while all four native devices perform their lifecycle tests;
  the second ICD worker must continue after the first exits independently.
  Existing EVENT probe may be used separately with glcoexist.
- Run the existing native DirectDraw 2D flip tests and D3D7/8/9 native pixel
  probes. Run 3DMark06 loading art/SM2 fullscreen and windowed tests (private
  managed mip shadows must preserve the art), and repeat create/close cycles.
- While the clean guest has two independent windowed graphics applications,
  test a permitted resolution/mode transition and recover both apps using
  their normal loss/reset path. In a lab build, additionally test switching
  to and from the secure desktop, where DirectDraw cleanup can occur in a
  different process. No synthetic privileged calls or malformed IRPs.
- In an explicitly lab-only display build run
  `lifecycleprobe.exe --lab-diag` before and after. Three counters (unexpected
  owner reentry, runtime-parser interleaving, nested PDEV rundown) must remain
  zero for ordinary runs. A nonzero count requires investigation rather than
  suppressing it. A release build must deny the diagnostic; use the existing
  escape-availability probe.

## Scope and lock-order review

Owner scopes are bounded stripes keyed from the current process identity, so
unrelated owners usually use separate gates. Collisions serialize rather than
expose other owners' objects. The registry semaphore is acquired only to search,
reserve, publish, retire, release slots, or account bytes; it is never held
while waiting to enter an owner scope, dispatching host transport, or calling
the runtime's unknown-op parser. No thread may acquire two owner scopes. The
unknown-op parser drops the scope, then checks the owner epoch and context
cookie after reacquisition before more parsing; interleaving causes failure,
not continuation on potentially retired pointers.

Microsoft documents D3dDestroyDDLocal as releasing the DD local pointer only
after the callback returns and DrvDisableDirectDraw as last-client rundown.
The latter takes one owner scope at a time. A reentrant teardown inside an
active callback violates this contract and is rejected defensively, but such
a case must not be treated as a verified successful teardown. Confirm the
normal and mode-switch behavior in the guest.

Surface-bound EngAllocPrivateUserMem/EngFreePrivateUserMem are the documented
way to free driver scratch memory when a secure-desktop or mode transition
causes cleanup on another process. See:
- https://learn.microsoft.com/en-us/windows/win32/api/winddi/nf-winddi-engallocprivateusermem
- https://learn.microsoft.com/en-us/windows/win32/api/ddrawint/nc-ddrawint-pdd_destroyddlocal
- https://learn.microsoft.com/en-us/windows/win32/api/winddi/nf-winddi-drvdisabledirectdraw

These gates protect driver-owned slot lifetimes, not arbitrary user VA mappings.
Normal DD runtime-owned surface and buffer access must still follow its DDI
lifetime guarantees; application-visible surface backing is distinct from
private, budgeted kernel mip shadows. A stress pass does not prove resistance
to every adversarial user mapping change or undocumented reentry pattern.

## Owner-registry performance A/B (lab-only)

The common hash topology is split by the existing 32 owner stripes; slot
publish/remove remains locked. DP2 lookups are eligible for a direct hash
read only when the exact owner scope is held, checked by the engine semaphore
API and the scope's owner identity. The normal owner/local/handle checks and
downstream generation checks remain in place. A missing scope or disabled
fast path uses the locked lookup. Foreign teardown has no fast-path lease.

With the same lab binary and same scene, run `sm2probe --opt 3ff` (locked
lookups) versus `sm2probe --opt 7ff` (owner-scoped lookups); verify the output
flag values. Reboot/fresh scene as needed, and repeat the exact same benchmark
settings without enabling timing first. Record GT1/GT2, not aggregate scores
across changed shader correctness. Independently run instrumented samples
using `sm2probe --perf-reset` (enables existing timing). Capture
`lifecycleprobe.exe --lab-diag` before and after each quiescent run; subtract
the profile counters (scope entries, scope wait ticks, owner lookups,
fast lookups, lookup ticks, guarded user copy calls/bytes/ticks). Tick
frequency is the guest performance counter frequency. These timestamps
perturb the hot path, so do not compare absolute FPS against uninstrumented
runs. Never package the lab display DLL. A release build must reject both
the lab flag setter and diagnostic. Use the normal native lifecycle, mixed
ICD, 2D flip and rendering regressions before accepting a performance change.

Host topology regression (no Windows guest; not a substitute for WDK/live
tests): `cc -O2 -Wall -Wextra -Werror -pthread Source/drivers/xp-vbe/tests/registry-hash.c -o /tmp/vag-registry-hash && /tmp/vag-registry-hash`.
Eight owners contend in pairs for four stripes; all have the same local and
colliding handles, with 64,000 globally recycled slot generations. Verify
each lookup finds only its own active generation and all buckets drain.
