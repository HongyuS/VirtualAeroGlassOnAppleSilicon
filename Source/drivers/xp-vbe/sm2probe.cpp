/* SPDX-License-Identifier: MIT
 * Self-contained native XP D3D9 SM2.0 + HWVP + VB/Cube probe.
 * Builds with WDK 7.1 only (no DXSDK needed); loads system d3d9.dll dynamically.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef DIRECT3D_VERSION
#define DIRECT3D_VERSION 0x0900
#endif

#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT SDKVersion);

/* Pre-assembled minimal vs_2_0:
 *   vs_2_0
 *   dcl_position v0
 *   dcl_color v1
 *   mov oPos, v0
 *   mov oD0, v1
 *   end
 */
static const DWORD kVs20[] = {
    0xFFFE0200u, /* vs_2_0 */
    0x0200001Fu, 0x80000000u, 0x900F0000u, /* dcl_position v0 */
    0x0200001Fu, 0x8000000Au, 0x900F0001u, /* dcl_color v1 */
    0x02000001u, 0xC00F0000u, 0x90E40000u, /* mov oPos, v0 */
    0x02000001u, 0xD00F0000u, 0x90E40001u, /* mov oD0, v1 */
    0x0000FFFFu  /* end */
};

/* Pre-assembled minimal ps_2_0:
 *   ps_2_0
 *   dcl v0
 *   mov oC0, v0
 *   end
 */
static const DWORD kPs20[] = {
    0xFFFF0200u, /* ps_2_0 */
    0x0200001Fu, 0x80000000u, 0x900F0000u, /* dcl v0 */
    0x02000001u, 0x800F0800u, 0x90E40000u, /* mov oC0, v0 */
    0x0000FFFFu  /* end */
};

struct VtxRhw { float x, y, z, rhw; DWORD color; };
struct VtxClip { float x, y, z, w; DWORD color; };

static bool sample_bb(IDirect3DDevice9 *dev, int x, int y, int *r, int *g, int *b)
{
    *r = *g = *b = -1;
    IDirect3DSurface9 *bb = NULL;
    HRESULT hr = dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (FAILED(hr) || !bb) {
        printf("  GetBackBuffer hr=0x%08lx\n", (unsigned long)hr);
        return false;
    }
    D3DLOCKED_RECT lr;
    memset(&lr, 0, sizeof(lr));
    hr = bb->LockRect(&lr, NULL, D3DLOCK_READONLY);
    if (FAILED(hr) || !lr.pBits) {
        printf("  LockRect hr=0x%08lx\n", (unsigned long)hr);
        bb->Release();
        return false;
    }
    const unsigned char *p = (const unsigned char *)lr.pBits + y * lr.Pitch + x * 4;
    *b = p[0]; *g = p[1]; *r = p[2];
    bb->UnlockRect();
    bb->Release();
    return true;
}


static bool sampleBumpPs1(IDirect3DDevice9 *dev)
{
    // ps_1_1: tex t0; texbem(l) t1,t0; mov r0,t1
    DWORD code[] = {0xffff0101u, 0x42u, 0xb00f0000u,
                    0x43u, 0xb00f0001u, 0xb0e40000u,
                    0x01u, 0x800f0000u, 0xb0e40001u, 0xffffu};
    const DWORD colors[4] = {0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu};
    struct V { float x,y,z,rhw,u0,v0,u1,v1; };
    const V quad[4] = {
        {0,0,0.5f,1,0.25f,0.25f,0.25f,0.25f}, {320,0,0.5f,1,0.25f,0.25f,0.25f,0.25f},
        {0,240,0.5f,1,0.25f,0.25f,0.25f,0.25f}, {320,240,0.5f,1,0.25f,0.25f,0.25f,0.25f}
    };
    IDirect3DPixelShader9 *ps[2] = {};
    IDirect3DTexture9 *normal = NULL, *env = NULL;
    D3DLOCKED_RECT lr = {};
    HRESULT hr = dev->CreatePixelShader(code, &ps[0]);
    code[3] = 0x44u;
    if (SUCCEEDED(hr)) hr = dev->CreatePixelShader(code, &ps[1]);
    printf("TEXBEM(L) CreatePixelShader hr=%08lx\n", hr);
    if (SUCCEEDED(hr)) hr = dev->CreateTexture(4, 4, 1, D3DUSAGE_DYNAMIC,
                                                D3DFMT_V8U8, D3DPOOL_DEFAULT, &normal, NULL);
    printf("V8U8 CreateTexture hr=%08lx\n", hr);
    if (SUCCEEDED(hr)) hr = normal->LockRect(0, &lr, NULL, 0);
    if (SUCCEEDED(hr)) {
        for (int y=0; y<4; ++y)
            for (int x=0; x<4; ++x)
                ((WORD *)((BYTE *)lr.pBits + y * lr.Pitch))[x] = 0xc040; // U=+64, V=-64
        hr = normal->UnlockRect(0);
    }
    if (SUCCEEDED(hr)) hr = dev->CreateTexture(4, 4, 1, D3DUSAGE_DYNAMIC,
                                                D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &env, NULL);
    if (SUCCEEDED(hr)) hr = env->LockRect(0, &lr, NULL, 0);
    if (SUCCEEDED(hr)) {
        for (int y=0; y<4; ++y)
            for (int x=0; x<4; ++x)
                ((DWORD *)((BYTE *)lr.pBits + y * lr.Pitch))[x] = colors[y/2*2+x/2];
        hr = env->UnlockRect(0);
    }
    if (SUCCEEDED(hr)) hr = dev->SetVertexShader(NULL);
    if (SUCCEEDED(hr)) hr = dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX2);
    if (SUCCEEDED(hr)) hr = dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    if (SUCCEEDED(hr)) hr = dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    if (SUCCEEDED(hr)) hr = dev->SetTexture(0, normal);
    if (SUCCEEDED(hr)) hr = dev->SetTexture(1, env);
    for (DWORD i=0; SUCCEEDED(hr) && i<2; ++i) {
        hr = dev->SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        if (SUCCEEDED(hr)) hr = dev->SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        if (SUCCEEDED(hr)) hr = dev->SetSamplerState(i, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        if (SUCCEEDED(hr)) hr = dev->SetSamplerState(i, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    }
    bool all = SUCCEEDED(hr);
    const int expected[4][3] = {{255,0,0},{0,255,0},{0,0,255},{0,0,128}};
    for (int n=0; SUCCEEDED(hr) && n<4; ++n) {
        hr = dev->SetPixelShader(ps[n==3 ? 1 : 0]);
        if (SUCCEEDED(hr)) hr = dev->SetTextureStageState(1, D3DTSS_BUMPENVMAT00, 0);
        if (SUCCEEDED(hr)) hr = dev->SetTextureStageState(1, D3DTSS_BUMPENVMAT10, n==1 ? 0xbf800000u : 0u);
        if (SUCCEEDED(hr)) hr = dev->SetTextureStageState(1, D3DTSS_BUMPENVMAT01, n>=2 ? 0x3f800000u : 0u);
        if (SUCCEEDED(hr)) hr = dev->SetTextureStageState(1, D3DTSS_BUMPENVMAT11, 0);
        if (SUCCEEDED(hr)) hr = dev->SetTextureStageState(1, D3DTSS_BUMPENVLSCALE, 0);
        if (SUCCEEDED(hr)) hr = dev->SetTextureStageState(1, D3DTSS_BUMPENVLOFFSET, 0x3f000000u);
        if (SUCCEEDED(hr)) hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff101010u, 1.0f, 0);
        if (SUCCEEDED(hr)) hr = dev->BeginScene();
        if (SUCCEEDED(hr)) {
            hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(V));
            HRESULT end = dev->EndScene();
            if (SUCCEEDED(hr)) hr = end;
        }
        int r=-1,g=-1,b=-1;
        const bool ok = SUCCEEDED(hr) && sample_bb(dev,160,120,&r,&g,&b)
                     && abs(r-expected[n][0])<=1 && abs(g-expected[n][1])<=1 && abs(b-expected[n][2])<=1;
        printf("BUMP %d hr=%08lx expected=(%d,%d,%d) got=(%d,%d,%d) %s\n",
               n,hr,expected[n][0],expected[n][1],expected[n][2],r,g,b,ok?"PASS":"FAIL");
        all = all && ok;
    }
    dev->SetPixelShader(NULL);
    dev->SetTexture(0,NULL);
    dev->SetTexture(1,NULL);
    for (int i=0;i<2;++i) if (ps[i]) ps[i]->Release();
    if (normal) normal->Release();
    if (env) env->Release();
    printf("BUMP setup/draw: %08lx, overall %s\n", hr, all?"PASS":"FAIL");
    return all;
}
static bool sampleCubeTargets(IDirect3DDevice9 *dev, IDirect3DVertexDeclaration9 *vd,
                              IDirect3DVertexShader9 *vs)
{
    if (!vd || !vs) return false;
    static const DWORD code[] = {
        0xFFFF0200u,
        0x0200001Fu, 0x98000000u, 0xA00F0800u, /* dcl_cube s0 */
        0x02000001u, 0x800F0001u, 0xA0E40000u, /* mov r1, c0 */
        0x03000042u, 0x800F0000u, 0x80E40001u, 0xA0E40800u, /* texld r0, r1, s0 */
        0x02000001u, 0x800F0800u, 0x80E40000u,
        0x0000FFFFu
    };
    static const float directions[6][4] = {
        {1,0,0,0}, {-1,0,0,0}, {0,1,0,0}, {0,-1,0,0}, {0,0,1,0}, {0,0,-1,0}
    };
    static const VtxClip tri[3] = {
        {0, 0.8f, 0.5f, 1, 0xFFFFFFFFu},
        {0.8f, -0.8f, 0.5f, 1, 0xFFFFFFFFu},
        {-0.8f, -0.8f, 0.5f, 1, 0xFFFFFFFFu}
    };
    IDirect3DSurface9 *back = NULL;
    IDirect3DSurface9 *faces[6] = {};
    IDirect3DCubeTexture9 *cube = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    HRESULT hr = dev->GetRenderTarget(0, &back);
    if (SUCCEEDED(hr)) hr = dev->SetDepthStencilSurface(NULL);
    if (SUCCEEDED(hr)) hr = dev->CreateCubeTexture(32, 1, D3DUSAGE_RENDERTARGET,
                                                    D3DFMT_R32F, D3DPOOL_DEFAULT, &cube, NULL);
    if (SUCCEEDED(hr)) hr = dev->CreatePixelShader(code, &ps);
    for (unsigned i = 0; SUCCEEDED(hr) && i < 6; ++i) {
        hr = cube->GetCubeMapSurface((D3DCUBEMAP_FACES)i, 0, &faces[i]);
        if (SUCCEEDED(hr)) hr = dev->SetRenderTarget(0, faces[i]);
        if (SUCCEEDED(hr)) hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, (i + 1) * 32u << 16, 1, 0);
    }
    if (SUCCEEDED(hr)) hr = dev->SetRenderTarget(0, back);
    if (SUCCEEDED(hr)) hr = dev->SetVertexDeclaration(vd);
    if (SUCCEEDED(hr)) hr = dev->SetVertexShader(vs);
    if (SUCCEEDED(hr)) hr = dev->SetPixelShader(ps);
    if (SUCCEEDED(hr)) hr = dev->SetTexture(0, cube);
    bool ok = SUCCEEDED(hr);
    for (unsigned i = 0; ok && i < 8; ++i) {
        unsigned face = i < 6 ? i : i - 6;
        if (i == 6) {
            hr = dev->SetTexture(0, NULL);
            if (SUCCEEDED(hr)) hr = dev->SetRenderTarget(0, faces[0]);
            if (SUCCEEDED(hr)) hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, 224u << 16, 1, 0);
            if (SUCCEEDED(hr)) hr = dev->SetRenderTarget(0, back);
            if (SUCCEEDED(hr)) hr = dev->SetTexture(0, cube);
        }
        if (SUCCEEDED(hr)) hr = dev->SetPixelShaderConstantF(0, directions[face], 1);
        if (SUCCEEDED(hr)) hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1, 0);
        if (SUCCEEDED(hr)) hr = dev->BeginScene();
        if (SUCCEEDED(hr)) {
            hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, tri, sizeof(VtxClip));
            HRESULT end = dev->EndScene();
            if (SUCCEEDED(hr)) hr = end;
        }
        int r = -1, g, b;
        int expected = i == 6 ? 224 : (int)(face + 1) * 32;
        ok = SUCCEEDED(hr) && sample_bb(dev, 160, 120, &r, &g, &b)
           && r >= expected - 1 && r <= expected + 1;
        printf("     cube face %u expected=%d got=%d hr=0x%08lx\n",
               face, expected, r, (unsigned long)hr);
    }
    dev->SetTexture(0, NULL);
    dev->SetPixelShader(NULL);
    if (back) {
        dev->SetRenderTarget(0, back);
        back->Release();
    }
    if (ps) ps->Release();
    for (unsigned i = 0; i < 6; ++i)
        if (faces[i]) faces[i]->Release();
    if (cube) cube->Release();
    if (FAILED(hr)) printf("     cube test hr=0x%08lx\n", (unsigned long)hr);
    return ok;
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    return DefWindowProcA(h, m, w, l);
}

