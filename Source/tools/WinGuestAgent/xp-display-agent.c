/* SPDX-License-Identifier: MIT
 * XP-only display agent. COM3 is a separate, local QEMU UART; COM2 guest
 * agent and its clipboard/shared-folder/lifecycle services are unchanged.
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0501
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "../../drivers/xp-vbe/vagdisplaymode.h"

typedef struct {
    LONG rc;
    DWORD width, height, bpp, refreshHz;
    BOOL fallback;
} MODE_RESULT;

static BOOL CurrentMode(DEVMODEW *dm)
{
    ZeroMemory(dm, sizeof(*dm));
    dm->dmSize = sizeof(*dm);
    return EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, dm);
}

static BOOL FindMode(DWORD w, DWORD h, DWORD bpp, DWORD hz, BOOL nearest, DEVMODEW *out)
{
    DWORD i;
    ULONG best = 0xffffffffUL;
    BOOL found = FALSE;
    /* Starting at zero refreshes the Win32 mode enumeration cache. */
    for (i = 0; i < 256; ++i) {
        DEVMODEW mode;
        ULONG dx, dy, score;
        ZeroMemory(&mode, sizeof(mode)); mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsW(NULL, i, &mode)) break;
        if (mode.dmBitsPerPel != bpp || (hz && mode.dmDisplayFrequency != hz)) continue;
        if (mode.dmPelsWidth == w && mode.dmPelsHeight == h) {
            *out = mode; return TRUE;
        }
        if (!nearest || mode.dmPelsWidth > w || mode.dmPelsHeight > h) continue;
        dx = w - mode.dmPelsWidth; dy = h - mode.dmPelsHeight;
        score = dx*dx + dy*dy;
        if (!found || score < best) { *out = mode; best = score; found = TRUE; }
    }
    return found;
}

static MODE_RESULT ApplyMode(DWORD width, DWORD height, DWORD bpp, DWORD hz)
{
    MODE_RESULT result;
    DEVMODEW dm, current;
    VAG_DISPLAY_MODE_REQUEST_EX req;
    HDC dc;
    LONG registered = 0;
    ZeroMemory(&result, sizeof(result)); result.rc = DISP_CHANGE_BADMODE;
    if (!hz) hz = CurrentMode(&current) && current.dmDisplayFrequency >= 24 && current.dmDisplayFrequency <= 240 ? current.dmDisplayFrequency : 60;
    if (width < 640 || width > 4096 || height < 480 || height > 2160 ||
        (bpp != 16 && bpp != 32) || hz < 24 || hz > 240) goto done;
    width &= ~7UL;
    if (CurrentMode(&current) && current.dmPelsWidth == width &&
        current.dmPelsHeight == height && current.dmBitsPerPel == bpp && current.dmDisplayFrequency == hz) {
        result.rc = DISP_CHANGE_SUCCESSFUL; goto done;
    }
    if (!FindMode(width, height, bpp, hz, FALSE, &dm)) {
        req.Width = width; req.Height = height; req.BitsPerPel = bpp; req.RefreshHz=hz;
        dc = CreateDCW(L"DISPLAY", NULL, NULL, NULL);
        if (dc) {
            ULONG code = VAG_ESCAPE_CUSTOM_MODE_REFRESH;
            if (ExtEscape(dc, QUERYESCSUPPORT, sizeof(code), (LPCSTR)&code, 0, NULL) > 0)
                registered = ExtEscape(dc, VAG_ESCAPE_CUSTOM_MODE_REFRESH, sizeof(req), (LPCSTR)&req, 0, NULL);
            else if (hz == 60)
                registered = ExtEscape(dc, VAG_ESCAPE_CUSTOM_MODE, sizeof(VAG_DISPLAY_MODE_REQUEST), (LPCSTR)&req, 0, NULL);
            DeleteDC(dc);
        }
        if (registered <= 0 || !FindMode(width, height, bpp, hz, FALSE, &dm)) {
            /* Only actual enumerated modes, never inflate framebuffer memory. */
            if (!FindMode(width, height, bpp, hz, TRUE, &dm) && !FindMode(width, height, bpp, 0, TRUE, &dm)) goto done;
            result.fallback = TRUE;
        }
    }
    /* Keep the enumerated frequency, pixel format and driver-selected fields. */
    result.rc = ChangeDisplaySettingsExW(NULL, &dm, NULL, CDS_TEST, NULL);
    if (result.rc == DISP_CHANGE_SUCCESSFUL)
        result.rc = ChangeDisplaySettingsExW(NULL, &dm, NULL, CDS_UPDATEREGISTRY, NULL);
done:
    if (CurrentMode(&current)) {
        result.width = current.dmPelsWidth; result.height = current.dmPelsHeight; result.bpp = current.dmBitsPerPel; result.refreshHz=current.dmDisplayFrequency;
        if (result.rc == DISP_CHANGE_SUCCESSFUL &&
            (result.width != (result.fallback ? dm.dmPelsWidth : width) ||
             result.height != (result.fallback ? dm.dmPelsHeight : height) || result.bpp != bpp ||
             result.refreshHz != (result.fallback ? dm.dmDisplayFrequency : hz)))
            result.rc = DISP_CHANGE_FAILED;
    } else if (result.rc == DISP_CHANGE_SUCCESSFUL) result.rc = DISP_CHANGE_FAILED;
    return result;
}

