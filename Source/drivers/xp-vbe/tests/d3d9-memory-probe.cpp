/* SPDX-License-Identifier: MIT
 * Native XP D3D9 accounting and ordinary resource-lifetime regression.
 * These are application-level HAL allocations, not malformed kernel requests.
 */
#define WIN32_LEAN_AND_MEAN
#define DIRECTDRAW_VERSION 0x0700
#include <windows.h>
#include <d3d9.h>
#include <ddraw.h>
#include <stdio.h>

typedef IDirect3D9 *(WINAPI *Create9)(UINT);
typedef HRESULT (WINAPI *CreateDD)(GUID *, LPVOID *, REFIID, IUnknown *);
static const GUID dd7 = {0x15e65ec0,0x3b9c,0x11d2,{0xb9,0x2f,0x00,0x60,0x97,0x97,0xea,0x5b}};
static const unsigned Capacity = 5000;
static IUnknown *resources[Capacity];

static ULONGLONG AvailVirtualMiB()
{
    MEMORYSTATUSEX m = {0};
    m.dwLength = sizeof(m);
    return GlobalMemoryStatusEx(&m) ? (m.ullAvailVirtual >> 20) : 0;
}

static void Memory(const char *label)
{
    MEMORYSTATUSEX m = {0};
    m.dwLength = sizeof(m);
    if (GlobalMemoryStatusEx(&m))
        printf("%s phys=%I64u/%I64u MiB virtual=%I64u/%I64u MiB page=%I64u/%I64u MiB\n",
               label, m.ullAvailPhys >> 20, m.ullTotalPhys >> 20,
               m.ullAvailVirtual >> 20, m.ullTotalVirtual >> 20,
               m.ullAvailPageFile >> 20, m.ullTotalPageFile >> 20);
}

static void Budget(IDirect3DDevice9 *dev, IDirectDraw7 *dd, const char *label)
{
    printf("%s D3D9 available=%u B\n", label, dev->GetAvailableTextureMem());
    if (!dd) return;
    const DWORD classes[] = {
        DDSCAPS_VIDEOMEMORY, DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM,
        DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM | DDSCAPS_TEXTURE,
        DDSCAPS_VIDEOMEMORY | DDSCAPS_NONLOCALVIDMEM | DDSCAPS_TEXTURE
    };
    for (unsigned i = 0; i < sizeof(classes)/sizeof(classes[0]); ++i) {
        DDSCAPS2 caps = {0};
        DWORD total = 0, free = 0;
        caps.dwCaps = classes[i];
        HRESULT hr = dd->GetAvailableVidMem(&caps, &total, &free);
        printf("%s DD7 caps=%08lx hr=%08lx total=%lu free=%lu B\n",
               label, (unsigned long)caps.dwCaps, (unsigned long)hr,
               (unsigned long)total, (unsigned long)free);
    }
}

/* Reuse the existing release-safe aggregate stats ABI. */
static void Stats(const char *label)
{
    DWORD v[39]={0};
    HDC dc=GetDC(NULL);
    int ok=dc?ExtEscape(dc,0x56414703,0,NULL,sizeof(v),(LPSTR)v):0;
    if (dc) ReleaseDC(NULL,dc);
    if (ok>0 && v[14]>=0x11458)
        printf("%s rev=%lx owned=%lu ownedKiB=%lu ctxLive=%lu liveSurfaces=%lu allocFail=%lu\n",
               label,v[14],v[30],v[31],v[35],v[38],v[33]);
}

static bool Pass(IDirect3DDevice9 *dev, bool verts, D3DPOOL pool,
                 UINT *outBefore, UINT *outLive, UINT *outAfter,
                 ULONGLONG *outVirtRetained)
{
    unsigned i = 0;
    HRESULT hr = S_OK;
    const ULONGLONG virtBefore = AvailVirtualMiB();
    const UINT before = dev->GetAvailableTextureMem();
    for (; i < Capacity; ++i) {
        if (verts) {
            IDirect3DVertexBuffer9 *vb = NULL;
            hr = dev->CreateVertexBuffer(64*1024, D3DUSAGE_WRITEONLY, 0, pool, &vb, NULL);
            if (FAILED(hr)) break;
            resources[i] = vb;
        } else {
            IDirect3DTexture9 *tex = NULL;
            hr = dev->CreateTexture(64,64,1,0,D3DFMT_A8R8G8B8,pool,&tex,NULL);
            if (FAILED(hr)) break;
            resources[i] = tex;
        }
    }
    const UINT live = dev->GetAvailableTextureMem();
    Stats("while-live");
    for (unsigned n = i; n; --n) { resources[n-1]->Release(); resources[n-1] = NULL; }
    const UINT after = dev->GetAvailableTextureMem();
    const ULONGLONG virtAfter = AvailVirtualMiB();
    const ULONGLONG retained = virtBefore > virtAfter ? virtBefore - virtAfter : 0;
    printf("%s pool=%u count=%u/%u firstFailure=%08lx available(before/live/released)=%u/%u/%u\n",
           verts ? "VB 64KiB" : "texture 16KiB", (unsigned)pool, i, Capacity,
           (unsigned long)hr, before, live, after);
    Memory("post-release");
    Stats("after-resources");
    if (outBefore) *outBefore = before;
    if (outLive) *outLive = live;
    if (outAfter) *outAfter = after;
    if (outVirtRetained) *outVirtRetained = retained;
    return i == Capacity;
}

