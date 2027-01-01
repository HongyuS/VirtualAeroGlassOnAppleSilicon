// SPDX-License-Identifier: MIT
// XP x86 lab only. Restrict installation to the VirtIO GPU.
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <stdio.h>
#include <string.h>
#include "xpnpt_ioctl.h"

#define TARGET_VGA_CC "PCI\\VEN_1AF4&DEV_1050&CC_0300"
#define TARGET_NONVGA "PCI\\VEN_1AF4&DEV_1050&CC_0380"
#define TARGET_VGA    "PCI\\VEN_1AF4&DEV_1050"

static BOOL SiblingPath(char *path, const char *name)
{
    DWORD length = GetModuleFileNameA(NULL, path, MAX_PATH);
    char *base;
    if (!length || length >= MAX_PATH) return FALSE;
    base = strrchr(path, '\\');
    if (!base || (size_t)(base + 1 - path) + strlen(name) >= MAX_PATH) return FALSE;
    strcpy(base + 1, name);
    return TRUE;
}

static const char *FindMatchingId(HDEVINFO list, SP_DEVINFO_DATA *device, DWORD prop)
{
    char ids[2048] = {0};
    char *id;
    DWORD type;
    if (!SetupDiGetDeviceRegistryPropertyA(list, device, prop,
        &type, (BYTE *)ids, sizeof(ids)-2, NULL) || type != REG_MULTI_SZ)
        return NULL;
    for (id = ids; *id; id += strlen(id) + 1)
        if (!_stricmp(id, TARGET_VGA_CC)) return TARGET_VGA_CC;
    for (id = ids; *id; id += strlen(id) + 1)
        if (!_stricmp(id, TARGET_NONVGA)) return TARGET_NONVGA;
    for (id = ids; *id; id += strlen(id) + 1)
        if (!_stricmp(id, TARGET_VGA)) return TARGET_VGA;
    return NULL;
}

static const char *MatchTarget(HDEVINFO list, SP_DEVINFO_DATA *device)
{
    const char *match = FindMatchingId(list, device, SPDRP_HARDWAREID);
    if (match) return match;
    return FindMatchingId(list, device, SPDRP_COMPATIBLEIDS);
}

static HKEY OpenDisplaySettings(void)
{
    static const char registryRoot[] = "\\Registry\\Machine\\";
    DISPLAY_DEVICEA display;
    DWORD index;
    HKEY key;

    for (index = 0; ; ++index) {
        memset(&display, 0, sizeof(display));
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesA(NULL, index, &display, 0)) break;
        if (!(display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
            _strnicmp(display.DeviceID, TARGET_VGA, sizeof(TARGET_VGA) - 1) ||
            _strnicmp(display.DeviceKey, registryRoot, sizeof(registryRoot) - 1)) {
            continue;
        }
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, display.DeviceKey + sizeof(registryRoot) - 1,
                          0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
            return key;
        }
    }
    return NULL;
}

