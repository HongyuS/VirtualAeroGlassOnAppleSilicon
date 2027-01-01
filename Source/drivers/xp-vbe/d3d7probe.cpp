
#define WIN32_LEAN_AND_MEAN
#define DIRECTDRAW_VERSION 0x0700
#define DIRECT3D_VERSION 0x0700
#define INITGUID
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
typedef HRESULT (WINAPI *PFN_DDCreateEx)(GUID *,LPVOID*,REFIID,IUnknown*);
static HRESULT makeTex(IDirectDraw7 *dd, IDirectDrawSurface7 **tex, bool light,DWORD cap=DDSCAPS_VIDEOMEMORY,DWORD *outCaps=NULL)
{
    DDSURFACEDESC2 sd={};sd.dwSize=sizeof(sd);
    sd.dwFlags=DDSD_CAPS|DDSD_WIDTH|DDSD_HEIGHT|DDSD_PIXELFORMAT;
    sd.dwWidth=4;sd.dwHeight=4;sd.ddsCaps.dwCaps=DDSCAPS_TEXTURE|cap;
    sd.ddpfPixelFormat.dwSize=sizeof(DDPIXELFORMAT);sd.ddpfPixelFormat.dwFlags=DDPF_RGB|DDPF_ALPHAPIXELS;
    sd.ddpfPixelFormat.dwRGBBitCount=32;sd.ddpfPixelFormat.dwRBitMask=0xff0000;
    sd.ddpfPixelFormat.dwGBitMask=0xff00;sd.ddpfPixelFormat.dwBBitMask=0xff;
    sd.ddpfPixelFormat.dwRGBAlphaBitMask=0xff000000u;
    HRESULT hr=dd->CreateSurface(&sd,tex,NULL);
    if(SUCCEEDED(hr)&&outCaps){DDSCAPS2 c={};if(SUCCEEDED((*tex)->GetCaps(&c)))*outCaps=c.dwCaps;}
    DDSURFACEDESC2 lock={};lock.dwSize=sizeof(lock);
    if(SUCCEEDED(hr))hr=(*tex)->Lock(NULL,&lock,DDLOCK_WAIT,NULL);
    if(SUCCEEDED(hr)){
       for(int y=0;y<4;++y)for(int x=0;x<4;++x)
           ((DWORD*)((BYTE*)lock.lpSurface+y*lock.lPitch))[x]=light?(x<2?0xffff00ffu:0xff808080u):0xff4080c0u;
       hr=(*tex)->Unlock(NULL);
    }
    return hr;
}
static LRESULT CALLBACK wndproc(HWND h,UINT m,WPARAM w,LPARAM l){return DefWindowProc(h,m,w,l);}
int main(int argc,char **argv){
    HMODULE dll=LoadLibraryA("ddraw.dll");if(!dll)return 1;
    char path[MAX_PATH]={};GetModuleFileNameA(dll,path,MAX_PATH);printf("Loaded %s\n",path);
    PFN_DDCreateEx fn=(PFN_DDCreateEx)GetProcAddress(dll,"DirectDrawCreateEx");if(!fn)return 2;
    WNDCLASSA wc={};wc.lpfnWndProc=wndproc;wc.hInstance=GetModuleHandleA(NULL);wc.lpszClassName="VagDD7Tc";
    RegisterClassA(&wc);HWND wnd=CreateWindowA(wc.lpszClassName,"D3D7 UV test",WS_POPUP,0,0,320,240,NULL,NULL,wc.hInstance,NULL);
    IDirectDraw7 *dd=NULL;IDirectDrawSurface7 *rt=NULL,*t[2]={};IDirect3D7 *d3d=NULL;IDirect3DDevice7 *dev=NULL;
    HRESULT hr=fn(NULL,(void**)&dd,IID_IDirectDraw7,NULL);
    printf("DDCreate %08lx\n",hr);
    if(SUCCEEDED(hr))hr=dd->SetCooperativeLevel(wnd,DDSCL_NORMAL);
    if(SUCCEEDED(hr))hr=dd->QueryInterface(IID_IDirect3D7,(void**)&d3d);
    printf("D3D7 query %08lx\n",hr);
    DDSURFACEDESC2 sd={};sd.dwSize=sizeof(sd);sd.dwFlags=DDSD_CAPS|DDSD_WIDTH|DDSD_HEIGHT;
    sd.dwWidth=320;sd.dwHeight=240;sd.ddsCaps.dwCaps=DDSCAPS_OFFSCREENPLAIN|DDSCAPS_3DDEVICE|DDSCAPS_VIDEOMEMORY;
    if(SUCCEEDED(hr))hr=dd->CreateSurface(&sd,&rt,NULL);
    if(SUCCEEDED(hr))hr=d3d->CreateDevice(IID_IDirect3DTnLHalDevice,rt,&dev);
    printf("D3D7 TnL device %08lx\n",hr);
    if(FAILED(hr))return 3;
    D3DDEVICEDESC7 caps={};hr=dev->GetCaps(&caps);
    printf("DEV caps=%08lx TEXSYSTEM=%u TEXVIDEO=%u TEXNONLOCAL=%u\n",caps.dwDevCaps,!!(caps.dwDevCaps&D3DDEVCAPS_TEXTURESYSTEMMEMORY),!!(caps.dwDevCaps&D3DDEVCAPS_TEXTUREVIDEOMEMORY),!!(caps.dwDevCaps&D3DDEVCAPS_TEXTURENONLOCALVIDMEM));
    printf("D3D7 caps hr=%08lx FVF=%08lx ops=%08lx stages=%u textures=%u\n",hr,caps.dwFVFCaps,caps.dwTextureOpCaps,caps.wMaxTextureBlendStages,caps.wMaxSimultaneousTextures);
    D3DMATRIX ident={};ident._11=ident._22=ident._33=ident._44=1;
    if(SUCCEEDED(hr))hr=dev->SetTransform(D3DTRANSFORMSTATE_WORLD,&ident);
    if(SUCCEEDED(hr))hr=dev->SetTransform(D3DTRANSFORMSTATE_VIEW,&ident);
    if(SUCCEEDED(hr))hr=dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION,&ident);
    D3DVIEWPORT7 vp={};vp.dwWidth=320;vp.dwHeight=240;vp.dvMaxZ=1;
    if(SUCCEEDED(hr))hr=dev->SetViewport(&vp);
    if(SUCCEEDED(hr))hr=makeTex(dd,&t[0],false);
    if(SUCCEEDED(hr))hr=makeTex(dd,&t[1],true);
    printf("D3D7 tex/create %08lx\n",hr);
    if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_ZENABLE,FALSE);
    if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_CULLMODE,D3DCULL_NONE);
    if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_LIGHTING,FALSE);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_TEXTURE);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_ALPHAOP,D3DTOP_DISABLE);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_MINFILTER,D3DTFN_POINT);
    if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_MAGFILTER,D3DTFG_POINT);
    struct V{float x,y,z,nx,ny,nz,u0,v0,u1,v1;};
    V q[4]={{-1,1,.5f,0,0,1,.25f,.25f,.75f,.25f},
            {1,1,.5f,0,0,1,.25f,.25f,.75f,.25f},
            {-1,-1,.5f,0,0,1,.25f,.25f,.75f,.25f},
            {1,-1,.5f,0,0,1,.25f,.25f,.75f,.25f}};
    bool all=SUCCEEDED(hr);
    DWORD fvf=D3DFVF_XYZ|D3DFVF_NORMAL|D3DFVF_TEX2;
    for(DWORD n=0;n<2&&SUCCEEDED(hr);++n){
        if(SUCCEEDED(hr))hr=dev->Clear(0,NULL,D3DCLEAR_TARGET,0xff000000u,1,0);
        if(SUCCEEDED(hr))hr=dev->BeginScene();
        if(SUCCEEDED(hr)){
            hr=dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE,FALSE);
            if(SUCCEEDED(hr))hr=dev->SetTextureStageState(0,D3DTSS_TEXCOORDINDEX,0);
            if(SUCCEEDED(hr))hr=dev->SetTexture(0,t[0]);
            if(SUCCEEDED(hr))hr=dev->DrawPrimitive(D3DPT_TRIANGLESTRIP,fvf,q,4,0);
            HRESULT stateHr=dev->SetTextureStageState(0,D3DTSS_TEXCOORDINDEX,n);
            DWORD value=0xdeadbeef;HRESULT getHr=dev->GetTextureStageState(0,D3DTSS_TEXCOORDINDEX,&value);
            printf("D3D7 TCI=%lu SetHRESULT=%08lx GetHRESULT=%08lx value=%lu\n",n,stateHr,getHr,value);
            if(FAILED(stateHr))hr=stateHr;
            if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE,TRUE);
            if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_SRCBLEND,D3DBLEND_DESTCOLOR);
            if(SUCCEEDED(hr))hr=dev->SetRenderState(D3DRENDERSTATE_DESTBLEND,D3DBLEND_ZERO);
            if(SUCCEEDED(hr))hr=dev->SetTexture(0,t[1]);
            if(SUCCEEDED(hr))hr=dev->DrawPrimitive(D3DPT_TRIANGLESTRIP,fvf,q,4,0);
            HRESULT e=dev->EndScene();if(SUCCEEDED(hr))hr=e;
        }
        DDSURFACEDESC2 l={};l.dwSize=sizeof(l);int r=-1,g=-1,b=-1;
        if(SUCCEEDED(hr))hr=rt->Lock(NULL,&l,DDLOCK_READONLY|DDLOCK_WAIT,NULL);
        if(SUCCEEDED(hr)){
            BYTE *v=(BYTE*)l.lpSurface+120*l.lPitch+160*4;
            b=v[0];g=v[1];r=v[2];rt->Unlock(NULL);
        }
        int er=n?32:64,eg=n?64:0,eb=n?96:192;
        bool ok=SUCCEEDED(hr)&&r>=er-1&&r<=er+1&&g>=eg-1&&g<=eg+1&&b>=eb-1&&b<=eb+1;
        printf("D3D7 TCI %lu got=(%d,%d,%d) expected=(%d,%d,%d) hr=%08lx %s\n",n,r,g,b,er,eg,eb,hr,ok?"PASS":"FAIL");all=all&&ok;
    }
    /* Query explicitly requested memory class and verify rendered bytes using HAL, not HEL. */
    if(argc>1&&!strcmp(argv[1],"--mem")){
        DDCAPS hw={},hel={};hw.dwSize=sizeof(hw);hel.dwSize=sizeof(hel);HRESULT ch=dd->GetCaps(&hw,&hel);
        printf("DD raw caps hr=%08lx caps=%08lx caps2=%08lx surface=%08lx total=%lu free=%lu\n",ch,hw.dwCaps,hw.dwCaps2,hw.ddsCaps.dwCaps,hw.dwVidMemTotal,hw.dwVidMemFree);
        DWORD mems[]={DDSCAPS_VIDEOMEMORY|DDSCAPS_LOCALVIDMEM,DDSCAPS_SYSTEMMEMORY,DDSCAPS_VIDEOMEMORY|DDSCAPS_NONLOCALVIDMEM};
        const char *names[]={"local","system","nonlocal"};
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE,FALSE);dev->SetTextureStageState(0,D3DTSS_TEXCOORDINDEX,0);
        dev->SetTexture(0,NULL);
        for(int m=0;m<3;++m){
            DDSCAPS2 mc={};mc.dwCaps=DDSCAPS_TEXTURE|mems[m];DWORD total=0,free=0,at=0,af=0;
            HRESULT mh=dd->GetAvailableVidMem(&mc,&total,&free); IDirectDrawSurface7 *mt=NULL;DWORD actual=0;
            HRESULT cr=makeTex(dd,&mt,false,mems[m],&actual);HRESULT dr=cr;int r=-1,g=-1,b=-1;
            if(SUCCEEDED(dr))dr=dev->Clear(0,NULL,D3DCLEAR_TARGET,0xff000000,1,0);
            if(SUCCEEDED(dr))dr=dev->BeginScene();
            if(SUCCEEDED(dr)){dr=dev->SetTexture(0,mt);if(SUCCEEDED(dr))dr=dev->DrawPrimitive(D3DPT_TRIANGLESTRIP,fvf,q,4,0);HRESULT e=dev->EndScene();if(SUCCEEDED(dr))dr=e;}
            DDSURFACEDESC2 l={};l.dwSize=sizeof(l);if(SUCCEEDED(dr))dr=rt->Lock(NULL,&l,DDLOCK_READONLY|DDLOCK_WAIT,NULL);
            if(SUCCEEDED(dr)){BYTE *v=(BYTE*)l.lpSurface+120*l.lPitch+160*4;b=v[0];g=v[1];r=v[2];rt->Unlock(NULL);}
            const bool ok=SUCCEEDED(dr)&&r==64&&g==128&&b==192;
            printf("MEM %s avail=%08lx total=%lu free=%lu create=%08lx caps=%08lx render=%08lx pixel=(%d,%d,%d) %s\n",names[m],mh,total,free,cr,actual,dr,r,g,b,ok?"PASS":"UNAVAILABLE/FAIL");
            if(m==0)all=all&&ok&&!!(actual&DDSCAPS_LOCALVIDMEM);
            if(m==1)all=all&&ok&&!!(actual&DDSCAPS_SYSTEMMEMORY);
            if(m==2){
                bool advertised=(caps.dwDevCaps&D3DDEVCAPS_TEXTURENONLOCALVIDMEM)!=0;
                bool correct=advertised?(ok&&!!(actual&DDSCAPS_NONLOCALVIDMEM)&&SUCCEEDED(mh)&&total>0):(!ok&&FAILED(cr)&&SUCCEEDED(mh)&&total==0&&free==0);
                printf("NONLOCAL advertised=%d contract %s\n",advertised,correct?"PASS":"FAIL");all=all&&correct;
            }
            dev->SetTexture(0,NULL);if(mt)mt->Release();mh=dd->GetAvailableVidMem(&mc,&at,&af);printf("MEM %s released avail=%08lx total=%lu free=%lu\n",names[m],mh,at,af);
        }
    }
    if(argc>1&&!strcmp(argv[1],"--indexed")){
        V v[12]={};for(int k=0;k<4;++k)v[k+4]=q[k];
        WORD list[6]={4,5,6,6,5,7},strip[4]={4,5,6,7};
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE,FALSE);
        dev->SetTextureStageState(0,D3DTSS_TEXCOORDINDEX,0);dev->SetTexture(0,t[0]);
        for(int n=0;n<2;++n){
            hr=dev->Clear(0,NULL,D3DCLEAR_TARGET,0xff000000,1,0);
            if(SUCCEEDED(hr))hr=dev->BeginScene();
            if(SUCCEEDED(hr)){hr=dev->DrawIndexedPrimitive(n?D3DPT_TRIANGLESTRIP:D3DPT_TRIANGLELIST,fvf,v,12,n?strip:list,n?4:6,0);HRESULT e=dev->EndScene();if(SUCCEEDED(hr))hr=e;}
            DDSURFACEDESC2 l={};l.dwSize=sizeof(l);bool ok=SUCCEEDED(hr)&&SUCCEEDED(rt->Lock(NULL,&l,DDLOCK_READONLY|DDLOCK_WAIT,NULL));
            if(ok){int failures=0;for(int y=5;y<235;++y)for(int x=5;x<315;++x){BYTE *p=(BYTE*)l.lpSurface+y*l.lPitch+x*4;if(p[0]!=192||p[1]!=128||p[2]!=64)++failures;}rt->Unlock(NULL);ok=failures==0;printf("INDEXED %d mismatched=%d of 71300 hr=%08lx %s\n",n,failures,hr,ok?"PASS":"FAIL");}
            all=all&&ok;
        }
    }
    if(argc>1&&!strcmp(argv[1],"--bench")){
        LARGE_INTEGER fq,t0,t1,t2,t3;QueryPerformanceFrequency(&fq);double drawMs=0,readMs=0,clearMs=0;
        struct TL{float x,y,z,rhw;DWORD color;float u,v;};
        TL tl[4]={{0,0,.5f,1,0xffffffff,.25f,.25f},{320,0,.5f,1,0xffffffff,.25f,.25f},{0,240,.5f,1,0xffffffff,.25f,.25f},{320,240,.5f,1,0xffffffff,.25f,.25f}};
        int typ=argc>2?atoi(argv[2]):0,frames=120,draws=32;
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE,FALSE);dev->SetTextureStageState(0,D3DTSS_TEXCOORDINDEX,0);dev->SetTexture(0,t[0]);
        QueryPerformanceCounter(&t0);
        for(int n=0;n<frames;++n){
            QueryPerformanceCounter(&t1);hr=dev->Clear(0,NULL,D3DCLEAR_TARGET,0xff000000,1,0);QueryPerformanceCounter(&t2);clearMs+=(t2.QuadPart-t1.QuadPart)*1000.0/fq.QuadPart;
            if(SUCCEEDED(hr))hr=dev->BeginScene();
            for(int i=0;i<draws&&SUCCEEDED(hr);++i)hr=typ?dev->DrawPrimitive(D3DPT_TRIANGLESTRIP,D3DFVF_XYZRHW|D3DFVF_DIFFUSE|D3DFVF_TEX1,tl,4,0):dev->DrawPrimitive(D3DPT_TRIANGLESTRIP,fvf,q,4,0);
            if(SUCCEEDED(hr))hr=dev->EndScene();QueryPerformanceCounter(&t3);drawMs+=(t3.QuadPart-t2.QuadPart)*1000.0/fq.QuadPart;
            DDSURFACEDESC2 l={};l.dwSize=sizeof(l);if(SUCCEEDED(hr))hr=rt->Lock(NULL,&l,DDLOCK_READONLY|DDLOCK_WAIT,NULL);
            if(SUCCEEDED(hr)){BYTE *v=(BYTE*)l.lpSurface+120*l.lPitch+160*4;bool ok=v[0]==192&&v[1]==128&&v[2]==64;rt->Unlock(NULL);if(!ok)hr=E_FAIL;}
            QueryPerformanceCounter(&t2);readMs+=(t2.QuadPart-t3.QuadPart)*1000.0/fq.QuadPart;
            if(FAILED(hr))break;
        }
        QueryPerformanceCounter(&t1);printf("BENCH typ=%d frames=%d draws=%d hr=%08lx total=%.3f ms clear=%.3f draw=%.3f read=%.3f FPS=%.3f\n",typ,frames,draws,hr,(t1.QuadPart-t0.QuadPart)*1000.0/fq.QuadPart,clearMs,drawMs,readMs,frames*fq.QuadPart/(double)(t1.QuadPart-t0.QuadPart));all=all&&SUCCEEDED(hr);
    }
    dev->SetTexture(0,NULL);
    if(dev)dev->Release();for(int i=0;i<2;++i)if(t[i])t[i]->Release();
    if(rt)rt->Release();if(d3d)d3d->Release();if(dd)dd->Release();
    printf("D3D7 lightmap %s\n",all?"PASS":"FAIL");return all?0:4;
}
