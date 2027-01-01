// SPDX-License-Identifier: MIT
// Native XP D3D9 lifecycle/ownership stress: two processes, each two devices
// on separate threads. No malformed input or private kernel requests.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Worker {
    int id;
    int cycles;
    HANDLE start;
    LONG passed;
};

struct Vertex {
    float x, y, z, rhw;
    DWORD diffuse;
};

typedef IDirect3D9 *(WINAPI *Direct3DCreate9Fn)(UINT);

/* Resolve the installed system runtime by its absolute path, then check the
 * actual loaded module. XP can reuse a previously loaded module by name. */
static HMODULE LoadSystemD3d9(Direct3DCreate9Fn *create)
{
    char expected[MAX_PATH], loaded[MAX_PATH];
    HMODULE h;
    UINT n = GetSystemDirectoryA(expected, MAX_PATH);
    DWORD m;
    *create = NULL;
    if (!n || n >= MAX_PATH-sizeof("\\d3d9.dll")) return NULL;
    memcpy(expected+n, "\\d3d9.dll", sizeof("\\d3d9.dll"));
    h = LoadLibraryA(expected);
    if (!h) return NULL;
    m = GetModuleFileNameA(h, loaded, MAX_PATH);
    if (!m || m >= MAX_PATH || _stricmp(expected,loaded) != 0 ||
        !(*create = (Direct3DCreate9Fn)GetProcAddress(h,"Direct3DCreate9"))) {
        FreeLibrary(h);
        return NULL;
    }
    return h;
}

static bool Paint(IDirect3DDevice9 *dev, UINT width, UINT height, DWORD color)
{
    IDirect3DSurface9 *target = NULL, *cpu = NULL;
    D3DLOCKED_RECT lock;
    Vertex v[3] = {
        {2.0f, 2.0f, 0.5f, 1.0f, color},
        {(float)width-2, 2.0f, 0.5f, 1.0f, color},
        {2.0f, (float)height-2, 0.5f, 1.0f, color}
    };
    bool ok = false;
    if (FAILED(dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0)) ||
        FAILED(dev->SetRenderState(D3DRS_LIGHTING, FALSE)) ||
        FAILED(dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE)) ||
        FAILED(dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE)) ||
        FAILED(dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE)) ||
        FAILED(dev->BeginScene())) goto done;
    {
        HRESULT draw = dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, v, sizeof(Vertex));
        HRESULT end = dev->EndScene();
        if (FAILED(draw) || FAILED(end)) goto done;
    }
    if (FAILED(dev->GetRenderTarget(0, &target)) ||
        FAILED(dev->CreateOffscreenPlainSurface(width, height, D3DFMT_X8R8G8B8,
                          D3DPOOL_SYSTEMMEM, &cpu, NULL)) ||
        FAILED(dev->GetRenderTargetData(target, cpu)) ||
        FAILED(cpu->LockRect(&lock, NULL, D3DLOCK_READONLY))) goto done;
    {
        DWORD inside = *(const DWORD *)((const BYTE *)lock.pBits + 8*lock.Pitch + 8*4);
        DWORD outside = *(const DWORD *)((const BYTE *)lock.pBits +
                           (height-4)*lock.Pitch + (width-4)*4);
        ok = (inside & 0xffffff) == (color & 0xffffff) && (outside & 0xffffff) == 0;
    }
    cpu->UnlockRect();
    if (FAILED(dev->Present(NULL, NULL, NULL, NULL))) ok = false;
done:
    if (cpu) cpu->Release();
    if (target) target->Release();
    return ok;
}

static unsigned __stdcall RunThread(void *param)
{
    Worker *w = (Worker *)param;
    IDirect3D9 *d3d = NULL;
    IDirect3DDevice9 *dev = NULL;
    HMODULE runtime = NULL;
    Direct3DCreate9Fn create = NULL;
    HWND window = NULL;
    D3DPRESENT_PARAMETERS pp;
    DWORD colors[4] = {0xffff0000, 0xff00ff00, 0xff0000ff, 0xff00ffff};
    int cycle, frame;
    unsigned ret = 1;
    if (WaitForSingleObject(w->start, 10000) != WAIT_OBJECT_0) goto done;
    window = CreateWindowA("VagLifecycleNative", "XPDM D3D9 lifecycle",
                          WS_POPUP | WS_VISIBLE, 30+140*w->id, 60, 128, 128,
                          NULL, NULL, GetModuleHandleA(NULL), NULL);
    if (!window || !(runtime=LoadSystemD3d9(&create)) ||
        !(d3d=create(D3D_SDK_VERSION))) goto done;
    for (cycle=0; cycle<w->cycles; ++cycle) {
        memset(&pp, 0, sizeof(pp));
        pp.Windowed = TRUE; pp.hDeviceWindow = window;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp.BackBufferFormat = D3DFMT_X8R8G8B8;
        pp.BackBufferCount = 1;
        pp.BackBufferWidth = 96; pp.BackBufferHeight = 96;
        pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        if (FAILED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                    D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED,
                    &pp, &dev))) goto done;
        for (frame=0; frame<4; ++frame) {
            MSG m;
            if (frame==2) {
                pp.BackBufferWidth = 112;
                if (FAILED(dev->Reset(&pp))) goto done;
            }
            if (!Paint(dev, pp.BackBufferWidth, pp.BackBufferHeight,
                       colors[(frame+w->id)&3])) goto done;
            ++w->passed;
            while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
        }
        dev->Release(); dev=NULL;
    }
    ret=0;
