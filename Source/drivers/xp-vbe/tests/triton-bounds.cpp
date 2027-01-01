/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <windows.h>
#include "tritonDDI9.h"
#include "npt_workaround.h"

uint32_t npt_host_workaround_flags(void) { return 0; }
void xpd3d9_tr9_log(const char *, ...) {}

static unsigned failures;
static void check(bool ok, const char *name)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

static bool translate(const UINT *tokens, UINT bytes)
{
    TRITON_SHADER9 sh;
    SIZE_T size = 0;
    void *out = NULL;
    ZeroMemory(&sh, sizeof(sh));
    if (tr9_shader_parse(&sh, tokens, bytes))
        out = tr9_compile_shader_dxbc_parsed(&sh, NULL, NULL, &size, NULL);
    tr9_shader_free(&sh);
    bool ok = out != NULL && size != 0;
    if (out) HeapFree(GetProcessHeap(), 0, out);
    return ok;
}

static bool sigChange(const UINT *tokens, SIZE_T bytes)
{
    unsigned char comp[32] = {2};
    SIZE_T size = 0;
    void *out = tritonReconcileVsInputSig(tokens, bytes, comp, &size);
    bool ok = out != NULL && size == bytes;
    if (out) HeapFree(GetProcessHeap(), 0, out);
    return ok;
}

int main()
{
    const UINT good[] = {0xFFFF0200, 0x02000001, 0x800F0800, 0xA0E40000, 0x0000FFFF};
    const UINT shortOp[] = {0xFFFF0200, 0x01000001, 0x800F0800, 0x0000FFFF};
    const UINT shortRelative[] = {0xFFFF0200, 0x02000001, 0x800F0800, 0xA0E42000, 0x0000FFFF};
    const UINT shortPredicated[] = {0xFFFF0200, 0x12000001, 0x800F0800, 0xA0E40000, 0x0000FFFF};
    // A minimal container with one ordinary ISGN input element and name.
    const UINT sig[] = {0x43425844, 0, 0, 0, 0, 1, 80, 1, 36,
                        0x4E475349, 36, 1, 8, 32, 0, 0, 3, 0, 15, 0x00003050};
    UINT bad[sizeof(sig) / sizeof(sig[0])];

    check(translate(good, sizeof(good)), "valid PS2 MOV");
    check(!translate(good, sizeof(good) - 4), "missing END");
    check(!translate(good, sizeof(good) - 8), "truncated instruction");
    check(!translate(shortOp, sizeof(shortOp)), "missing source operand");
    check(!translate(shortRelative, sizeof(shortRelative)), "missing relative operand");
    check(!translate(shortPredicated, sizeof(shortPredicated)), "missing predicated operand");
    check(sigChange(sig, sizeof(sig)), "valid ISGN input retype");
    check(!sigChange(sig, sizeof(sig) - 4), "truncated container payload");
    CopyMemory(bad, sig, sizeof(sig)); bad[7] = 0xffffffff;
    check(!sigChange(bad, sizeof(bad)), "invalid chunk count");
    CopyMemory(bad, sig, sizeof(sig)); bad[8] = sizeof(sig);
    check(!sigChange(bad, sizeof(bad)), "empty chunk location");
    CopyMemory(bad, sig, sizeof(sig)); bad[10] = 8;
    check(!sigChange(bad, sizeof(bad)), "entry extends beyond its chunk");
    CopyMemory(bad, sig, sizeof(sig)); bad[11] = 2;
    check(!sigChange(bad, sizeof(bad)), "oversized element count");
    return failures ? 1 : 0;
}
