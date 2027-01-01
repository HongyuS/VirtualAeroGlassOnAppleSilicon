// SPDX-License-Identifier: MIT
// WDK 7.1 entry point for media assembled on an XP build machine.
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0501
#include <windows.h>
#include <newdev.h>
#include <setupapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "xp_seed_boot_menu.h"

static const WCHAR title[] = L"Virtual Aero Glass Guest Tools";
static const WCHAR gpuPrefix[] = L"PCI\\VEN_1AF4&DEV_1050";
static const WCHAR displayDriver[] = L"vagdisp\0";
static BOOL quiet;
static FILE *logFile;

static int Fail(const WCHAR *operation, DWORD error)
{
    WCHAR message[512];
    _snwprintf(message, ARRAYSIZE(message), L"%ls failed (0x%08lX).\nSee %%TEMP%%\\VAG-XP-Display.log.",
             operation, error);
    if (logFile) fwprintf(logFile, L"%ls\n", message);
    if (!quiet) MessageBoxW(NULL, message, title, MB_OK | MB_ICONERROR);
    return 1;
}

static DWORD LaunchFullSetup(const WCHAR *root, const WCHAR *args)
{
    WCHAR exe[MAX_PATH];
    WCHAR command[32768];
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process = {0};
    DWORD result = 1;

    if (!PathCombineW(exe, root, L"SetupFull.exe") ||
        _snwprintf(command, ARRAYSIZE(command), L"\"%ls\" %ls", exe, args) < 0)
        return Fail(L"Locate the full Guest Tools installer", ERROR_BUFFER_OVERFLOW);
    startup.cb = sizeof(startup);
    if (!CreateProcessW(exe, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process))
        return Fail(L"Start the full Guest Tools installer", GetLastError());
    if (WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &result);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return result;
}

static BOOL AddCertificate(const WCHAR *filename, const WCHAR *storeName)
{
    PCCERT_CONTEXT cert = NULL;
    HCERTSTORE store;
    BOOL ok = FALSE;
    DWORD error;
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, filename, CERT_QUERY_CONTENT_FLAG_CERT,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0, NULL, NULL, NULL,
                          NULL, NULL, (const void **)&cert))
        return FALSE;
    /* TrustedPublisher can be absent until its first use on clean XP. */
    store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                          CERT_SYSTEM_STORE_LOCAL_MACHINE,
                          storeName);
    if (store)
        ok = CertAddCertificateContextToStore(store, cert, CERT_STORE_ADD_USE_EXISTING, NULL);
    error = ok ? ERROR_SUCCESS : GetLastError();
    if (store) CertCloseStore(store, 0);
    CertFreeCertificateContext(cert);
    SetLastError(error);
    return ok;
}

static const WCHAR *MatchGpu(HDEVINFO list, SP_DEVINFO_DATA *dev, DWORD property)
{
    static const WCHAR *targets[] = {
        L"PCI\\VEN_1AF4&DEV_1050&CC_0300", L"PCI\\VEN_1AF4&DEV_1050&CC_0380", gpuPrefix
    };
    WCHAR ids[2048] = {0};
    const WCHAR *id;
    DWORD type;
    unsigned int i;
    if (!SetupDiGetDeviceRegistryPropertyW(list, dev, property, &type,
                                           (BYTE *)ids, sizeof(ids) - 2 * sizeof(WCHAR), NULL) ||
        type != REG_MULTI_SZ)
        return NULL;
    for (i = 0; i < ARRAYSIZE(targets); ++i)
        for (id = ids; *id; id += wcslen(id) + 1)
            if (!_wcsicmp(id, targets[i])) return targets[i];
    return NULL;
}

static BOOL SetDisplayDriver(HKEY key)
{
    if (key != INVALID_HANDLE_VALUE) {
        LONG rc = RegSetValueExW(key, L"InstalledDisplayDrivers", 0, REG_MULTI_SZ,
                                 (const BYTE *)displayDriver, sizeof(displayDriver));
        RegCloseKey(key);
        return rc == ERROR_SUCCESS;
    }
    return FALSE;
}

