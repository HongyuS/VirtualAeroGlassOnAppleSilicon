// SPDX-License-Identifier: MIT
// Native XPDM Direct3D 8 probe: strictly loads %SystemRoot%\System32\d3d8.dll.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d3d8_min.h"

typedef IDirect3D8 *(WINAPI *PFN_Direct3DCreate8)(UINT);

#define D3DVSD_STREAM(s)     (0x20000000u | (DWORD)(s))
#define D3DVSD_REG(r, t)     (0x40000000u | ((DWORD)(t) << 16) | (DWORD)(r))
#define D3DVSD_END()         0xFFFFFFFFu
#define D3DVSDT_FLOAT3       0x02u
#define D3DVSDT_D3DCOLOR     0x04u

struct VAG_DP2_DIAG {
    DWORD opCount[256];
    DWORD unknownCount[256];
    DWORD skippedCount[256];
    DWORD firstBadOp;
    DWORD firstBadOffset;
    DWORD remainingBytes;
    DWORD lastFvf;
    DWORD vertexSize;
    DWORD vertexLength;
    DWORD vertexFlags;
    DWORD vs8Create;
    DWORD vs8Set;
    DWORD vs8Delete;
    DWORD fvfSet;
    DWORD sm1CompileOk;
    DWORD sm1CompileFail;
    DWORD sm1UnhandledOp;
    DWORD legacyDraw;
    DWORD legacyIndexed;
    DWORD legacyImm;
    DWORD lightData;
    DWORD lightEnable;
    DWORD lightDisable;
    DWORD colorKeySrc;
    DWORD colorKeyDst;
    DWORD colorKeyOverride;
    DWORD texMissingFmt;
    DWORD tciGenCount;
    DWORD litNoColorCount;
    DWORD tfBlackCount;
    DWORD stage2Used;
    DWORD multiTexDraw;
    DWORD hasSpecCount;
    DWORD tssTexXformCount;
    DWORD stage0OpMask;
    DWORD stage1OpMask;
    DWORD stage2OpMask;
    DWORD texMissingSurf;
    DWORD s1AddSig;
    DWORD s1AddNoTexCount;
    DWORD s2Sig;
    DWORD tciGenSig0;
    DWORD tciGenSig1;
    DWORD fvfPsDraw;
    DWORD ddBltCalls;
    DWORD ddBltReject;
    DWORD ddBltFlags;
    DWORD ddBltRop;
    DWORD ddBltSrcFp;
    DWORD ddBltDstFp;
    DWORD ddBltSrcPitch;
    DWORD ddBltDstPitch;
    DWORD ddBltSrcCaps;
    DWORD ddBltDstCaps;
    DWORD ddSetCkCalls;
    DWORD litDraws;
    DWORD litWithColor;
    DWORD litLightMask;
    DWORD litLightTypes;
    DWORD litAmbArgb;
    DWORD litMatDiff0;
    DWORD litMatAmb0;
    DWORD litMatEmi0;
    DWORD litLt0Diff0;
    DWORD litLt0DirX;
    DWORD litLt0PosX;
    DWORD ps1Draw;
    DWORD ps1Tok0;
    DWORD ps1Tok1;
    DWORD ps1Tok2;
    DWORD ps1Tok3;
    DWORD ps1TexMask;
    DWORD ps1Fmt0;
    DWORD ps1Fmt1;
    DWORD s0AddCount;
    DWORD s0AddSig;
    DWORD s0AddBlend;
    DWORD s0AddFmt;
    DWORD tci0Hit;
    DWORD tci0Ops;
    DWORD tci0TtfFmt;
    DWORD tci0TexPx0;
    DWORD tci1Hit;
    DWORD tci1Ops;
    DWORD tci1TtfFmt;
    DWORD tci1TexPx0;
    DWORD magHit;
    DWORD magKind;
    DWORD magFmtEnc;
    DWORD magPx0;
    DWORD magOps;
    DWORD magVtxC;
    DWORD magBlend;
    DWORD magFlags;
};