static int SelectDisplay(HDEVINFO list, SP_DEVINFO_DATA *device, BOOL useXpdm)
{
    static const char inbox[] = "framebuf\0";
    static const char xpdm[] = "vagdisp\0";
    static const char file[] = "\\vagdisp.dll";
    char service[128] = {0};
    char path[MAX_PATH];
    char source[MAX_PATH];
    UINT length;
    HKEY key;
    LONG rc;

    if (!SetupDiGetDeviceRegistryPropertyA(list, device, SPDRP_SERVICE, NULL,
            (BYTE *)service, sizeof(service)-1, NULL) || _stricmp(service, "vagvbe")) {
        puts("The VirtIO GPU is not using the vagvbe miniport");
        return 2;
    }
    key = OpenDisplaySettings();
    if (!key) {
        puts("Cannot open the active VirtIO GPU display settings");
        return 4;
    }
    if (useXpdm) {
        length = GetSystemDirectoryA(path, sizeof(path));
        if (!length || length > sizeof(path) - sizeof(file) ||
            !SiblingPath(source, "vagdisp.dll")) {
            puts("Cannot locate the display DLL or system directory");
            RegCloseKey(key);
            return 5;
        }
        memcpy(path + length, file, sizeof(file));
        if (!CopyFileA(source, path, FALSE)) {
            DWORD err = GetLastError();
            if (err == ERROR_SHARING_VIOLATION || err == ERROR_ACCESS_DENIED) {
                char staged[MAX_PATH];
                if (strlen(path) + 5 < sizeof(staged)) {
                    sprintf(staged, "%s.new", path);
                    if (CopyFileA(source, staged, FALSE) &&
                        MoveFileExA(staged, path,
                                    MOVEFILE_DELAY_UNTIL_REBOOT | MOVEFILE_REPLACE_EXISTING)) {
                        printf("Scheduled vagdisp.dll replacement on reboot.\n");
                    } else {
                        printf("Stage vagdisp.dll failed: %lu\n", GetLastError());
                        RegCloseKey(key);
                        return 5;
                    }
                } else {
                    printf("Copy vagdisp.dll failed: %lu\n", err);
                    RegCloseKey(key);
                    return 5;
                }
            } else {
                printf("Copy vagdisp.dll failed: %lu\n", err);
                RegCloseKey(key);
                return 5;
            }
        }
    }
    rc = RegSetValueExA(key, "InstalledDisplayDrivers", 0, REG_MULTI_SZ,
                       (const BYTE *)(useXpdm ? xpdm : inbox),
                       useXpdm ? sizeof(xpdm) : sizeof(inbox));
    RegCloseKey(key);
    if (rc == ERROR_SUCCESS) {
        char driverKey[128] = {0};
        if (SetupDiGetDeviceRegistryPropertyA(list, device, SPDRP_DRIVER, NULL,
                (BYTE *)driverKey, sizeof(driverKey) - 1, NULL) && driverKey[0]) {
            char settingsPath[MAX_PATH];
            if (strlen(driverKey) + 64 < sizeof(settingsPath)) {
                sprintf(settingsPath,
                        "SYSTEM\\CurrentControlSet\\Control\\Class\\%s\\Settings",
                        driverKey);
                if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, settingsPath,
                                  0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
                    rc = RegSetValueExA(key, "InstalledDisplayDrivers", 0, REG_MULTI_SZ,
                                        (const BYTE *)(useXpdm ? xpdm : inbox),
                                        useXpdm ? sizeof(xpdm) : sizeof(inbox));
                    RegCloseKey(key);
                }
            }
        }
    }
    if (rc == ERROR_SUCCESS &&
        RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "SYSTEM\\CurrentControlSet\\Services\\vagvbe\\Device0",
                      0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        rc = RegSetValueExA(key, "InstalledDisplayDrivers", 0, REG_MULTI_SZ,
                            (const BYTE *)(useXpdm ? xpdm : inbox),
                            useXpdm ? sizeof(xpdm) : sizeof(inbox));
        RegCloseKey(key);
    }
    if (rc != ERROR_SUCCESS) {
        printf("Select display failed: %ld\n", rc);
        return 5;
    }
    printf("%s will load after reboot.\n", useXpdm ? "vagdisp" : "framebuf");
    return 0;
}

static int Inspect(HDEVINFO list, SP_DEVINFO_DATA *device, BOOL remove)
{
    DWORD data[5], size = sizeof(data), type;
    HKEY key;
    LONG rc;
    char service[128] = {0};
    char filters[512] = {0};
    BOOL hasFilter = FALSE;
    char *f;
    SetupDiGetDeviceRegistryPropertyA(list, device, SPDRP_SERVICE, NULL,
        (BYTE *)service, sizeof(service)-1, NULL);
    if (SetupDiGetDeviceRegistryPropertyA(list, device, SPDRP_LOWERFILTERS, &type,
        (BYTE *)filters, sizeof(filters)-2, NULL) && type == REG_MULTI_SZ) {
        for (f = filters; *f; f += strlen(f) + 1)
            if (!_stricmp(f, "xpnpt")) { hasFilter = TRUE; break; }
    }
    printf("VirtIO GPU service: %s (lowerFilter xpnpt: %s)\n",
           service, hasFilter ? "yes" : "no");
    if (_stricmp(service, "xpnpt") && !hasFilter) return 2;
    if (remove) {
        if (SetupDiCallClassInstaller(DIF_REMOVE, list, device)) return 0;
        printf("Remove failed %lu\n", GetLastError());
        return 3;
    }
    key = SetupDiOpenDevRegKey(list, device, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) return 4;
    rc = RegQueryValueExA(key, "XpNptResult", NULL, &type, (BYTE *)data, &size);
    RegCloseKey(key);
    if (rc || type != REG_BINARY || size != sizeof(data)) {
        printf("Probe result unavailable (%ld)\n", rc);
        return 5;
    }
    printf("stage=%lu capsets=%lu wire=%lu caps=0x%08lx reply=0x%04lx\n",
           data[0], data[1], data[2], data[3], data[4]);
    return (data[0] == 20 || data[0] == 19) ? 0 : 6;
}