static void SetDisplayDriverAt(HKEY root, const WCHAR *path)
{
    HKEY key;
    if (RegOpenKeyExW(root, path, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS)
        SetDisplayDriver(key);
}

static void SelectDisplay(HDEVINFO list, SP_DEVINFO_DATA *dev)
{
    static const WCHAR registryPrefix[] = L"\\Registry\\Machine\\";
    HKEY driver = SetupDiOpenDevRegKey(list, dev, DICS_FLAG_GLOBAL, 0, DIREG_DRV,
                                      KEY_SET_VALUE | KEY_ENUMERATE_SUB_KEYS);
    DWORD i;
    if (driver != INVALID_HANDLE_VALUE) {
        SetDisplayDriverAt(driver, L"Settings");
        SetDisplayDriver(driver);
    }
    for (i = 0; ; ++i) {
        DISPLAY_DEVICEW display = {0};
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesW(NULL, i, &display, 0)) break;
        if ((display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
            !_wcsnicmp(display.DeviceID, gpuPrefix, ARRAYSIZE(gpuPrefix) - 1) &&
            !_wcsnicmp(display.DeviceKey, registryPrefix, ARRAYSIZE(registryPrefix) - 1)) {
            SetDisplayDriverAt(HKEY_LOCAL_MACHINE, display.DeviceKey + ARRAYSIZE(registryPrefix) - 1);
        }
    }
    SetDisplayDriverAt(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\vagvbe\\Device0");
}

static BOOL HasPackage(const WCHAR *package)
{
    static const WCHAR *files[] = {
        L"xpnpt.inf", L"xpnpt.cat", L"xpnpt.cer", L"vagvbe.sys", L"xpnpt.sys",
        L"vagdisp.dll", L"vaggl.dll", L"vagd3d9.dll", L"vagxpdisplay.exe",
        L"app-local\\d3d9.dll", L"app-local\\d3d8.dll",
        L"app-local\\ddraw.dll", L"app-local\\opengl32.dll"
    };
    WCHAR path[MAX_PATH];
    DWORD attrs;
    unsigned int i;
    for (i = 0; i < ARRAYSIZE(files); ++i) {
        if (!PathCombineW(path, package, files[i])) return FALSE;
        attrs = GetFileAttributesW(path);
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return FALSE;
    }
    return TRUE;
}

static DWORD InstallDriver(const WCHAR *package)
{
    WCHAR inf[MAX_PATH];
    WCHAR cert[MAX_PATH];
    HDEVINFO list;
    SP_DEVINFO_DATA dev = {0};
    const WCHAR *hardwareId = NULL;
    DWORD index;
    BOOL reboot;
    DWORD result = 1;

    if (!PathCombineW(inf, package, L"xpnpt.inf") ||
        !PathCombineW(cert, package, L"xpnpt.cer"))
        return Fail(L"Locate the XP driver package", ERROR_BUFFER_OVERFLOW);
    list = SetupDiGetClassDevsW(NULL, L"PCI", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (list == INVALID_HANDLE_VALUE)
        return Fail(L"Enumerate PCI devices", GetLastError());
    dev.cbSize = sizeof(dev);
    for (index = 0; SetupDiEnumDeviceInfo(list, index, &dev); ++index) {
        hardwareId = MatchGpu(list, &dev, SPDRP_HARDWAREID);
        if (!hardwareId) hardwareId = MatchGpu(list, &dev, SPDRP_COMPATIBLEIDS);
        if (hardwareId) break;
    }
    if (!hardwareId) {
        DWORD error = GetLastError();
        if (error == ERROR_NO_MORE_ITEMS) {
            Fail(L"Locate the VirtIO GPU (1AF4:1050)", ERROR_NOT_FOUND);
            /* The full installer can still update the agent on legacy VGA. */
            result = ERROR_NOT_FOUND;
        } else {
            Fail(L"Enumerate PCI devices", error);
        }
    } else if (!AddCertificate(cert, L"ROOT")) {
        Fail(L"Import the XP driver signing certificate into LocalMachine\\ROOT", GetLastError());
    } else if (!AddCertificate(cert, L"TrustedPublisher")) {
        Fail(L"Import the XP driver signing certificate into LocalMachine\\TrustedPublisher", GetLastError());
    } else if (!UpdateDriverForPlugAndPlayDevicesW(NULL, hardwareId, inf,
                                                  INSTALLFLAG_FORCE, &reboot)) {
        Fail(L"Bind the XP Neptune display driver", GetLastError());
    } else {
        if (logFile) fwprintf(logFile, L"Bound %ls using %ls (restart requested: %d)\n",
                              hardwareId, inf, reboot);
        SelectDisplay(list, &dev);
        result = ERROR_SUCCESS_REBOOT_REQUIRED;
    }
    SetupDiDestroyDeviceInfoList(list);
    return result;
}

static BOOL CopyAppLocal(const WCHAR *package)
{
    static const WCHAR *names[] = {L"d3d9.dll", L"d3d8.dll", L"ddraw.dll", L"opengl32.dll"};
    WCHAR programFiles[MAX_PATH], product[MAX_PATH], destination[MAX_PATH], source[MAX_PATH];
    WCHAR from[MAX_PATH], to[MAX_PATH];
    unsigned int i;
    int mkdirResult;

    if (FAILED(SHGetFolderPathW(NULL, CSIDL_PROGRAM_FILES, NULL, SHGFP_TYPE_CURRENT, programFiles)) ||
        !PathCombineW(product, programFiles, L"Virtual Aero Glass") ||
        !PathCombineW(destination, product, L"app-local") ||
        !PathCombineW(source, package, L"app-local")) {
        SetLastError(ERROR_BAD_PATHNAME);
        return FALSE;
    }
    mkdirResult = SHCreateDirectoryExW(NULL, destination, NULL);
    if (mkdirResult != ERROR_SUCCESS && mkdirResult != ERROR_ALREADY_EXISTS &&
        mkdirResult != ERROR_FILE_EXISTS) {
        SetLastError(mkdirResult);
        return FALSE;
    }
    for (i = 0; i < ARRAYSIZE(names); ++i) {
        if (!PathCombineW(from, source, names[i]) || !PathCombineW(to, destination, names[i])) {
            SetLastError(ERROR_BUFFER_OVERFLOW);
            return FALSE;
        }
        if (!CopyFileW(from, to, FALSE) || !SetFileAttributesW(to, FILE_ATTRIBUTE_NORMAL))
            return FALSE;
    }
    if (logFile) fwprintf(logFile, L"Installed app-local DLLs to %ls\n", destination);
    return TRUE;
}

/* The display companion uses an independent XP-only serial link. The
 * original guest agent remains installed and keeps its COM2 services. */
static BOOL InstallDisplayCompanion(const WCHAR *package)
{
    WCHAR programFiles[MAX_PATH], product[MAX_PATH], dst[MAX_PATH], tmp[MAX_PATH], src[MAX_PATH];
    WCHAR command[MAX_PATH + 4];
    HKEY key;
    LONG err;
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_PROGRAM_FILES, NULL, SHGFP_TYPE_CURRENT, programFiles)) ||
        !PathCombineW(product,programFiles,L"Virtual Aero Glass") ||
        !PathCombineW(dst,product,L"vagxpdisplay.exe") ||
        !PathCombineW(tmp,product,L"vagxpdisplay.new") ||
        !PathCombineW(src,package,L"vagxpdisplay.exe")) {
        SetLastError(ERROR_BAD_PATHNAME);return FALSE;
    }
    if(!CopyFileW(src,tmp,FALSE)||!SetFileAttributesW(tmp,FILE_ATTRIBUTE_NORMAL))return FALSE;
    if(!MoveFileExW(tmp,dst,MOVEFILE_REPLACE_EXISTING)) {
        if(!MoveFileExW(tmp,dst,MOVEFILE_REPLACE_EXISTING|MOVEFILE_DELAY_UNTIL_REBOOT))return FALSE;
    }
    if(_snwprintf(command,ARRAYSIZE(command),L"\"%ls\"",dst)<0){
        SetLastError(ERROR_BUFFER_OVERFLOW);return FALSE;
    }
    err=RegCreateKeyExW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run",
        0,NULL,0,KEY_SET_VALUE,NULL,&key,NULL);
    if(err==ERROR_SUCCESS){
        err=RegSetValueExW(key,L"VAGXpDisplayAgent",0,REG_SZ,(const BYTE*)command,
            (DWORD)((wcslen(command)+1)*sizeof(WCHAR)));
        RegCloseKey(key);
    }
    SetLastError(err);return err==ERROR_SUCCESS;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR args, int show)
{
    WCHAR root[MAX_PATH], package[MAX_PATH], temp[MAX_PATH], logPath[MAX_PATH];
    LPWSTR *argv;
    int argc, i;
    BOOL fullSetup = FALSE;
    OSVERSIONINFOEXW os = {0};
    DWORD length, result;

    UNREFERENCED_PARAMETER(instance);
    UNREFERENCED_PARAMETER(previous);
    UNREFERENCED_PARAMETER(show);
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (i = 1; i < argc; ++i) {
            if (!_wcsicmp(argv[i], L"/quiet") || !_wcsicmp(argv[i], L"-quiet")) quiet = TRUE;
            if (!_wcsicmp(argv[i], L"/nodriver") || !_wcsicmp(argv[i], L"-nodriver") ||
                !_wcsicmp(argv[i], L"/tlsfix") || !_wcsicmp(argv[i], L"-tlsfix"))
                fullSetup = TRUE;
        }
        LocalFree(argv);
    }
    length = GetModuleFileNameW(NULL, root, ARRAYSIZE(root));
    if (!length || length >= ARRAYSIZE(root) || !PathRemoveFileSpecW(root))
        return Fail(L"Locate the Guest Tools disc", ERROR_BAD_PATHNAME);
    os.dwOSVersionInfoSize = sizeof(os);
    if (!GetVersionExW((OSVERSIONINFOW *)&os) || os.dwMajorVersion != 5 || os.dwMinorVersion != 1 ||
        os.dwBuildNumber != 2600 || fullSetup)
        return LaunchFullSetup(root, args);
    if (os.wServicePackMajor < 3)
        return Fail(L"Windows XP SP3 x86 required", ERROR_OLD_WIN_VERSION);
    length = GetTempPathW(ARRAYSIZE(temp), temp);
    if (length && length < ARRAYSIZE(temp) && PathCombineW(logPath, temp, L"VAG-XP-Display.log"))
        logFile = _wfopen(logPath, L"wt, ccs=UTF-8");
    if (!PathCombineW(package, root, L"drivers\\xp-x86"))
        result = Fail(L"Locate the XP driver package", ERROR_BUFFER_OVERFLOW);
    else if (!HasPackage(package))
        result = Fail(L"XP driver package is incomplete", ERROR_FILE_NOT_FOUND);
    else {
        result = InstallDriver(package);
        if (result == ERROR_SUCCESS_REBOOT_REQUIRED && !CopyAppLocal(package))
            result = Fail(L"Install the application-local 3D libraries", GetLastError());
        if (result == ERROR_SUCCESS_REBOOT_REQUIRED && !InstallDisplayCompanion(package))
            result = Fail(L"Install the XP display agent", GetLastError());
    }
    if (result == ERROR_SUCCESS_REBOOT_REQUIRED) {
        int bootMenu = VagRepairXpSeedBootMenu();
        if (logFile && bootMenu > 0)
            fwprintf(logFile, L"Removed the XP Express FAT32 seed entry from boot.ini.\n");
        if (logFile && bootMenu < 0)
            fwprintf(logFile, L"Could not remove the XP Express FAT32 seed entry (0x%08lX).\n",
                     GetLastError());
    }
    if (logFile) fclose(logFile);
    if (!quiet && result == ERROR_SUCCESS_REBOOT_REQUIRED) {
        MessageBoxW(NULL, L"The XP display driver was installed. Restart Windows to activate it.",
                    title, MB_OK | MB_ICONINFORMATION);
    }
    return result;
}
