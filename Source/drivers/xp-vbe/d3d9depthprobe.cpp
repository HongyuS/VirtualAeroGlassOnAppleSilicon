/* SPDX-License-Identifier: MIT
 * Native D3D9 HAL depth-bias sign, magnitude and cache reset probes.
 * D24 emulation on floating-depth Metal is tested at z=.875, where the
 * logical D24 increment and physical float increment agree to one ULP.
 * This does not assert exact D24 bias across all depth exponents.
 */
#define WIN32_LEAN_AND_MEAN
#define DIRECT3D_VERSION 0x0900
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
static const unsigned W=64,H=64;
static DWORD bits(float f) { DWORD u; memcpy(&u,&f,4); return u; }
static HRESULT quad(IDirect3DDevice9 *d,float z,float slope,DWORD color) {
    struct V{float x,y,z,rhw;DWORD c;};
    V v[4]={{-.5f,-.5f,z,1,color},{W-.5f,-.5f,z+slope,1,color},
            {-.5f,H-.5f,z,1,color},{W-.5f,H-.5f,z+slope,1,color}};
    return d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,v,sizeof(V));
}
static bool test(IDirect3DDevice9 *d,const char *name,float delta,float bias,float slopeBias,float planeSlope,DWORD want) {
    HRESULT hr=d->Clear(0,NULL,D3DCLEAR_TARGET|D3DCLEAR_ZBUFFER,0xff101010,1,0);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_DEPTHBIAS,0);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS,0);
    if(SUCCEEDED(hr))hr=d->BeginScene();
    if(FAILED(hr))return false;
    hr=quad(d,.875f,planeSlope,0xffff0000);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_DEPTHBIAS,bits(bias));
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS,bits(slopeBias));
    if(SUCCEEDED(hr))hr=quad(d,.875f+delta,planeSlope,0xff00ff00);
    HRESULT end=d->EndScene();if(SUCCEEDED(hr))hr=end;
    IDirect3DSurface9 *bb=NULL;D3DLOCKED_RECT lr={};DWORD pixel=0;
    if(SUCCEEDED(hr))hr=d->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&bb);
    if(SUCCEEDED(hr))hr=bb->LockRect(&lr,NULL,D3DLOCK_READONLY);
    if(SUCCEEDED(hr)){pixel=*(DWORD *)((BYTE *)lr.pBits+32*lr.Pitch+32*4);bb->UnlockRect();}
    if(bb)bb->Release();
    bool ok=SUCCEEDED(hr)&&(pixel&0xffffff)==want;
    printf("%s hr=%08lx got=%08lx want=%08lx %s\n",name,(unsigned long)hr,(unsigned long)(pixel&0xffffff),(unsigned long)want,ok?"PASS":"FAIL");
    return ok;
}
int main() {
    char path[MAX_PATH];GetSystemDirectoryA(path,MAX_PATH);strcat(path,"\\d3d9.dll");
    HMODULE m=LoadLibraryA(path);typedef IDirect3D9 *(WINAPI *Create9)(UINT);
    Create9 fn=m?(Create9)GetProcAddress(m,"Direct3DCreate9"):NULL;
    IDirect3D9 *api=fn?fn(D3D_SDK_VERSION):NULL;
    HWND wnd=CreateWindowA("STATIC","XPDM depth bias",WS_OVERLAPPEDWINDOW|WS_VISIBLE,20,20,128,128,NULL,NULL,GetModuleHandleA(NULL),NULL);
    if(!api||!wnd)return 2;
    const D3DFORMAT fmts[]={D3DFMT_D16,D3DFMT_D24S8,D3DFMT_D32F_LOCKABLE};
    const char *names[]={"D16","D24S8","D32F_LOCKABLE"};
    const DWORD R=0xff0000,G=0x00ff00;
    int failed=0,required=0,passed=0;
    for(unsigned i=0;i<3;i++) {
        D3DPRESENT_PARAMETERS pp={};pp.Windowed=TRUE;pp.hDeviceWindow=wnd;
        pp.BackBufferWidth=W;pp.BackBufferHeight=H;pp.BackBufferFormat=D3DFMT_X8R8G8B8;
        pp.SwapEffect=D3DSWAPEFFECT_DISCARD;pp.Flags=D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
        pp.EnableAutoDepthStencil=TRUE;pp.AutoDepthStencilFormat=fmts[i];
        IDirect3DDevice9 *d=NULL;
        HRESULT hr=api->CreateDevice(0,D3DDEVTYPE_HAL,wnd,D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,&d);
        printf("FORMAT %s create=%08lx\n",names[i],(unsigned long)hr);
        if(FAILED(hr)||!d){if(i<2)failed++;else printf("D32F unsupported; no exact float-depth claim\n");continue;}
        if(i==2){printf("D32F accepted by runtime; driver maps non-D16 to logical D24, not native float. Not counted as native float coverage.\n");d->Release();continue;}
        hr=d->SetRenderState(D3DRS_LIGHTING,FALSE);
        if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE);
        if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_ZENABLE,D3DZB_TRUE);
        if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_ZWRITEENABLE,TRUE);
        if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_ZFUNC,D3DCMP_LESSEQUAL);
        if(SUCCEEDED(hr))hr=d->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1);
        if(SUCCEEDED(hr))hr=d->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_DIFFUSE);
        if(SUCCEEDED(hr))hr=d->SetFVF(D3DFVF_XYZRHW|D3DFVF_DIFFUSE);
        if(FAILED(hr)){failed++;d->Release();continue;}
        /* Use >= 1 physical D16 unit to avoid a same-quantized-depth
         * result, but below two units of bias. */
        const float bias=1.f/32768.f,nearBias=1.f/65536.f,farBias=1.f/8192.f;
        passed+=test(d,"zero equal",0,0,0,0,G);required++;
        passed+=test(d,"positive equal",0,bias,0,0,R);required++;
        passed+=test(d,"positive slightly nearer",-nearBias,bias,0,0,R);required++;
        passed+=test(d,"positive far nearer",-farBias,bias,0,0,G);required++;
        passed+=test(d,"negative slightly farther",nearBias,-bias,0,0,G);required++;
        passed+=test(d,"negative far farther",farBias,-bias,0,0,R);required++;
        passed+=test(d,"slope positive equal",0,0,1.f,.05f,R);required++;
        passed+=test(d,"slope negative equal",0,0,-1.f,.05f,G);required++;
        passed+=test(d,"reset zero equal",0,0,0,0,G);required++;
        d->Release();
    }
    api->Release();DestroyWindow(wnd);FreeLibrary(m);
    printf("SUMMARY_DEPTH %d/%d required setupFailures=%d\n",passed,required,failed);
    return failed||required!=18||passed!=required?1:0;
}
