/* SPDX-License-Identifier: MIT
 * Native XP D3D9 EVENT query regression. No app-local D3D wrapper.
 */
#define WIN32_LEAN_AND_MEAN
#define DIRECT3D_VERSION 0x0900
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>

typedef IDirect3D9 *(WINAPI *PFN_CREATE9)(UINT);

static bool issue(IDirect3DDevice9 *dev, IDirect3DQuery9 *q, D3DCOLOR color)
{
    HRESULT hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, color, 1.0f, 0);
    if (SUCCEEDED(hr)) hr = q->Issue(D3DISSUE_END);
    printf("Clear + Issue(END) hr=%08lx\n", (ULONG)hr);
    return SUCCEEDED(hr);
}

static bool wait_event(IDirect3DQuery9 *q)
{
    HRESULT hr;
    BOOL done = FALSE;
    DWORD start = GetTickCount();
    ULONG pending = 0;
    do {
        hr = q->GetData(&done, sizeof(done), D3DGETDATA_FLUSH);
        if (hr != S_FALSE) break;
        ++pending;
        Sleep(1);
    } while (GetTickCount() - start < 3000);
    printf("Event GetData hr=%08lx done=%d pending=%lu time=%lu ms\n",
           (ULONG)hr, done, pending, GetTickCount() - start);
    return hr == S_OK && done == TRUE;
}

int main()
{
    char path[MAX_PATH];
    UINT n = GetSystemDirectoryA(path, MAX_PATH);
    if (!n || n + 10 >= MAX_PATH) return 2;
    lstrcatA(path, "\\d3d9.dll");
    HMODULE dll = LoadLibraryA(path);
    if (!dll) return 2;
    PFN_CREATE9 create = (PFN_CREATE9)GetProcAddress(dll, "Direct3DCreate9");
    IDirect3D9 *api = create ? create(D3D_SDK_VERSION) : NULL;
    if (!api) return 2;
    printf("Native runtime: %s\n", path);

    HWND w = CreateWindowA("STATIC", "XP D3D9 EVENT probe",
                          WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                          80, 80, 352, 292, NULL, NULL, NULL, NULL);
    D3DPRESENT_PARAMETERS pp = {};
    pp.BackBufferWidth = 320;
    pp.BackBufferHeight = 240;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1;
    pp.hDeviceWindow = w;
    pp.SwapEffect = D3DSWAPEFFECT_COPY;
    pp.Windowed = TRUE;
    pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    IDirect3DDevice9 *dev = NULL;
    HRESULT hr = api->CreateDevice(0, D3DDEVTYPE_HAL, w,
        D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    printf("CreateDevice HAL/COPY/windowed hr=%08lx\n", (ULONG)hr);
    if (FAILED(hr) || !dev) return 2;
    HRESULT cap = dev->CreateQuery(D3DQUERYTYPE_EVENT, NULL);
    HRESULT occ = dev->CreateQuery(D3DQUERYTYPE_OCCLUSION, NULL);
    printf("EVENT availability hr=%08lx; OCCLUSION hr=%08lx\n", (ULONG)cap, (ULONG)occ);
    IDirect3DQuery9 *a = NULL, *b = NULL;
    hr = dev->CreateQuery(D3DQUERYTYPE_EVENT, &a);
    printf("Create EVENT object hr=%08lx\n", (ULONG)hr);
    if (FAILED(hr) || !a || FAILED(dev->CreateQuery(D3DQUERYTYPE_EVENT, &b)) ||
        !b || cap != S_OK || occ != D3DERR_NOTAVAILABLE) return 1;

    bool ok = a->GetDataSize() == sizeof(BOOL) &&
              issue(dev, a, D3DCOLOR_XRGB(7, 19, 31)) &&
              issue(dev, b, D3DCOLOR_XRGB(23, 89, 173)) &&
              wait_event(b) && wait_event(a);
    ok = issue(dev, a, D3DCOLOR_XRGB(31, 63, 127)) && wait_event(a) && ok;
    IDirect3DSurface9 *bb = NULL;
    D3DLOCKED_RECT lr = {};
    hr = dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (SUCCEEDED(hr)) hr = bb->LockRect(&lr, NULL, D3DLOCK_READONLY);
    DWORD pixel = 0;
    if (SUCCEEDED(hr) && lr.pBits) {
        pixel = *(const DWORD *)((const BYTE *)lr.pBits + 120 * lr.Pitch + 160 * 4) & 0xffffff;
        bb->UnlockRect();
    }
    printf("Backbuffer pixel=%06lx expected=1f3f7f lock hr=%08lx\n", pixel, (ULONG)hr);
    ok = ok && pixel == 0x1f3f7f;
    if (bb) bb->Release();
    // Release a pending query without waiting, then make another one.
    ok = issue(dev, b, D3DCOLOR_XRGB(8, 16, 32)) && ok;
    b->Release();
    a->Release();
    dev->Release();
    api->Release();
    if (w) DestroyWindow(w);
    FreeLibrary(dll);
    printf("D3D9 EVENT probe: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
