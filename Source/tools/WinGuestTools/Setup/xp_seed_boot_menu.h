// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#include <string.h>
#include <wchar.h>

/* XP Setup saves the pre-aligned FAT32 seed as BOOTSECT.DOS. Its
 * volume ID, LBA, and empty boot-code area distinguish it from DOS. */
static BOOL VagIsXpSeedBootSector(void)
{
    BYTE sector[512];
    static const BYTE emptyCode[420] = {0};
    DWORD read = 0;
    HANDLE file = CreateFileW(L"C:\\bootsect.dos", GENERIC_READ, FILE_SHARE_READ,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    BOOL match;
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    match = ReadFile(file, sector, sizeof(sector), &read, NULL) &&
            read == sizeof(sector) && !memcmp(sector + 3, "MSWIN4.1", 8) &&
            !memcmp(sector + 28, "\x00\x08\x00\x00", 4) &&
            !memcmp(sector + 67, "PXH ", 4) && !memcmp(sector + 82, "FAT32   ", 8) &&
            !memcmp(sector + 90, emptyCode, sizeof(emptyCode)) &&
            sector[510] == 0x55 && sector[511] == 0xAA;
    CloseHandle(file);
    return match;
}

/* Return 1 for a repair, 0 for an unrelated or already repaired menu and -1
 * for a write error. Keep the real Windows entry and its switches intact. */
static int VagRepairXpSeedBootMenu(void)
{
    static const WCHAR ini[] = L"C:\\boot.ini";
    static const WCHAR section[] = L"operating systems";
    static const WCHAR xpPath[] = L"multi(0)disk(0)rdisk(0)partition(1)\\WINDOWS";
    WCHAR windowsDir[MAX_PATH], defaultEntry[MAX_PATH], entries[4096], *entry;
    DWORD attributes, length, error;
    BOOL foundXp = FALSE, foundSeed = FALSE, written;

    length = GetWindowsDirectoryW(windowsDir, ARRAYSIZE(windowsDir));
    if (!length || length >= ARRAYSIZE(windowsDir) ||
        _wcsicmp(windowsDir, L"C:\\WINDOWS") || !VagIsXpSeedBootSector())
        return 0;
    GetPrivateProfileStringW(L"boot loader", L"default", L"", defaultEntry,
                             ARRAYSIZE(defaultEntry), ini);
    if (_wcsicmp(defaultEntry, xpPath)) return 0;
    length = GetPrivateProfileSectionW(section, entries, ARRAYSIZE(entries), ini);
    if (!length || length >= ARRAYSIZE(entries) - 2) return 0;

    for (entry = entries; *entry; entry += wcslen(entry) + 1) {
        WCHAR *equals = wcschr(entry, L'=');
        WCHAR *end = equals;
        size_t keyLength;
        if (!equals) return 0;
        while (end > entry && (end[-1] == L' ' || end[-1] == L'\t')) --end;
        keyLength = (size_t)(end - entry);
        if (!foundXp && keyLength == ARRAYSIZE(xpPath) - 1 &&
            !_wcsnicmp(entry, xpPath, keyLength))
            foundXp = TRUE;
        else if (!foundSeed && keyLength == 3 && !_wcsnicmp(entry, L"C:\\", 3))
            foundSeed = TRUE;
        else
            return 0;
    }
    if (!foundXp || !foundSeed) return 0;
    attributes = GetFileAttributesW(ini);
    if (attributes == INVALID_FILE_ATTRIBUTES) return -1;
    if ((attributes & FILE_ATTRIBUTE_READONLY) &&
        !SetFileAttributesW(ini, attributes & ~FILE_ATTRIBUTE_READONLY))
        return -1;
    written = WritePrivateProfileStringW(section, L"C:\\", NULL, ini);
    error = written ? ERROR_SUCCESS : GetLastError();
    if (!SetFileAttributesW(ini, attributes) && written) return -1;
    SetLastError(error);
    return written ? 1 : -1;
}