static int dump_dp2(bool reset) {
    HDC dc = GetDC(NULL);
    if (reset) {
        char rst[4] = "RST";
        int ok = ExtEscape(dc, 0x56414710, 3, rst, 0, NULL);
        ReleaseDC(NULL, dc);
        printf("dp2 reset ok=%d\n", ok);
        return ok > 0 ? 0 : 1;
    }
    VAG_DP2_DIAG dg;
    memset(&dg, 0, sizeof(dg));
    int ok = ExtEscape(dc, 0x56414710, 0, NULL, sizeof(dg), (LPSTR)&dg);
    ReleaseDC(NULL, dc);
    if (ok <= 0) { printf("dp2 diag unavailable\n"); return 1; }
    printf("dp2 ops:");
    for (int i = 0; i < 256; ++i) {
        if (dg.opCount[i]) printf(" %d=%lu", i, (unsigned long)dg.opCount[i]);
    }
    printf("\n");
    printf("dp2 unk:");
    for (int i = 0; i < 256; ++i) {
        if (dg.unknownCount[i]) printf(" %d=%lu", i, (unsigned long)dg.unknownCount[i]);
    }
    printf("\n");
    printf("dp2 skp:");
    for (int i = 0; i < 256; ++i) {
        if (dg.skippedCount[i]) printf(" %d=%lu", i, (unsigned long)dg.skippedCount[i]);
    }
    printf("\n");
    printf("badOp=%lu badOff=%lu rem=%lu fvf=0x%lx vSz=%lu vLen=%lu vFl=0x%lx\n",
           (unsigned long)dg.firstBadOp, (unsigned long)dg.firstBadOffset,
           (unsigned long)dg.remainingBytes, (unsigned long)dg.lastFvf,
           (unsigned long)dg.vertexSize, (unsigned long)dg.vertexLength,
           (unsigned long)dg.vertexFlags);
    printf("vs8: c=%lu s=%lu d=%lu fvf=%lu  sm1: ok=%lu fail=%lu unh=%lu  leg: d=%lu i=%lu imm=%lu  lt: data=%lu en=%lu dis=%lu\n",
           (unsigned long)dg.vs8Create, (unsigned long)dg.vs8Set,
           (unsigned long)dg.vs8Delete, (unsigned long)dg.fvfSet,
           (unsigned long)dg.sm1CompileOk, (unsigned long)dg.sm1CompileFail,
           (unsigned long)dg.sm1UnhandledOp,
           (unsigned long)dg.legacyDraw, (unsigned long)dg.legacyIndexed,
           (unsigned long)dg.legacyImm,
           (unsigned long)dg.lightData, (unsigned long)dg.lightEnable,
           (unsigned long)dg.lightDisable);
    printf("dbg: misFmt=%lu misSurf=%lu tciGen=%lu litNoC=%lu tfBlk=%lu stg2=%lu mt=%lu spec=%lu txXf=%lu\n",
           (unsigned long)dg.texMissingFmt, (unsigned long)dg.texMissingSurf,
           (unsigned long)dg.tciGenCount, (unsigned long)dg.litNoColorCount,
           (unsigned long)dg.tfBlackCount, (unsigned long)dg.stage2Used,
           (unsigned long)dg.multiTexDraw, (unsigned long)dg.hasSpecCount,
           (unsigned long)dg.tssTexXformCount);
    printf("opMask: s0=0x%08lx s1=0x%08lx s2=0x%08lx\n",
           (unsigned long)dg.stage0OpMask, (unsigned long)dg.stage1OpMask,
           (unsigned long)dg.stage2OpMask);
    printf("sig: s1Add=0x%08lx(nt=%lu) s2=0x%08lx tci=%08lx/%08lx fvfPs=%lu\n",
           (unsigned long)dg.s1AddSig, (unsigned long)dg.s1AddNoTexCount,
           (unsigned long)dg.s2Sig, (unsigned long)dg.tciGenSig0,
           (unsigned long)dg.tciGenSig1, (unsigned long)dg.fvfPsDraw);
    printf("dd: blt=%lu rej=%lu fl=0x%lx rop=0x%lx sf=0x%lx df=0x%lx sp=%lu dp=%lu sc=0x%lx dc=0x%lx ck=%lu\n",
           (unsigned long)dg.ddBltCalls, (unsigned long)dg.ddBltReject,
           (unsigned long)dg.ddBltFlags, (unsigned long)dg.ddBltRop,
           (unsigned long)dg.ddBltSrcFp, (unsigned long)dg.ddBltDstFp,
           (unsigned long)dg.ddBltSrcPitch, (unsigned long)dg.ddBltDstPitch,
           (unsigned long)dg.ddBltSrcCaps, (unsigned long)dg.ddBltDstCaps,
           (unsigned long)dg.ddSetCkCalls);
    printf("lit: drw=%lu wCol=%lu mask=0x%lx typ=0x%08lx amb=0x%08lx mD=%08lx mA=%08lx mE=%08lx lD=%08lx lDir=%08lx lPos=%08lx\n",
           (unsigned long)dg.litDraws, (unsigned long)dg.litWithColor,
           (unsigned long)dg.litLightMask, (unsigned long)dg.litLightTypes,
           (unsigned long)dg.litAmbArgb, (unsigned long)dg.litMatDiff0,
           (unsigned long)dg.litMatAmb0, (unsigned long)dg.litMatEmi0,
           (unsigned long)dg.litLt0Diff0, (unsigned long)dg.litLt0DirX,
           (unsigned long)dg.litLt0PosX);
    printf("ps1: n=%lu tok=%08lx,%08lx,%08lx,%08lx tm=0x%lx f0=0x%08lx f1=0x%08lx\n",
           (unsigned long)dg.ps1Draw, (unsigned long)dg.ps1Tok0,
           (unsigned long)dg.ps1Tok1, (unsigned long)dg.ps1Tok2,
           (unsigned long)dg.ps1Tok3, (unsigned long)dg.ps1TexMask,
           (unsigned long)dg.ps1Fmt0, (unsigned long)dg.ps1Fmt1);
    printf("s0Add: n=%lu sig=0x%08lx bl=0x%08lx fmt=0x%lx\n",
           (unsigned long)dg.s0AddCount, (unsigned long)dg.s0AddSig,
           (unsigned long)dg.s0AddBlend, (unsigned long)dg.s0AddFmt);
    printf("tci0: n=%lu ops=%08lx tf=%08lx px=%08lx  tci1: n=%lu ops=%08lx tf=%08lx px=%08lx\n",
           (unsigned long)dg.tci0Hit, (unsigned long)dg.tci0Ops,
           (unsigned long)dg.tci0TtfFmt, (unsigned long)dg.tci0TexPx0,
           (unsigned long)dg.tci1Hit, (unsigned long)dg.tci1Ops,
           (unsigned long)dg.tci1TtfFmt, (unsigned long)dg.tci1TexPx0);
    printf("mag: n=%lu k=%lu fe=%08lx px=%08lx op=%08lx vc=%08lx bl=%08lx fvf=%lx\n",
           (unsigned long)dg.magHit, (unsigned long)dg.magKind,
           (unsigned long)dg.magFmtEnc, (unsigned long)dg.magPx0,
           (unsigned long)dg.magOps, (unsigned long)dg.magVtxC,
           (unsigned long)dg.magBlend, (unsigned long)dg.magFlags);
    return 0;
}