done:
    if (dev) dev->Release();
    if (d3d) d3d->Release();
    if (runtime) FreeLibrary(runtime);
    if (window) DestroyWindow(window);
    printf("pid=%lu device-thread=%d pixels=%ld %s\n",
           GetCurrentProcessId(), w->id, w->passed, ret ? "FAIL" : "PASS");
    return ret;
}

static int RunWorker(int worker, int cycles)
{
    HANDLE start = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE threads[2] = {NULL,NULL};
    Worker w[2] = {{worker*2,cycles,start,0},{worker*2+1,cycles,start,0}};
    WNDCLASSA wc;
    int i, ret=1;
    if (!start) return 1;
    memset(&wc,0,sizeof(wc));
    wc.lpfnWndProc=DefWindowProcA;
    wc.hInstance=GetModuleHandleA(NULL);
    wc.lpszClassName="VagLifecycleNative";
    if (!RegisterClassA(&wc)) goto done;
    for (i=0; i<2; ++i) {
        threads[i]=(HANDLE)_beginthreadex(NULL,0,RunThread,&w[i],0,NULL);
        if (!threads[i]) goto done;
    }
    SetEvent(start);
    if (WaitForMultipleObjects(2,threads,TRUE,90000)!=WAIT_OBJECT_0) {
        fprintf(stderr,"native owner worker timeout; terminating probe process\n");
        ExitProcess(1);
    }
    ret=0;
    for(i=0;i<2;++i) {
        DWORD code=1;
        GetExitCodeThread(threads[i], &code);
        if (code || w[i].passed != cycles*4) ret=1;
    }
done:
    SetEvent(start);
    for(i=0;i<2;++i) if(threads[i]) {
        if (WaitForSingleObject(threads[i],10000)!=WAIT_OBJECT_0) ExitProcess(1);
        CloseHandle(threads[i]);
    }
    CloseHandle(start);
    return ret;
}

int main(int argc, char **argv)
{
    PROCESS_INFORMATION pi[2];
    STARTUPINFOA si;
    char exe[MAX_PATH], cmd[MAX_PATH+64];
    int i, ret=1;
    DWORD n;
    int cycles = 4;
    if (argc==2 && !strcmp(argv[1],"--lab-diag")) {
        BYTE buf[3*sizeof(ULONG)+8*sizeof(ULONGLONG)] = {0};
        ULONG counters[3];
        ULONGLONG profile[8];
        HDC dc=GetDC(NULL);
        if (!dc) return 1;
        int rc=ExtEscape(dc,0x5641471EUL,0,NULL,sizeof(buf),(LPSTR)buf);
        ReleaseDC(NULL,dc);
        if (rc<=0) {
            puts("lifecycle lab diagnostic unavailable (expected on release build)");
            return 2;
        }
        memcpy(counters,buf,sizeof(counters));
        memcpy(profile,buf+sizeof(counters),sizeof(profile));
        printf("owner reentries=%lu parser interleavings=%lu PDEV reentries=%lu\n",
               counters[0],counters[1],counters[2]);
        printf("owner profile scope=%I64u waitTicks=%I64u lookups=%I64u fast=%I64u lookupTicks=%I64u copies=%I64u bytes=%I64u copyTicks=%I64u\n",
               profile[0],profile[1],profile[2],profile[3],profile[4],profile[5],profile[6],profile[7]);
        return (counters[0] || counters[1] || counters[2]) ? 1 : 0;
    }
    if (argc==4 && !strcmp(argv[1],"--worker")) {
        int id=atoi(argv[2]), count=atoi(argv[3]);
        if (id<0 || id>1 || count<1 || count>50) return 2;
        return RunWorker(id,count);
    }
    if (argc==2) cycles=atoi(argv[1]);
    if (cycles<1 || cycles>50) return 2;
    memset(pi,0,sizeof(pi));
    memset(&si,0,sizeof(si)); si.cb=sizeof(si);
    n=GetModuleFileNameA(NULL,exe,MAX_PATH);
    if (!n || n>=MAX_PATH) return 1;
    for(i=0;i<2;++i) {
        if (sprintf_s(cmd,sizeof(cmd),"\"%s\" --worker %d %d",exe,i,cycles)<0 ||
            !CreateProcessA(exe,cmd,NULL,NULL,TRUE,0,NULL,NULL,&si,&pi[i])) goto done;
    }
    ret=0;
    for(i=0;i<2;++i) {
        DWORD code=1;
        if (WaitForSingleObject(pi[i].hProcess,120000)!=WAIT_OBJECT_0 ||
            !GetExitCodeProcess(pi[i].hProcess,&code) || code) ret=1;
    }
done:
    for(i=0;i<2;++i) if(pi[i].hProcess) {
        if (WaitForSingleObject(pi[i].hProcess,0)!=WAIT_OBJECT_0) {
            TerminateProcess(pi[i].hProcess,1);
            WaitForSingleObject(pi[i].hProcess,5000);
        }
        CloseHandle(pi[i].hThread); CloseHandle(pi[i].hProcess);
    }
    printf("two native D3D9 processes x two devices x %d create/reset/destroy cycles: %s\n",
           cycles,ret?"FAIL":"PASS");
    return ret;
}