static bool stats()
{
    DWORD v[39] = {0};
    HDC dc = GetDC(NULL);
    int ok = ExtEscape(dc, 0x56414703, 0, NULL, sizeof(v), (LPSTR)v);
    ReleaseDC(NULL, dc);
    if (ok <= 0) { printf("No VAG stats (old driver?)\n"); return false; }
    printf("flip=%lu primaryBlt=%lu presentFail=%lu readOk=%lu readFail=%lu grow=%lu targetFail=%lu\n"
           "sm2Ok=%lu fallback=%lu lastStep=0x%lx unknown=%lu lastOp=%lu textureMiss=%lu shaderFail=%lu\n",
           v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9],v[10],v[11],v[12],v[13]);
    if (v[14] < 0x11402) {
        printf("Missing driver rev 11402+ - check deployed vagdisp.dll and shared copy.\n");
        return false;
    }
    printf("rev=%lx zeroFlip=%lu flipRead=%lu flipIdle=%lu flipAlias=%lu noRt=%lu attached=%lu\n",
           v[14],v[15],v[16],v[17],v[18],v[19],v[28]);
    printf("badPtr=%lu rawLow=0x%lx handle=%lu caps=0x%lx size=%lux%lu pitch=%ld hasPdev=%lu\n",
           v[20],v[21],v[22],v[23],v[24],v[25],(LONG)v[26],v[27]);
    printf("sysDrop=%lu owned=%lu ownedKiB=%lu peakKiB=%lu allocFail=%lu tokens=%lu "
           "ctxLive=%lu destroyFail=%lu shaderReleases=%lu liveSurfaces=%lu\n",
           v[29],v[30],v[31],v[32],v[33],v[34],v[35],v[36],v[37],v[38]);
    return true;
}

/* No LockRect before Present: it would mask a missing flip readback. */
static int flipTest(IDirect3D9 *d3d, HWND hwnd)
{
    static const D3DVERTEXELEMENT9 decl[] = {
        {0,0,D3DDECLTYPE_FLOAT4,D3DDECLMETHOD_DEFAULT,D3DDECLUSAGE_POSITION,0},
        {0,16,D3DDECLTYPE_D3DCOLOR,D3DDECLMETHOD_DEFAULT,D3DDECLUSAGE_COLOR,0},
        D3DDECL_END()
    };
    static const VtxClip v[] = {
        {0,0.8f,0.5f,1,0xFFFF0000u}, {0.8f,-0.8f,0.5f,1,0xFF00FF00u},
        {-0.8f,-0.8f,0.5f,1,0xFF0000FFu}
    };
    D3DDISPLAYMODE mode = {0};
    D3DPRESENT_PARAMETERS pp = {0};
    IDirect3DDevice9 *dev = NULL;
    IDirect3DVertexDeclaration9 *vd = NULL;
    IDirect3DVertexShader9 *vs = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    HRESULT hr = d3d->GetAdapterDisplayMode(0, &mode);
    int frames = 0;
    if (FAILED(hr) || !mode.Height || !mode.Width || mode.Width > 4096 ||
        mode.Height > 16777216u / ((mode.Width * 4u + 255u) & ~255u)) return 7;
    pp.hDeviceWindow = hwnd;
    pp.BackBufferWidth = mode.Width;
    pp.BackBufferHeight = mode.Height;
    pp.BackBufferFormat = mode.Format;
    pp.BackBufferCount = 1;
    pp.SwapEffect = D3DSWAPEFFECT_FLIP;
    printf("Fullscreen %lux%lu, 6 frames, triangle on blue/purple. Esc exits.\n",mode.Width,mode.Height);
    fflush(stdout);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    hr = d3d->CreateDevice(0,D3DDEVTYPE_HAL,hwnd,D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,&dev);
    if (SUCCEEDED(hr)) hr = dev->CreateVertexDeclaration(decl,&vd);
    if (SUCCEEDED(hr)) hr = dev->CreateVertexShader(kVs20,&vs);
    if (SUCCEEDED(hr)) hr = dev->CreatePixelShader(kPs20,&ps);
    if (SUCCEEDED(hr)) hr = dev->SetVertexDeclaration(vd);
    if (SUCCEEDED(hr)) hr = dev->SetVertexShader(vs);
    if (SUCCEEDED(hr)) hr = dev->SetPixelShader(ps);
    if (SUCCEEDED(hr)) hr = dev->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE);
    while (SUCCEEDED(hr) && frames < 6 && !(GetAsyncKeyState(VK_ESCAPE) & 0x8000)) {
        hr = dev->Clear(0,NULL,D3DCLEAR_TARGET,frames & 1 ? 0xFF803080u : 0xFF104080u,1,0);
        if (SUCCEEDED(hr)) hr = dev->BeginScene();
        if (SUCCEEDED(hr)) {
            hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST,1,v,sizeof(VtxClip));
            HRESULT end = dev->EndScene();
            if (SUCCEEDED(hr)) hr = end;
        }
        if (SUCCEEDED(hr)) hr = dev->Present(NULL,NULL,NULL,NULL);
        if (SUCCEEDED(hr)) { ++frames; Sleep(250); }
    }
    if (ps) ps->Release();
    if (vs) vs->Release();
    if (vd) vd->Release();
    if (dev) dev->Release();
    ShowWindow(hwnd, SW_HIDE);
    printf("Present frames=%d hr=%08lx (check image and counter deltas)\n",frames,hr);
    return frames == 6 ? 0 : 8;
}