static bool read_pixel(IDirect3DDevice8 *dev, D3DFORMAT fmt, UINT w, UINT h, UINT x, UINT y, int *r, int *g, int *b) {
    IDirect3DSurface8 *bb = NULL, *sys = NULL;
    if (FAILED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return false;
    if (FAILED(dev->CreateImageSurface(w, h, fmt, &sys)) || !sys) { bb->Release(); return false; }
    HRESULT hr = dev->CopyRects(bb, NULL, 0, sys, NULL);
    bb->Release();
    if (FAILED(hr)) { sys->Release(); return false; }
    D3DLOCKED_RECT lr;
    if (FAILED(sys->LockRect(&lr, NULL, D3DLOCK_READONLY))) { sys->Release(); return false; }
    const BYTE *row = (const BYTE *)lr.pBits + (size_t)y * lr.Pitch;
    *b = row[x * 4 + 0]; *g = row[x * 4 + 1]; *r = row[x * 4 + 2];
    sys->UnlockRect(); sys->Release();
    return true;
}

static void setup_base(IDirect3DDevice8 *dev, UINT w, UINT h) {
    D3DVIEWPORT8 vp = { 0, 0, w, h, 0.0f, 1.0f };
    dev->SetViewport(&vp);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    D3DMATRIX id; memset(&id, 0, sizeof(id));
    id._11 = id._22 = id._33 = id._44 = 1.0f;
    dev->SetTransform(D3DTS_WORLD, &id);
    dev->SetTransform(D3DTS_VIEW, &id);
    dev->SetTransform(D3DTS_PROJECTION, &id);
    dev->SetTexture(0, NULL);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
}

static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep) {
    DWORD eip = (DWORD)ep->ContextRecord->Eip;
    DWORD esp = (DWORD)ep->ContextRecord->Esp;
    printf("CRASH code=0x%08lx eip=0x%08lx esp=0x%08lx addr=0x%08lx\n",
           (unsigned long)ep->ExceptionRecord->ExceptionCode,
           (unsigned long)eip, (unsigned long)esp,
           (unsigned long)(ep->ExceptionRecord->NumberParameters >= 2 ? ep->ExceptionRecord->ExceptionInformation[1] : 0));
    const DWORD *st = (const DWORD *)esp;
    for (int i = 0; i < 6; ++i) {
        HMODULE m = NULL;
        char name[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)st[i], &m) && m) {
            GetModuleFileNameA(m, name, MAX_PATH);
            printf("  stk[%d]=0x%08lx (%s+0x%lx)\n", i, (unsigned long)st[i], name, (unsigned long)(st[i] - (DWORD)m));
        } else {
            printf("  stk[%d]=0x%08lx\n", i, (unsigned long)st[i]);
        }
    }
    fflush(stdout);
    return EXCEPTION_EXECUTE_HANDLER;
}

