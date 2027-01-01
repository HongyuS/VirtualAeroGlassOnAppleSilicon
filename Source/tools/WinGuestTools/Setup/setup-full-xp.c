/* SPDX-License-Identifier: MIT
 * Buildable WDK7.1 XP-only full Guest Tools front end.
 * Non-XP systems forward the exact command line to the original full setup.
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0501
#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <stdlib.h>
#include <stdio.h>
#include <wchar.h>

#define ID_UPDATE 1001
#define ID_CANCEL 1002
#define ID_TLS 1010
#define ID_WINSAT 1011
#define ID_DONE (WM_APP+1)
static WCHAR root[MAX_PATH], argsCopy[32768];
static BOOL zh, quiet, noDriver, driverOnly, noRestart;
static BOOL running, finished;
static DWORD finalCode=1, driverCode=1, coreCode=1;
static HWND titleCtl, summaryCtl, updateCtl, cancelCtl, tlsCtl, aeroCtl, noteCtl;
static HFONT font;
static const WCHAR *T(const WCHAR *en,const WCHAR *cn){return zh?cn:en;}
static BOOL ArgEq(const WCHAR *a,const WCHAR *b){return !_wcsicmp(a,b);}
static DWORD RunChild(const WCHAR *name,const WCHAR *arguments)
{
    WCHAR path[MAX_PATH],cmd[32768];
    STARTUPINFOW si={0};PROCESS_INFORMATION pi={0};
    DWORD result=1;
    if(!PathCombineW(path,root,name) ||
       _snwprintf(cmd,ARRAYSIZE(cmd),L"\"%ls\" %ls",path,arguments)<0) return ERROR_BAD_PATHNAME;
    si.cb=sizeof(si);
    if(!CreateProcessW(path,cmd,NULL,NULL,FALSE,0,NULL,root,&si,&pi))return GetLastError();
    if(WaitForSingleObject(pi.hProcess,INFINITE)==WAIT_OBJECT_0)GetExitCodeProcess(pi.hProcess,&result);
    CloseHandle(pi.hThread);CloseHandle(pi.hProcess);return result;
}
static BOOL Good(DWORD code){return code==0||code==ERROR_SUCCESS_REBOOT_REQUIRED;}
static BOOL CanUpdateAgent(void){return Good(driverCode)||driverCode==ERROR_NOT_FOUND;}
static DWORD UpdateTools(void)
{
    WCHAR coreArgs[32768];
    driverCode=0;coreCode=0;
    if(!noDriver){
        driverCode=RunChild(L"Setup.exe",L"/quiet /norestart /xpdriveronly");
        // A legacy VGA guest still needs its Guest Agent updated. No other
        // display-install errors are swallowed, and driver-only remains explicit.
        if(!CanUpdateAgent()||(driverOnly&&driverCode==ERROR_NOT_FOUND)) return driverCode;
    } else if(driverOnly) return ERROR_INVALID_PARAMETER;
    if(!driverOnly){
        if(_snwprintf(coreArgs,ARRAYSIZE(coreArgs),L"%ls /quiet /nodriver /norestart /nowinsat",argsCopy)<0)
            return ERROR_BAD_ARGUMENTS;
        coreCode=RunChild(L"SetupCore.exe",coreArgs);
        if(!Good(coreCode)) return coreCode;
    }
    return (driverCode==ERROR_SUCCESS_REBOOT_REQUIRED||coreCode==ERROR_SUCCESS_REBOOT_REQUIRED)?ERROR_SUCCESS_REBOOT_REQUIRED:0;
}
static DWORD WINAPI Worker(LPVOID arg)
{
    finalCode=UpdateTools();
    PostMessageW((HWND)arg,ID_DONE,0,0);return 0;
}
static HWND Child(HWND parent,const WCHAR *cls,const WCHAR *text,DWORD ext,DWORD style,
    int x,int y,int w,int h,int id)
{
    HWND c=CreateWindowExW(ext,cls,text,WS_CHILD|WS_VISIBLE|style,x,y,w,h,parent,
                         (HMENU)(INT_PTR)id,GetModuleHandleW(NULL),NULL);
    if(c&&font)SendMessageW(c,WM_SETFONT,(WPARAM)font,TRUE);
    return c;
}
static LRESULT CALLBACK WndProc(HWND h,UINT msg,WPARAM wp,LPARAM lp)
{
    WCHAR summary[768];
    switch(msg){
    case WM_CREATE:
        font=(HFONT)GetStockObject(DEFAULT_GUI_FONT);
        titleCtl=Child(h,L"STATIC",T(L"Virtual Aero Glass Guest Tools",L"Virtual Aero Glass 客户机工具"),0,SS_LEFT,18,16,490,25,0);
        summaryCtl=Child(h,L"STATIC",T(L"Windows XP SP3 (32-bit) · XPDM 3D\r\n\r\nInstall or update the native display driver and Guest Agent.\r\nDirect3D 7/8/9 · OpenGL 1.1–1.5",L"Windows XP SP3（32 位）· XPDM 3D\r\n\r\n安装或更新原生显卡驱动和客户机代理。\r\nDirect3D 7/8/9 · OpenGL 1.1–1.5"),0,SS_LEFT,18,49,490,95,0);
        tlsCtl=Child(h,L"BUTTON",T(L"Enable Modern HTTPS (TLS 1.2)",L"启用现代 HTTPS（TLS 1.2）"),0,BS_AUTOCHECKBOX|WS_DISABLED,18,154,490,22,ID_TLS);
        aeroCtl=Child(h,L"BUTTON",T(L"Schedule one-time Aero performance assessment (winsat formal)",L"在下次登录后运行一次 Aero 性能评估 (winsat formal)"),0,BS_AUTOCHECKBOX|WS_DISABLED,18,185,490,22,ID_WINSAT);
        EnableWindow(tlsCtl,FALSE);EnableWindow(aeroCtl,FALSE);
        noteCtl=Child(h,L"STATIC",T(L"TLS 1.2 and Aero assessment are not supported on Windows XP.",L"Windows XP 不支持原生 TLS 1.2 或 Aero 性能评估。"),0,SS_LEFT,38,215,470,40,0);
        updateCtl=Child(h,L"BUTTON",T(L"Install / Update",L"安装 / 更新"),0,BS_DEFPUSHBUTTON|WS_TABSTOP,302,284,104,27,ID_UPDATE);
        cancelCtl=Child(h,L"BUTTON",T(L"Cancel",L"取消"),0,BS_PUSHBUTTON|WS_TABSTOP,414,284,94,27,ID_CANCEL);
        return 0;
    case WM_COMMAND:
        if(HIWORD(wp)!=BN_CLICKED)return 0;
        if(LOWORD(wp)==ID_UPDATE){
            if(finished){DestroyWindow(h);return 0;}
            if(!running){
                HANDLE t;
                running=TRUE;EnableWindow(updateCtl,FALSE);EnableWindow(cancelCtl,FALSE);
                SetWindowTextW(summaryCtl,T(L"Installing display driver and updating Guest Agent…",L"正在安装显卡驱动并更新客户机代理…"));
                t=CreateThread(NULL,0,Worker,h,0,NULL);
                if(t)CloseHandle(t);else{finalCode=GetLastError();PostMessageW(h,ID_DONE,0,0);}
            }
        }else if(LOWORD(wp)==ID_CANCEL&&!running){finalCode=ERROR_CANCELLED;DestroyWindow(h);}
        return 0;
    case ID_DONE:
        running=FALSE;finished=TRUE;
        SetWindowTextW(titleCtl,Good(finalCode)?T(L"Guest Tools update complete",L"客户机工具更新完成"):T(L"Setup did not complete",L"客户机工具未能完成安装"));
        _snwprintf(summary,ARRAYSIZE(summary),L"%ls %ls\r\n%ls %ls\r\n%ls",
            T(L"Display Driver (XPDM 3D):",L"显卡驱动（XPDM 3D）："),
            noDriver?T(L"Skipped",L"已跳过"):
                (driverCode==ERROR_NOT_FOUND?T(L"Skipped (no VirtIO GPU)",L"已跳过（未检测到 VirtIO 显卡）"):
                (Good(driverCode)?T(L"Installed",L"已安装"):T(L"Failed",L"安装失败"))),
            T(L"Guest Agent:",L"客户机代理："),driverOnly?T(L"Skipped",L"已跳过"):
                (!CanUpdateAgent()?T(L"Not run",L"未执行"):(Good(coreCode)?T(L"Updated",L"已更新"):T(L"Failed",L"更新失败"))),
            finalCode==ERROR_SUCCESS_REBOOT_REQUIRED?T(L"Restart Windows to activate the driver.",L"请重启 Windows 以启用显卡驱动。"):
                (!Good(finalCode)?T(L"See %TEMP%\\VAG-XP-Display.log and the Guest Tools log.",L"请查看 %TEMP%\\VAG-XP-Display.log 和客户机工具日志。"):T(L"Finished.",L"已完成。")));
        summary[ARRAYSIZE(summary)-1]=0;SetWindowTextW(summaryCtl,summary);
        ShowWindow(tlsCtl,SW_HIDE);ShowWindow(aeroCtl,SW_HIDE);ShowWindow(noteCtl,SW_HIDE);
        ShowWindow(cancelCtl,SW_HIDE);SetWindowTextW(updateCtl,T(L"Finish",L"完成"));EnableWindow(updateCtl,TRUE);
        return 0;
    case WM_CLOSE:if(!running){if(!finished)finalCode=ERROR_CANCELLED;DestroyWindow(h);}return 0;
    case WM_DESTROY:PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(h,msg,wp,lp);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE previous,LPWSTR args,int show)
{
    OSVERSIONINFOEXW os={0}; WCHAR **argv;int argc,i;
    WNDCLASSW wc={0};HWND h;MSG msg;
    UNREFERENCED_PARAMETER(previous);
    zh=PRIMARYLANGID(GetUserDefaultUILanguage())==LANG_CHINESE;
    if(GetModuleFileNameW(NULL,root,ARRAYSIZE(root))>=ARRAYSIZE(root)||!PathRemoveFileSpecW(root))
        return ERROR_BAD_PATHNAME;
    lstrcpynW(argsCopy,args,ARRAYSIZE(argsCopy));
    os.dwOSVersionInfoSize=sizeof(os);
    /* XP SP3: the unified INF and existing XP installer require exactly 5.1. */
    if(!GetVersionExW((OSVERSIONINFOW*)&os)||os.dwMajorVersion!=5||os.dwMinorVersion!=1||
       os.dwBuildNumber!=2600||os.wServicePackMajor<3) return RunChild(L"SetupCore.exe",argsCopy);
    argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    if(argv){
        for(i=1;i<argc;++i){
            if(ArgEq(argv[i],L"/quiet")||ArgEq(argv[i],L"-quiet")||ArgEq(argv[i],L"/q")||ArgEq(argv[i],L"/s"))quiet=TRUE;
            else if(ArgEq(argv[i],L"/nodriver")||ArgEq(argv[i],L"-nodriver"))noDriver=TRUE;
            else if(ArgEq(argv[i],L"/xpdriveronly")||ArgEq(argv[i],L"-xpdriveronly"))driverOnly=TRUE;
            else if(ArgEq(argv[i],L"/norestart")||ArgEq(argv[i],L"-norestart"))noRestart=TRUE;
        }
        LocalFree(argv);
    }
    if(quiet)return UpdateTools();
    wc.lpfnWndProc=WndProc;wc.hInstance=instance;
    wc.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(1));
    wc.hCursor=LoadCursorW(NULL,IDC_ARROW);wc.hbrBackground=(HBRUSH)(COLOR_BTNFACE+1);
    wc.lpszClassName=L"VAGXPFullSetup";RegisterClassW(&wc);
    h=CreateWindowExW(0,wc.lpszClassName,T(L"Virtual Aero Glass Guest Tools Setup",L"Virtual Aero Glass 客户机工具安装程序"),
       WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX, (GetSystemMetrics(SM_CXSCREEN)-544)/2,(GetSystemMetrics(SM_CYSCREEN)-352)/2,
       544,352,NULL,NULL,instance,NULL);
    if(!h)return GetLastError();
    ShowWindow(h,show?show:SW_SHOW);UpdateWindow(h);
    while(GetMessageW(&msg,NULL,0,0)>0){if(!IsDialogMessageW(h,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}}
    return finalCode;
}