int main(int argc, char **)
{
    wchar_t system[MAX_PATH];
    UINT n = GetSystemDirectoryW(system, MAX_PATH);
    if (!n || n >= MAX_PATH-12) return 2;
    wchar_t dll9[MAX_PATH], dllDD[MAX_PATH];
    wsprintfW(dll9,L"%s\\d3d9.dll",system); wsprintfW(dllDD,L"%s\\ddraw.dll",system);
    HMODULE lib = LoadLibraryW(dll9), ddLib = LoadLibraryW(dllDD);
    Create9 create = lib ? (Create9)GetProcAddress(lib,"Direct3DCreate9") : NULL;
    CreateDD createDD = ddLib ? (CreateDD)GetProcAddress(ddLib,"DirectDrawCreateEx") : NULL;
    IDirect3D9 *api = create ? create(D3D_SDK_VERSION) : NULL;
    IDirectDraw7 *dd = NULL;
    IDirect3DDevice9 *dev = NULL;
    HWND window = CreateWindowA("STATIC","XPDM native memory probe",WS_OVERLAPPEDWINDOW,
                                20,20,320,240,NULL,NULL,GetModuleHandle(NULL),NULL);
    if (createDD && SUCCEEDED(createDD(NULL,(LPVOID*)&dd,dd7,NULL)))
        if (FAILED(dd->SetCooperativeLevel(window,DDSCL_NORMAL))) { dd->Release(); dd=NULL; }
    D3DPRESENT_PARAMETERS p = {0};
    p.Windowed = TRUE; p.hDeviceWindow = window; p.BackBufferWidth = 128;
    p.BackBufferHeight = 128; p.BackBufferFormat = D3DFMT_X8R8G8B8;
    p.SwapEffect = D3DSWAPEFFECT_DISCARD;
    HRESULT hr = api && window ? api->CreateDevice(0,D3DDEVTYPE_HAL,window,
                                                   D3DCREATE_HARDWARE_VERTEXPROCESSING,&p,&dev) : E_FAIL;
    D3DADAPTER_IDENTIFIER9 id = {0};
    D3DDISPLAYMODE mode = {0};
    if (api) { api->GetAdapterIdentifier(0,0,&id); api->GetAdapterDisplayMode(0,&mode); }
    printf("native HAL create=%08lx driver=%s ver=%08lx:%08lx display=%ux%u/%u\n",
           (unsigned long)hr,id.Driver,(unsigned long)id.DriverVersion.HighPart,
           (unsigned long)id.DriverVersion.LowPart,mode.Width,mode.Height,mode.RefreshRate);
    bool ok = SUCCEEDED(hr);
    if (ok) {
        Memory("initial");
        Budget(dev,dd,"initial");
        if (argc > 1) {
            UINT texBefore = 0, texLive = 0, texAfter = 0;
            ULONGLONG texRetained = 0;
            const bool vb = Pass(dev,true,D3DPOOL_DEFAULT,NULL,NULL,NULL,NULL);
            const bool t = Pass(dev,false,D3DPOOL_DEFAULT,&texBefore,&texLive,&texAfter,&texRetained);
            const bool m = Pass(dev,false,D3DPOOL_MANAGED,NULL,NULL,NULL,NULL);
            IDirect3DVertexBuffer9 *dynVb = NULL;
            HRESULT dynHr = dev->CreateVertexBuffer(8*1024*1024,
                                                    D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY,
                                                    0, D3DPOOL_DEFAULT, &dynVb, NULL);
            if (dynVb) dynVb->Release();
            /* Verify driver-owned D3DPOOL_DEFAULT textures decrement and restore
             * GetAvailableTextureMem() and release EngAllocPrivateUserMem VA. */
            const bool budgetTracked = (texBefore < 128U*1024U*1024U) ||
                                       (texLive < texBefore && texAfter == texBefore);
            printf("dynamic-8MiB-VB hr=%08lx texVirtRetained=%I64u MiB budgetTracked=%d\n",
                   (unsigned long)dynHr, texRetained, budgetTracked ? 1 : 0);
            ok = vb && t && m && SUCCEEDED(dynHr) && texRetained <= 16 && budgetTracked;
        }
        Budget(dev,dd,"final");
    }
    if (dev) dev->Release();
    if (dd) dd->Release();
    if (window) DestroyWindow(window);
    if (api) api->Release();
    if (ddLib) FreeLibrary(ddLib);
    if (lib) FreeLibrary(lib);
    Memory("post-device-release");
    Stats("after-device");
    return ok ? 0 : 1;
}
