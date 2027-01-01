/* SPDX-License-Identifier: MIT
 * Ordinary fullscreen D3D9 process-exit and asymmetric desktop restore.
 * Run only on a disposable XP test guest; this temporarily changes display mode.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>

typedef IDirect3D9 *(WINAPI *Create9)(UINT);
static const COLORREF palette[] = {RGB(30,164,232),RGB(244,96,23),RGB(87,199,51),RGB(138,45,202)};

static LRESULT CALLBACK DesktopPaint(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg != WM_PAINT) return DefWindowProc(w,msg,wp,lp);
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w,&ps);
    RECT r;
    GetClientRect(w,&r);
    for (unsigned i=0; i<4; ++i) {
        RECT t={(i & 1) ? r.right/2 : 0,(i & 2) ? r.bottom/2 : 0,
                (i & 1) ? r.right : r.right/2,(i & 2) ? r.bottom : r.bottom/2};
        HBRUSH b=CreateSolidBrush(palette[i]);
        FillRect(dc,&t,b);
        DeleteObject(b);
    }
    EndPaint(w,&ps);
    return 0;
}

static bool ReadMode(DEVMODEA *d)
{
    ZeroMemory(d,sizeof(*d));d->dmSize=sizeof(*d);
    return EnumDisplaySettingsA(NULL,ENUM_CURRENT_SETTINGS,d)!=0;
}

static int Fullscreen(bool abrupt)
{
    wchar_t path[MAX_PATH];
    UINT n=GetSystemDirectoryW(path,MAX_PATH);
    if (!n || n>=MAX_PATH-10) return 2;
    lstrcatW(path,L"\\d3d9.dll");
    HMODULE l=LoadLibraryW(path);
    Create9 f=l?(Create9)GetProcAddress(l,"Direct3DCreate9"):NULL;
    IDirect3D9 *api=f?f(D3D_SDK_VERSION):NULL;
    HWND w=CreateWindowA("STATIC","Native XPDM fullscreen restore",WS_POPUP|WS_VISIBLE,
                         0,0,1024,768,NULL,NULL,GetModuleHandle(NULL),NULL);
    SetForegroundWindow(w);
    IDirect3DDevice9 *dev=NULL;
    D3DPRESENT_PARAMETERS pp={0};
    pp.BackBufferWidth=1024;pp.BackBufferHeight=768;
    pp.BackBufferFormat=D3DFMT_X8R8G8B8;pp.BackBufferCount=1;
    pp.hDeviceWindow=w;pp.SwapEffect=D3DSWAPEFFECT_DISCARD;
    pp.PresentationInterval=D3DPRESENT_INTERVAL_IMMEDIATE;
    HRESULT hr=api&&w?api->CreateDevice(0,D3DDEVTYPE_HAL,w,
                                       D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,&dev):E_FAIL;
    for (unsigned i=0; SUCCEEDED(hr) && i<4; ++i) {
        for (unsigned j=0; SUCCEEDED(hr) && j<4; ++j) {
            D3DRECT r={(j&1)?512:0,(j&2)?384:0,(j&1)?1024:512,(j&2)?768:384};
            const COLORREF c=palette[3-j];
            hr=dev->Clear(1,&r,D3DCLEAR_TARGET,D3DCOLOR_XRGB(GetRValue(c),GetGValue(c),GetBValue(c)),1.f,0);
        }
        if (SUCCEEDED(hr)) hr=dev->Present(NULL,NULL,NULL,NULL);
    }
    /* Leave the fullscreen render target dirty (unpresented) with a sentinel
     * color before abrupt exit so a shutdown readback into the restored desktop
     * scanout would be immediately visible. */
    if (abrupt && SUCCEEDED(hr)) {
        hr=dev->Clear(0,NULL,D3DCLEAR_TARGET,D3DCOLOR_XRGB(255,0,255),1.f,0);
    }
    DEVMODEA d;
    bool inMode=ReadMode(&d)&&d.dmPelsWidth==1024&&d.dmPelsHeight==768&&d.dmBitsPerPel==32;
    printf("fullscreen HAL hr=%08lx mode=%lux%lux%lu\n",
           (unsigned long)hr,d.dmPelsWidth,d.dmPelsHeight,d.dmBitsPerPel);
    fflush(stdout);
    Sleep(300);
    if (abrupt) ExitProcess(SUCCEEDED(hr)&&inMode?0:1);
    if (dev) dev->Release();
    if (api) api->Release();
    if (w) DestroyWindow(w);
    if (l) FreeLibrary(l);
    return SUCCEEDED(hr)&&inMode?0:1;
}