int main(int argc, char **argv)
{
    HDEVINFO list;
    SP_DEVINFO_DATA device;
    DWORD i;
    int rc = 1;
    BOOL reboot = FALSE;
    if (argc == 2 && !strcmp(argv[1], "abi")) {
        HANDLE h = CreateFileA(XPNPT_WIN32_PATH_A, GENERIC_READ | GENERIC_WRITE,
                               0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        XPNPT_INFO info;
        DWORD bytes = 0;
        if (h == INVALID_HANDLE_VALUE) {
            printf("Live xpnpt.sys unavailable (err=%lu)\n", GetLastError());
            return 1;
        }
        memset(&info, 0, sizeof(info));
        if (!DeviceIoControl(h, IOCTL_XPNPT_GET_INFO, NULL, 0,
                             &info, sizeof(info), &bytes, NULL)) {
            printf("IOCTL_XPNPT_GET_INFO failed (err=%lu)\n", GetLastError());
            CloseHandle(h);
            return 1;
        }
        CloseHandle(h);
        printf("Live xpnpt.sys ABI: %lu (required: %lu)\n",
               info.abi_version, (ULONG)XPNPT_ABI_VERSION);
        return (info.abi_version >= XPNPT_ABI_VERSION) ? 0 : 1;
    }
    if (argc == 2 && !strcmp(argv[1], "install")) {
        const char *hwid = NULL;
        char inf[MAX_PATH];
        HDEVINFO scan;
        if (!SiblingPath(inf, "xpnpt.inf")) {
            puts("Cannot locate xpnpt.inf beside lab.exe");
            return 7;
        }
        scan = SetupDiGetClassDevsA(NULL, "PCI", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
        if (scan != INVALID_HANDLE_VALUE) {
            device.cbSize = sizeof(device);
            for (i = 0; SetupDiEnumDeviceInfo(scan, i, &device); ++i) {
                hwid = MatchTarget(scan, &device);
                if (hwid) break;
            }
            SetupDiDestroyDeviceInfoList(scan);
        }
        if (!hwid) hwid = TARGET_NONVGA;
        if (!UpdateDriverForPlugAndPlayDevicesA(NULL, hwid, inf,
            INSTALLFLAG_FORCE, &reboot)) {
            printf("Update failed for %s: 0x%08lx\n", hwid, GetLastError());
            return 7;
        }
        printf("Installed on %s. Reboot required: %d\n", hwid, reboot);
    }
    list = SetupDiGetClassDevsA(NULL, "PCI", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (list == INVALID_HANDLE_VALUE) return 8;
    device.cbSize = sizeof(device);
    for (i = 0; SetupDiEnumDeviceInfo(list, i, &device); ++i) {
        if (!MatchTarget(list, &device)) continue;
        if (argc == 2 && !strcmp(argv[1], "use-display"))
            rc = SelectDisplay(list, &device, TRUE);
        else if (argc == 2 && !strcmp(argv[1], "install"))
            rc = SelectDisplay(list, &device, TRUE);
        else if (argc == 2 && !strcmp(argv[1], "restore-display"))
            rc = SelectDisplay(list, &device, FALSE);
        else
            rc = Inspect(list, &device, argc == 2 && !strcmp(argv[1], "remove"));
        break;
    }
    if (rc == 1) puts("No matching VirtIO GPU (1af4:1050)");
    SetupDiDestroyDeviceInfoList(list);
    return rc;
}