static BOOL WriteAll(HANDLE port, const char *s)
{
    DWORD len = (DWORD)strlen(s), sent = 0, n;
    while (sent < len) {
        if (!WriteFile(port, s + sent, len - sent, &n, NULL) || n == 0) return FALSE;
        sent += n;
    }
    return TRUE;
}

static const char *Value(const char *line, const char *key)
{
    char name[64];
    const char *p;
    _snprintf(name, sizeof(name)-1, "\"%s\"", key); name[sizeof(name)-1] = 0;
    p = strstr(line, name);
    if (!p) return NULL;
    p += strlen(name);
    while (*p && isspace((unsigned char)*p)) ++p;
    if (*p++ != ':') return NULL;
    while (*p && isspace((unsigned char)*p)) ++p;
    return p;
}
static BOOL StringField(const char *line, const char *key, char *out, DWORD capacity)
{
    const char *p = Value(line, key); DWORD n = 0;
    if (!p || *p++ != '"') return FALSE;
    while (*p && *p != '"' && n+1 < capacity) {
        if (!isalnum((unsigned char)*p) && *p != '-') return FALSE;
        out[n++] = *p++;
    }
    out[n] = 0;
    return *p == '"' && n != 0;
}
static BOOL NumberField(const char *line, const char *key, DWORD *out)
{
    const char *p = Value(line,key);
    DWORD n=0, digits=0;
    if (!p) return FALSE;
    while (*p >= '0' && *p <= '9' && digits < 5) { n=n*10+(*p++-'0'); ++digits; }
    if (!digits || (*p >= '0' && *p <= '9')) return FALSE;
    *out=n; return TRUE;
}
static BOOL HandleLine(HANDLE port, const char *line)
{
    char type[64], id[64], out[384];
    DWORD w,h,b,hz=0;
    MODE_RESULT res;
    if (!StringField(line, "type", type, sizeof(type))) return TRUE;
    if (!strcmp(type,"query-status"))
        return WriteAll(port,"{\"type\":\"hello\",\"os\":\"Windows XP\",\"agentVersion\":\"xp-display-1.0\",\"desktopReady\":true}\n");
    if (!strcmp(type,"ping")) return WriteAll(port,"{\"type\":\"pong\"}\n");
    if (strcmp(type,"set-display-mode") || !StringField(line,"id",id,sizeof(id))) return TRUE;
    if (!NumberField(line,"width",&w) || !NumberField(line,"height",&h) ||
        !NumberField(line,"bpp",&b)) {
        ZeroMemory(&res,sizeof(res)); res.rc=DISP_CHANGE_BADPARAM;
    } else {
        (void)NumberField(line,"refreshHz",&hz);
        res=ApplyMode(w,h,b,hz);
    }
    _snprintf(out,sizeof(out)-1,
        "{\"type\":\"display-mode-result\",\"id\":\"%s\",\"ok\":%s,\"width\":%lu,\"height\":%lu,\"bpp\":%lu,\"refreshHz\":%lu,\"dispChange\":%ld,\"fallback\":%s}\n",
        id,res.rc==DISP_CHANGE_SUCCESSFUL?"true":"false",res.width,res.height,res.bpp,res.refreshHz,res.rc,res.fallback?"true":"false");
    out[sizeof(out)-1]=0;
    return WriteAll(port,out);
}
static HANDLE OpenPort(void)
{
    HANDLE port=CreateFileW(L"\\\\.\\COM3",GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,0,NULL);
    DCB cfg; COMMTIMEOUTS t;
    if (port==INVALID_HANDLE_VALUE) return port;
    ZeroMemory(&cfg,sizeof(cfg));cfg.DCBlength=sizeof(cfg);
    if (!GetCommState(port,&cfg)) goto fail;
    cfg.BaudRate=CBR_115200;cfg.ByteSize=8;cfg.Parity=NOPARITY;cfg.StopBits=ONESTOPBIT;
    cfg.fBinary=TRUE;cfg.fParity=FALSE;cfg.fOutxCtsFlow=FALSE;cfg.fOutxDsrFlow=FALSE;
    cfg.fDtrControl=DTR_CONTROL_ENABLE;cfg.fRtsControl=RTS_CONTROL_ENABLE;cfg.fOutX=FALSE;cfg.fInX=FALSE;
    cfg.fAbortOnError=FALSE;
    /* Return available bytes immediately, or wait up to 100 ms for
     * the first byte. See COMMTIMEOUTS documentation (both MAXDWORDs). */
    ZeroMemory(&t,sizeof(t));t.ReadIntervalTimeout=MAXDWORD;t.ReadTotalTimeoutMultiplier=MAXDWORD;
    t.ReadTotalTimeoutConstant=100;t.WriteTotalTimeoutConstant=1000;
    if (!SetCommState(port,&cfg)||!SetCommTimeouts(port,&t)) goto fail;
    SetupComm(port,4096,4096);PurgeComm(port,PURGE_RXCLEAR|PURGE_TXCLEAR);
    return port;
fail:
    CloseHandle(port);return INVALID_HANDLE_VALUE;
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE previous,LPWSTR args,int show)
{
    HANDLE lock,port;
    int argc;
    WCHAR **argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    UNREFERENCED_PARAMETER(instance);UNREFERENCED_PARAMETER(previous);
    UNREFERENCED_PARAMETER(args);UNREFERENCED_PARAMETER(show);
    if (argv && argc==5 && !_wcsicmp(argv[1],L"/test")) {
        FILE *f; MODE_RESULT res=ApplyMode(_wtoi(argv[2]),_wtoi(argv[3]),32,0);
        f=_wfopen(argv[4],L"wt");
        if(f){fprintf(f,"requested=%lsx%ls rc=%ld actual=%lux%lux%lu fallback=%d\n",argv[2],argv[3],res.rc,res.width,res.height,res.bpp,res.fallback);fclose(f);}
        LocalFree(argv);return res.rc==0?0:1;
    }
    if(argv)LocalFree(argv);
    lock=CreateMutexW(NULL,TRUE,L"Local\\VAGXPDisplayAgent");
    if (!lock || GetLastError()==ERROR_ALREADY_EXISTS) { if(lock)CloseHandle(lock); return 0; }
    for (;;) {
        char line[2048]; DWORD used=0; BOOL overflow=FALSE;
        port=OpenPort();
        if(port==INVALID_HANDLE_VALUE){Sleep(2000);continue;}
        if (!WriteAll(port,"{\"type\":\"hello\",\"os\":\"Windows XP\",\"agentVersion\":\"xp-display-1.0\",\"desktopReady\":true}\n")) {CloseHandle(port);Sleep(1000);continue;}
        for (;;) {
            char chunk[256]; DWORD got=0,i;
            if(!ReadFile(port,chunk,sizeof(chunk),&got,NULL))break;
            for(i=0;i<got;++i) {
                if(chunk[i]=='\n'){
                    if(!overflow){line[used]=0;if(!HandleLine(port,line))goto reconnect;}
                    used=0;overflow=FALSE;
                }else if(!overflow){
                    if(used+1<sizeof(line))line[used++]=chunk[i];else overflow=TRUE;
                }
            }
        }
reconnect:
        CloseHandle(port);Sleep(1000);
    }
}
