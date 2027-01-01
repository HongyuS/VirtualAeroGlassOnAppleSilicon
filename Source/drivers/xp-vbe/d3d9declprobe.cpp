/* SPDX-License-Identifier: MIT
 * Native XPDM declaration lifetime stress. 600 distinct live declarations
 * are actually bound and drawn before any is released. A second pass
 * releases/recreates alternating entries and checks all old/new pixels.
 */
#define WIN32_LEAN_AND_MEAN
#define DIRECT3D_VERSION 0x0900
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
static const unsigned Count=600, Cols=20, Width=160, Height=240, Tile=8;
static const DWORD vsCode[]={
  0xfffe0200u,0x0200001fu,0x80000000u,0x900f0000u,
  0x0200001fu,0x80000005u,0x900f0001u,
  0x0200001fu,0x8000000au,0x900f0002u,
  0x02000001u,0xc00f0000u,0x90e40000u,
  0x02000001u,0xe00f0000u,0x90e40001u,
  0x02000001u,0xd00f0000u,0x90e40002u,0x0000ffffu};
static const DWORD psCode[]={0xffff0200u,0x02000001u,0x800f0800u,0xa0e40000u,0x0000ffffu};
static unsigned colorOff(unsigned i) { return 16+4*(i%24); }
static unsigned uvOff(unsigned i) { return colorOff(i)+4+4*(i/24); }
static HRESULT makeDecl(IDirect3DDevice9 *d,unsigned i,IDirect3DVertexDeclaration9 **out) {
    D3DVERTEXELEMENT9 decl[]={
      {0,0,D3DDECLTYPE_FLOAT4,D3DDECLMETHOD_DEFAULT,D3DDECLUSAGE_POSITION,0},
      {0,(WORD)colorOff(i),D3DDECLTYPE_D3DCOLOR,D3DDECLMETHOD_DEFAULT,D3DDECLUSAGE_COLOR,0},
      {0,(WORD)uvOff(i),D3DDECLTYPE_FLOAT2,D3DDECLMETHOD_DEFAULT,D3DDECLUSAGE_TEXCOORD,0},
      D3DDECL_END()};
    return d->CreateVertexDeclaration(decl,out);
}
static HRESULT tile(IDirect3DDevice9 *d,IDirect3DVertexDeclaration9 *vd,unsigned i) {
    const unsigned stride=uvOff(i)+8;
    BYTE verts[4*256]; memset(verts,0,sizeof(verts));
    const float x0=2.f*(float)((i%Cols)*Tile)/(float)Width-1.f;
    const float x1=2.f*(float)((i%Cols+1)*Tile)/(float)Width-1.f;
    const float y0=1.f-2.f*(float)((i/Cols)*Tile)/(float)Height;
    const float y1=1.f-2.f*(float)((i/Cols+1)*Tile)/(float)Height;
    const float pos[4][4]={{x0,y0,.5f,1.f},{x1,y0,.5f,1.f},{x0,y1,.5f,1.f},{x1,y1,.5f,1.f}};
    const float uv[2]={.25f,.25f};const DWORD red=0xffff0000;
    for(unsigned k=0;k<4;k++) {
        memcpy(verts+k*stride,pos[k],16);
        memcpy(verts+k*stride+colorOff(i),&red,4);
        memcpy(verts+k*stride+uvOff(i),uv,8);
    }
    HRESULT hr=d->SetVertexDeclaration(vd);
    if(SUCCEEDED(hr))hr=d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,verts,stride);
    return hr;
}
static bool sample(IDirect3DDevice9 *d,IDirect3DSurface9 *rt,
                   unsigned count,DWORD want,const char *tag,bool backBuffer) {
    IDirect3DSurface9 *read=NULL;
    D3DLOCKED_RECT lr={};
    D3DSURFACE_DESC desc={};
    HRESULT hr=rt->GetDesc(&desc);
    if(SUCCEEDED(hr)&&backBuffer){read=rt;read->AddRef();}
    else if(SUCCEEDED(hr)) {
        hr=d->CreateOffscreenPlainSurface(desc.Width,desc.Height,desc.Format,D3DPOOL_SYSTEMMEM,&read,NULL);
        if(SUCCEEDED(hr))hr=d->GetRenderTargetData(rt,read);
    }
    if(SUCCEEDED(hr))hr=read->LockRect(&lr,NULL,D3DLOCK_READONLY);
    unsigned matched=0;
    if(SUCCEEDED(hr)&&lr.pBits&&lr.Pitch>=(LONG)(Width*4)&&desc.Width>=Width&&desc.Height>=Height) {
        for(unsigned i=0;i<count;i++) {
            const DWORD px=*(const DWORD *)((const BYTE *)lr.pBits+(i/Cols*Tile+4)*lr.Pitch+(i%Cols*Tile+4)*4);
            if((px&0xffffff)==want) matched++;
            else if(i<5||i==127||i==128||i==255||i==256||i==511||i==599)
                printf("%s decl%u pixel=%08lx expected=%08lx\n",tag,i,(unsigned long)px,(unsigned long)want);
        }
    }
    if(SUCCEEDED(hr))read->UnlockRect();
    if(read)read->Release();
    printf("%s read=%s hr=%08lx fmt=%u extent=%lux%lu pitch=%ld matched=%u/%u\n",tag,
        backBuffer?"direct LockRect":"GetRenderTargetData", (unsigned long)hr,(unsigned)desc.Format,
        desc.Width,desc.Height,lr.Pitch,matched,count);
    return SUCCEEDED(hr)&&matched==count;
}
static bool render(IDirect3DDevice9 *d,IDirect3DSurface9 *rt,IDirect3DVertexDeclaration9 **decls,unsigned phase,bool backBuffer,bool oneBatch) {
    const float colors[2][4]={{0,1,0,1},{0,1,1,1}};
    const DWORD expected[2]={0x0000ff00,0x0000ffff};
    HRESULT hr=d->SetPixelShaderConstantF(0,colors[phase],1);
    if(SUCCEEDED(hr))hr=d->Clear(0,0,D3DCLEAR_TARGET,0xff202020,1.f,0);
    bool clearOk=true,oneOk=true;
    HRESULT end;
    if(!oneBatch) {
        clearOk=SUCCEEDED(hr)&&sample(d,rt,Count,0x202020,"clear-only",backBuffer);
        if(SUCCEEDED(hr))hr=d->BeginScene();
        if(FAILED(hr)){printf("phase%u begin=%08lx\n",phase,(unsigned long)hr);return false;}
        hr=tile(d,decls[0],0);
        end=d->EndScene();if(SUCCEEDED(hr))hr=end;
        oneOk=SUCCEEDED(hr)&&sample(d,rt,1,expected[phase],"single decl",backBuffer);
    } else printf("phase%u one-batch: no intermediate readback\n",phase);
    if(SUCCEEDED(hr))hr=d->BeginScene();
    if(FAILED(hr))return false;
    unsigned drawn=0;
    for(;drawn<Count;drawn++) {
        hr=tile(d,decls[drawn],drawn);
        if(FAILED(hr))break;
    }
    end=d->EndScene();
    if(SUCCEEDED(hr))hr=end;
    bool allOk=SUCCEEDED(hr)&&sample(d,rt,Count,expected[phase],"600 decls",backBuffer);
    printf("phase%u hr=%08lx drawn=%u clear=%d single=%d all=%d\n",phase,(unsigned long)hr,drawn,clearOk,oneOk,allOk);
    return SUCCEEDED(hr)&&drawn==Count&&clearOk&&oneOk&&allOk;
}
int main(int argc,char **argv) {
    bool backBuffer=false,oneBatch=false;
    for(int i=1;i<argc;i++) {
        if(!strcmp(argv[i],"--backbuffer"))backBuffer=true;
        else if(!strcmp(argv[i],"--one-batch"))oneBatch=true;
        else {printf("unknown option %s\n",argv[i]);return 2;}
    }
    char path[MAX_PATH];GetSystemDirectoryA(path,MAX_PATH);strcat(path,"\\d3d9.dll");
    HMODULE m=LoadLibraryA(path);
    typedef IDirect3D9 *(WINAPI *Create9)(UINT);
    Create9 fn=m?(Create9)GetProcAddress(m,"Direct3DCreate9"):NULL;
    IDirect3D9 *api=fn?fn(D3D_SDK_VERSION):NULL;
    HWND wnd=CreateWindowA("STATIC","XPDM declaration lifetime",WS_OVERLAPPEDWINDOW|WS_VISIBLE,10,10,Width+32,Height+64,NULL,NULL,GetModuleHandleA(NULL),NULL);
    IDirect3DDevice9 *d=NULL;IDirect3DVertexShader9 *vs=NULL;IDirect3DPixelShader9 *ps=NULL;
    IDirect3DSurface9 *rt=NULL;
    IDirect3DVertexDeclaration9 *decls[Count];memset(decls,0,sizeof(decls));
    D3DPRESENT_PARAMETERS pp={};pp.Windowed=TRUE;pp.hDeviceWindow=wnd;
    pp.BackBufferWidth=Width;pp.BackBufferHeight=Height;pp.BackBufferFormat=D3DFMT_X8R8G8B8;
    pp.SwapEffect=D3DSWAPEFFECT_DISCARD;pp.Flags=D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
    HRESULT hr=api&&wnd?api->CreateDevice(0,D3DDEVTYPE_HAL,wnd,D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,&d):E_FAIL;
    if(SUCCEEDED(hr)) {
        if(backBuffer)hr=d->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&rt);
        else {
            hr=d->CreateRenderTarget(Width,Height,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,&rt,NULL);
            if(SUCCEEDED(hr))hr=d->SetRenderTarget(0,rt);
        }
    }
    D3DVIEWPORT9 vp={0,0,Width,Height,0.f,1.f};
    if(SUCCEEDED(hr))hr=d->SetViewport(&vp);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_LIGHTING,FALSE);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_ALPHABLENDENABLE,FALSE);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_ALPHATESTENABLE,FALSE);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_SCISSORTESTENABLE,FALSE);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_COLORWRITEENABLE,0xf);
    if(SUCCEEDED(hr))hr=d->CreateVertexShader(vsCode,&vs);
    if(SUCCEEDED(hr))hr=d->CreatePixelShader(psCode,&ps);
    if(SUCCEEDED(hr))hr=d->SetVertexShader(vs);
    if(SUCCEEDED(hr))hr=d->SetPixelShader(ps);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE);
    if(SUCCEEDED(hr))hr=d->SetRenderState(D3DRS_ZENABLE,FALSE);
    unsigned made=0;
    for(;SUCCEEDED(hr)&&made<Count;made++)hr=makeDecl(d,made,&decls[made]);
    printf("create hr=%08lx attempted=%u/%u (native HAL)\n",(unsigned long)hr,made,Count);
    bool ok=SUCCEEDED(hr)&&render(d,rt,decls,0,backBuffer,oneBatch);
    if(ok) {
        d->SetVertexDeclaration(NULL);
        for(unsigned i=1;i<Count;i+=2){decls[i]->Release();decls[i]=NULL;}
        for(unsigned i=1;SUCCEEDED(hr)&&i<Count;i+=2)hr=makeDecl(d,i,&decls[i]);
        ok=SUCCEEDED(hr)&&render(d,rt,decls,1,backBuffer,oneBatch);
    }
    if(d)d->SetVertexDeclaration(NULL);
    for(unsigned i=0;i<Count;i++)if(decls[i])decls[i]->Release();
    if(ps)ps->Release();if(vs)vs->Release();if(rt)rt->Release();if(d)d->Release();if(api)api->Release();
    if(wnd)DestroyWindow(wnd);if(m)FreeLibrary(m);
    printf("SUMMARY_DECL_STRESS %s\n",ok?"PASS":"FAIL");
    return ok?0:1;
}