int main(int argc,char **argv)
{
    if (argc==2 && !strcmp(argv[1],"--child-abort")) return Fullscreen(true);
    if (argc==2 && !strcmp(argv[1],"--child-clean")) return Fullscreen(false);
    const bool abrupt=argc==2&&!strcmp(argv[1],"--abort");
    DEVMODEA prev, now;
    if (!ReadMode(&prev)||prev.dmPelsWidth==1024||prev.dmPelsHeight==768) {
        printf("Set an asymmetric 32-bpp desktop such as 1440x810 before running.\n");
        return 2;
    }
    WNDCLASSA wc={0};
    wc.lpfnWndProc=DesktopPaint;wc.hInstance=GetModuleHandle(NULL);wc.lpszClassName="VAGModeProbe";
    if (!RegisterClassA(&wc)) return 2;
    HWND w=CreateWindowA(wc.lpszClassName,"XPDM mode restore: GDI quadrants",WS_POPUP|WS_VISIBLE,
                         0,0,prev.dmPelsWidth,prev.dmPelsHeight,NULL,NULL,wc.hInstance,NULL);
    if (!w) return 2;
    UpdateWindow(w);
    char path[MAX_PATH], command[MAX_PATH+32];
    DWORD n=GetModuleFileNameA(NULL,path,MAX_PATH);
    if (!n||n>=MAX_PATH) return 2;
    sprintf(command,"\"%s\" %s",path,abrupt?"--child-abort":"--child-clean");
    STARTUPINFOA si={0};si.cb=sizeof(si);
    PROCESS_INFORMATION p={0};
    if (!CreateProcessA(NULL,command,NULL,NULL,TRUE,0,NULL,NULL,&si,&p)) return 2;
    DWORD start=GetTickCount(),code=1;
    bool exited=false;
    while (GetTickCount()-start<20000) {
        MSG msg;
        while (PeekMessage(&msg,NULL,0,0,PM_REMOVE)) {TranslateMessage(&msg);DispatchMessage(&msg);}
        if (WaitForSingleObject(p.hProcess,10)==WAIT_OBJECT_0) {exited=true;break;}
    }
    if (!exited) TerminateProcess(p.hProcess,2); /* only the test child */
    GetExitCodeProcess(p.hProcess,&code);
    CloseHandle(p.hThread);CloseHandle(p.hProcess);
    start=GetTickCount();
    bool restored=false;
    do {
        restored=ReadMode(&now)&&now.dmPelsWidth==prev.dmPelsWidth&&
                 now.dmPelsHeight==prev.dmPelsHeight&&now.dmBitsPerPel==prev.dmBitsPerPel;
        if (restored) break;
        Sleep(30);
    } while (GetTickCount()-start<5000);
    /* Before forcing a desktop repaint, verify that no unpresented magenta
     * sentinel pixels from the aborted 1024x768 fullscreen render target
     * leaked into the restored desktop scanout. */
    Sleep(200);
    unsigned leaked=0;
    HDC preScreen=GetDC(NULL);
    if (preScreen && restored) {
        const COLORREF sentinel=RGB(255,0,255);
        for (unsigned ry=0; ry<4; ++ry) {
            for (unsigned rx=0; rx<4; ++rx) {
                int sx=(int)(prev.dmPelsWidth*(rx*2+1)/8);
                int sy=(int)(prev.dmPelsHeight*(ry*2+1)/12);
                COLORREF got=GetPixel(preScreen,sx,sy);
                if (got==sentinel) {
                    ++leaked;
                    printf("pre-redraw leak at (%d,%d) got=%08lx\n",sx,sy,(unsigned long)got);
                }
            }
        }
    }
    if (preScreen) ReleaseDC(NULL,preScreen);
    SetWindowPos(w,HWND_TOPMOST,0,0,prev.dmPelsWidth,prev.dmPelsHeight,SWP_SHOWWINDOW);
    RedrawWindow(w,NULL,NULL,RDW_INVALIDATE|RDW_UPDATENOW);
    HDC screen=GetDC(NULL);
    unsigned match=0;
    for (unsigned i=0; i<4; ++i) {
        COLORREF got=screen?GetPixel(screen,prev.dmPelsWidth*((i&1)?3:1)/4,
                                    prev.dmPelsHeight*((i&2)?3:1)/4):CLR_INVALID;
        if (got==palette[i]) ++match;
        else printf("quadrant %u got=%08lx want=%08lx\n",i,(unsigned long)got,(unsigned long)palette[i]);
    }
    if (screen) ReleaseDC(NULL,screen);
    bool ok=exited&&code==0&&restored&&leaked==0&&match==4;
    printf("restore mode=%lux%lux%lu child=%lu preRedrawLeaks=%u samples=%u/4 %s\n",
           now.dmPelsWidth,now.dmPelsHeight,now.dmBitsPerPel,code,leaked,match,ok?"PASS":"FAIL");
    fflush(stdout);
    Sleep(850); /* allow the host test harness to inspect scanout */
    DestroyWindow(w);
    return ok?0:1;
}