int main(int argc, char **argv)
{
    HMODULE mod = LoadLibraryA("d3d9.dll");
    if (!mod) { printf("LoadLibrary d3d9.dll failed\n"); return 1; }
    char path[MAX_PATH] = {0};
    GetModuleFileNameA(mod, path, MAX_PATH);
    printf("Loaded: %s\n", path);

    char sys[MAX_PATH] = {0};
    UINT n = GetSystemDirectoryA(sys, MAX_PATH);
    if (!n || n >= MAX_PATH - 10) return 5;
    strcat(sys, "\\d3d9.dll");
    if (lstrcmpiA(path, sys)) { printf("Expected %s\n", sys); return 5; }
    if (argc == 2 && !strcmp(argv[1], "--transfer")) {
        static const char *const names[] = {
            "flip-direct", "flip-backed", "cube-sample", "2d-sample", "lock", "blt",
            "rt-evict", "destroy", "fallback", "flip-copy", "ps-float-cb", "vs-float-cb",
            "cube-gpu-copy"
        };
        unsigned __int64 data[1 + 3 * (sizeof(names) / sizeof(names[0]))] = {};
        HDC dc = GetDC(NULL);
        int ok = ExtEscape(dc, 0x5641470C, 0, NULL, sizeof(data), (LPSTR)data);
        ReleaseDC(NULL, dc);
        if (ok <= 0) return 6;
        printf("Transfer timing Hz=%I64u (enabled by --perf-reset)\n", data[0]);
        for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
            printf("%-12s count=%I64u bytes=%I64u ticks=%I64u\n",
                   names[i], data[1 + i * 3], data[2 + i * 3], data[3 + i * 3]);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--waits")) {
        static const char *const wnames[] = {
            "other", "create-vs", "create-ps", "create-il", "create-buf",
            "create-tex", "create-state", "sync-map", "sync-unmap",
            "flip-map", "flip-unmap", "other-map", "other-unmap",
            "wait-space", "notify", "compile-ps", "compile-vs",
            "il-prep", "publish-only", "read-copy"
        };
        unsigned __int64 freq = 0;
        DWORD opt = 0;
        DWORD cs[16] = {};
        unsigned __int64 wt[20 * 2] = {};
        unsigned char buf[sizeof(freq) + sizeof(opt) + sizeof(cs) + sizeof(wt)] = {};
        HDC dc = GetDC(NULL);
        int ok = ExtEscape(dc, 0x5641470D, 0, NULL, sizeof(buf), (LPSTR)buf);
        ReleaseDC(NULL, dc);
        if (ok <= 0) return 7;
        unsigned char *p = buf;
        memcpy(&freq, p, sizeof(freq)); p += sizeof(freq);
        memcpy(&opt, p, sizeof(opt)); p += sizeof(opt);
        memcpy(cs, p, sizeof(cs)); p += sizeof(cs);
        memcpy(wt, p, sizeof(wt));
        printf("Wait timing Hz=%I64u opt=0x%02lx\n", freq, (unsigned long)opt);
        printf("cache: ps=%lu/%lu(ev%lu) vs=%lu/%lu(ev%lu,sig%lu) il=%lu/%lu(ev%lu)\n",
               (unsigned long)cs[0], (unsigned long)cs[1], (unsigned long)cs[2],
               (unsigned long)cs[3], (unsigned long)cs[4], (unsigned long)cs[5],
               (unsigned long)cs[6], (unsigned long)cs[7], (unsigned long)cs[8],
               (unsigned long)cs[9]);
        printf("ffSync: own=%lu glob=%lu bytes=%lu  pub=%lu notify=%lu surfHit=%lu\n",
               (unsigned long)cs[10], (unsigned long)cs[11], (unsigned long)cs[12],
               (unsigned long)cs[13], (unsigned long)cs[14], (unsigned long)cs[15]);
        for (unsigned i = 0; i < 20; ++i) {
            unsigned __int64 cnt = wt[i * 2];
            unsigned __int64 tks = wt[i * 2 + 1];
            double ms = freq ? (1000.0 * (double)tks / (double)freq) : 0.0;
            if (cnt || tks)
                printf("%-13s count=%I64u ms=%.2f\n", wnames[i], cnt, ms);
        }
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--opt")) {
        DWORD val = (DWORD)strtoul(argv[2], NULL, 16);
        DWORD got = 0;
        HDC dc = GetDC(NULL);
        int ok = ExtEscape(dc, 0x5641470E, sizeof(val), (LPCSTR)&val, sizeof(got), (LPSTR)&got);
        ReleaseDC(NULL, dc);
        printf("opt set ok=%d flags=0x%02lx\n", ok, (unsigned long)got);
        return ok > 0 ? 0 : 8;
    }
    if (argc == 2 && (!strcmp(argv[1], "--perf") || !strcmp(argv[1], "--perf-reset"))) {
        DWORD p[64] = {0};
        DWORD ex[32] = {0};
        HDC dc = GetDC(NULL);
        int ok;
        if (!strcmp(argv[1], "--perf-reset")) {
            char rst[4] = "RST";
            ok = ExtEscape(dc, 0x56414707, 3, rst, 0, NULL);
            ReleaseDC(NULL, dc);
            printf("perf reset ok=%d\n", ok);
            return ok > 0 ? 0 : 6;
        }
        ok = ExtEscape(dc, 0x56414707, 0, NULL, sizeof(p), (LPSTR)p);
        if (ok > 0) (void)ExtEscape(dc, 0x56414708, 0, NULL, sizeof(ex), (LPSTR)ex);
        DWORD p2[32] = {0};
        DWORD ffs[8] = {0};
        DWORD hud[8] = {0};
        int ok2 = (ok > 0) ? ExtEscape(dc, 0x56414709, 0, NULL, sizeof(p2), (LPSTR)p2) : 0;
        int okf = (ok > 0) ? ExtEscape(dc, 0x5641470A, 0, NULL, sizeof(ffs), (LPSTR)ffs) : 0;
        int okh = (ok > 0) ? ExtEscape(dc, 0x5641470B, 0, NULL, sizeof(hud), (LPSTR)hud) : 0;
        ReleaseDC(NULL, dc);
        if (ok <= 0) { printf("No perf\n"); return 6; }
        stats();
        printf("geom: cached=%lu cachedIdx=%lu stream=%lu swvp=%lu ff=%lu drawCmds=%lu\n",
               p[0], p[1], p[2], p[3], p[4], p[15]);
        printf("rej:  !ls=%lu noVb=%lu noBytes=%lu noFp=%lu vbRng=%lu noIb=%lu ibRng=%lu base=%lu eVb=%lu eIb=%lu\n",
               p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[14]);
        printf("up:   bufC=%lu bufU=%lu(%luKiB) cbU=%lu(%luKiB) texC=%lu texU=%lu(%luKiB) strU=%lu(%luKiB)\n",
               p[16], p[17], p[18], p[19], p[20], p[21], p[22], p[23], p[24], p[25]);
        printf("sync: flush=%lu waitOk=%lu waitTO=%lu waitLoopsK=%lu syncOk=%lu syncFail=%lu (src=%lu dst=%lu map=%lu unmap=%lu rep=0x%lx/%08lx)\n",
               p[26], p[27], p[30], p[31], p[28], p[29], p[56], p[57], p[58], p[59], p[60], p[61]);
        printf("life: rtC=%lu rtR=%lu rtHit=%lu vsC=%lu psC=%lu ilC=%lu blC=%lu rsC=%lu sC=%lu rel=%lu\n",
               p[36], p[37], p[38], p[39], p[40], p[41], p[42], p[43], p[44], p[45]);
        printf("flip: same=%lu diff=%lu readFail=%lu close=%lu closeReason=0x%lx\n",
               p[46], p[47], p[51], p[32], p[33]);
        printf("fail: first=0x%lx arg=0x%08lx ringSt=0x%lx atDraw=%lu atFlip=%lu\n",
               p[34], p[35], p[48], p[49], p[50]);
        printf("st:   lighting=%lu scEn=%lu psBytes=%lu psTok0=0x%08lx vbBytes=%lu ibBytes=%lu\n",
               p[52], p[53], p[54], p[55], p[62], p[63]);
        if (ok2 > 0) {
            unsigned __int64 ffB, swB, stB, caB;
            memcpy(&ffB, &p2[24], 8);
            memcpy(&swB, &p2[26], 8);
            memcpy(&stB, &p2[28], 8);
            memcpy(&caB, &p2[30], 8);
            printf("p2.rej: lock=%lu neverUnl=%lu badAddr=%lu bufCb=%lu/%lu/%lu evict=%lu reup=%lu\n",
                   p2[0], p2[1], p2[2], p2[3], p2[4], p2[5], p2[12], p2[13]);
            printf("p2.ff:  gpuCached=%lu gpuStream=%lu cpuFb=%lu bat=%lu/%lu/%lu\n",
                   p2[6], p2[7], p2[8], p2[9], p2[10], p2[11]);
            printf("p2.byt: ff=%I64u swvp=%I64u str=%I64u cache=%I64u\n",
                   ffB, swB, stB, caB);
            printf("p2.st:  sent=%lu skip=%lu syncPath=%lu/%lu/%lu/%lu waitSp=%luK/%lu fwTO=%lu tdTO=%lu\n",
                   p2[14], p2[15], p2[16], p2[17], p2[18], p2[19],
                   p2[20], p2[21], p2[22], p2[23]);
        }
        if (okf > 0) {
            printf("ffSkip: vs=%lu !xyz=%lu prim=%lu str=%lu ens=%lu info=0x%08lx fvf=0x%lx decl=%lu\n",
                   ffs[0], ffs[1], ffs[2], ffs[3], ffs[4], ffs[5], ffs[6], ffs[7]);
        }
        if (okh > 0) {
            printf("hud:  staleBuf=%lu bytes=%lu caps=0x%lx caps2=0x%lx bind=0x%lx unlNoLk=%lu dyn=%lu staleTex=%lu\n",
                   hud[0], hud[1], hud[2], hud[3], hud[4], hud[5], hud[6], hud[7]);
        }
        {
            DWORD bd[16] = {0};
            HDC dcb = GetDC(NULL);
            int okb = ExtEscape(dcb, 0x5641470F, 0, NULL, sizeof(bd), (LPSTR)bd);
            ReleaseDC(NULL, dcb);
            if (okb > 0) {
                printf("blt:  ddD=%lu ddS=%lu tex=%lu dp2=%lu gpu=%lu cpu=%lu miss(sz=%lu s=%lu d=%lu f=%lu)\n",
                       bd[0], bd[1], bd[2], bd[3], bd[4], bd[15], bd[5], bd[6], bd[7], bd[8]);
                printf("blt2: src=%lux%lu dst=%lux%lu fmt=%lu/%lu fl=0x%08lx tb=%lux%lu dd=%lux%lu\n",
                       bd[9] >> 16, bd[9] & 0xFFFFu, bd[10] >> 16, bd[10] & 0xFFFFu,
                       bd[11] >> 16, bd[11] & 0xFFFFu, bd[12],
                       bd[13] >> 16, bd[13] & 0xFFFFu, bd[14] >> 16, bd[14] & 0xFFFFu);
            }
        }
        {
            float m[16];
            int k;
            for (k = 0; k < 16; ++k) memcpy(&m[k], &ex[k], 4);
            printf("wvp r0=(%.3f,%.3f,%.3f,%.3f) r1=(%.3f,%.3f,%.3f,%.3f)\n",
                   m[0],m[1],m[2],m[3], m[4],m[5],m[6],m[7]);
            printf("wvp r2=(%.3f,%.3f,%.3f,%.3f) r3=(%.3f,%.3f,%.3f,%.3f)\n",
                   m[8],m[9],m[10],m[11], m[12],m[13],m[14],m[15]);
            printf("ps:");
            for (k = 16; k < 32; ++k) printf(" %08lx", (unsigned long)ex[k]);
            printf("\n");
        }
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--snap")) {
        DWORD b[8] = {0};
        HDC dc = GetDC(NULL);
        int ok = ExtEscape(dc, 0x56414705, 0, NULL, sizeof(b), (LPSTR)b);
        ReleaseDC(NULL, dc);
        if (ok <= 0) { printf("No snap\n"); return 6; }
        printf("prim=%lu stride=%lu decl=%lu streamMask=0x%lx types=0x%08lx usages=0x%08lx\n",
               (unsigned long)b[0], (unsigned long)b[1], (unsigned long)(b[2] & 0xFFFFu),
               (unsigned long)(b[2] >> 16), (unsigned long)b[3], (unsigned long)b[4]);
        printf("useTex=0x%lx hasVs=%lu hwvp=%lu vsBlobOk=%lu strideOk=%lu blend=%lu cull=%lu zEn=%lu rt=%lux%lu vp=%lux%lu\n",
               (unsigned long)(b[5] & 0x0FFFu),
               (unsigned long)((b[5] >> 12) & 1u),
               (unsigned long)((b[5] >> 13) & 1u),
               (unsigned long)((b[5] >> 14) & 1u),
               (unsigned long)((b[5] >> 15) & 1u),
               (unsigned long)((b[5] >> 16) & 1u),
               (unsigned long)((b[5] >> 20) & 0xFu),
               (unsigned long)((b[5] >> 24) & 1u),
               (unsigned long)(b[6] & 0xFFFFu), (unsigned long)(b[6] >> 16),
               (unsigned long)(b[7] & 0xFFFFu), (unsigned long)(b[7] >> 16));
        {
            DWORD s2[12] = {0};
            HDC dc2 = GetDC(NULL);
            int ok2 = ExtEscape(dc2, 0x56414706, 0, NULL, sizeof(s2), (LPSTR)s2);
            ReleaseDC(NULL, dc2);
            if (ok2 > 0) {
                float v0x, v0y, v0z, m00, m11, m30, m31;
                memcpy(&v0x, &s2[4], 4);
                memcpy(&v0y, &s2[5], 4);
                memcpy(&v0z, &s2[6], 4);
                memcpy(&m00, &s2[8], 4);
                memcpy(&m11, &s2[9], 4);
                memcpy(&m30, &s2[10], 4);
                memcpy(&m31, &s2[11], 4);
                printf("mode=%lu vpXY=%lu,%lu scEn=%lu scValid=%lu sc=(%ld,%ld,%ld,%ld)\n",
                       (unsigned long)s2[7],
                       (unsigned long)(s2[0] & 0xFFFFu), (unsigned long)(s2[0] >> 16),
                       (unsigned long)(s2[1] & 1u), (unsigned long)((s2[1] >> 1) & 1u),
                       (long)(short)(s2[2] & 0xFFFFu), (long)(short)(s2[2] >> 16),
                       (long)(short)(s2[3] & 0xFFFFu), (long)(short)(s2[3] >> 16));
                printf("v0=(%.3f,%.3f,%.3f) wvp=(m00=%.3f m11=%.3f m30=%.3f m31=%.3f)\n",
                       v0x, v0y, v0z, m00, m11, m30, m31);
            }
        }
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--stats")) return stats() ? 0 : 6;
    bool flip = argc == 2 && !strcmp(argv[1], "--flip");
    if (!stats() && flip) return 6;
    PFN_Direct3DCreate9 fn = (PFN_Direct3DCreate9)GetProcAddress(mod, "Direct3DCreate9");
    if (!fn) { printf("No Direct3DCreate9\n"); return 2; }
    IDirect3D9 *d3d = fn(D3D_SDK_VERSION);
    if (!d3d) { printf("Direct3DCreate9 returned NULL\n"); return 3; }

    D3DADAPTER_IDENTIFIER9 id;
    memset(&id, 0, sizeof(id));
    d3d->GetAdapterIdentifier(0, 0, &id);
    printf("Adapter: %s (%s)\n", id.Description, id.Driver);

    D3DCAPS9 caps;
    memset(&caps, 0, sizeof(caps));
    HRESULT hr = d3d->GetDeviceCaps(0, D3DDEVTYPE_HAL, &caps);
    printf("GetDeviceCaps hr=0x%08lx DevCaps=0x%08lx VS=%08lx PS=%08lx TexCaps=0x%08lx\n",
           (unsigned long)hr, (unsigned long)caps.DevCaps,
           (unsigned long)caps.VertexShaderVersion, (unsigned long)caps.PixelShaderVersion,
           (unsigned long)caps.TextureCaps);

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "Sm2ProbeWnd";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("Sm2ProbeWnd", "SM2 Probe", WS_POPUP,
                              40, 40, 320, 240, NULL, NULL, wc.hInstance, NULL);

    if (flip) {
        int result = flipTest(d3d, hwnd);
        d3d->Release();
        DestroyWindow(hwnd);
        stats();
        return result;
    }
    if (argc == 2 && !strcmp(argv[1], "--immediate")) {
        bool all = (caps.PresentationIntervals & D3DPRESENT_INTERVAL_IMMEDIATE) != 0;
        printf("IMMEDIATE caps=%08lx %s\n",caps.PresentationIntervals,all?"PASS":"FAIL");
        ShowWindow(hwnd,SW_SHOW); UpdateWindow(hwnd);
        D3DPRESENT_PARAMETERS ip={};
        ip.Windowed=TRUE;ip.SwapEffect=D3DSWAPEFFECT_DISCARD;
        ip.BackBufferWidth=320;ip.BackBufferHeight=240;ip.BackBufferFormat=D3DFMT_X8R8G8B8;
        ip.hDeviceWindow=hwnd;ip.Flags=D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
        ip.PresentationInterval=D3DPRESENT_INTERVAL_IMMEDIATE;
        IDirect3DDevice9 *idev=NULL;
        HRESULT ih=d3d->CreateDevice(0,D3DDEVTYPE_HAL,hwnd,D3DCREATE_HARDWARE_VERTEXPROCESSING,&ip,&idev);
        printf("IMMEDIATE windowed CreateDevice=%08lx\n",ih);
        all=all&&SUCCEEDED(ih)&&idev;
        DWORD cs[]={0xffff0000u,0xff00ff00u,0xff0000ffu,0xff204080u,0xffc08040u,0xff404040u};
        int presentPass=0;
        for(int n=0;idev&&n<6;++n){
            ih=idev->Clear(0,NULL,D3DCLEAR_TARGET,cs[n],1,0);
            int rr=-1,gg=-1,bb=-1;bool sample=SUCCEEDED(ih)&&sample_bb(idev,8,8,&rr,&gg,&bb);
            if(SUCCEEDED(ih))ih=idev->Present(NULL,NULL,NULL,NULL);
            POINT pt={8,8};ClientToScreen(hwnd,&pt);HDC dc=GetDC(NULL);COLORREF screen=dc?GetPixel(dc,pt.x,pt.y):CLR_INVALID;if(dc)ReleaseDC(NULL,dc);
            bool ok=sample&&SUCCEEDED(ih)&&rr==((cs[n]>>16)&255)&&gg==((cs[n]>>8)&255)&&bb==(cs[n]&255)&&screen==RGB(rr,gg,bb);
            printf("IMMEDIATE frame%d present=%08lx back=(%d,%d,%d) screen=%06lx %s\n",n,ih,rr,gg,bb,screen,ok?"PASS":"FAIL");
            presentPass+=ok?1:0;all=all&&ok;
        }
        if(idev)idev->Release();d3d->Release();DestroyWindow(hwnd);
        printf("IMMEDIATE %d/6 %s\n",presentPass,all?"PASS":"FAIL");stats();return all?0:11;
    }
    D3DPRESENT_PARAMETERS pp;
    memset(&pp, 0, sizeof(pp));
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferWidth = 320;
    pp.BackBufferHeight = 240;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
    pp.hDeviceWindow = hwnd;

    IDirect3DDevice9 *dev = NULL;
    hr = d3d->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    printf("CreateDevice(HWVP) hr=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr) || !dev) return 4;

    if (argc == 2 && !strcmp(argv[1], "--bump")) {
        const bool ok = sampleBumpPs1(dev);
        dev->Release();
        d3d->Release();
        DestroyWindow(hwnd);
        stats();
        return ok ? 0 : 10;
    }

    int r, g, b;

    /* Exercise a small first RT followed by a larger backbuffer. */
    IDirect3DSurface9 *bb = NULL, *smallRt = NULL;
    HRESULT rt = dev->GetRenderTarget(0, &bb);
    if (SUCCEEDED(rt)) rt = dev->CreateRenderTarget(64, 64, D3DFMT_X8R8G8B8,
        D3DMULTISAMPLE_NONE, 0, FALSE, &smallRt, NULL);
    if (SUCCEEDED(rt)) rt = dev->SetRenderTarget(0, smallRt);
    if (SUCCEEDED(rt)) rt = dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFFCC3322u, 1, 0);
    if (bb) {
        HRESULT restore = dev->SetRenderTarget(0, bb);
        if (FAILED(restore)) rt = restore;
        bb->Release();
    }
    if (smallRt) smallRt->Release();
    printf("[0] 64x64 -> 320x240 hr=0x%08lx\n", rt);
    stats();

    /* Test 1: Clear + LockRect */
    hr = dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF104080u, 1.0f, 0);
    sample_bb(dev, 8, 8, &r, &g, &b);
    printf("[1] Clear(16,64,128): hr=0x%08lx got=(%d,%d,%d)\n", (unsigned long)hr, r, g, b);

    stats();
    /* Test 2: FF XYZRHW DrawPrimitiveUP */
    static const VtxRhw vRhw[3] = {
        { 160.0f,  20.0f, 0.5f, 1.0f, 0xFFFF0000u },
        { 300.0f, 220.0f, 0.5f, 1.0f, 0xFF00FF00u },
        {  20.0f, 220.0f, 0.5f, 1.0f, 0xFF0000FFu },
    };
    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF104080u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, vRhw, sizeof(VtxRhw));
    dev->EndScene();
    sample_bb(dev, 160, 120, &r, &g, &b);
    printf("[2] FF-XYZRHW UP: hr=0x%08lx center=(%d,%d,%d)\n", (unsigned long)hr, r, g, b);

    /* Test 3: SM2.0 VS + PS DrawPrimitiveUP */
    static const D3DVERTEXELEMENT9 decl[] = {
        { 0, 0,  D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 16, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    0 },
        D3DDECL_END()
    };
    IDirect3DVertexDeclaration9 *vd = NULL;
    IDirect3DVertexShader9 *vs = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    hr = dev->CreateVertexDeclaration(decl, &vd);
    printf("[3a] CreateVertexDeclaration hr=0x%08lx\n", (unsigned long)hr);
    hr = dev->CreateVertexShader(kVs20, &vs);
    printf("[3b] CreateVertexShader(vs_2_0) hr=0x%08lx\n", (unsigned long)hr);
    hr = dev->CreatePixelShader(kPs20, &ps);
    printf("[3c] CreatePixelShader(ps_2_0) hr=0x%08lx\n", (unsigned long)hr);

    if (vd && vs && ps) {
        static const VtxClip vClip[3] = {
            {  0.0f,  0.8f, 0.5f, 1.0f, 0xFFFF0000u },
            {  0.8f, -0.8f, 0.5f, 1.0f, 0xFF00FF00u },
            { -0.8f, -0.8f, 0.5f, 1.0f, 0xFF0000FFu },
        };
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF202020u, 1.0f, 0);
        dev->BeginScene();
        dev->SetVertexDeclaration(vd);
        dev->SetVertexShader(vs);
        dev->SetPixelShader(ps);
        hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, vClip, sizeof(VtxClip));
        dev->EndScene();
        sample_bb(dev, 8, 8, &r, &g, &b);
        printf("[3d] SM2.0 UP bg=(%d,%d,%d) hr=0x%08lx\n", r, g, b, (unsigned long)hr);
        sample_bb(dev, 160, 120, &r, &g, &b);
        printf("[3e] SM2.0 UP center=(%d,%d,%d)\n", r, g, b);
        {
            DWORD diag[8] = {0};
            HDC hdc = GetDC(hwnd);
            int esc = ExtEscape(hdc, 0x56414702, 0, NULL, sizeof(diag), (LPSTR)diag);
            ReleaseDC(hwnd, hdc);
            printf("[3f] SM2 diag esc=%d step=0x%lx ps=%lu vs=%lu decl=%lu tris=%lu stride=%lu psB=%lu vsB=%lu\n",
                   esc, (unsigned long)diag[0], (unsigned long)diag[1],
                   (unsigned long)diag[2], (unsigned long)diag[3],
                   (unsigned long)diag[4], (unsigned long)diag[5],
                   (unsigned long)diag[6], (unsigned long)diag[7]);
        }
    }

    /* Test 4: D3DPOOL_DEFAULT VertexBuffer create + lock(0) + lock(offset) */
    IDirect3DVertexBuffer9 *vb = NULL;
    hr = dev->CreateVertexBuffer(1024, D3DUSAGE_WRITEONLY, D3DFVF_XYZ | D3DFVF_DIFFUSE,
                                 D3DPOOL_DEFAULT, &vb, NULL);
    printf("[4a] CreateVertexBuffer(DEFAULT,1024) hr=0x%08lx vb=%p\n", (unsigned long)hr, vb);
    if (SUCCEEDED(hr) && vb) {
        void *p0 = NULL, *p1 = NULL;
        hr = vb->Lock(0, 1024, &p0, 0);
        printf("[4b] VB Lock(0,1024) hr=0x%08lx p0=%p\n", (unsigned long)hr, p0);
        if (SUCCEEDED(hr) && p0) {
            memset(p0, 0xAA, 1024);
            vb->Unlock();
        }
        hr = vb->Lock(512, 256, &p1, 0);
        printf("[4c] VB Lock(512,256) hr=0x%08lx p1=%p diff=%ld\n",
               (unsigned long)hr, p1, (long)((char *)p1 - (char *)p0));
        if (SUCCEEDED(hr) && p1) {
            memset(p1, 0x55, 256);
            vb->Unlock();
        }
        vb->Release();
    }

    /* Test 5: CubeTextures */
    IDirect3DCubeTexture9 *ct = NULL;
    static const DWORD kCubeFmts[3] = { D3DFMT_A8R8G8B8, D3DFMT_DXT1, D3DFMT_DXT3 };
    for (int i = 0; i < 3; ++i) {
        ct = NULL;
        hr = dev->CreateCubeTexture(64, 1, 0, (D3DFORMAT)kCubeFmts[i], D3DPOOL_DEFAULT, &ct, NULL);
        printf("[5.%d] CreateCubeTexture(fmt=0x%08lx) hr=0x%08lx\n",
               i, (unsigned long)kCubeFmts[i], (unsigned long)hr);
        if (ct) ct->Release();
    }

    /* Test 6: SM2.0 DrawIndexedPrimitive with D3DPOOL_DEFAULT VB + IB */
    {
        IDirect3DVertexBuffer9 *dvb = NULL;
        IDirect3DIndexBuffer9 *dib = NULL;
        HRESULT hvb = dev->CreateVertexBuffer(sizeof(VtxClip) * 6, D3DUSAGE_WRITEONLY, 0,
                                              D3DPOOL_DEFAULT, &dvb, NULL);
        HRESULT hib = dev->CreateIndexBuffer(sizeof(WORD) * 3, D3DUSAGE_WRITEONLY,
                                             D3DFMT_INDEX16, D3DPOOL_DEFAULT, &dib, NULL);
        printf("[6a] Create DEFAULT VB=0x%08lx IB=0x%08lx\n",
               (unsigned long)hvb, (unsigned long)hib);
        if (SUCCEEDED(hvb) && SUCCEEDED(hib) && dvb && dib && vd && vs && ps) {
            static const VtxClip vClip[3] = {
                {  0.0f,  0.8f, 0.5f, 1.0f, 0xFFFF0000u },
                {  0.8f, -0.8f, 0.5f, 1.0f, 0xFF00FF00u },
                { -0.8f, -0.8f, 0.5f, 1.0f, 0xFF0000FFu },
            };
            static const WORD idx[3] = { 0, 1, 2 };
            void *vp = NULL, *ip = NULL;
            if (SUCCEEDED(dvb->Lock(0, 6 * sizeof(VtxClip), &vp, 0)) && vp) {
                memcpy(vp, vClip, sizeof(vClip));
                memcpy((BYTE *)vp + 3 * sizeof(VtxClip), vClip, sizeof(vClip));
                dvb->Unlock();
            }
            if (SUCCEEDED(dib->Lock(0, sizeof(idx), &ip, 0)) && ip) {
                memcpy(ip, idx, sizeof(idx));
                dib->Unlock();
            }
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1.0f, 0);
            dev->BeginScene();
            dev->SetVertexDeclaration(vd);
            dev->SetVertexShader(vs);
            dev->SetPixelShader(ps);
            dev->SetStreamSource(0, dvb, 0, sizeof(VtxClip));
            dev->SetIndices(dib);
            hr = dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1);
            dev->EndScene();
            sample_bb(dev, 160, 120, &r, &g, &b);
            printf("[6b] SM2.0 DIP hr=0x%08lx center=(%d,%d,%d)\n",
                   (unsigned long)hr, r, g, b);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1.0f, 0);
            HRESULT bind = dev->SetStreamSource(0, dvb, 2 * sizeof(VtxClip), sizeof(VtxClip));
            hr = dev->BeginScene();
            if (SUCCEEDED(hr)) {
                hr = dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 1, 0, 3, 0, 1);
                dev->EndScene();
            }
            sample_bb(dev, 160, 120, &r, &g, &b);
            printf("[6c] offset+base bind=%08lx draw=%08lx center=(%d,%d,%d)\n", bind, hr, r,g,b);
            ShowWindow(hwnd, SW_SHOW);
            UpdateWindow(hwnd);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF104080u, 1, 0);
            hr = dev->Present(NULL, NULL, NULL, NULL);
            printf("[6d] blue Present hr=%08lx\n", hr);
            Sleep(800);
        }
        if (dib) dib->Release();
        if (dvb) dvb->Release();
    }

    /* Test 7: D3DUSAGE_DYNAMIC VB Lock DISCARD / NOOVERWRITE */
    {
        IDirect3DVertexBuffer9 *dyn = NULL;
        HRESULT hdyn = dev->CreateVertexBuffer(65536, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY,
                                               0, D3DPOOL_DEFAULT, &dyn, NULL);
        void *p0 = NULL, *p1 = NULL;
        HRESULT hl0 = (SUCCEEDED(hdyn) && dyn) ? dyn->Lock(0, 1024, &p0, D3DLOCK_DISCARD) : E_FAIL;
        if (SUCCEEDED(hl0) && p0) { memset(p0, 0x11, 1024); dyn->Unlock(); }
        HRESULT hl1 = (SUCCEEDED(hdyn) && dyn) ? dyn->Lock(2048, 512, &p1, D3DLOCK_NOOVERWRITE) : E_FAIL;
        if (SUCCEEDED(hl1) && p1) { memset(p1, 0x22, 512); dyn->Unlock(); }
        printf("[7] DYNAMIC VB create=0x%08lx L0=0x%08lx(%p) L1=0x%08lx(%p)\n",
               (unsigned long)hdyn, (unsigned long)hl0, p0, (unsigned long)hl1, p1);
        if (dyn) dyn->Release();
    }

    /* Test 8: SM2.0 VS constant buffer (mov oPos, v0; mov oD0, c0) */
    {
        static const DWORD kVsCb[] = {
            0xFFFE0200u, /* vs_2_0 */
            0x0200001Fu, 0x80000000u, 0x900F0000u, /* dcl_position v0 */
            0x02000001u, 0xC00F0000u, 0x90E40000u, /* mov oPos, v0 */
            0x02000001u, 0xD00F0000u, 0xA0E40000u, /* mov oD0, c0 */
            0x0000FFFFu
        };
        static const float cGreen[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
        IDirect3DVertexShader9 *vsCb = NULL;
        HRESULT hvs = dev->CreateVertexShader(kVsCb, &vsCb);
        if (SUCCEEDED(hvs) && vsCb && vd && ps) {
            static const VtxClip vClip[3] = {
                {  0.0f,  0.8f, 0.5f, 1.0f, 0xFFFF0000u },
                {  0.8f, -0.8f, 0.5f, 1.0f, 0xFFFF0000u },
                { -0.8f, -0.8f, 0.5f, 1.0f, 0xFFFF0000u },
            };
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1.0f, 0);
            dev->BeginScene();
            dev->SetVertexDeclaration(vd);
            dev->SetVertexShader(vsCb);
            dev->SetPixelShader(ps);
            dev->SetVertexShaderConstantF(0, cGreen, 1);
            hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, vClip, sizeof(VtxClip));
            dev->EndScene();
            sample_bb(dev, 160, 120, &r, &g, &b);
            printf("[8] SM2.0 VS CB(0,255,0): hvs=0x%08lx hr=0x%08lx center=(%d,%d,%d)\n",
                   (unsigned long)hvs, (unsigned long)hr, r, g, b);
            vsCb->Release();
        } else {
            printf("[8] SM2.0 VS CB create=0x%08lx\n", (unsigned long)hvs);
        }
    }

    /* Test 9: SM2.0 PS constant buffer (mov oC0, c0) */
    {
        static const DWORD kPsCb[] = {
            0xFFFF0200u, /* ps_2_0 */
            0x02000001u, 0x800F0800u, 0xA0E40000u, /* mov oC0, c0 */
            0x0000FFFFu
        };
        static const float cCyan[4] = { 0.0f, 1.0f, 1.0f, 1.0f };
        IDirect3DPixelShader9 *psCb = NULL;
        HRESULT hps = dev->CreatePixelShader(kPsCb, &psCb);
        if (SUCCEEDED(hps) && psCb && vd && vs) {
            static const VtxClip vClip[3] = {
                {  0.0f,  0.8f, 0.5f, 1.0f, 0xFFFF0000u },
                {  0.8f, -0.8f, 0.5f, 1.0f, 0xFFFF0000u },
                { -0.8f, -0.8f, 0.5f, 1.0f, 0xFFFF0000u },
            };
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1.0f, 0);
            dev->BeginScene();
            dev->SetVertexDeclaration(vd);
            dev->SetVertexShader(vs);
            dev->SetPixelShader(psCb);
            dev->SetPixelShaderConstantF(0, cCyan, 1);
            hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, vClip, sizeof(VtxClip));
            dev->EndScene();
            sample_bb(dev, 160, 120, &r, &g, &b);
            printf("[9] SM2.0 PS CB(0,255,255): hps=0x%08lx hr=0x%08lx center=(%d,%d,%d)\n",
                   (unsigned long)hps, (unsigned long)hr, r, g, b);
            psCb->Release();
        } else {
            printf("[9] SM2.0 PS CB create=0x%08lx\n", (unsigned long)hps);
        }
    }

    /* Test 10: SM2.0 PS texld from solid yellow 64x64 A8R8G8B8 texture */
    {
        struct VtxUv { float x, y, z, w, u, v; };
        static const D3DVERTEXELEMENT9 uvDecl[] = {
            { 0, 0,  D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
            { 0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
            D3DDECL_END()
        };
        static const DWORD kVsUv[] = {
            0xFFFE0200u, /* vs_2_0 */
            0x0200001Fu, 0x80000000u, 0x900F0000u, /* dcl_position v0 */
            0x0200001Fu, 0x80000005u, 0x900F0001u, /* dcl_texcoord v1 */
            0x02000001u, 0xC00F0000u, 0x90E40000u, /* mov oPos, v0 */
            0x02000001u, 0xE00F0000u, 0x90E40001u, /* mov oT0, v1 */
            0x0000FFFFu
        };
        static const DWORD kPsTex[] = {
            0xFFFF0200u, /* ps_2_0 */
            0x0200001Fu, 0x80000000u, 0xB00F0000u, /* dcl t0.xyzw */
            0x0200001Fu, 0x90000000u, 0xA00F0800u, /* dcl_2d s0 */
            0x03000042u, 0x800F0000u, 0xB0E40000u, 0xA0E40800u, /* texld r0, t0, s0 */
            0x02000001u, 0x800F0800u, 0x80E40000u, /* mov oC0, r0 */
            0x0000FFFFu
        };
        IDirect3DVertexDeclaration9 *uvd = NULL;
        IDirect3DVertexShader9 *vsUv = NULL;
        IDirect3DPixelShader9 *psTex = NULL;
        IDirect3DTexture9 *tex = NULL;
        HRESULT h1 = dev->CreateVertexDeclaration(uvDecl, &uvd);
        HRESULT h2 = dev->CreateVertexShader(kVsUv, &vsUv);
        HRESULT h3 = dev->CreatePixelShader(kPsTex, &psTex);
        HRESULT h4 = dev->CreateTexture(64, 64, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &tex, NULL);
        if (SUCCEEDED(h4) && tex) {
            D3DLOCKED_RECT lr;
            HRESULT hlr = tex->LockRect(0, &lr, NULL, 0);
            printf("[10a] tex LockRect hr=0x%08lx pBits=%p pitch=%d\n",
                   (unsigned long)hlr, lr.pBits, (int)lr.Pitch);
            if (SUCCEEDED(hlr) && lr.pBits) {
                for (int y = 0; y < 64; ++y) {
                    DWORD *row = (DWORD *)((BYTE *)lr.pBits + y * lr.Pitch);
                    for (int x = 0; x < 64; ++x) row[x] = 0xFFFFFF00u; /* yellow */
                }
                tex->UnlockRect(0);
            }
        }
        if (SUCCEEDED(h1) && SUCCEEDED(h2) && SUCCEEDED(h3) && SUCCEEDED(h4) &&
            uvd && vsUv && psTex && tex) {
            static const VtxUv q[3] = {
                {  0.0f,  0.8f, 0.5f, 1.0f, 0.5f, 0.0f },
                {  0.8f, -0.8f, 0.5f, 1.0f, 1.0f, 1.0f },
                { -0.8f, -0.8f, 0.5f, 1.0f, 0.0f, 1.0f },
            };
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1.0f, 0);
            dev->BeginScene();
            dev->SetVertexDeclaration(uvd);
            dev->SetVertexShader(vsUv);
            dev->SetPixelShader(psTex);
            dev->SetTexture(0, tex);
            hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, q, sizeof(VtxUv));
            dev->EndScene();
            sample_bb(dev, 160, 120, &r, &g, &b);
            printf("[10] SM2.0 texld(255,255,0): hr=0x%08lx center=(%d,%d,%d)\n",
                   (unsigned long)hr, r, g, b);
            {
                DWORD diag[8] = {0};
                HDC hdc = GetDC(hwnd);
                ExtEscape(hdc, 0x56414702, 0, NULL, sizeof(diag), (LPSTR)diag);
                ReleaseDC(hwnd, hdc);
                printf("[10f] step=0x%lx useTex=0x%lx bndTex=0x%lx th=%lu w=%lu px0=0x%08lx bcBpp=0x%lx pitch=%lu\n",
                       (unsigned long)diag[0], (unsigned long)diag[1],
                       (unsigned long)diag[2], (unsigned long)diag[3],
                       (unsigned long)diag[4], (unsigned long)diag[5],
                       (unsigned long)diag[6], (unsigned long)diag[7]);
            }
            /* Test 11: FF Tex2D with the exact same yellow texture */
            {
                struct VtxRhwUv { float x, y, z, rhw, u, v; };
                static const VtxRhwUv fq[3] = {
                    { 160.0f,  20.0f, 0.5f, 1.0f, 0.5f, 0.0f },
                    { 300.0f, 220.0f, 0.5f, 1.0f, 1.0f, 1.0f },
                    {  20.0f, 220.0f, 0.5f, 1.0f, 0.0f, 1.0f },
                };
                dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1.0f, 0);
                dev->BeginScene();
                dev->SetVertexShader(NULL);
                dev->SetPixelShader(NULL);
                dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
                dev->SetTexture(0, tex);
                dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
                dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
                hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, fq, sizeof(VtxRhwUv));
                dev->EndScene();
                sample_bb(dev, 160, 120, &r, &g, &b);
                printf("[11] FF Tex2D(255,255,0): hr=0x%08lx center=(%d,%d,%d)\n",
                       (unsigned long)hr, r, g, b);
            }
            /* Test 12: D3DPOOL_MANAGED A8R8G8B8 texture (TEXBLT path) with SM2.0 texld */
            {
                IDirect3DTexture9 *mtex = NULL;
                HRESULT hm = dev->CreateTexture(64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &mtex, NULL);
                if (SUCCEEDED(hm) && mtex) {
                    D3DLOCKED_RECT lr;
                    if (SUCCEEDED(mtex->LockRect(0, &lr, NULL, 0)) && lr.pBits) {
                        for (int y = 0; y < 64; ++y) {
                            DWORD *row = (DWORD *)((BYTE *)lr.pBits + y * lr.Pitch);
                            for (int x = 0; x < 64; ++x) row[x] = 0xFF00FF80u; /* spring green */
                        }
                        mtex->UnlockRect(0);
                    }
                    static const VtxUv q[3] = {
                        {  0.0f,  0.8f, 0.5f, 1.0f, 0.5f, 0.0f },
                        {  0.8f, -0.8f, 0.5f, 1.0f, 1.0f, 1.0f },
                        { -0.8f, -0.8f, 0.5f, 1.0f, 0.0f, 1.0f },
                    };
                    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1.0f, 0);
                    dev->BeginScene();
                    dev->SetVertexDeclaration(uvd);
                    dev->SetVertexShader(vsUv);
                    dev->SetPixelShader(psTex);
                    dev->SetTexture(0, mtex);
                    hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, q, sizeof(VtxUv));
                    dev->EndScene();
                    sample_bb(dev, 160, 120, &r, &g, &b);
                    printf("[12] MANAGED texld(0,255,128): hm=0x%08lx hr=0x%08lx center=(%d,%d,%d)\n",
                           (unsigned long)hm, (unsigned long)hr, r, g, b);
                    {
                        DWORD diag[8] = {0};
                        HDC hdc = GetDC(hwnd);
                        ExtEscape(hdc, 0x56414702, 0, NULL, sizeof(diag), (LPSTR)diag);
                        ReleaseDC(hwnd, hdc);
                        printf("[12f] step=0x%lx useTex=0x%lx bndTex=0x%lx th=%lu w=%lu px0=0x%08lx bcBpp=0x%lx pitch=%lu\n",
                               (unsigned long)diag[0], (unsigned long)diag[1],
                               (unsigned long)diag[2], (unsigned long)diag[3],
                               (unsigned long)diag[4], (unsigned long)diag[5],
                               (unsigned long)diag[6], (unsigned long)diag[7]);
                    }
                    /* Keep s0 empty so a truncated sampler index cannot pass. */
                    {
                        DWORD high[sizeof(kPsTex) / sizeof(DWORD)];
                        IDirect3DPixelShader9 *ps11 = NULL;
                        CopyMemory(high, kPsTex, sizeof(high));
                        high[6] |= 11;  /* dcl_2d s11 */
                        high[10] |= 11; /* texld r0, t0, s11 */
                        hr = dev->CreatePixelShader(high, &ps11);
                        if (SUCCEEDED(hr)) hr = dev->SetPixelShader(ps11);
                        if (SUCCEEDED(hr)) hr = dev->SetTexture(0, NULL);
                        if (SUCCEEDED(hr)) hr = dev->SetTexture(11, mtex);
                        if (SUCCEEDED(hr)) hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1, 0);
                        if (SUCCEEDED(hr)) hr = dev->BeginScene();
                        if (SUCCEEDED(hr)) {
                            hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, q, sizeof(VtxUv));
                            dev->EndScene();
                        }
                        sample_bb(dev, 160, 120, &r, &g, &b);
                        printf("[12s] texld s11 hr=0x%08lx pixel=(%d,%d,%d) %s\n",
                               (unsigned long)hr, r, g, b,
                               SUCCEEDED(hr) && r == 0 && g == 255 && b == 128 ? "PASS" : "FAIL");
                        dev->SetTexture(11, NULL);
                        dev->SetPixelShader(psTex);
                        if (ps11) ps11->Release();
                    }
                    mtex->Release();
                } else {
                    printf("[12] MANAGED create fail hm=0x%08lx\n", (unsigned long)hm);
                }
            }
            /* Test 13: D3DPOOL_MANAGED DXT1 solid red 64x64 texture */
            {
                IDirect3DTexture9 *dtex = NULL;
                HRESULT hd = dev->CreateTexture(64, 64, 1, 0, D3DFMT_DXT1, D3DPOOL_MANAGED, &dtex, NULL);
                if (SUCCEEDED(hd) && dtex) {
                    D3DLOCKED_RECT lr;
                    if (SUCCEEDED(dtex->LockRect(0, &lr, NULL, 0)) && lr.pBits) {
                        for (int by = 0; by < 16; ++by) {
                            WORD *blk = (WORD *)((BYTE *)lr.pBits + by * lr.Pitch);
                            for (int bx = 0; bx < 16; ++bx) {
                                /* c0=RGB565 red (0xF800), c1=0xF800, indices=0 */
                                blk[bx * 4 + 0] = 0xF800u;
                                blk[bx * 4 + 1] = 0xF800u;
                                blk[bx * 4 + 2] = 0x0000u;
                                blk[bx * 4 + 3] = 0x0000u;
                            }
                        }
                        dtex->UnlockRect(0);
                    }
                    static const VtxUv q[3] = {
                        {  0.0f,  0.8f, 0.5f, 1.0f, 0.5f, 0.0f },
                        {  0.8f, -0.8f, 0.5f, 1.0f, 1.0f, 1.0f },
                        { -0.8f, -0.8f, 0.5f, 1.0f, 0.0f, 1.0f },
                    };
                    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1.0f, 0);
                    dev->BeginScene();
                    dev->SetVertexDeclaration(uvd);
                    dev->SetVertexShader(vsUv);
                    dev->SetPixelShader(psTex);
                    dev->SetTexture(0, dtex);
                    hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, q, sizeof(VtxUv));
                    dev->EndScene();
                    sample_bb(dev, 160, 120, &r, &g, &b);
                    printf("[13] MANAGED DXT1 texld(255,0,0): hd=0x%08lx hr=0x%08lx center=(%d,%d,%d)\n",
                           (unsigned long)hd, (unsigned long)hr, r, g, b);
                    {
                        DWORD diag[8] = {0};
                        HDC hdc = GetDC(hwnd);
                        ExtEscape(hdc, 0x56414702, 0, NULL, sizeof(diag), (LPSTR)diag);
                        ReleaseDC(hwnd, hdc);
                        printf("[13f] step=0x%lx useTex=0x%lx bndTex=0x%lx th=%lu w=%lu px0=0x%08lx bcBpp=0x%lx pitch=%lu\n",
                               (unsigned long)diag[0], (unsigned long)diag[1],
                               (unsigned long)diag[2], (unsigned long)diag[3],
                               (unsigned long)diag[4], (unsigned long)diag[5],
                               (unsigned long)diag[6], (unsigned long)diag[7]);
                    }
                    {
                        DWORD bc[8] = {0};
                        HDC hdc = GetDC(hwnd);
                        ExtEscape(hdc, 0x56414704, 0, NULL, sizeof(bc), (LPSTR)bc);
                        ReleaseDC(hwnd, hdc);
                        printf("[13b] bcStep=0x%lx dstSrcBc=0x%lx r=%lu b=%lu sp=%lu dp=%lu spx0=0x%08lx dxdy=0x%lx\n",
                               (unsigned long)bc[0], (unsigned long)bc[1],
                               (unsigned long)bc[2], (unsigned long)bc[3],
                               (unsigned long)bc[4], (unsigned long)bc[5],
                               (unsigned long)bc[6], (unsigned long)bc[7]);
                    }
                    dtex->Release();
                } else {
                    printf("[13] DXT1 create fail hd=0x%08lx\n", (unsigned long)hd);
                }
            }
        } else {
            printf("[10] setup fail d=0x%08lx vs=0x%08lx ps=0x%08lx t=0x%08lx\n",
                   (unsigned long)h1, (unsigned long)h2, (unsigned long)h3, (unsigned long)h4);
        }
        if (tex) tex->Release();
        if (psTex) psTex->Release();
        if (vsUv) vsUv->Release();
        if (uvd) uvd->Release();
    }

    /* Managed native 2D mip chain, exact last level under minification. */
    {
        struct V { float x,y,z,rhw,u,v; };
        const V q[4]={{0,0,.5f,1,0,0},{320,0,.5f,1,4096,0},
                      {0,240,.5f,1,0,4096},{320,240,.5f,1,4096,4096}};
        D3DFORMAT fmts[2]={D3DFMT_A8R8G8B8,D3DFMT_DXT1};
        for(int f=0;f<2;++f){
            IDirect3DTexture9 *mt=NULL;
            HRESULT mh=dev->CreateTexture(64,64,7,0,fmts[f],D3DPOOL_MANAGED,&mt,NULL);
            if(SUCCEEDED(mh))for(UINT k=0;k<7;++k){
                D3DLOCKED_RECT ml; UINT w=64>>k;
                mh=mt->LockRect(k,&ml,NULL,0); if(FAILED(mh))break;
                if(f){for(UINT y=0;y<(w+3)/4;++y){WORD *p=(WORD*)((BYTE*)ml.pBits+y*ml.Pitch);
                    for(UINT x=0;x<(w+3)/4;++x){p[4*x]=p[4*x+1]=k==6?0x07e0:0xf800;p[4*x+2]=p[4*x+3]=0;}}}
                else {for(UINT y=0;y<w;++y){DWORD *p=(DWORD*)((BYTE*)ml.pBits+y*ml.Pitch);for(UINT x=0;x<w;++x)p[x]=k==6?0xff00ff00:0xffff0000;}}
                mh=mt->UnlockRect(k); if(FAILED(mh))break;
            }
            dev->SetVertexShader(NULL);dev->SetPixelShader(NULL);
            dev->SetRenderState(D3DRS_LIGHTING,FALSE);dev->SetRenderState(D3DRS_ZENABLE,FALSE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE,FALSE);dev->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE);
            dev->SetFVF(D3DFVF_XYZRHW|D3DFVF_TEX1);dev->SetTexture(0,mt);
            dev->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1);dev->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_TEXTURE);
            dev->SetTextureStageState(0,D3DTSS_ALPHAOP,D3DTOP_SELECTARG1);dev->SetTextureStageState(0,D3DTSS_ALPHAARG1,D3DTA_TEXTURE);
            dev->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE);dev->SetTextureStageState(1,D3DTSS_ALPHAOP,D3DTOP_DISABLE);
            dev->SetSamplerState(0,D3DSAMP_ADDRESSU,D3DTADDRESS_WRAP);dev->SetSamplerState(0,D3DSAMP_ADDRESSV,D3DTADDRESS_WRAP);
            dev->SetSamplerState(0,D3DSAMP_MINFILTER,D3DTEXF_POINT);dev->SetSamplerState(0,D3DSAMP_MAGFILTER,D3DTEXF_POINT);
            for(int m=0;m<3;++m){
                dev->SetSamplerState(0,D3DSAMP_MIPFILTER,m);dev->Clear(0,NULL,D3DCLEAR_TARGET,0xff000000,1,0);
                dev->BeginScene(); HRESULT dh=dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,q,sizeof(V));dev->EndScene();
                sample_bb(dev,160,120,&r,&g,&b);
                printf("[13m.%d.%d] managed mip hr=%08lx draw=%08lx pixel=(%d,%d,%d) %s\n",f,m,mh,dh,r,g,b,SUCCEEDED(mh)&&SUCCEEDED(dh)&&b<5&&(m?(g>250&&r<5):(r>250&&g<5))?"PASS":"FAIL");
            }
            dev->SetTexture(0,NULL);if(mt)mt->Release();
        }
        dev->SetSamplerState(0,D3DSAMP_MIPFILTER,D3DTEXF_NONE);dev->SetSamplerState(0,D3DSAMP_ADDRESSU,D3DTADDRESS_CLAMP);dev->SetSamplerState(0,D3DSAMP_ADDRESSV,D3DTADDRESS_CLAMP);
    }

    /* DX9 fixed function, stride 20, POSITION float3 and TEXCOORD at 12.
     * Only the bottom right texel is colored. XRGB has a zero unused byte. */
    {
        struct XyzUv { float x, y, z, u, v; };
        static const XyzUv quad[] = {
            {-1, 1, 0.5f, 0, 0}, {1, 1, 0.5f, 1, 0},
            {-1,-1, 0.5f, 0, 1}, {1,-1, 0.5f, 1, 1}
        };
        IDirect3DTexture9 *t = NULL;
        D3DLOCKED_RECT lr;
        hr = dev->CreateTexture(2, 2, 1, D3DUSAGE_DYNAMIC, D3DFMT_X8R8G8B8,
                                D3DPOOL_DEFAULT, &t, NULL);
        if (SUCCEEDED(hr)) hr = t->LockRect(0, &lr, NULL, 0);
        if (SUCCEEDED(hr)) {
            DWORD *bottom = (DWORD *)((BYTE *)lr.pBits + lr.Pitch);
            ((DWORD *)lr.pBits)[0] = ((DWORD *)lr.pBits)[1] = bottom[0] = 0;
            bottom[1] = 0x004080FFu;
            hr = t->UnlockRect(0);
        }
        if (SUCCEEDED(hr)) hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1, 0);
        if (SUCCEEDED(hr)) hr = dev->BeginScene();
        if (SUCCEEDED(hr)) {
            dev->SetVertexShader(NULL);
            dev->SetPixelShader(NULL);
            dev->SetRenderState(D3DRS_LIGHTING, FALSE);
            dev->SetRenderState(D3DRS_ZENABLE, FALSE);
            dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            hr = dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
            if (SUCCEEDED(hr)) hr = dev->SetTexture(0, t);
            if (SUCCEEDED(hr)) hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(XyzUv));
            dev->EndScene();
        }
        sample_bb(dev, 240, 180, &r, &g, &b);
        printf("[14] FF XYZ/UV XRGB(64,128,255) hr=0x%08lx pixel=(%d,%d,%d) %s\n",
               (unsigned long)hr, r, g, b,
               SUCCEEDED(hr) && r == 64 && g == 128 && b == 255 ? "PASS" : "FAIL");
        /* One-stage SELECTARG1 texture RGB + alpha ignores ARG2. Test
         * the native HUD state with an actual translucent ARGB texel. */
        {
            IDirect3DTexture9 *argb = NULL;
            HRESULT ahr = dev->CreateTexture(2, 2, 1, D3DUSAGE_DYNAMIC,
                                            D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &argb, NULL);
            if (SUCCEEDED(ahr)) ahr = argb->LockRect(0, &lr, NULL, 0);
            if (SUCCEEDED(ahr)) {
                DWORD *row = (DWORD *)((BYTE *)lr.pBits + lr.Pitch);
                ((DWORD *)lr.pBits)[0] = ((DWORD *)lr.pBits)[1] = row[0] = row[1] = 0x8080C0FFu;
                ahr = argb->UnlockRect(0);
            }
            if (SUCCEEDED(ahr)) ahr = dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1, 0);
            if (SUCCEEDED(ahr)) ahr = dev->BeginScene();
            if (SUCCEEDED(ahr)) {
                dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_SPECULAR);
                dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_SPECULAR);
                dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
                ahr = dev->SetTexture(0, argb);
                if (SUCCEEDED(ahr)) ahr = dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(XyzUv));
                dev->EndScene();
            }
            sample_bb(dev, 160, 120, &r, &g, &b);
            printf("[14a] FF texture-only ignored SPECULAR (64,96,128) hr=0x%08lx pixel=(%d,%d,%d) %s\n",
                   (unsigned long)ahr, r, g, b,
                   SUCCEEDED(ahr) && r >= 63 && r <= 65 && g >= 95 && g <= 97 && b >= 127 && b <= 129 ? "PASS" : "FAIL");
            dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_CURRENT);
            dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
            dev->SetTexture(0, t);
            if (argb) argb->Release();
        }
        /* Reproduce 3DMark06 loading state's TL texture factor multiply:
         * XRGB unused byte must be opaque, factor applies to RGB and alpha. */
        {
            struct TlUv { float x,y,z,rhw,u,v; };
            static const TlUv tl[]={{0,0,.5f,1,0,0},{320,0,.5f,1,1,0},{0,240,.5f,1,0,1},{320,240,.5f,1,1,1}};
            DWORD factors[]={0xffffffffu,0x8080ff40u};
            int ex[2][3]={{64,128,255},{16,64,32}};
            for(int k=0;k<2;++k){
                HRESULT qhr=dev->Clear(0,NULL,D3DCLEAR_TARGET,0xff000000u,1,0);
                if(SUCCEEDED(qhr))qhr=dev->BeginScene();
                if(SUCCEEDED(qhr)){
                    dev->SetFVF(D3DFVF_XYZRHW|D3DFVF_TEX1);
                    dev->SetTexture(0,t);
                    dev->SetRenderState(D3DRS_TEXTUREFACTOR,factors[k]);
                    dev->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_MODULATE);
                    dev->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_TEXTURE);
                    dev->SetTextureStageState(0,D3DTSS_COLORARG2,D3DTA_TFACTOR);
                    dev->SetTextureStageState(0,D3DTSS_ALPHAOP,D3DTOP_MODULATE);
                    dev->SetTextureStageState(0,D3DTSS_ALPHAARG1,D3DTA_TEXTURE);
                    dev->SetTextureStageState(0,D3DTSS_ALPHAARG2,D3DTA_TFACTOR);
                    dev->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE);
                    qhr=dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,tl,sizeof(TlUv));
                    dev->EndScene();
                }
                sample_bb(dev,240,180,&r,&g,&b);
                printf("[14b.%d] TL XRGB*TFACTOR %08lx expected=(%d,%d,%d) got=(%d,%d,%d) hr=%08lx %s\n",k,(unsigned long)factors[k],ex[k][0],ex[k][1],ex[k][2],r,g,b,(unsigned long)qhr,SUCCEEDED(qhr)&&abs(r-ex[k][0])<=1&&abs(g-ex[k][1])<=1&&abs(b-ex[k][2])<=1?"PASS":"FAIL");
            }
            dev->SetFVF(D3DFVF_XYZ|D3DFVF_TEX1);
            dev->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1);
            dev->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_TEXTURE);
            dev->SetTextureStageState(0,D3DTSS_ALPHAOP,D3DTOP_SELECTARG1);
            dev->SetTextureStageState(0,D3DTSS_ALPHAARG1,D3DTA_TEXTURE);
            dev->SetRenderState(D3DRS_TEXTUREFACTOR,0xffffffffu);
        }
        if (SUCCEEDED(hr)) {
            /* Shift the colored quadrant from x=240 to x=80. */
            D3DMATRIX world = {0};
            world._11 = world._22 = world._33 = world._44 = 1.0f;
            world._41 = -1.0f;
            hr = dev->SetTransform(D3DTS_WORLD, &world);
            if (SUCCEEDED(hr)) hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101010u, 1, 0);
            if (SUCCEEDED(hr)) hr = dev->BeginScene();
            if (SUCCEEDED(hr)) {
                hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(XyzUv));
                dev->EndScene();
            }
            sample_bb(dev, 80, 180, &r, &g, &b);
            printf("[15] FF translated XYZ hr=0x%08lx pixel=(%d,%d,%d) %s\n",
                   (unsigned long)hr, r, g, b,
                   SUCCEEDED(hr) && r == 64 && g == 128 && b == 255 ? "PASS" : "FAIL");
        }
        dev->SetTexture(0, NULL);
        if (t) t->Release();
    }

    /* [16] D24S8 Z-buffer occlusion: near green (z=0.2) then far red (z=0.8) */
    {
        IDirect3DSurface9 *ds = NULL, *oldDs = NULL;
        HRESULT hds = dev->CreateDepthStencilSurface(320, 240, D3DFMT_D24S8,
                                                     D3DMULTISAMPLE_NONE, 0, TRUE, &ds, NULL);
        static const VtxClip nearG[3] = {
            { 0.0f,  0.8f, 0.2f, 1.0f, 0xFF00FF00u },
            { 0.8f, -0.8f, 0.2f, 1.0f, 0xFF00FF00u },
            {-0.8f, -0.8f, 0.2f, 1.0f, 0xFF00FF00u },
        };
        static const VtxClip farR[3] = {
            { 0.0f,  0.8f, 0.8f, 1.0f, 0xFFFF0000u },
            { 0.8f, -0.8f, 0.8f, 1.0f, 0xFFFF0000u },
            {-0.8f, -0.8f, 0.8f, 1.0f, 0xFFFF0000u },
        };
        if (SUCCEEDED(hds) && ds && vd && vs && ps) {
            dev->GetDepthStencilSurface(&oldDs);
            dev->SetDepthStencilSurface(ds);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            dev->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
            dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
            dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
            hr = dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF101010u, 1.0f, 0);
            if (SUCCEEDED(hr)) hr = dev->BeginScene();
            if (SUCCEEDED(hr)) {
                dev->SetVertexDeclaration(vd);
                dev->SetVertexShader(vs);
                dev->SetPixelShader(ps);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, nearG, sizeof(VtxClip));
                dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, farR, sizeof(VtxClip));
                dev->EndScene();
            }
            sample_bb(dev, 160, 120, &r, &g, &b);
            printf("[16] ZBuf D24S8(0,255,0): hds=0x%08lx hr=0x%08lx got=(%d,%d,%d) %s\n",
                   (unsigned long)hds, (unsigned long)hr, r, g, b,
                   (r == 0 && g == 255 && b == 0) ? "PASS" : "FAIL");
            dev->SetDepthStencilSurface(oldDs);
            if (oldDs) oldDs->Release();
            ds->Release();
        } else {
            printf("[16] ZBuf D24S8 create FAILED hr=0x%08lx\n", (unsigned long)hds);
        }
    }

    /* [17] D3DRS_BLENDFACTOR(0x40404040) over black -> (64,0,0) */
    {
        static const VtxClip redTri[3] = {
            { 0.0f,  0.8f, 0.5f, 1.0f, 0xFFFF0000u },
            { 0.8f, -0.8f, 0.5f, 1.0f, 0xFFFF0000u },
            {-0.8f, -0.8f, 0.5f, 1.0f, 0xFFFF0000u },
        };
        dev->SetRenderState(D3DRS_ZENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_BLENDFACTOR);
        dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
        dev->SetRenderState(D3DRS_BLENDFACTOR, 0x40404040u);
        hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
        if (SUCCEEDED(hr)) hr = dev->BeginScene();
        if (SUCCEEDED(hr)) {
            dev->SetVertexDeclaration(vd);
            dev->SetVertexShader(vs);
            dev->SetPixelShader(ps);
            hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, redTri, sizeof(VtxClip));
            dev->EndScene();
        }
        sample_bb(dev, 160, 120, &r, &g, &b);
        printf("[17] BlendFactor(64,0,0): hr=0x%08lx got=(%d,%d,%d) %s\n",
               (unsigned long)hr, r, g, b,
               (r >= 62 && r <= 66 && g == 0 && b == 0) ? "PASS" : "FAIL");
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        dev->SetRenderState(D3DRS_BLENDFACTOR, 0xFFFFFFFFu);
    }

    /* Read c15..c18 through a matrix instruction, then switch buffer sizes
     * without rewriting the constants for the small shader. */
    bool matrixOk = vd && ps;
    if (matrixOk) {
        IDirect3DVertexShader9 *smallVs = NULL, *largeVs = NULL;
        static const float identity[16] = {
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1
        };
        static const VtxClip red[3] = {
            {0, 0.8f, 0.5f, 1, 0xFFFF0000u},
            {0.8f, -0.8f, 0.5f, 1, 0xFFFF0000u},
            {-0.8f, -0.8f, 0.5f, 1, 0xFFFF0000u}
        };
        // Replace the first mov with m4x4 oPos, v0, c0 (or c15).
        DWORD matrixCode[sizeof(kVs20) / sizeof(kVs20[0]) + 1];
        memcpy(matrixCode, kVs20, 7 * sizeof(DWORD));
        matrixCode[7] = 0x03000014u;
        matrixCode[8] = 0xC00F0000u;
        matrixCode[9] = 0x90E40000u;
        matrixCode[10] = 0xA0E40000u;
        memcpy(matrixCode + 11, kVs20 + 10, 4 * sizeof(DWORD));
        hr = dev->CreateVertexShader(matrixCode, &smallVs);
        matrixCode[10] = 0xA0E4000Fu;
        if (SUCCEEDED(hr)) hr = dev->CreateVertexShader(matrixCode, &largeVs);
        if (SUCCEEDED(hr)) hr = dev->SetVertexDeclaration(vd);
        if (SUCCEEDED(hr)) hr = dev->SetPixelShader(ps);
        if (SUCCEEDED(hr)) hr = dev->SetRenderState(D3DRS_ZENABLE, FALSE);
        if (SUCCEEDED(hr)) hr = dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        if (SUCCEEDED(hr)) hr = dev->SetVertexShaderConstantF(0, identity, 4);
        if (SUCCEEDED(hr)) hr = dev->SetVertexShaderConstantF(15, identity, 4);
        matrixOk = SUCCEEDED(hr);
        for (unsigned pass = 0; matrixOk && pass < 4; ++pass) {
            if (pass == 2) {
                const float translatedRow[4] = {1, 0, 0, 3};
                hr = dev->SetVertexShaderConstantF(15, translatedRow, 1);
            }
            if (SUCCEEDED(hr)) hr = dev->SetVertexShader(pass == 0 || pass == 3 ? smallVs : largeVs);
            if (SUCCEEDED(hr)) hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1, 0);
            if (SUCCEEDED(hr)) hr = dev->BeginScene();
            if (SUCCEEDED(hr)) {
                hr = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, red, sizeof(VtxClip));
                HRESULT end = dev->EndScene();
                if (SUCCEEDED(hr)) hr = end;
            }
            matrixOk = SUCCEEDED(hr) && sample_bb(dev, 160, 120, &r, &g, &b)
                     && r == (pass == 2 ? 0 : 255) && g == 0 && b == 0;
            printf("     matrix pass %u hr=0x%08lx rgb=(%d,%d,%d)\n",
                   pass, (unsigned long)hr, r, g, b);
        }
        dev->SetVertexShader(NULL);
        if (smallVs) smallVs->Release();
        if (largeVs) largeVs->Release();
    }
    printf("[18] Matrix constant buffers %s\n", matrixOk ? "PASS" : "FAIL");
    bool cubeOk = sampleCubeTargets(dev, vd, vs);
    printf("[19] R32F cube render and sample %s\n", cubeOk ? "PASS" : "FAIL");

    if (ps) ps->Release();
    if (vs) vs->Release();
    if (vd) vd->Release();
    dev->Release();
    d3d->Release();
    stats();
    printf("DONE\n");
    return matrixOk && cubeOk ? 0 : 9;
}
