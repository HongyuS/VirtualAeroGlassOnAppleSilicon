/* SPDX-License-Identifier: MIT
 * Native XP D3D9 FVF/explicit-declaration transitions with PS2.0.  The
 * nontrivial pixel shader distinguishes a hardware PS draw from texture-only
 * fixed-function fallback.  Test XYZRHW plus a FLOAT4 texture coordinate in
 * software and hardware VP, via UP and vertex-buffer draws.
 */
#define WIN32_LEAN_AND_MEAN
#define DIRECT3D_VERSION 0x0900
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
static const DWORD code[] = {0xFFFF0200U, 0x0200001FU, 0x80000000U, 0xB0030000U, 0x0200001FU,
                             0x90000000U, 0xA00F0800U, 0x03000042U, 0x800F0000U, 0xB0E40000U,
                             0xA0E40800U, 0x03000005U, 0x800F0000U, 0x80E40000U, 0xA0E40000U,
                             0x02000001U, 0x800F0800U, 0x80E40000U, 0x0000FFFFU};
struct V
{
    float x, y, z, rhw, u, v, w, q;
};
static const V quad[] = {{0, 0, .5, 1, .25, .25, 0, 1},
                         {320, 0, .5, 1, .25, .25, 0, 1},
                         {0, 240, .5, 1, .25, .25, 0, 1},
                         {320, 240, .5, 1, .25, .25, 0, 1}};
static bool draw(IDirect3DDevice9 *d, const char *tag, bool vb = false)
{
    HRESULT hr = d->Clear(0, 0, D3DCLEAR_TARGET, 0xff242424, 1, 0);
    if (SUCCEEDED(hr))
        hr = d->BeginScene();
    if (SUCCEEDED(hr))
    {
        hr = vb ? d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2)
                : d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(V));
        HRESULT e = d->EndScene();
        if (SUCCEEDED(hr))
            hr = e;
    }
    IDirect3DSurface9 *b = NULL;
    D3DLOCKED_RECT lr = {};
    DWORD pixel = 0;
    if (SUCCEEDED(hr))
        hr = d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &b);
    if (SUCCEEDED(hr))
        hr = b->LockRect(&lr, 0, D3DLOCK_READONLY);
    if (SUCCEEDED(hr))
    {
        pixel = *(DWORD *)((BYTE *)lr.pBits + 120 * lr.Pitch + 160 * 4);
        b->UnlockRect();
    }
    if (b)
        b->Release();
    bool pass = SUCCEEDED(hr) && (pixel & 0xffffff) == 0x00a600;
    printf("%s hr=%08lx pixel=%08lx %s\n", tag, hr, pixel, pass ? "PASS" : "FAIL");
    return pass;
}
int main()
{
    HMODULE m = LoadLibraryA("C:\\WINDOWS\\system32\\d3d9.dll");
    typedef IDirect3D9 *(WINAPI * CF)(UINT);
    CF cf = (CF)GetProcAddress(m, "Direct3DCreate9");
    IDirect3D9 *api = cf(D3D_SDK_VERSION);
    HWND w = CreateWindowA("STATIC", "FVF-PS2", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 384,
                           300, 0, 0, 0, 0);
    int fails = 0;
    for (int mode = 0; mode < 2; mode++)
    {
        IDirect3DDevice9 *d = NULL;
        D3DPRESENT_PARAMETERS pp = {};
        pp.Windowed = TRUE;
        pp.hDeviceWindow = w;
        pp.BackBufferWidth = 320;
        pp.BackBufferHeight = 240;
        pp.BackBufferFormat = D3DFMT_X8R8G8B8;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
        HRESULT hr = api->CreateDevice(0, D3DDEVTYPE_HAL, w,
                                       mode ? D3DCREATE_HARDWARE_VERTEXPROCESSING
                                            : D3DCREATE_SOFTWARE_VERTEXPROCESSING,
                                       &pp, &d);
        printf("mode=%s create=%08lx\n", mode ? "HWVP" : "SWVP", hr);
        if (FAILED(hr))
        {
            fails++;
            continue;
        }
        IDirect3DPixelShader9 *ps = NULL;
        IDirect3DTexture9 *t = NULL;
        IDirect3DVertexDeclaration9 *vd = NULL;
        D3DLOCKED_RECT lr = {};
        static const D3DVERTEXELEMENT9 decl[] = {
            {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITIONT, 0},
            {0, 16, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
            D3DDECL_END()};
        hr = d->CreatePixelShader(code, &ps);
        if (SUCCEEDED(hr))
            hr = d->CreateTexture(4, 4, 1, D3DUSAGE_DYNAMIC, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &t,
                                  0);
        if (SUCCEEDED(hr))
            hr = t->LockRect(0, &lr, 0, 0);
        if (SUCCEEDED(hr))
        {
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++)
                    *(DWORD *)((BYTE *)lr.pBits + y * lr.Pitch + x * 4) = 0xff42a66d;
            hr = t->UnlockRect(0);
        }
        if (SUCCEEDED(hr))
            hr = d->SetVertexShader(0);
        if (SUCCEEDED(hr))
            hr = d->SetPixelShader(ps);
        const float k[4] = {0, 1, 0, 1};
        if (SUCCEEDED(hr))
            hr = d->SetPixelShaderConstantF(0, k, 1);
        if (SUCCEEDED(hr))
            hr = d->SetTexture(0, t);
        if (SUCCEEDED(hr))
            hr = d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        if (SUCCEEDED(hr))
            hr = d->SetRenderState(D3DRS_ZENABLE, FALSE);
        if (SUCCEEDED(hr))
            hr = d->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE4(0));
        if (FAILED(hr))
        {
            printf("setup=%08lx\n", hr);
            fails++;
        }
        else
        {
            fails += !draw(d, "FVF to PS2");
            IDirect3DVertexBuffer9 *vbuf = NULL;
            VOID *dst = NULL;
            hr = d->CreateVertexBuffer(sizeof(quad), 0, 0, D3DPOOL_DEFAULT, &vbuf, 0);
            if (SUCCEEDED(hr))
                hr = vbuf->Lock(0, sizeof(quad), &dst, 0);
            if (SUCCEEDED(hr))
            {
                memcpy(dst, quad, sizeof(quad));
                hr = vbuf->Unlock();
            }
            if (SUCCEEDED(hr))
                hr = d->SetStreamSource(0, vbuf, 0, sizeof(V));
            if (SUCCEEDED(hr))
                hr = d->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE4(0));
            fails += FAILED(hr) || !draw(d, "FVF VB to PS2", true);
            if (vbuf)
                vbuf->Release();
            hr = d->CreateVertexDeclaration(decl, &vd);
            if (SUCCEEDED(hr))
                hr = d->SetVertexDeclaration(vd);
            fails += FAILED(hr) || !draw(d, "Explicit declaration");
            hr = d->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE4(0));
            fails += FAILED(hr) || !draw(d, "Return to FVF");
        }
        if (vd)
            vd->Release();
        if (t)
            t->Release();
        if (ps)
            ps->Release();
        d->Release();
    }
    DestroyWindow(w);
    api->Release();
    return fails ? 1 : 0;
}