int main(int argc, char **argv) {
    SetUnhandledExceptionFilter(crash_filter);
    if (argc == 2 && !strcmp(argv[1], "--dp2")) return dump_dp2(false);
    if (argc == 2 && !strcmp(argv[1], "--reset")) return dump_dp2(true);

    char sysDir[MAX_PATH] = { 0 }, dllPath[MAX_PATH] = { 0 }, loaded[MAX_PATH] = { 0 };
    GetSystemDirectoryA(sysDir, MAX_PATH);
    _snprintf(dllPath, MAX_PATH - 1, "%s\\d3d8.dll", sysDir);
    HMODULE h8 = LoadLibraryA(dllPath);
    if (!h8) { printf("FAIL: load %s err=%lu\n", dllPath, (unsigned long)GetLastError()); return 1; }
    GetModuleFileNameA(h8, loaded, MAX_PATH);
    printf("Loaded d3d8.dll: %s\n", loaded);

    PFN_Direct3DCreate8 create8 = (PFN_Direct3DCreate8)GetProcAddress(h8, "Direct3DCreate8");
    if (!create8) { printf("FAIL: missing Direct3DCreate8\n"); return 1; }
    IDirect3D8 *d3d = create8(D3D8_SDK_VERSION);
    if (!d3d) { printf("FAIL: Direct3DCreate8 NULL\n"); return 1; }

    D3DCAPS8 caps;
    memset(&caps, 0, sizeof(caps));
    HRESULT hrc = d3d->GetDeviceCaps(0, D3DDEVTYPE_HAL, &caps);
    printf("GetDeviceCaps hr=0x%08lx Caps2=0x%08lx DevCaps=0x%08lx VS=0x%08lx PS=0x%08lx MaxConst=%lu MaxTex=%lu\n",
           (unsigned long)hrc, (unsigned long)caps.Caps2, (unsigned long)caps.DevCaps,
           (unsigned long)caps.VertexShaderVersion, (unsigned long)caps.PixelShaderVersion,
           (unsigned long)caps.MaxVertexShaderConst, (unsigned long)caps.MaxSimultaneousTextures);
    if (FAILED(hrc)) return 2;

    WNDCLASSA wc; memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "VagD3D8Probe";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("VagD3D8Probe", "d3d8probe", WS_POPUP, 0, 0, 64, 64, NULL, NULL, wc.hInstance, NULL);
    D3DPRESENT_PARAMETERS8 pp; memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth = 64; pp.BackBufferHeight = 64; pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1; pp.SwapEffect = D3DSWAPEFFECT_COPY; pp.hDeviceWindow = hwnd; pp.Windowed = TRUE;

    IDirect3DDevice8 *dev = NULL;
    HRESULT hrd = d3d->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    printf("CreateDevice(HWVP) hr=0x%08lx\n", (unsigned long)hrd);
    if (FAILED(hrd) || !dev) {
        hrd = d3d->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev);
        printf("CreateDevice(SWVP) hr=0x%08lx\n", (unsigned long)hrd);
        if (FAILED(hrd) || !dev) return 3;
    }

    int passed = 0, total = 5, r = 0, g = 0, b = 0;

    /* Test 1: XYZRHW + FF 3D T&L */
    printf("[1] setup_base\n"); fflush(stdout);
    setup_base(dev, 64, 64);
    printf("[1] clear\n"); fflush(stdout);
    dev->Clear(0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(32, 16, 48), 1.0f, 0);
    printf("[1] begin\n"); fflush(stdout);
    dev->BeginScene();
    struct V2D { float x, y, z, rhw; D3DCOLOR c; };
    V2D q2d[4] = {
        { 7.5f, 7.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        { 23.5f, 7.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        { 7.5f, 23.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        { 23.5f, 23.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
    };
    printf("[1] draw2d\n"); fflush(stdout);
    dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q2d, sizeof(V2D));
    struct V3D { float x, y, z; D3DCOLOR c; };
    V3D q3d[4] = {
        { 0.25f, 0.5f, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
        { 0.75f, 0.5f, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
        { 0.25f, 0.0f, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
        { 0.75f, 0.0f, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
    };
    printf("[1] draw3d\n"); fflush(stdout);
    dev->SetVertexShader(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q3d, sizeof(V3D));
    printf("[1] end\n"); fflush(stdout);
    dev->EndScene();
    printf("[1] read\n"); fflush(stdout);
    int r2 = 0, g2 = 0, b2 = 0;
    bool ok1 = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 15, 15, &r, &g, &b) && (r < 20 && g > 220 && b < 20) &&
               read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 48, 24, &r2, &g2, &b2) && (r2 < 20 && g2 > 220 && b2 > 220);
    printf("Test1(DX8-XYZRHW+TL): 2d=(%d,%d,%d) 3d=(%d,%d,%d) %s\n", r, g, b, r2, g2, b2, ok1 ? "PASS" : "FAIL");
    passed += ok1 ? 1 : 0;

    /* Test 2: MANAGED texture + TSS MODULATE */
    bool ok2 = false;
    IDirect3DTexture8 *tex = NULL;
    if (SUCCEEDED(dev->CreateTexture(2, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) && tex) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(tex->LockRect(0, &lr, NULL, 0))) {
            for (int y = 0; y < 2; ++y) {
                DWORD *row = (DWORD *)((BYTE *)lr.pBits + y * lr.Pitch);
                row[0] = row[1] = D3DCOLOR_ARGB(255, 255, 128, 0);
            }
            tex->UnlockRect(0);
        }
        setup_base(dev, 64, 64);
        dev->SetTexture(0, tex);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)17, D3DTEXF_POINT);
        dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)16, D3DTEXF_POINT);
        struct V2T { float x, y, z, rhw; D3DCOLOR c; float u, v; };
        V2T qt[4] = {
            { 0, 0, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 0, 0 },
            { 64, 0, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 1, 0 },
            { 0, 64, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 0, 1 },
            { 64, 64, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 1, 1 },
        };
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
        dev->BeginScene();
        dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qt, sizeof(V2T));
        dev->EndScene();
        ok2 = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 32, 32, &r, &g, &b) &&
              (r >= 115 && r <= 140 && g >= 115 && g <= 140 && b < 15);
        printf("Test2(DX8-TSS-Modulate): rgb=(%d,%d,%d) %s\n", r, g, b, ok2 ? "PASS" : "FAIL");
        dev->SetTexture(0, NULL);
        tex->Release();
    }
    passed += ok2 ? 1 : 0;

    /* Test 3: StateBlock + TFACTOR */
    bool ok3 = false;
    DWORD sb = 0;
    setup_base(dev, 64, 64);
    dev->BeginStateBlock();
    dev->SetRenderState(D3DRS_TEXTUREFACTOR, D3DCOLOR_XRGB(64, 192, 255));
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
    if (SUCCEEDED(dev->EndStateBlock(&sb)) && sb) {
        dev->SetRenderState(D3DRS_TEXTUREFACTOR, D3DCOLOR_XRGB(0, 0, 0));
        dev->ApplyStateBlock(sb);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
        dev->BeginScene();
        V2D qf[4] = {
            { 0, 0, 0.5f, 1.0f, 0 }, { 64, 0, 0.5f, 1.0f, 0 },
            { 0, 64, 0.5f, 1.0f, 0 }, { 64, 64, 0.5f, 1.0f, 0 },
        };
        dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qf, sizeof(V2D));
        dev->EndScene();
        ok3 = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 32, 32, &r, &g, &b) &&
              (r >= 55 && r <= 75 && g >= 180 && g <= 205 && b >= 245);
        dev->DeleteStateBlock(sb);
        printf("Test3(DX8-StateBlock+TFACTOR): rgb=(%d,%d,%d) %s\n", r, g, b, ok3 ? "PASS" : "FAIL");
    } else {
        printf("Test3(DX8-StateBlock+TFACTOR): EndStateBlock FAIL\n");
    }
    passed += ok3 ? 1 : 0;

    /* Test 4: D3D8 D3DVSD_* + vs_1_1 (no dcl_*) + ps_1_1 */
    bool ok4 = false, ok5 = false;
    {
        static const DWORD decl[] = {
            D3DVSD_STREAM(0),
            D3DVSD_REG(0, D3DVSDT_FLOAT3),
            D3DVSD_REG(5, D3DVSDT_D3DCOLOR),
            D3DVSD_END()
        };
        static const DWORD vs11[] = {
            0xFFFE0101u,
            0x00000001u, 0xC00F0000u, 0x90E40000u,
            0x00000001u, 0xD00F0000u, 0x90E40005u,
            0x0000FFFFu
        };
        static const DWORD ps11[] = {
            0xFFFF0101u,
            0x00000001u, 0x800F0000u, 0x90E40000u,
            0x0000FFFFu
        };
        DWORD hVS = 0, hPS = 0;
        HRESULT hvs = dev->CreateVertexShader(decl, vs11, &hVS, 0);
        HRESULT hps = dev->CreatePixelShader(ps11, &hPS);
        if (SUCCEEDED(hvs) && SUCCEEDED(hps)) {
            V3D qvs[4] = {
                { -1, 1, 0.5f, D3DCOLOR_XRGB(255, 0, 128) },
                {  1, 1, 0.5f, D3DCOLOR_XRGB(255, 0, 128) },
                { -1,-1, 0.5f, D3DCOLOR_XRGB(255, 0, 128) },
                {  1,-1, 0.5f, D3DCOLOR_XRGB(255, 0, 128) },
            };
            dev->SetVertexShader(hVS);
            dev->SetPixelShader(hPS);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
            dev->BeginScene();
            dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qvs, sizeof(V3D));
            dev->EndScene();
            ok4 = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 32, 32, &r, &g, &b) &&
                  (r > 240 && g < 15 && b >= 115 && b <= 140);
            printf("Test4(DX8-VSD+VS1.1+PS1.1): hVS=0x%lx rgb=(%d,%d,%d) %s\n", (unsigned long)hVS, r, g, b, ok4 ? "PASS" : "FAIL");

            /* Test 5: VS1.1 -> FVF -> VS1.1 cross-batch switch */
            setup_base(dev, 64, 64);
            dev->SetPixelShader(0);
            dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
            dev->BeginScene();
            V2D qsw[4] = {
                { 0, 0, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 200, 50) },
                { 64, 0, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 200, 50) },
                { 0, 64, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 200, 50) },
                { 64, 64, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 200, 50) },
            };
            dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qsw, sizeof(V2D));
            dev->EndScene();
            int rf = 0, gf = 0, bf = 0;
            bool fOk = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 32, 32, &rf, &gf, &bf) &&
                       (rf < 20 && gf > 180 && bf >= 35 && bf <= 65);
            dev->SetVertexShader(hVS);
            dev->SetPixelShader(hPS);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
            dev->BeginScene();
            dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qvs, sizeof(V3D));
            dev->EndScene();
            int rv = 0, gv = 0, bv = 0;
            bool vOk = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 32, 32, &rv, &gv, &bv) &&
                       (rv > 240 && gv < 15 && bv >= 115 && bv <= 140);
            ok5 = fOk && vOk;
            printf("Test5(DX8-VS->FVF->VS): fvf=(%d,%d,%d) vs=(%d,%d,%d) %s\n", rf, gf, bf, rv, gv, bv, ok5 ? "PASS" : "FAIL");
            dev->SetPixelShader(0);
            dev->DeletePixelShader(hPS);
            dev->DeleteVertexShader(hVS);
        } else {
            printf("Test4(DX8-VSD+VS1.1+PS1.1): create FAIL hvs=0x%08lx hps=0x%08lx\n",
                   (unsigned long)hvs, (unsigned long)hps);
            if (SUCCEEDED(hvs)) dev->DeleteVertexShader(hVS);
            if (SUCCEEDED(hps)) dev->DeletePixelShader(hPS);
        }
    }
    passed += ok4 ? 1 : 0;
    passed += ok5 ? 1 : 0;

    printf("SUMMARY8: %d/%d PASS\n", passed, total);
    dump_dp2(false);
    dev->Release();
    d3d->Release();
    DestroyWindow(hwnd);
    FreeLibrary(h8);
    return (passed == total) ? 0 : 1;
}
