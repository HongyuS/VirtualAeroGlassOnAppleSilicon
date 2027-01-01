/* SPDX-License-Identifier: MIT
 * Native windowed XP D3D9 transfer/presentation regression.
 * Build against the stock runtime using WDK 7.1.
 */
#define WIN32_LEAN_AND_MEAN
#define DIRECT3D_VERSION 0x0900
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
int main()
{
    HMODULE m=LoadLibraryA("C:\\WINDOWS\\system32\\d3d9.dll");
    typedef IDirect3D9 *(WINAPI *CreateFn)(UINT);
    CreateFn create=(CreateFn)GetProcAddress(m,"Direct3DCreate9");
    IDirect3D9 *api=create?create(D3D_SDK_VERSION):NULL;
    if(!api)return 2;
    HWND w=CreateWindowA("STATIC","XP D3D9 windowed presentation probe",WS_OVERLAPPEDWINDOW|WS_VISIBLE,100,100,384,300,0,0,0,0);
    D3DPRESENT_PARAMETERS pp={};
    pp.BackBufferWidth=320; pp.BackBufferHeight=240; pp.BackBufferFormat=D3DFMT_X8R8G8B8;
    pp.BackBufferCount=1; pp.hDeviceWindow=w; pp.SwapEffect=D3DSWAPEFFECT_COPY;pp.Windowed=TRUE;
    pp.PresentationInterval=D3DPRESENT_INTERVAL_IMMEDIATE;
    IDirect3DDevice9 *d=NULL;
    HRESULT hr=api->CreateDevice(0,D3DDEVTYPE_HAL,w,D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,&d);
    if (FAILED(hr)) {printf("CreateDevice=%08lx\n",hr);return 2;}
    IDirect3DSurface9 *bb=NULL,*gpu=NULL,*cpu=NULL,*update=NULL;
    IDirect3DTexture9 *tex=NULL;
    D3DLOCKED_RECT lr={};
    DWORD pixel=0;
    hr=d->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&bb);
    if (SUCCEEDED(hr)) hr=d->CreateTexture(128,96,1,D3DUSAGE_RENDERTARGET,D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&tex,NULL);
    if (SUCCEEDED(hr)) hr=tex->GetSurfaceLevel(0,&gpu);
    if (SUCCEEDED(hr)) hr=d->CreateOffscreenPlainSurface(128,96,D3DFMT_A8R8G8B8,D3DPOOL_SYSTEMMEM,&cpu,NULL);
    if (SUCCEEDED(hr)) hr=d->SetRenderTarget(0,gpu);
    if (SUCCEEDED(hr)) hr=d->Clear(0,NULL,D3DCLEAR_TARGET,0x703563ad,1,0);
    if (SUCCEEDED(hr)) hr=d->SetRenderTarget(0,bb);
    printf("Prepare offscreen rt=%08lx\n",hr);
    if (SUCCEEDED(hr)) hr=d->GetRenderTargetData(gpu,cpu);
    printf("GetRenderTargetData=%08lx\n",hr);
    if (SUCCEEDED(hr)) hr=cpu->LockRect(&lr,NULL,D3DLOCK_READONLY);
    if (SUCCEEDED(hr)) {pixel=*(DWORD*)((BYTE*)lr.pBits+48*lr.Pitch+64*4);cpu->UnlockRect();}
    printf("A8 RT readback hr=%08lx pixel=%08lx expect=703563ad %s\n",hr,pixel,pixel==0x703563ad?"PASS":"FAIL");
    // Upload through the explicit system-memory -> video-memory surface path.
    HRESULT hr2=d->CreateRenderTarget(128,96,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,&update,NULL);
    DWORD uploaded=0;
    if (SUCCEEDED(hr2)) hr2=cpu->LockRect(&lr,NULL,0);
    if (SUCCEEDED(hr2)) {
        for (int y=0;y<96;y++)for(int x=0;x<128;x++) *((DWORD*)((BYTE*)lr.pBits+y*lr.Pitch)+x)=0xff43a36c;
        cpu->UnlockRect();
        hr2=d->UpdateSurface(cpu,NULL,update,NULL);
        printf("UpdateSurface=%08lx\n",hr2);
    }
    if (SUCCEEDED(hr2)) hr2=d->GetRenderTargetData(update,cpu);
    if (SUCCEEDED(hr2)) hr2=cpu->LockRect(&lr,NULL,D3DLOCK_READONLY);
    if (SUCCEEDED(hr2)) {uploaded=*(DWORD*)((BYTE*)lr.pBits+19*lr.Pitch+23*4);cpu->UnlockRect();}
    printf("Surface upload readback hr=%08lx pixel=%08lx expect=ff43a36c %s\n",hr2,uploaded,uploaded==0xff43a36c?"PASS":"FAIL");
    DWORD inRect=0,outside=0;
    HRESULT partial=hr2;
    if (SUCCEEDED(partial)) partial=cpu->LockRect(&lr,NULL,0);
    if (SUCCEEDED(partial)) {
        for (int y=0;y<96;y++) for (int x=0;x<128;x++)
            *((DWORD*)((BYTE*)lr.pBits+y*lr.Pitch)+x)=0xff907121;
        cpu->UnlockRect();
        RECT srcRect={4,7,31,43}; POINT dstPoint={15,16};
        partial=d->UpdateSurface(cpu,&srcRect,update,&dstPoint);
    }
    if (SUCCEEDED(partial)) partial=d->GetRenderTargetData(update,cpu);
    if (SUCCEEDED(partial)) partial=cpu->LockRect(&lr,NULL,D3DLOCK_READONLY);
    if (SUCCEEDED(partial)) {
        inRect=*(DWORD*)((BYTE*)lr.pBits+20*lr.Pitch+17*4);
        outside=*(DWORD*)((BYTE*)lr.pBits+3*lr.Pitch+2*4);
        cpu->UnlockRect();
    }
    const bool partialOk=SUCCEEDED(partial)&&inRect==0xff907121&&outside==0xff43a36c;
    printf("Offset upload hr=%08lx inside=%08lx outside=%08lx %s\n",partial,inRect,outside,partialOk?"PASS":"FAIL");
    // ANGLE-style SECONDARY windowed COPY chain with an explicitly clipped RECT.
    IDirect3DSwapChain9 *chain=NULL; IDirect3DSurface9 *b2=NULL;
    HRESULT hr3=d->CreateAdditionalSwapChain(&pp,&chain);
    if (SUCCEEDED(hr3)) hr3=chain->GetBackBuffer(0,D3DBACKBUFFER_TYPE_MONO,&b2);
    if (SUCCEEDED(hr3)) hr3=d->SetRenderTarget(0,b2);
    if (SUCCEEDED(hr3)) hr3=d->Clear(0,NULL,D3DCLEAR_TARGET,0xff19a264,1,0);
    if (SUCCEEDED(hr3)) hr3=d->SetRenderTarget(0,bb);
    RECT r={0,0,160,150};
    if (SUCCEEDED(hr3)) hr3=chain->Present(&r,&r,NULL,NULL,0);
    Sleep(180);
    POINT pt={80,70}; ClientToScreen(w,&pt); HDC dc=GetDC(NULL); COLORREF actual=GetPixel(dc,pt.x,pt.y); ReleaseDC(NULL,dc);
    printf("Additional COPY Present(rect) hr=%08lx screen=%08lx expect=%08lx %s\n",hr3,actual,RGB(0x19,0xa2,0x64),actual==RGB(0x19,0xa2,0x64)?"PASS":"FAIL");
    if (b2)b2->Release();
    if (chain)chain->Release();
    if (update)update->Release();
    if (cpu)cpu->Release();
    if (gpu)gpu->Release();
    if (tex)tex->Release();
    if (bb)bb->Release();
    d->Release(); api->Release(); DestroyWindow(w); FreeLibrary(m);
    const bool ok = pixel==0x703563ad && uploaded==0xff43a36c && partialOk &&
                    SUCCEEDED(hr3) && actual==RGB(0x19,0xa2,0x64);
    return ok ? 0 : 1;
}
