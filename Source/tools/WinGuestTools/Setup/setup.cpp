#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <oleauto.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <taskschd.h>
#include <tlhelp32.h>
#include <wincrypt.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "shlwapi.lib")

namespace {

constexpr int IDI_APPICON = 1;

constexpr UINT WM_APP_LOG_LINE = WM_APP + 10;
constexpr UINT WM_APP_PROGRESS = WM_APP + 11;
constexpr UINT WM_APP_INSTALL_DONE = WM_APP + 12;

constexpr int IDC_BTN_PRIMARY = 1001;
constexpr int IDC_BTN_SECONDARY = 1002;
constexpr int IDC_CHK_TLS = 1010;
constexpr int IDC_CHK_WINSAT = 1011;
constexpr int IDC_CHK_REBOOT = 1012;
constexpr int IDC_LBL_HEADER_TITLE = 1020;
constexpr int IDC_LBL_HEADER_SUB = 1021;
constexpr int IDC_LBL_INTRO = 1030;
constexpr int IDC_LBL_COMPONENTS = 1031;
constexpr int IDC_LBL_TLS_NOTE = 1032;
constexpr int IDC_LBL_WINSAT_NOTE = 1033;
constexpr int IDC_LBL_STEP = 1040;
constexpr int IDC_PROGRESS = 1041;
constexpr int IDC_EDIT_LOG = 1042;
constexpr int IDC_LBL_DONE_TITLE = 1050;
constexpr int IDC_EDIT_SUMMARY = 1051;

// ---------------- String & Encoding Helpers ----------------

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::wstring ConsoleBytesToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (n <= 0) {
        cp = GetOEMCP();
        flags = 0;
        n = MultiByteToWideChar(cp, flags, s.data(), (int)s.size(), nullptr, 0);
    }
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(cp, flags, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring TrimWide(const std::wstring& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
    return s.substr(a, b - a);
}

std::string TrimAscii(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool ContainsInsensitive(const std::wstring& hay, const wchar_t* needle) {
    if (hay.empty() || !needle || !*needle) return false;
    std::wstring low = hay;
    for (auto& ch : low) ch = (wchar_t)towlower(ch);
    std::wstring n(needle);
    for (auto& ch : n) ch = (wchar_t)towlower(ch);
    return low.find(n) != std::wstring::npos;
}

// ---------------- Bilingual Localization (EN & zh-Hans) ----------------

bool g_isZh = false;

const wchar_t* L(const wchar_t* en, const wchar_t* zh) {
    return g_isZh ? zh : en;
}

// ---------------- COM RAII Helpers (MSVC & MinGW compatible) ----------------

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    void Reset() {
        if (ptr_) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }
    T* Get() const { return ptr_; }
    T** Put() {
        Reset();
        return &ptr_;
    }
    T* operator->() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }
private:
    T* ptr_ = nullptr;
};

class Bstr {
public:
    Bstr() = default;
    explicit Bstr(const wchar_t* s) : b_(s ? SysAllocString(s) : nullptr) {}
    explicit Bstr(const std::wstring& s) : b_(SysAllocStringLen(s.c_str(), (UINT)s.size())) {}
    ~Bstr() { if (b_) SysFreeString(b_); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    BSTR Get() const { return b_; }
private:
    BSTR b_ = nullptr;
};

class Var {
public:
    Var() { VariantInit(&v_); }
    explicit Var(const wchar_t* s) {
        VariantInit(&v_);
        if (s) {
            v_.vt = VT_BSTR;
            v_.bstrVal = SysAllocString(s);
        }
    }
    explicit Var(const std::wstring& s) {
        VariantInit(&v_);
        v_.vt = VT_BSTR;
        v_.bstrVal = SysAllocStringLen(s.c_str(), (UINT)s.size());
    }
    ~Var() { VariantClear(&v_); }
    Var(const Var&) = delete;
    Var& operator=(const Var&) = delete;
    void Set(const std::wstring& s) {
        VariantClear(&v_);
        v_.vt = VT_BSTR;
        v_.bstrVal = SysAllocStringLen(s.c_str(), (UINT)s.size());
    }
    VARIANT Get() const { return v_; }
private:
    VARIANT v_;
};

// ---------------- WOW64 / OS / System Helpers ----------------

bool Is64BitOS() {
#if defined(_WIN64)
    return true;
#else
    static int cached = -1;
    if (cached < 0) {
        typedef BOOL(WINAPI* PFN_IsWow64Process)(HANDLE, PBOOL);
        auto fn = reinterpret_cast<PFN_IsWow64Process>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process"));
        BOOL wow64 = FALSE;
        cached = (fn && fn(GetCurrentProcess(), &wow64) && wow64 != FALSE) ? 1 : 0;
    }
    return cached == 1;
#endif
}

REGSAM Native64RegFlag() {
    return Is64BitOS() ? KEY_WOW64_64KEY : 0;
}

std::wstring NativeSystemExe(const wchar_t* exeName) {
#if !defined(_WIN64)
    if (Is64BitOS()) {
        wchar_t winDir[MAX_PATH] = {};
        if (GetWindowsDirectoryW(winDir, MAX_PATH) > 0) {
            std::wstring candidate = std::wstring(winDir) + L"\\Sysnative\\" + exeName;
            if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
                return candidate;
            }
        }
    }
#endif
    wchar_t sysDir[MAX_PATH] = {};
    if (GetSystemDirectoryW(sysDir, MAX_PATH) > 0) {
        return std::wstring(sysDir) + L"\\" + exeName;
    }
    return std::wstring(L"C:\\Windows\\System32\\") + exeName;
}

std::wstring NativeSystem32DisplayPath(const wchar_t* exeName) {
    // Task Scheduler & services run natively, so they need C:\Windows\System32\..., not Sysnative.
    wchar_t winDir[MAX_PATH] = {};
    if (GetWindowsDirectoryW(winDir, MAX_PATH) > 0) {
        return std::wstring(winDir) + L"\\System32\\" + exeName;
    }
    return std::wstring(L"C:\\Windows\\System32\\") + exeName;
}

std::wstring NativeProgramFiles() {
    wchar_t buf[MAX_PATH] = {};
    if (Is64BitOS()) {
        if (GetEnvironmentVariableW(L"ProgramW6432", buf, MAX_PATH) > 0) {
            return std::wstring(buf);
        }
    }
    if (GetEnvironmentVariableW(L"ProgramFiles", buf, MAX_PATH) > 0) {
        return std::wstring(buf);
    }
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr, SHGFP_TYPE_CURRENT, buf))) {
        return std::wstring(buf);
    }
    return L"C:\\Program Files";
}

std::wstring GetProgramDataVagDir() {
    wchar_t buf[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, SHGFP_TYPE_CURRENT, buf))) {
        return std::wstring(buf) + L"\\VirtualAeroGlass";
    }
    if (GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH) > 0) {
        return std::wstring(buf) + L"\\VirtualAeroGlass";
    }
    return L"C:\\ProgramData\\VirtualAeroGlass";
}

struct WindowsNTVersion {
    DWORD major = 0;
    DWORD minor = 0;
    DWORD build = 0;
    std::wstring versionString;
    std::wstring displayNameEn;
    std::wstring displayNameZh;
};

WindowsNTVersion GetWindowsNTVersion() {
    static WindowsNTVersion cached;
    static bool init = false;
    if (init) return cached;

    OSVERSIONINFOW osv = {};
    osv.dwOSVersionInfoSize = sizeof(osv);
    bool got = false;
    HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
    if (hNt) {
        typedef LONG(WINAPI* PFN_RtlGetVersion)(OSVERSIONINFOW*);
        auto fn = reinterpret_cast<PFN_RtlGetVersion>(GetProcAddress(hNt, "RtlGetVersion"));
        if (fn && fn(&osv) == 0) got = true;
    }
    if (!got) {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
        GetVersionExW(&osv);
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    }

    cached.major = osv.dwMajorVersion;
    cached.minor = osv.dwMinorVersion;
    cached.build = osv.dwBuildNumber;
    cached.versionString = std::to_wstring(cached.major) + L"." + std::to_wstring(cached.minor);
    if (cached.major == 6 && cached.minor == 1) {
        cached.displayNameEn = L"Windows 7";
        cached.displayNameZh = L"Windows 7";
    } else if (cached.major == 6 && cached.minor == 0) {
        cached.displayNameEn = L"Windows Vista";
        cached.displayNameZh = L"Windows Vista";
    } else if (cached.major == 6 && cached.minor == 2) {
        cached.displayNameEn = L"Windows 8";
        cached.displayNameZh = L"Windows 8";
    } else if (cached.major == 6 && cached.minor == 3) {
        cached.displayNameEn = L"Windows 8.1";
        cached.displayNameZh = L"Windows 8.1";
    } else if (cached.major >= 10) {
        cached.displayNameEn = (cached.build >= 22000) ? L"Windows 11" : L"Windows 10";
        cached.displayNameZh = cached.displayNameEn;
    } else {
        cached.displayNameEn = L"Windows NT " + cached.versionString;
        cached.displayNameZh = cached.displayNameEn;
    }
    init = true;
    return cached;
}

bool IsWin7OrVista() {
    WindowsNTVersion nt = GetWindowsNTVersion();
    return nt.major == 6 && (nt.minor == 0 || nt.minor == 1);
}

bool FileExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool DirExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool ReadBinaryFile(const std::wstring& path, std::vector<uint8_t>& out, size_t maxBytes = 16 * 1024 * 1024) {
    out.clear();
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(hf, &sz) || sz.QuadPart <= 0 || (uint64_t)sz.QuadPart > maxBytes) {
        CloseHandle(hf);
        return false;
    }
    out.resize((size_t)sz.QuadPart);
    DWORD readBytes = 0;
    BOOL ok = ReadFile(hf, out.data(), (DWORD)out.size(), &readBytes, nullptr);
    CloseHandle(hf);
    if (!ok || readBytes != out.size()) {
        out.clear();
        return false;
    }
    return true;
}

std::string ReadSmallUtf8File(const std::wstring& path, size_t maxBytes = 65536) {
    std::vector<uint8_t> raw;
    if (!ReadBinaryFile(path, raw, maxBytes)) return "";
    std::string s(reinterpret_cast<const char*>(raw.data()), raw.size());
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) {
        s.erase(0, 3);
    }
    return s;
}

bool WriteUtf8FileAtomic(const std::wstring& path, const std::string& content) {
    std::wstring tmpPath = path + L".tmp";
    HANDLE hf = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = (content.empty() ||
               (WriteFile(hf, content.data(), (DWORD)content.size(), &written, nullptr) && written == content.size()));
    CloseHandle(hf);
    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        HANDLE hf2 = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf2 == INVALID_HANDLE_VALUE) return false;
        written = 0;
        ok = (content.empty() ||
              (WriteFile(hf2, content.data(), (DWORD)content.size(), &written, nullptr) && written == content.size()));
        CloseHandle(hf2);
        return ok != FALSE;
    }
    return true;
}

// ---------------- Registry, KB, Driver, WinSAT Detection ----------------

bool RegWriteDword(HKEY root, const wchar_t* subKey, const wchar_t* name, DWORD value, REGSAM extraSam = 0) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE | extraSam, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = RegSetValueExW(hk, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(hk);
    return rc == ERROR_SUCCESS;
}

bool SetTlsRebootPendingVolatile() {
    HKEY hParent = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\VirtualAeroGlass", 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_CREATE_SUB_KEY | Native64RegFlag(),
                        nullptr, &hParent, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    HKEY hSession = nullptr;
    LONG rc = RegCreateKeyExW(hParent, L"Session", 0, nullptr,
                              REG_OPTION_VOLATILE, KEY_SET_VALUE | Native64RegFlag(),
                              nullptr, &hSession, nullptr);
    RegCloseKey(hParent);
    if (rc != ERROR_SUCCESS) return false;
    DWORD one = 1;
    rc = RegSetValueExW(hSession, L"TLSRebootPending", 0, REG_DWORD,
                        reinterpret_cast<const BYTE*>(&one), sizeof(one));
    RegCloseKey(hSession);
    return rc == ERROR_SUCCESS;
}

bool IsTls12RegistryEnabled() {
    HKEY hk = nullptr;
    bool schannelOk = false;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.2\\Client",
                      0, KEY_READ | Native64RegFlag(), &hk) == ERROR_SUCCESS) {
        DWORD type = 0, enabled = 0, disabledByDef = 0, cb = sizeof(DWORD);
        bool hasEnabled = (RegQueryValueExW(hk, L"Enabled", nullptr, &type,
                                            reinterpret_cast<LPBYTE>(&enabled), &cb) == ERROR_SUCCESS &&
                           type == REG_DWORD);
        cb = sizeof(DWORD);
        bool hasDisabled = (RegQueryValueExW(hk, L"DisabledByDefault", nullptr, &type,
                                             reinterpret_cast<LPBYTE>(&disabledByDef), &cb) == ERROR_SUCCESS &&
                            type == REG_DWORD);
        RegCloseKey(hk);
        schannelOk = hasEnabled && (enabled == 1) && (!hasDisabled || disabledByDef == 0);
    }
    if (!schannelOk) return false;

    bool winHttpOk = false;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\WinHttp",
                      0, KEY_READ | Native64RegFlag(), &hk) == ERROR_SUCCESS) {
        DWORD type = 0, proto = 0, cb = sizeof(DWORD);
        if (RegQueryValueExW(hk, L"DefaultSecureProtocols", nullptr, &type,
                             reinterpret_cast<LPBYTE>(&proto), &cb) == ERROR_SUCCESS &&
            type == REG_DWORD && (proto & 0x00000800u) != 0) {
            winHttpOk = true;
        }
        RegCloseKey(hk);
    }
    return winHttpOk;
}

WORD GetWinHttpFileVersionRevision() {
    std::wstring path = NativeSystemExe(L"winhttp.dll");
    DWORD dummy = 0;
    DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (sz == 0 || sz > 2 * 1024 * 1024) return 0;
    std::vector<uint8_t> buf(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) return 0;
    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<LPVOID*>(&ffi), &len) || !ffi || len < sizeof(VS_FIXEDFILEINFO)) {
        return 0;
    }
    return LOWORD(ffi->dwFileVersionLS);
}

bool HasCbsPackageContainingAny(const wchar_t* const* lowerNeedles, size_t count) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Component Based Servicing\\Packages",
                      0, KEY_READ | Native64RegFlag(), &hk) != ERROR_SUCCESS) {
        return false;
    }
    bool found = false;
    wchar_t name[512];
    for (DWORD idx = 0; !found; ++idx) {
        DWORD nameLen = 512;
        LONG rc = RegEnumKeyExW(hk, idx, name, &nameLen, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        std::wstring low(name, nameLen);
        for (auto& ch : low) ch = (wchar_t)towlower(ch);
        for (size_t i = 0; i < count; ++i) {
            if (low.find(lowerNeedles[i]) != std::wstring::npos) {
                found = true;
                break;
            }
        }
    }
    RegCloseKey(hk);
    return found;
}

bool IsKB3140245Present() {
    WindowsNTVersion nt = GetWindowsNTVersion();
    if (!(nt.major == 6 && nt.minor == 1)) return false;
    static const wchar_t* kNeedles[] = { L"kb3140245", L"kb3125574" };
    return HasCbsPackageContainingAny(kNeedles, 2) || (GetWinHttpFileVersionRevision() >= 23375);
}

bool IsKB4019276Present() {
    WindowsNTVersion nt = GetWindowsNTVersion();
    if (!(nt.major == 6 && nt.minor == 0)) return false;
    static const wchar_t* kNeedles[] = { L"kb4019276" };
    return HasCbsPackageContainingAny(kNeedles, 1) || (GetWinHttpFileVersionRevision() >= 24088);
}

std::wstring ReadInstalledDisplayDriverVersion() {
    static const wchar_t* kDisplayClass =
        L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    HKEY rootKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDisplayClass, 0, KEY_READ | Native64RegFlag(), &rootKey) != ERROR_SUCCESS) {
        return L"";
    }
    auto readStr = [](HKEY k, const wchar_t* name) -> std::wstring {
        DWORD type = 0, bytes = 0;
        if (RegQueryValueExW(k, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
            (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t) || bytes > 4096) {
            return L"";
        }
        std::wstring buf(bytes / sizeof(wchar_t), L'\0');
        if (RegQueryValueExW(k, name, nullptr, &type, reinterpret_cast<LPBYTE>(&buf[0]), &bytes) != ERROR_SUCCESS) {
            return L"";
        }
        size_t nul = buf.find(L'\0');
        if (nul != std::wstring::npos) buf.resize(nul);
        return buf;
    };

    std::wstring found;
    for (int i = 0; i < 32; ++i) {
        wchar_t sub[16] = {};
        swprintf(sub, 16, L"%04d", i);
        HKEY subKey = nullptr;
        if (RegOpenKeyExW(rootKey, sub, 0, KEY_READ | Native64RegFlag(), &subKey) != ERROR_SUCCESS) continue;
        std::wstring matchId = readStr(subKey, L"MatchingDeviceId");
        std::wstring infPath = readStr(subKey, L"InfPath");
        std::wstring desc = readStr(subKey, L"DriverDesc");
        std::wstring ver = readStr(subKey, L"DriverVersion");
        RegCloseKey(subKey);
        if (!ver.empty() &&
            (ContainsInsensitive(matchId, L"ven_1af4&dev_1050") ||
             ContainsInsensitive(infPath, L"viogpu3d") ||
             ContainsInsensitive(desc, L"virtio") ||
             ContainsInsensitive(desc, L"virtual aero glass"))) {
            found = ver;
            break;
        }
    }
    RegCloseKey(rootKey);
    return found;
}

bool HasExistingWinSatFormalAssessment() {
    wchar_t winDir[MAX_PATH] = {};
    if (GetWindowsDirectoryW(winDir, MAX_PATH) == 0) return false;
    std::wstring pattern = std::wstring(winDir) + L"\\Performance\\WinSAT\\DataStore\\*Formal.Assessment*.xml";
    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return false;
    FindClose(hFind);
    return true;
}

bool IsTestSigningActiveThisBoot() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control",
                      0, KEY_READ | Native64RegFlag(), &hk) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t buf[1024] = {};
    DWORD type = 0, cb = sizeof(buf) - sizeof(wchar_t);
    bool active = false;
    if (RegQueryValueExW(hk, L"SystemStartOptions", nullptr, &type,
                         reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        active = ContainsInsensitive(buf, L"TESTSIGNING");
    }
    RegCloseKey(hk);
    return active;
}

// ---------------- CryptoAPI Certificate Helpers ----------------

bool AddDerOrPemCertToStore(HCERTSTORE hStore, const std::vector<uint8_t>& raw) {
    if (raw.empty()) return false;
    if (CertAddEncodedCertificateToStore(hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                         raw.data(), (DWORD)raw.size(),
                                         CERT_STORE_ADD_REPLACE_EXISTING, nullptr)) {
        return true;
    }
    DWORD derSize = 0;
    if (!CryptStringToBinaryA(reinterpret_cast<const char*>(raw.data()), (DWORD)raw.size(),
                              CRYPT_STRING_BASE64HEADER, nullptr, &derSize, nullptr, nullptr) ||
        derSize == 0) {
        return false;
    }
    std::vector<uint8_t> der(derSize);
    if (!CryptStringToBinaryA(reinterpret_cast<const char*>(raw.data()), (DWORD)raw.size(),
                              CRYPT_STRING_BASE64HEADER, der.data(), &derSize, nullptr, nullptr)) {
        return false;
    }
    return CertAddEncodedCertificateToStore(hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                            der.data(), derSize,
                                            CERT_STORE_ADD_REPLACE_EXISTING, nullptr) != FALSE;
}

bool ImportSingleCertToLocalMachineStore(const std::wstring& certPath, const wchar_t* storeName, DWORD& outErr) {
    outErr = ERROR_SUCCESS;
    std::vector<uint8_t> bytes;
    if (!ReadBinaryFile(certPath, bytes)) {
        outErr = GetLastError();
        return false;
    }
    HCERTSTORE hStore = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                      CERT_SYSTEM_STORE_LOCAL_MACHINE, storeName);
    if (!hStore) {
        outErr = GetLastError();
        return false;
    }
    bool ok = AddDerOrPemCertToStore(hStore, bytes);
    if (!ok) outErr = GetLastError();
    CertCloseStore(hStore, 0);
    return ok;
}

bool ImportRootCertsDirectory(const std::wstring& certsDir, int& outImported, int& outFailed, std::wstring& outErr) {
    outImported = 0;
    outFailed = 0;
    if (!DirExists(certsDir)) return true;

    HCERTSTORE hRoot = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                     CERT_SYSTEM_STORE_LOCAL_MACHINE, L"ROOT");
    if (!hRoot) {
        outErr = L"Failed to open LocalMachine\\ROOT certificate store (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    std::wstring sstPath = certsDir + L"\\roots.sst";
    if (FileExists(sstPath)) {
        std::vector<uint8_t> sstBytes;
        if (ReadBinaryFile(sstPath, sstBytes)) {
            CRYPT_DATA_BLOB blob = {};
            blob.cbData = (DWORD)sstBytes.size();
            blob.pbData = sstBytes.data();
            HCERTSTORE hSrc = CertOpenStore(CERT_STORE_PROV_SERIALIZED,
                                            X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                            0, CERT_STORE_READONLY_FLAG, &blob);
            if (hSrc) {
                PCCERT_CONTEXT ctx = nullptr;
                while ((ctx = CertEnumCertificatesInStore(hSrc, ctx)) != nullptr) {
                    if (CertAddCertificateContextToStore(hRoot, ctx, CERT_STORE_ADD_REPLACE_EXISTING, nullptr)) {
                        outImported++;
                    } else {
                        outFailed++;
                    }
                }
                CertCloseStore(hSrc, 0);
            } else {
                outFailed++;
            }
        } else {
            outFailed++;
        }
    }

    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW((certsDir + L"\\*").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring name(fd.cFileName);
            size_t dot = name.rfind(L'.');
            if (dot == std::wstring::npos) continue;
            std::wstring ext = name.substr(dot);
            for (auto& ch : ext) ch = (wchar_t)towlower(ch);
            if (ext != L".cer" && ext != L".crt") continue;
            std::vector<uint8_t> bytes;
            if (ReadBinaryFile(certsDir + L"\\" + name, bytes) && AddDerOrPemCertToStore(hRoot, bytes)) {
                outImported++;
            } else {
                outFailed++;
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    CertCloseStore(hRoot, 0);
    return true;
}

// ---------------- Process & Service Helpers ----------------

bool RunHiddenCaptureOutput(const std::wstring& cmdLine, DWORD timeoutMs, DWORD& outExitCode, std::wstring& outText) {
    outExitCode = 1;
    outText.clear();

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        return false;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;
    si.hStdInput = INVALID_HANDLE_VALUE;

    PROCESS_INFORMATION pi = {};
    std::wstring mutableCmd = cmdLine;
    BOOL created = CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(hWrite);
    if (!created) {
        CloseHandle(hRead);
        return false;
    }

    std::string rawOut;
    char buf[4096];
    DWORD readBytes = 0;
    while (ReadFile(hRead, buf, sizeof(buf), &readBytes, nullptr) && readBytes > 0) {
        if (rawOut.size() < 262144) {
            rawOut.append(buf, readBytes);
        }
    }
    CloseHandle(hRead);

    DWORD waitRc = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (waitRc == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &outExitCode);
    } else {
        TerminateProcess(pi.hProcess, 1);
        outExitCode = WAIT_TIMEOUT;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    outText = ConsoleBytesToWide(rawOut);
    return waitRc == WAIT_OBJECT_0;
}

void TerminateRunningProcessesByName(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    std::vector<HANDLE> procs;
    DWORD selfPid = GetCurrentProcessId();
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID != selfPid && _wcsicmp(pe.szExeFile, exeName) == 0) {
                HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
                if (hProc) {
                    TerminateProcess(hProc, 0);
                    procs.push_back(hProc);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    for (HANDLE h : procs) {
        WaitForSingleObject(h, 5000);
        CloseHandle(h);
    }
    if (!procs.empty()) {
        Sleep(200);
    }
}

bool EnablePrivilegeByName(const wchar_t* privName) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return false;
    LUID luid = {};
    bool ok = false;
    if (LookupPrivilegeValueW(nullptr, privName, &luid)) {
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        ok = (GetLastError() == ERROR_SUCCESS);
    }
    CloseHandle(tok);
    return ok;
}

bool TriggerWindowsRestart() {
    EnablePrivilegeByName(SE_SHUTDOWN_NAME);
    if (InitiateSystemShutdownExW(
            nullptr, nullptr, 1, FALSE, TRUE,
            SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_INSTALLATION | SHTDN_REASON_FLAG_PLANNED)) {
        return true;
    }
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = L"\"" + NativeSystemExe(L"shutdown.exe") + L"\" /r /t 1";
    if (CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }
    return false;
}

// ---------------- Installer State & Metadata ----------------

struct IsoMetadata {
    std::wstring driverPackage;
    std::wstring driverVersion;
    std::wstring agentVersion;
    std::wstring rootCertBundleVersion;
    int rootCertCount = 0;
};

struct InstallOptions {
    bool quiet = false;
    bool noRestart = false;
    bool enableTlsFix = true;
    bool scheduleWinSat = true;
};

struct InstallOutcome {
    bool succeeded = false;
    bool needsReboot = false;
    bool tlsApplied = false;
    bool tlsSkippedOs = false;
    bool kb3140245Present = false;
    bool kb4019276Present = false;
    bool winSatScheduled = false;
    int certsImported = 0;
    int certsFailed = 0;
    std::wstring errorMessage;
    std::wstring logFilePath;
};

enum class WizardPage {
    Welcome,
    Installing,
    Complete,
};

HANDLE g_installerMutex = nullptr;
std::wstring g_isoRoot;
IsoMetadata g_isoMeta;
std::wstring g_installedDriverVer;
bool g_installedAgentPresent = false;
bool g_isUpgrade = false;
bool g_hasWinSatFormal = false;
InstallOptions g_opts;
InstallOutcome g_outcome;

std::mutex g_logMutex;
HANDLE g_logFile = INVALID_HANDLE_VALUE;
HWND g_mainHwnd = nullptr;
WizardPage g_page = WizardPage::Welcome;
int g_dpi = 96;

HFONT g_fontNormal = nullptr;
HFONT g_fontTitle = nullptr;
HFONT g_fontSmall = nullptr;
HFONT g_fontLog = nullptr;
HICON g_iconBig = nullptr;
HICON g_iconSmall = nullptr;
HBRUSH g_whiteBrush = nullptr;

HWND g_lblHeaderTitle = nullptr;
HWND g_lblHeaderSub = nullptr;
HWND g_lblIntro = nullptr;
HWND g_lblComponents = nullptr;
HWND g_chkTls = nullptr;
HWND g_lblTlsNote = nullptr;
HWND g_chkWinSat = nullptr;
HWND g_lblWinSatNote = nullptr;
HWND g_lblStep = nullptr;
HWND g_progress = nullptr;
HWND g_editLog = nullptr;
HWND g_lblDoneTitle = nullptr;
HWND g_editSummary = nullptr;
HWND g_chkReboot = nullptr;
HWND g_btnPrimary = nullptr;
HWND g_btnSecondary = nullptr;

int S(int px) {
    return MulDiv(px, g_dpi, 96);
}

void OpenInstallLog() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    std::wstring dir = GetProgramDataVagDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    g_outcome.logFilePath = dir + L"\\install.log";
    if (g_logFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
    g_logFile = CreateFileW(g_outcome.logFilePath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_logFile != INVALID_HANDLE_VALUE) {
        // Write UTF-8 BOM for Notepad compatibility on Windows 7
        const BYTE bom[3] = {0xEF, 0xBB, 0xBF};
        DWORD w = 0;
        WriteFile(g_logFile, bom, 3, &w, nullptr);
    }
}

void CloseInstallLog() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
}

void LogLine(const std::wstring& msg) {
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        if (g_logFile != INVALID_HANDLE_VALUE) {
            std::string utf8 = WideToUtf8(msg) + "\r\n";
            DWORD written = 0;
            WriteFile(g_logFile, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
            FlushFileBuffers(g_logFile);
        }
    }
    if (g_mainHwnd) {
        auto* copy = new std::wstring(msg);
        if (!PostMessageW(g_mainHwnd, WM_APP_LOG_LINE, 0, reinterpret_cast<LPARAM>(copy))) {
            delete copy;
        }
    }
}

void LogMultilineOutput(const std::wstring& prefix, const std::wstring& text) {
    size_t start = 0;
    while (start < text.size()) {
        size_t nl = text.find(L'\n', start);
        std::wstring line = (nl == std::wstring::npos) ? text.substr(start) : text.substr(start, nl - start);
        line = TrimWide(line);
        if (!line.empty()) {
            LogLine(prefix + line);
        }
        if (nl == std::wstring::npos) break;
        start = nl + 1;
    }
}

void ReportProgress(int pct, const std::wstring& stepText) {
    LogLine(L"[" + std::to_wstring(pct) + L"%] " + stepText);
    if (g_mainHwnd) {
        auto* copy = new std::wstring(stepText);
        if (!PostMessageW(g_mainHwnd, WM_APP_PROGRESS, (WPARAM)pct, reinterpret_cast<LPARAM>(copy))) {
            delete copy;
        }
    }
}

void LoadIsoMetadata() {
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        std::wstring p(exePath);
        size_t sl = p.rfind(L'\\');
        g_isoRoot = (sl == std::wstring::npos) ? L"." : p.substr(0, sl);
    } else {
        g_isoRoot = L".";
    }

    std::string raw = ReadSmallUtf8File(g_isoRoot + L"\\VERSION.txt", 16384);
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t nl = raw.find('\n', pos);
        std::string line = (nl == std::string::npos) ? raw.substr(pos) : raw.substr(pos, nl - pos);
        size_t eq = line.find('=');
        if (eq != std::string::npos) {
            std::string k = TrimAscii(line.substr(0, eq));
            std::string v = TrimAscii(line.substr(eq + 1));
            if (k == "DriverPackage") g_isoMeta.driverPackage = Utf8ToWide(v);
            else if (k == "DriverVer") {
                size_t comma = v.find(',');
                std::string dotted = (comma != std::string::npos) ? TrimAscii(v.substr(comma + 1)) : v;
                g_isoMeta.driverVersion = Utf8ToWide(dotted);
            } else if (k == "AgentVersion") {
                g_isoMeta.agentVersion = Utf8ToWide(v);
            } else if (k == "RootCertBundleVersion") {
                g_isoMeta.rootCertBundleVersion = Utf8ToWide(v);
            } else if (k == "RootCertCount") {
                g_isoMeta.rootCertCount = std::atoi(v.c_str());
            }
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    if (g_isoMeta.agentVersion.empty()) g_isoMeta.agentVersion = L"1.4";

    g_installedDriverVer = ReadInstalledDisplayDriverVersion();
    g_installedAgentPresent = FileExists(NativeProgramFiles() + L"\\Virtual Aero Glass\\vag-agent.exe");
    g_isUpgrade = !g_installedDriverVer.empty() || g_installedAgentPresent;
    g_hasWinSatFormal = HasExistingWinSatFormalAssessment();
}

// ---------------- Native Task Scheduler 2.0 Registration ----------------

bool ConfigureBatterySafeSettings(ITaskDefinition* td, const wchar_t* execLimit, TASK_INSTANCES_POLICY instancesPolicy) {
    ComPtr<ITaskSettings> settings;
    if (FAILED(td->get_Settings(settings.Put())) || !settings) return false;
    settings->put_Enabled(VARIANT_TRUE);
    settings->put_AllowDemandStart(VARIANT_TRUE);
    settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
    settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
    settings->put_MultipleInstances(instancesPolicy);
    if (execLimit) {
        settings->put_ExecutionTimeLimit(Bstr(execLimit).Get());
    }
    return true;
}

bool AddExecAction(ITaskDefinition* td, const std::wstring& exePath, const std::wstring& args) {
    ComPtr<IActionCollection> actions;
    if (FAILED(td->get_Actions(actions.Put())) || !actions) return false;
    ComPtr<IAction> action;
    if (FAILED(actions->Create(TASK_ACTION_EXEC, action.Put())) || !action) return false;
    ComPtr<IExecAction> execAction;
    if (FAILED(action->QueryInterface(IID_IExecAction, reinterpret_cast<void**>(execAction.Put()))) || !execAction) return false;
    if (FAILED(execAction->put_Path(Bstr(exePath).Get()))) return false;
    if (!args.empty()) {
        if (FAILED(execAction->put_Arguments(Bstr(args).Get()))) return false;
    }
    return true;
}

bool AddLogonTrigger(ITaskDefinition* td) {
    ComPtr<ITriggerCollection> triggers;
    if (FAILED(td->get_Triggers(triggers.Put())) || !triggers) return false;
    ComPtr<ITrigger> trigger;
    if (FAILED(triggers->Create(TASK_TRIGGER_LOGON, trigger.Put())) || !trigger) return false;
    ComPtr<ILogonTrigger> logonTrig;
    if (SUCCEEDED(trigger->QueryInterface(IID_ILogonTrigger, reinterpret_cast<void**>(logonTrig.Put()))) && logonTrig) {
        logonTrig->put_Enabled(VARIANT_TRUE);
    } else {
        trigger->put_Enabled(VARIANT_TRUE);
    }
    return true;
}

bool RegisterSystemOnDemandTask(ITaskService* svc, ITaskFolder* rootFolder,
                                const wchar_t* taskName, const std::wstring& exePath,
                                const std::wstring& args, const wchar_t* timeLimit) {
    ComPtr<ITaskDefinition> td;
    if (FAILED(svc->NewTask(0, td.Put())) || !td) return false;

    ComPtr<IRegistrationInfo> regInfo;
    if (SUCCEEDED(td->get_RegistrationInfo(regInfo.Put())) && regInfo) {
        regInfo->put_Author(Bstr(L"Virtual Aero Glass").Get());
    }

    ComPtr<IPrincipal> principal;
    if (FAILED(td->get_Principal(principal.Put())) || !principal) return false;
    principal->put_UserId(Bstr(L"S-1-5-18").Get());
    principal->put_LogonType(TASK_LOGON_SERVICE_ACCOUNT);
    principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST);

    if (!ConfigureBatterySafeSettings(td.Get(), timeLimit, TASK_INSTANCES_PARALLEL)) return false;
    if (!AddExecAction(td.Get(), exePath, args)) return false;

    static const wchar_t* kSddl = L"D:(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;AU)";
    ComPtr<IRegisteredTask> regTask;
    HRESULT hr = rootFolder->RegisterTaskDefinition(
        Bstr(taskName).Get(), td.Get(), TASK_CREATE_OR_UPDATE,
        Var(L"S-1-5-18").Get(), Var().Get(),
        TASK_LOGON_SERVICE_ACCOUNT, Var(kSddl).Get(), regTask.Put());
    if (FAILED(hr)) {
        hr = rootFolder->RegisterTaskDefinition(
            Bstr(taskName).Get(), td.Get(), TASK_CREATE_OR_UPDATE,
            Var(L"S-1-5-18").Get(), Var().Get(),
            TASK_LOGON_SERVICE_ACCOUNT, Var().Get(), regTask.Put());
        if (SUCCEEDED(hr) && regTask) {
            regTask->SetSecurityDescriptor(Bstr(kSddl).Get(), 0);
        }
    }
    return SUCCEEDED(hr);
}

std::wstring CurrentProcessUserSidString() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return L"";
    DWORD needed = 0;
    GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
    std::wstring sidStr;
    if (needed > 0 && needed < 65536) {
        std::vector<uint8_t> buf(needed);
        if (GetTokenInformation(tok, TokenUser, buf.data(), needed, &needed)) {
            auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
            LPWSTR rawSid = nullptr;
            if (tu && tu->User.Sid && ConvertSidToStringSidW(tu->User.Sid, &rawSid) && rawSid) {
                sidStr = rawSid;
                LocalFree(rawSid);
            }
        }
    }
    CloseHandle(tok);
    return sidStr;
}

bool RegisterLogonTask(ITaskService* svc, ITaskFolder* rootFolder,
                       const wchar_t* taskName, const std::wstring& exePath,
                       const std::wstring& args, TASK_RUNLEVEL_TYPE runLevel,
                       const wchar_t* timeLimit, bool allInteractiveUsers) {
    ComPtr<ITaskDefinition> td;
    if (FAILED(svc->NewTask(0, td.Put())) || !td) return false;

    ComPtr<IRegistrationInfo> regInfo;
    if (SUCCEEDED(td->get_RegistrationInfo(regInfo.Put())) && regInfo) {
        regInfo->put_Author(Bstr(L"Virtual Aero Glass").Get());
    }

    if (!AddLogonTrigger(td.Get())) return false;
    if (!ConfigureBatterySafeSettings(td.Get(), timeLimit, TASK_INSTANCES_IGNORE_NEW)) return false;
    if (!AddExecAction(td.Get(), exePath, args)) return false;

    ComPtr<IPrincipal> principal;
    if (FAILED(td->get_Principal(principal.Put())) || !principal) return false;
    principal->put_RunLevel(runLevel);

    ComPtr<IRegisteredTask> regTask;
    HRESULT hr = E_FAIL;
    if (allInteractiveUsers) {
        const wchar_t* groupSid = (runLevel == TASK_RUNLEVEL_HIGHEST) ? L"S-1-5-32-544" : L"S-1-5-4";
        principal->put_GroupId(Bstr(groupSid).Get());
        principal->put_LogonType(TASK_LOGON_GROUP);
        hr = rootFolder->RegisterTaskDefinition(
            Bstr(taskName).Get(), td.Get(), TASK_CREATE_OR_UPDATE,
            Var(groupSid).Get(), Var().Get(),
            TASK_LOGON_GROUP, Var().Get(), regTask.Put());
    }
    if (FAILED(hr)) {
        // Fallback or per-user interactive token registration using current user's SID
        std::wstring userSid = CurrentProcessUserSidString();
        principal->put_GroupId(nullptr);
        if (!userSid.empty()) {
            principal->put_UserId(Bstr(userSid).Get());
        }
        principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
        Var userVar;
        if (!userSid.empty()) userVar.Set(userSid);
        hr = rootFolder->RegisterTaskDefinition(
            Bstr(taskName).Get(), td.Get(), TASK_CREATE_OR_UPDATE,
            userVar.Get(), Var().Get(),
            TASK_LOGON_INTERACTIVE_TOKEN, Var().Get(), regTask.Put());
    }
    return SUCCEEDED(hr);
}

bool ConfigureWebClientService() {
    REGSAM view64 = Native64RegFlag();
    RegWriteDword(HKEY_LOCAL_MACHINE,
                  L"SYSTEM\\CurrentControlSet\\Services\\WebClient\\Parameters",
                  L"BasicAuthLevel", 2, view64);
    RegWriteDword(HKEY_LOCAL_MACHINE,
                  L"SYSTEM\\CurrentControlSet\\Services\\WebClient\\Parameters",
                  L"FileSizeLimitInBytes", 0xFFFFFFFFu, view64);
    RegWriteDword(HKEY_LOCAL_MACHINE,
                  L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",
                  L"EnableLinkedConnections", 1, view64);

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, L"WebClient",
                                 SERVICE_QUERY_STATUS | SERVICE_CHANGE_CONFIG | SERVICE_STOP | SERVICE_START);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }
    ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE,
                         nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);

    SERVICE_STATUS ss = {};
    if (QueryServiceStatus(svc, &ss) && ss.dwCurrentState != SERVICE_STOPPED) {
        ControlService(svc, SERVICE_CONTROL_STOP, &ss);
        for (int i = 0; i < 30; ++i) {
            Sleep(200);
            if (QueryServiceStatus(svc, &ss) && ss.dwCurrentState == SERVICE_STOPPED) break;
        }
    }
    if (StartServiceW(svc, 0, nullptr)) {
        for (int i = 0; i < 30; ++i) {
            Sleep(200);
            if (QueryServiceStatus(svc, &ss) && ss.dwCurrentState == SERVICE_RUNNING) break;
        }
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return true;
}

bool RegisterPreLogonDpiService(const std::wstring& agentExePath) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE | SC_MANAGER_CONNECT);
    if (!scm) return false;
    std::wstring binPath = L"\"" + agentExePath + L"\" --dpi-service";
    const wchar_t* displayName = L"Virtual Aero Glass Pre-Logon DPI Sync";
    SC_HANDLE svc = CreateServiceW(
        scm, L"VAGPreLogonDPI", displayName,
        SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
        SERVICE_ERROR_NORMAL, binPath.c_str(), L"Event Log",
        nullptr, nullptr, nullptr, nullptr);
    bool ok = (svc != nullptr);
    if (!svc && GetLastError() == ERROR_SERVICE_EXISTS) {
        svc = OpenServiceW(scm, L"VAGPreLogonDPI", SERVICE_CHANGE_CONFIG | SERVICE_STOP | SERVICE_QUERY_STATUS);
        if (svc) {
            SERVICE_STATUS ss = {};
            ControlService(svc, SERVICE_CONTROL_STOP, &ss);
            ok = ChangeServiceConfigW(
                svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                binPath.c_str(), L"Event Log", nullptr, nullptr, nullptr, nullptr, displayName) != FALSE;
        }
    }
    if (svc) CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok;
}

bool CopyDirectoryFiles(const std::wstring& srcDir, const std::wstring& dstDir) {
    if (!DirExists(srcDir)) return true;
    SHCreateDirectoryExW(nullptr, dstDir.c_str(), nullptr);
    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW((srcDir + L"\\*").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return true;
    bool allOk = true;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring src = srcDir + L"\\" + fd.cFileName;
        std::wstring dst = dstDir + L"\\" + fd.cFileName;
        if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            allOk = false;
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return allOk;
}

// ---------------- Core 9-Step Installation Worker ----------------

void RunInstallationWorker() {
    struct ComScope {
        bool initialized = false;
        explicit ComScope(DWORD flags) {
            HRESULT hr = CoInitializeEx(nullptr, flags);
            initialized = (hr == S_OK || hr == S_FALSE);
        }
        ~ComScope() {
            if (initialized) CoUninitialize();
        }
    } comScope(COINIT_MULTITHREADED);
    OpenInstallLog();

    WindowsNTVersion nt = GetWindowsNTVersion();
    bool is64 = Is64BitOS();
    std::wstring arch = is64 ? L"x64" : L"x86";
    LogLine(L"=== Virtual Aero Glass Guest Tools Setup ===");
    LogLine(L"OS: " + nt.displayNameEn + L" (NT " + nt.versionString + L"." + std::to_wstring(nt.build) + L", " + arch + L")");
    LogLine(L"ISO Root: " + g_isoRoot);
    LogLine(L"Mode: " + std::wstring(g_isUpgrade ? L"Upgrade" : L"Install") +
            (g_opts.quiet ? L" (quiet)" : L" (interactive)"));

    std::wstring drvInf = is64
        ? (g_isoRoot + L"\\drivers\\viogpu3d\\viogpu3d.inf")
        : (g_isoRoot + L"\\drivers\\viogpu3d-x86\\viogpu3d.inf");
    std::wstring agentSrc = is64
        ? (g_isoRoot + L"\\agent\\vag-agent.exe")
        : (g_isoRoot + L"\\agent\\vag-agent-x86.exe");
    std::wstring agentDir = NativeProgramFiles() + L"\\Virtual Aero Glass";
    std::wstring agentDst = agentDir + L"\\vag-agent.exe";
    std::wstring dataDir = GetProgramDataVagDir();

    auto failWith = [&](const std::wstring& errEn, const std::wstring& errZh) {
        g_outcome.succeeded = false;
        g_outcome.errorMessage = g_isZh ? errZh : errEn;
        LogLine(L"ERROR: " + errEn);
        CloseInstallLog();
        if (g_mainHwnd) PostMessageW(g_mainHwnd, WM_APP_INSTALL_DONE, 0, 0);
    };

    if (!FileExists(drvInf)) {
        failWith(L"Driver INF not found for " + arch + L": " + drvInf,
                 L"未找到适用于 " + arch + L" 的驱动 INF 文件: " + drvInf);
        return;
    }
    if (!FileExists(agentSrc)) {
        failWith(L"Guest Agent binary not found for " + arch + L": " + agentSrc,
                 L"未找到适用于 " + arch + L" 的客户机代理程序: " + agentSrc);
        return;
    }

    // Step 1: Import WDKTestCert.cer into LocalMachine ROOT & TrustedPublisher
    ReportProgress(10, L(L"Step 1/9: Installing driver test certificate...",
                         L"步骤 1/9：正在安装驱动测试证书..."));
    std::wstring testCert = g_isoRoot + L"\\cert\\WDKTestCert.cer";
    if (FileExists(testCert)) {
        DWORD err = 0;
        if (!ImportSingleCertToLocalMachineStore(testCert, L"ROOT", err)) {
            failWith(L"Failed to import driver certificate into Trusted Root store (error " + std::to_wstring(err) + L").",
                     L"无法将驱动证书导入受信任的根证书存储 (错误 " + std::to_wstring(err) + L")。");
            return;
        }
        if (!ImportSingleCertToLocalMachineStore(testCert, L"TrustedPublisher", err)) {
            failWith(L"Failed to import driver certificate into Trusted Publishers store (error " + std::to_wstring(err) + L").",
                     L"无法将驱动证书导入受信任的发布者存储 (错误 " + std::to_wstring(err) + L")。");
            return;
        }
        LogLine(L"  Imported WDKTestCert.cer into LocalMachine\\ROOT and LocalMachine\\TrustedPublisher.");
    } else {
        LogLine(L"  Skipped: cert\\WDKTestCert.cer not found.");
    }

    // Step 2: Enable testsigning in BCD
    ReportProgress(20, L(L"Step 2/9: Enabling Windows test-signing mode...",
                         L"步骤 2/9：正在启用 Windows 测试签名模式..."));
    bool testSigningActive = IsTestSigningActiveThisBoot();
    {
        DWORD rc = 1;
        std::wstring out;
        std::wstring cmd = L"\"" + NativeSystemExe(L"bcdedit.exe") + L"\" /set testsigning on";
        if (!RunHiddenCaptureOutput(cmd, 30000, rc, out) || rc != 0) {
            LogMultilineOutput(L"  [bcdedit] ", out);
            failWith(L"bcdedit /set testsigning on failed (exit code " + std::to_wstring(rc) + L").",
                     L"bcdedit /set testsigning on 执行失败 (退出码 " + std::to_wstring(rc) + L")。");
            return;
        }
        LogMultilineOutput(L"  [bcdedit] ", out);
        if (testSigningActive) {
            LogLine(L"  Test-signing is already active for this boot.");
        } else {
            g_outcome.needsReboot = true;
            LogLine(L"  Test-signing enabled in BCD (reboot required before WDDM driver loads).");
        }
    }

    // Step 3: Install WDDM 1.1 driver via pnputil
    ReportProgress(35, L(L"Step 3/9: Installing WDDM 1.1 Aero Glass display driver...",
                         L"步骤 3/9：正在安装 WDDM 1.1 Aero Glass 显卡驱动..."));
    {
        DWORD rc = 1;
        std::wstring out;
        std::wstring cmd = L"\"" + NativeSystemExe(L"pnputil.exe") + L"\" -i -a \"" + drvInf + L"\"";
        bool ran = RunHiddenCaptureOutput(cmd, 180000, rc, out);
        LogMultilineOutput(L"  [pnputil] ", out);
        if (!ran || (rc != 0 && rc != 259 && rc != 3010)) {
            failWith(L"pnputil failed while installing display driver (exit code " + std::to_wstring(rc) + L").",
                     L"显卡驱动安装失败 (pnputil 退出码 " + std::to_wstring(rc) + L")。");
            return;
        }
        if (rc == 3010) {
            g_outcome.needsReboot = true;
            LogLine(L"  pnputil requested a reboot (exit code 3010).");
        } else {
            LogLine(L"  Display driver package installed (exit code " + std::to_wstring(rc) + L").");
        }
    }

    // Step 4: Configure WebClient for Shared Folders
    ReportProgress(45, L(L"Step 4/9: Configuring WebClient for Shared Folders...",
                         L"步骤 4/9：正在配置共享文件夹 WebClient 服务..."));
    if (ConfigureWebClientService()) {
        LogLine(L"  WebClient configured (BasicAuthLevel=2, EnableLinkedConnections=1, Auto-start).");
    } else {
        LogLine(L"  [WARN] WebClient service could not be started (non-fatal).");
    }

    // Step 5: Install Guest Agent binary, certs, fallback scripts, and ProgramData ACL
    ReportProgress(55, L(L"Step 5/9: Installing Virtual Aero Glass Guest Agent...",
                         L"步骤 5/9：正在安装 Virtual Aero Glass 客户机代理..."));
    SHCreateDirectoryExW(nullptr, agentDir.c_str(), nullptr);
    TerminateRunningProcessesByName(L"vag-agent.exe");
    bool copiedAgent = false;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (CopyFileW(agentSrc.c_str(), agentDst.c_str(), FALSE)) {
            copiedAgent = true;
            break;
        }
        Sleep(250);
    }
    if (!copiedAgent) {
        DWORD err = GetLastError();
        failWith(L"Failed to copy vag-agent.exe to " + agentDst + L" (error " + std::to_wstring(err) + L").",
                 L"无法复制 vag-agent.exe 至 " + agentDst + L" (错误 " + std::to_wstring(err) + L")。");
        return;
    }
    LogLine(L"  Installed " + agentDst);

    // Copy certs/ directory (including BUNDLE_VERSION.txt, roots.sst, *.cer, *.crt)
    std::wstring isoCertsDir = g_isoRoot + L"\\certs";
    if (DirExists(isoCertsDir)) {
        CopyDirectoryFiles(isoCertsDir, agentDir + L"\\certs");
        LogLine(L"  Copied Root CA bundle to " + agentDir + L"\\certs");
    }

    // Copy fallback InstallTLSFix.bat from tools\ (or legacy root)
    std::wstring tlsBatSrc = g_isoRoot + L"\\tools\\InstallTLSFix.bat";
    if (!FileExists(tlsBatSrc)) tlsBatSrc = g_isoRoot + L"\\InstallTLSFix.bat";
    if (FileExists(tlsBatSrc)) {
        CopyFileW(tlsBatSrc.c_str(), (agentDir + L"\\InstallTLSFix.bat").c_str(), FALSE);
    }

    // Ensure %ProgramData%\VirtualAeroGlass exists with Users Modify ACL
    SHCreateDirectoryExW(nullptr, dataDir.c_str(), nullptr);
    {
        DWORD rc = 0;
        std::wstring out;
        std::wstring cmd = L"\"" + NativeSystemExe(L"icacls.exe") + L"\" \"" + dataDir +
                           L"\" /grant *S-1-5-32-545:(OI)(CI)M /T";
        RunHiddenCaptureOutput(cmd, 15000, rc, out);
    }

    // Step 6: Register scheduled tasks via native COM Task Scheduler 2.0
    ReportProgress(70, L(L"Step 6/9: Registering Guest Agent & elevated helper tasks...",
                         L"步骤 6/9：正在注册计划任务..."));
    ComPtr<ITaskService> taskSvc;
    ComPtr<ITaskFolder> rootFolder;
    bool taskSchedulerReady = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_ITaskService, reinterpret_cast<void**>(taskSvc.Put()))) && taskSvc) {
        if (SUCCEEDED(taskSvc->Connect(Var().Get(), Var().Get(), Var().Get(), Var().Get())) &&
            SUCCEEDED(taskSvc->GetFolder(Bstr(L"\\").Get(), rootFolder.Put())) && rootFolder) {
            taskSchedulerReady = true;
        }
    }
    if (!taskSchedulerReady) {
        failWith(L"Failed to connect to Windows Task Scheduler 2.0 service.",
                 L"无法连接到 Windows 计划任务服务 (Task Scheduler 2.0)。");
        return;
    }

    if (!RegisterLogonTask(taskSvc.Get(), rootFolder.Get(), L"VAGGuestAgent",
                           agentDst, L"", TASK_RUNLEVEL_LUA, L"PT0S", true)) {
        failWith(L"Failed to register VAGGuestAgent logon task.",
                 L"注册 VAGGuestAgent 登录任务失败。");
        return;
    }
    LogLine(L"  Registered logon task VAGGuestAgent (battery-safe, LUA).");

    if (RegisterSystemOnDemandTask(taskSvc.Get(), rootFolder.Get(), L"VAGClockSync",
                                   agentDst, L"--apply-clock-file", L"PT1M")) {
        LogLine(L"  Registered on-demand SYSTEM task VAGClockSync.");
    } else {
        LogLine(L"  [WARN] Could not register VAGClockSync task.");
    }

    if (RegisterSystemOnDemandTask(taskSvc.Get(), rootFolder.Get(), L"VAGApplyTLSFix",
                                   agentDst, L"--apply-tls-fix", L"PT5M")) {
        LogLine(L"  Registered on-demand SYSTEM task VAGApplyTLSFix.");
    } else {
        LogLine(L"  [WARN] Could not register VAGApplyTLSFix task.");
    }

    if (g_opts.scheduleWinSat) {
        std::wstring cmdExe = NativeSystem32DisplayPath(L"cmd.exe");
        std::wstring winSatArgs = L"/c schtasks /Delete /F /TN VAGWinSATOnce & winsat formal";
        if (RegisterLogonTask(taskSvc.Get(), rootFolder.Get(), L"VAGWinSATOnce",
                              cmdExe, winSatArgs, TASK_RUNLEVEL_HIGHEST, L"PT30M", false)) {
            g_outcome.winSatScheduled = true;
            LogLine(L"  Registered one-time logon task VAGWinSATOnce (battery-safe).");
        } else {
            LogLine(L"  [WARN] Could not register VAGWinSATOnce task.");
        }
    }

    // Step 7: Register VAGPreLogonDPI early-boot service
    ReportProgress(78, L(L"Step 7/9: Registering Pre-Logon DPI boot service...",
                         L"步骤 7/9：正在注册登录前 DPI 同步服务..."));
    if (RegisterPreLogonDpiService(agentDst)) {
        LogLine(L"  Registered early-boot service VAGPreLogonDPI.");
    } else {
        LogLine(L"  [WARN] Could not register VAGPreLogonDPI service (non-fatal).");
    }

    // Step 8: Modern HTTPS (TLS 1.2 + Root CA bundle)
    ReportProgress(88, L(L"Step 8/9: Configuring Modern HTTPS (TLS 1.2 & Root CAs)...",
                         L"步骤 8/9：正在配置现代 HTTPS (TLS 1.2 与根证书)..."));
    if (g_opts.enableTlsFix && IsWin7OrVista()) {
        bool wasEnabled = IsTls12RegistryEnabled();
        REGSAM view64 = Native64RegFlag();
        bool regOk = true;
        regOk &= RegWriteDword(HKEY_LOCAL_MACHINE,
            L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.1\\Client",
            L"DisabledByDefault", 0, view64);
        regOk &= RegWriteDword(HKEY_LOCAL_MACHINE,
            L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.1\\Client",
            L"Enabled", 1, view64);
        regOk &= RegWriteDword(HKEY_LOCAL_MACHINE,
            L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.2\\Client",
            L"DisabledByDefault", 0, view64);
        regOk &= RegWriteDword(HKEY_LOCAL_MACHINE,
            L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.2\\Client",
            L"Enabled", 1, view64);
        regOk &= RegWriteDword(HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\WinHttp",
            L"DefaultSecureProtocols", 0x00000A80u, view64);
        regOk &= RegWriteDword(HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
            L"SecureProtocols", 0x00000A80u, view64);
        if (is64) {
            RegWriteDword(HKEY_LOCAL_MACHINE,
                L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\WinHttp",
                L"DefaultSecureProtocols", 0x00000A80u, KEY_WOW64_32KEY);
            RegWriteDword(HKEY_LOCAL_MACHINE,
                L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
                L"SecureProtocols", 0x00000A80u, KEY_WOW64_32KEY);
        }
        RegWriteDword(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
            L"SecureProtocols", 0x00000A80u);

        if (regOk && !wasEnabled) {
            SetTlsRebootPendingVolatile();
            g_outcome.needsReboot = true;
            LogLine(L"  Enabled TLS 1.1/1.2 in Schannel & WinHTTP (reboot required to activate system-wide).");
        } else if (regOk) {
            LogLine(L"  TLS 1.2 registry settings verified.");
        } else {
            LogLine(L"  [WARN] Some TLS 1.2 registry writes returned an error.");
        }

        std::wstring certErr;
        if (ImportRootCertsDirectory(agentDir + L"\\certs", g_outcome.certsImported, g_outcome.certsFailed, certErr)) {
            LogLine(L"  Imported " + std::to_wstring(g_outcome.certsImported) +
                    L" Root CA certificates (failed: " + std::to_wstring(g_outcome.certsFailed) + L").");
        } else {
            LogLine(L"  [WARN] " + certErr);
        }

        std::wstring bundleVerPath = agentDir + L"\\certs\\BUNDLE_VERSION.txt";
        if (g_outcome.certsImported > 0 && FileExists(bundleVerPath)) {
            std::string ver = TrimAscii(ReadSmallUtf8File(bundleVerPath, 512));
            if (!ver.empty()) {
                WriteUtf8FileAtomic(dataDir + L"\\root_certs.version", ver + "\n");
                LogLine(L"  Recorded Root CA bundle version: " + Utf8ToWide(ver));
            }
        }

        g_outcome.tlsApplied = regOk && IsTls12RegistryEnabled();
        g_outcome.kb3140245Present = IsKB3140245Present();
        g_outcome.kb4019276Present = IsKB4019276Present();
        if (nt.major == 6 && nt.minor == 1) {
            LogLine(g_outcome.kb3140245Present
                        ? L"  [OK] Windows 7 TLS 1.2 update KB3140245 (or superseding rollup) detected."
                        : L"  [NOTE] Windows 7 update KB3140245 was not detected (required for WinHTTP default TLS 1.2).");
        } else if (nt.major == 6 && nt.minor == 0) {
            LogLine(g_outcome.kb4019276Present
                        ? L"  [OK] Windows Vista TLS 1.2 update KB4019276 detected."
                        : L"  [NOTE] Windows Vista update KB4019276 was not detected (required for native Schannel TLS 1.2).");
        }
    } else if (!IsWin7OrVista()) {
        g_outcome.tlsSkippedOs = true;
        LogLine(L"  Skipped Modern HTTPS registry writes: native TLS 1.2 is built into " + nt.displayNameEn + L".");
    } else {
        LogLine(L"  Skipped Modern HTTPS configuration (deselected).");
    }

    // Step 9 (LAST): Start Guest Agent
    ReportProgress(100, L(L"Step 9/9: Starting Virtual Aero Glass Guest Agent...",
                          L"步骤 9/9：正在启动 Virtual Aero Glass 客户机代理..."));
    bool agentStarted = false;
    {
        ComPtr<IRegisteredTask> regTask;
        if (SUCCEEDED(rootFolder->GetTask(Bstr(L"VAGGuestAgent").Get(), regTask.Put())) && regTask) {
            ComPtr<IRunningTask> running;
            if (SUCCEEDED(regTask->Run(Var().Get(), running.Put()))) {
                agentStarted = true;
                LogLine(L"  Launched VAGGuestAgent via Task Scheduler.");
            }
        }
    }
    if (!agentStarted) {
        DWORD rc = 1;
        std::wstring out;
        std::wstring cmd = L"\"" + NativeSystemExe(L"schtasks.exe") + L"\" /Run /TN \"VAGGuestAgent\"";
        if (RunHiddenCaptureOutput(cmd, 8000, rc, out) && rc == 0) {
            agentStarted = true;
            LogLine(L"  Launched VAGGuestAgent via schtasks.");
        }
    }
    if (!agentStarted) {
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};
        std::wstring cmd = L"\"" + agentDst + L"\"";
        if (CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, agentDir.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            agentStarted = true;
            LogLine(L"  Launched vag-agent.exe directly.");
        } else {
            LogLine(L"  [WARN] Could not start vag-agent.exe immediately; it will start on next logon.");
        }
    }

    g_outcome.succeeded = true;
    LogLine(L"=== Setup completed successfully (needsReboot=" + std::wstring(g_outcome.needsReboot ? L"true" : L"false") + L") ===");
    CloseInstallLog();
    if (g_mainHwnd) {
        PostMessageW(g_mainHwnd, WM_APP_INSTALL_DONE, 1, 0);
    }
}

// ---------------- Native Win32 Aero Wizard UI ----------------

void UpdatePrimaryButtonForCompletePage() {
    if (!g_btnPrimary || !g_chkReboot) return;
    if (g_outcome.succeeded && SendMessageW(g_chkReboot, BM_GETCHECK, 0, 0) == BST_CHECKED) {
        SetWindowTextW(g_btnPrimary, L(L"Restart Now", L"立即重启"));
    } else {
        SetWindowTextW(g_btnPrimary, L(L"Finish", L"完成"));
    }
}

std::wstring BuildCompletionSummary() {
    WindowsNTVersion nt = GetWindowsNTVersion();
    std::wstring s;
    if (!g_outcome.succeeded) {
        s += L(L"Setup encountered an error and could not complete:\r\n",
               L"安装过程中发生错误，未能完成：\r\n");
        s += g_outcome.errorMessage + L"\r\n\r\n";
        s += L(L"Log file: ", L"日志文件：") + g_outcome.logFilePath;
        return s;
    }

    std::wstring drvVer = !g_isoMeta.driverVersion.empty() ? g_isoMeta.driverVersion : ReadInstalledDisplayDriverVersion();
    s += std::wstring(L(L"Display Driver (WDDM 1.1): ", L"显卡驱动 (WDDM 1.1)：")) +
         (drvVer.empty() ? L(L"Installed", L"已安装") : drvVer) + L"\r\n";
    s += std::wstring(L(L"Guest Agent: v", L"客户机代理：v")) + g_isoMeta.agentVersion + L"\r\n";

    if (g_outcome.tlsSkippedOs) {
        s += L(L"Modern HTTPS (TLS 1.2): Built into ", L"现代 HTTPS (TLS 1.2)：已内置于 ") +
             (g_isZh ? nt.displayNameZh : nt.displayNameEn) + L"\r\n";
    } else if (g_outcome.tlsApplied) {
        s += L(L"Modern HTTPS (TLS 1.2): Enabled", L"现代 HTTPS (TLS 1.2)：已启用");
        if (g_outcome.certsImported > 0) {
            s += g_isZh
                ? (L"（已导入 " + std::to_wstring(g_outcome.certsImported) + L" 个根证书）")
                : (L" (" + std::to_wstring(g_outcome.certsImported) + L" Root CAs imported)");
        }
        s += L"\r\n";
        if (nt.major == 6 && nt.minor == 1 && !g_outcome.kb3140245Present) {
            s += L(L"Note: Windows 7 update KB3140245 was not detected. Install KB3140245 from Microsoft Update Catalog for WinHTTP default TLS 1.2.\r\n",
                   L"提示：未检测到 Windows 7 更新 KB3140245。如需 WinHTTP 默认启用 TLS 1.2，请从 Microsoft Update Catalog 安装 KB3140245。\r\n");
        } else if (nt.major == 6 && nt.minor == 0 && !g_outcome.kb4019276Present) {
            s += L(L"Note: Windows Vista update KB4019276 was not detected. Install KB4019276 for native Schannel TLS 1.2 support.\r\n",
                   L"提示：未检测到 Windows Vista 更新 KB4019276。如需原生 Schannel TLS 1.2 支持，请安装 KB4019276。\r\n");
        }
    } else if (IsWin7OrVista()) {
        s += L(L"Modern HTTPS (TLS 1.2): Not changed\r\n", L"现代 HTTPS (TLS 1.2)：未更改\r\n");
    }

    if (g_outcome.winSatScheduled) {
        s += L(L"Aero Assessment: Scheduled one-time winsat formal at next logon\r\n",
               L"Aero 性能评估：已安排在下次登录后运行一次 winsat formal\r\n");
    }

    if (g_outcome.needsReboot) {
        s += L(L"\r\nA restart is required for Windows to activate all changes.\r\n",
               L"\r\n需要重启 Windows 以使全部更改生效。\r\n");
    }
    s += L(L"\r\nInstall log: ", L"\r\n安装日志：") + g_outcome.logFilePath;
    return s;
}

void ShowWizardPage(WizardPage page) {
    g_page = page;
    auto show = [](HWND h, bool vis) {
        if (h) ShowWindow(h, vis ? SW_SHOW : SW_HIDE);
    };

    bool p1 = (page == WizardPage::Welcome);
    bool p2 = (page == WizardPage::Installing);
    bool p3 = (page == WizardPage::Complete);

    show(g_lblIntro, p1);
    show(g_lblComponents, p1);
    show(g_chkTls, p1);
    show(g_lblTlsNote, p1);
    show(g_chkWinSat, p1);
    show(g_lblWinSatNote, p1);

    show(g_lblStep, p2);
    show(g_progress, p2);
    show(g_editLog, p2);

    show(g_lblDoneTitle, p3);
    show(g_editSummary, p3);
    show(g_chkReboot, p3 && g_outcome.succeeded);

    HMENU sysMenu = GetSystemMenu(g_mainHwnd, FALSE);
    if (sysMenu) {
        EnableMenuItem(sysMenu, SC_CLOSE, MF_BYCOMMAND | (p2 ? MF_GRAYED : MF_ENABLED));
    }

    if (p1) {
        SetWindowTextW(g_btnPrimary, g_isUpgrade ? L(L"Upgrade", L"更新") : L(L"Install", L"安装"));
        EnableWindow(g_btnPrimary, TRUE);
        SetWindowTextW(g_btnSecondary, L(L"Cancel", L"取消"));
        ShowWindow(g_btnSecondary, SW_SHOW);
        EnableWindow(g_btnSecondary, TRUE);
        SetFocus(g_btnPrimary);
    } else if (p2) {
        SetWindowTextW(g_btnPrimary, L(L"Installing...", L"正在安装..."));
        EnableWindow(g_btnPrimary, FALSE);
        ShowWindow(g_btnSecondary, SW_HIDE);
    } else if (p3) {
        if (g_outcome.succeeded) {
            SetWindowTextW(g_lblDoneTitle, g_isUpgrade
                ? L(L"Guest Tools Upgrade Complete", L"客户机工具更新完成")
                : L(L"Guest Tools Installation Complete", L"客户机工具安装完成"));
            SendMessageW(g_chkReboot, BM_SETCHECK,
                         (g_outcome.needsReboot && !g_opts.noRestart) ? BST_CHECKED : BST_UNCHECKED, 0);
        } else {
            SetWindowTextW(g_lblDoneTitle, L(L"Installation Failed", L"安装失败"));
        }
        SetWindowTextW(g_editSummary, BuildCompletionSummary().c_str());
        EnableWindow(g_btnPrimary, TRUE);
        ShowWindow(g_btnSecondary, SW_HIDE);
        UpdatePrimaryButtonForCompletePage();
        SetFocus(g_btnPrimary);
    }
    InvalidateRect(g_mainHwnd, nullptr, TRUE);
}

void CreateWizardFonts() {
    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);
    LOGFONTW lf = {};
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        lf = ncm.lfMessageFont;
    } else {
        lf.lfHeight = -MulDiv(9, g_dpi, 72);
        wcscpy(lf.lfFaceName, g_isZh ? L"Microsoft YaHei UI" : L"Segoe UI");
    }
    lf.lfQuality = CLEARTYPE_QUALITY;
    g_fontNormal = CreateFontIndirectW(&lf);

    LOGFONTW lfTitle = lf;
    int baseH = (lf.lfHeight < 0) ? -lf.lfHeight : lf.lfHeight;
    if (baseH < 10) baseH = MulDiv(9, g_dpi, 72);
    lfTitle.lfHeight = -MulDiv(baseH, 138, 100);
    lfTitle.lfWeight = FW_SEMIBOLD;
    g_fontTitle = CreateFontIndirectW(&lfTitle);

    LOGFONTW lfSmall = lf;
    lfSmall.lfHeight = -MulDiv(baseH, 92, 100);
    g_fontSmall = CreateFontIndirectW(&lfSmall);

    LOGFONTW lfMono = {};
    lfMono.lfHeight = -MulDiv(85, g_dpi, 720);
    lfMono.lfWeight = FW_NORMAL;
    lfMono.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    lfMono.lfQuality = CLEARTYPE_QUALITY;
    wcscpy(lfMono.lfFaceName, L"Consolas");
    g_fontLog = CreateFontIndirectW(&lfMono);
}

std::wstring BuildHeaderSubtitle() {
    WindowsNTVersion nt = GetWindowsNTVersion();
    std::wstring osPart = (g_isZh ? nt.displayNameZh : nt.displayNameEn) +
                          (Is64BitOS() ? L(L" (64-bit)", L" (64 位)") : L(L" (32-bit)", L" (32 位)"));
    std::wstring verPart;
    if (g_isUpgrade) {
        if (!g_installedDriverVer.empty() && !g_isoMeta.driverVersion.empty() &&
            g_installedDriverVer != g_isoMeta.driverVersion) {
            verPart = L(L"Upgrade ", L"升级 ") + g_installedDriverVer + L" -> " + g_isoMeta.driverVersion;
        } else if (!g_isoMeta.driverVersion.empty()) {
            verPart = L(L"Upgrade / Repair · v", L"更新 / 修复 · v") + g_isoMeta.agentVersion +
                      L" (" + g_isoMeta.driverVersion + L")";
        } else {
            verPart = L(L"Upgrade · Agent v", L"更新 · 代理 v") + g_isoMeta.agentVersion;
        }
    } else {
        if (!g_isoMeta.driverVersion.empty()) {
            verPart = L(L"Install · v", L"安装 · v") + g_isoMeta.agentVersion +
                      L" (" + g_isoMeta.driverVersion + L")";
        } else {
            verPart = L(L"Install · Agent v", L"安装 · 代理 v") + g_isoMeta.agentVersion;
        }
    }
    return osPart + L"  ·  " + verPart;
}

void CreateWizardControls(HWND hwnd, HINSTANCE hInst) {
    auto setFont = [](HWND h, HFONT f) {
        if (h && f) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
    };

    // Header strip controls (white background, icon drawn via WM_PAINT at (16, 12) size 48x48)
    g_lblHeaderTitle = CreateWindowExW(0, L"STATIC",
        L(L"Virtual Aero Glass Guest Tools", L"Virtual Aero Glass 客户机工具"),
        WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
        S(76), S(14), S(428), S(26), hwnd, reinterpret_cast<HMENU>(IDC_LBL_HEADER_TITLE), hInst, nullptr);
    setFont(g_lblHeaderTitle, g_fontTitle);

    std::wstring sub = BuildHeaderSubtitle();
    g_lblHeaderSub = CreateWindowExW(0, L"STATIC", sub.c_str(),
        WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
        S(76), S(42), S(428), S(20), hwnd, reinterpret_cast<HMENU>(IDC_LBL_HEADER_SUB), hInst, nullptr);
    setFont(g_lblHeaderSub, g_fontSmall);

    // Page 1: Welcome / Options
    g_lblIntro = CreateWindowExW(0, L"STATIC",
        g_isUpgrade
            ? L(L"This wizard will update Virtual Aero Glass Guest Tools on this Windows virtual machine:",
                L"此向导将更新此 Windows 虚拟机上的 Virtual Aero Glass 客户机工具：")
            : L(L"This wizard will install Virtual Aero Glass Guest Tools on this Windows virtual machine:",
                L"此向导将在此 Windows 虚拟机上安装 Virtual Aero Glass 客户机工具："),
        WS_CHILD | SS_LEFT | SS_NOPREFIX,
        S(20), S(88), S(480), S(32), hwnd, reinterpret_cast<HMENU>(IDC_LBL_INTRO), hInst, nullptr);
    setFont(g_lblIntro, g_fontNormal);

    g_lblComponents = CreateWindowExW(0, L"STATIC",
        L(L"• WDDM 1.1 Aero Glass Display Driver (Direct3D 9Ex / 10.1 / 11)\r\n"
          L"• Guest Agent (Clipboard, Shared Folders Z:, Drag & Drop, DPI & Clock Sync)",
          L"• WDDM 1.1 Aero Glass 显卡驱动 (Direct3D 9Ex / 10.1 / 11)\r\n"
          L"• 客户机代理（剪贴板、共享文件夹 Z:、文件拖放、DPI 与时钟同步）"),
        WS_CHILD | SS_LEFT | SS_NOPREFIX,
        S(28), S(124), S(468), S(42), hwnd, reinterpret_cast<HMENU>(IDC_LBL_COMPONENTS), hInst, nullptr);
    setFont(g_lblComponents, g_fontNormal);

    g_chkTls = CreateWindowExW(0, L"BUTTON",
        L(L"Enable Modern HTTPS (TLS 1.2 && updated Root CAs)",
          L"启用现代 HTTPS（TLS 1.2 与最新根证书）"),
        WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX,
        S(20), S(182), S(480), S(22), hwnd, reinterpret_cast<HMENU>(IDC_CHK_TLS), hInst, nullptr);
    setFont(g_chkTls, g_fontNormal);

    bool tlsSupported = IsWin7OrVista();
    if (tlsSupported) {
        SendMessageW(g_chkTls, BM_SETCHECK, g_opts.enableTlsFix ? BST_CHECKED : BST_UNCHECKED, 0);
    } else {
        SendMessageW(g_chkTls, BM_SETCHECK, BST_UNCHECKED, 0);
        EnableWindow(g_chkTls, FALSE);
    }

    g_lblTlsNote = CreateWindowExW(0, L"STATIC",
        tlsSupported
            ? L(L"Enables TLS 1.2 in Schannel/WinHTTP and installs modern Root CA certificates.",
                L"在 Schannel/WinHTTP 中启用 TLS 1.2 并导入最新根证书机构列表。")
            : L(L"Already built into this version of Windows — no registry changes needed.",
                L"此版本 Windows 已内置现代 TLS 1.2，无需修改注册表。"),
        WS_CHILD | SS_LEFT | SS_NOPREFIX,
        S(38), S(206), S(462), S(32), hwnd, reinterpret_cast<HMENU>(IDC_LBL_TLS_NOTE), hInst, nullptr);
    setFont(g_lblTlsNote, g_fontSmall);

    g_chkWinSat = CreateWindowExW(0, L"BUTTON",
        L(L"Schedule one-time Aero performance assessment (winsat formal) at next logon",
          L"在下次登录后运行一次 Aero 性能评估 (winsat formal)"),
        WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX,
        S(20), S(246), S(480), S(22), hwnd, reinterpret_cast<HMENU>(IDC_CHK_WINSAT), hInst, nullptr);
    setFont(g_chkWinSat, g_fontNormal);
    SendMessageW(g_chkWinSat, BM_SETCHECK, g_opts.scheduleWinSat ? BST_CHECKED : BST_UNCHECKED, 0);

    g_lblWinSatNote = CreateWindowExW(0, L"STATIC",
        g_hasWinSatFormal
            ? L(L"An Aero performance rating already exists on this VM (unchecked by default on upgrade).",
                L"此虚拟机已完成过 Aero 性能评估（更新时默认不勾选）。")
            : L(L"Activates Windows 7 / Vista Aero Glass transparency automatically after reboot.",
                L"重启后自动激活 Windows 7 / Vista Aero Glass 毛玻璃特效。"),
        WS_CHILD | SS_LEFT | SS_NOPREFIX,
        S(38), S(270), S(462), S(32), hwnd, reinterpret_cast<HMENU>(IDC_LBL_WINSAT_NOTE), hInst, nullptr);
    setFont(g_lblWinSatNote, g_fontSmall);

    // Page 2: Installing
    g_lblStep = CreateWindowExW(0, L"STATIC",
        L(L"Preparing installation...", L"正在准备安装..."),
        WS_CHILD | SS_LEFT | SS_NOPREFIX,
        S(20), S(88), S(480), S(22), hwnd, reinterpret_cast<HMENU>(IDC_LBL_STEP), hInst, nullptr);
    setFont(g_lblStep, g_fontNormal);

    g_progress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr,
        WS_CHILD | PBS_SMOOTH,
        S(20), S(114), S(480), S(18), hwnd, reinterpret_cast<HMENU>(IDC_PROGRESS), hInst, nullptr);
    SendMessageW(g_progress, PBM_SETRANGE32, 0, 100);
    SendMessageW(g_progress, PBM_SETPOS, 0, 0);

    g_editLog = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VSCROLL | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
        S(20), S(142), S(480), S(182), hwnd, reinterpret_cast<HMENU>(IDC_EDIT_LOG), hInst, nullptr);
    setFont(g_editLog, g_fontLog);

    // Page 3: Complete / Error
    g_lblDoneTitle = CreateWindowExW(0, L"STATIC", L"",
        WS_CHILD | SS_LEFT | SS_NOPREFIX,
        S(20), S(88), S(480), S(26), hwnd, reinterpret_cast<HMENU>(IDC_LBL_DONE_TITLE), hInst, nullptr);
    setFont(g_lblDoneTitle, g_fontTitle);

    g_editSummary = CreateWindowExW(0, L"EDIT", L"",
        WS_CHILD | WS_VSCROLL | ES_LEFT | ES_MULTILINE | ES_READONLY,
        S(20), S(122), S(480), S(164), hwnd, reinterpret_cast<HMENU>(IDC_EDIT_SUMMARY), hInst, nullptr);
    setFont(g_editSummary, g_fontNormal);

    g_chkReboot = CreateWindowExW(0, L"BUTTON",
        L(L"Restart Windows now", L"立即重启 Windows"),
        WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX,
        S(20), S(296), S(480), S(24), hwnd, reinterpret_cast<HMENU>(IDC_CHK_REBOOT), hInst, nullptr);
    setFont(g_chkReboot, g_fontNormal);

    // Bottom button bar
    g_btnPrimary = CreateWindowExW(0, L"BUTTON", L(L"Install", L"安装"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        S(304), S(350), S(96), S(26), hwnd, reinterpret_cast<HMENU>(IDC_BTN_PRIMARY), hInst, nullptr);
    setFont(g_btnPrimary, g_fontNormal);

    g_btnSecondary = CreateWindowExW(0, L"BUTTON", L(L"Cancel", L"取消"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        S(408), S(350), S(92), S(26), hwnd, reinterpret_cast<HMENU>(IDC_BTN_SECONDARY), hInst, nullptr);
    setFont(g_btnSecondary, g_fontNormal);
}

void AppendLogToEditControl(const std::wstring& line) {
    if (!g_editLog) return;
    int len = GetWindowTextLengthW(g_editLog);
    SendMessageW(g_editLog, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    std::wstring chunk = (len > 0 ? L"\r\n" : L"") + line;
    SendMessageW(g_editLog, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(chunk.c_str()));
    SendMessageW(g_editLog, EM_SCROLLCARET, 0, 0);
}

void ReleaseInstallerMutex() {
    if (g_installerMutex) {
        ReleaseMutex(g_installerMutex);
        CloseHandle(g_installerMutex);
        g_installerMutex = nullptr;
    }
}

LRESULT CALLBACK SetupWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            CreateWizardControls(hwnd, cs->hInstance);
            ShowWizardPage(WizardPage::Welcome);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps = {};
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rcClient = {};
            GetClientRect(hwnd, &rcClient);

            // Top white header strip
            RECT rcHeader = { 0, 0, rcClient.right, S(72) };
            FillRect(hdc, &rcHeader, g_whiteBrush);

            // 48x48 crisp app icon
            if (g_iconBig) {
                DrawIconEx(hdc, S(16), S(12), g_iconBig, S(48), S(48), 0, nullptr, DI_NORMAL);
            }

            // Subtle header & footer divider lines
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(217, 217, 217));
            HPEN oldPen = static_cast<HPEN>(SelectObject(hdc, pen));
            MoveToEx(hdc, 0, S(72), nullptr);
            LineTo(hdc, rcClient.right, S(72));
            MoveToEx(hdc, 0, S(338), nullptr);
            LineTo(hdc, rcClient.right, S(338));
            SelectObject(hdc, oldPen);
            DeleteObject(pen);

            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctrl = reinterpret_cast<HWND>(lParam);
            if (ctrl == g_lblHeaderTitle || ctrl == g_lblHeaderSub) {
                SetBkColor(hdc, RGB(255, 255, 255));
                SetTextColor(hdc, (ctrl == g_lblHeaderSub) ? RGB(90, 90, 90) : RGB(20, 20, 20));
                return reinterpret_cast<LRESULT>(g_whiteBrush);
            }
            if (ctrl == g_lblTlsNote || ctrl == g_lblWinSatNote) {
                SetTextColor(hdc, RGB(96, 96, 96));
            } else {
                SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
            }
            if (ctrl == g_editLog) {
                SetBkColor(hdc, GetSysColor(COLOR_WINDOW));
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
            }
            SetBkColor(hdc, GetSysColor(COLOR_BTNFACE));
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_CHK_REBOOT && code == BN_CLICKED && g_page == WizardPage::Complete) {
                UpdatePrimaryButtonForCompletePage();
                return 0;
            }
            if ((id == IDC_BTN_SECONDARY || id == IDCANCEL) && code == BN_CLICKED) {
                if (g_page != WizardPage::Installing) {
                    DestroyWindow(hwnd);
                }
                return 0;
            }
            if ((id == IDC_BTN_PRIMARY || id == IDOK) && code == BN_CLICKED) {
                if (g_page == WizardPage::Installing) return 0;
                if (g_page == WizardPage::Welcome) {
                    g_opts.enableTlsFix = IsWin7OrVista() &&
                        (SendMessageW(g_chkTls, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    g_opts.scheduleWinSat =
                        (SendMessageW(g_chkWinSat, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    ShowWizardPage(WizardPage::Installing);
                    std::thread(RunInstallationWorker).detach();
                } else if (g_page == WizardPage::Complete) {
                    bool doReboot = g_outcome.succeeded &&
                        (SendMessageW(g_chkReboot, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    ReleaseInstallerMutex();
                    if (doReboot) {
                        TriggerWindowsRestart();
                    }
                    DestroyWindow(hwnd);
                }
                return 0;
            }
            break;
        }
        case WM_APP_LOG_LINE: {
            auto* line = reinterpret_cast<std::wstring*>(lParam);
            if (line) {
                AppendLogToEditControl(*line);
                delete line;
            }
            return 0;
        }
        case WM_APP_PROGRESS: {
            int pct = (int)wParam;
            auto* text = reinterpret_cast<std::wstring*>(lParam);
            if (g_progress) SendMessageW(g_progress, PBM_SETPOS, (WPARAM)pct, 0);
            if (text) {
                if (g_lblStep) SetWindowTextW(g_lblStep, text->c_str());
                delete text;
            }
            return 0;
        }
        case WM_APP_INSTALL_DONE: {
            ShowWizardPage(WizardPage::Complete);
            return 0;
        }
        case WM_CLOSE: {
            if (g_page == WizardPage::Installing) {
                MessageBeep(MB_OK);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HANDLE AcquireInstallerMutex(bool& outAlreadyExists) {
    outAlreadyExists = false;
    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    // Allow SYSTEM, Administrators full access, and Everyone SYNCHRONIZE so non-elevated vag-agent can detect it.
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100000;;;WD)", SDDL_REVISION_1, &sd, nullptr)) {
        sa.lpSecurityDescriptor = sd;
    }
    HANDLE h = CreateMutexW(sd ? &sa : nullptr, TRUE, L"Global\\VAGGuestToolsInstaller");
    DWORD err = GetLastError();
    if (sd) LocalFree(sd);
    if (h && err == ERROR_ALREADY_EXISTS) {
        outAlreadyExists = true;
        CloseHandle(h);
        return nullptr;
    }
    return h;
}

void ParseCommandLine() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;
    bool explicitNoTls = false;
    bool explicitNoWinSat = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        for (auto& ch : arg) ch = (wchar_t)towlower(ch);
        if (arg == L"/quiet" || arg == L"-quiet" || arg == L"/q" || arg == L"/s") {
            g_opts.quiet = true;
        } else if (arg == L"/norestart" || arg == L"-norestart") {
            g_opts.noRestart = true;
        } else if (arg == L"/notlsfix" || arg == L"-notlsfix") {
            explicitNoTls = true;
        } else if (arg == L"/nowinsat" || arg == L"-nowinsat") {
            explicitNoWinSat = true;
        }
    }
    LocalFree(argv);

    g_opts.enableTlsFix = IsWin7OrVista() && !explicitNoTls;
    g_opts.scheduleWinSat = IsWin7OrVista() && !g_hasWinSatFormal && !explicitNoWinSat;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    // Enable DPI awareness dynamically (Vista+)
    if (HMODULE hUser = GetModuleHandleW(L"user32.dll")) {
        typedef BOOL(WINAPI* PFN_SetProcessDPIAware)(void);
        auto fn = reinterpret_cast<PFN_SetProcessDPIAware>(GetProcAddress(hUser, "SetProcessDPIAware"));
        if (fn) fn();
    }

    g_isZh = (PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE);

    LoadIsoMetadata();
    ParseCommandLine();

    bool alreadyRunning = false;
    g_installerMutex = AcquireInstallerMutex(alreadyRunning);
    if (alreadyRunning) {
        if (!g_opts.quiet) {
            MessageBoxW(nullptr,
                        L(L"Virtual Aero Glass Guest Tools Setup is already running.",
                          L"Virtual Aero Glass 客户机工具安装程序已在运行中。"),
                        L(L"Virtual Aero Glass Guest Tools", L"Virtual Aero Glass 客户机工具"),
                        MB_OK | MB_ICONINFORMATION);
        }
        return 1;
    }

    if (g_opts.quiet) {
        RunInstallationWorker();
        ReleaseInstallerMutex();
        if (!g_outcome.succeeded) return 1;
        return g_outcome.needsReboot ? ERROR_SUCCESS_REBOOT_REQUIRED : 0;
    }

    INITCOMMONCONTROLSEX icc = {};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS;
    InitCommonControlsEx(&icc);

    HDC hdc = GetDC(nullptr);
    if (hdc) {
        g_dpi = GetDeviceCaps(hdc, LOGPIXELSX);
        if (g_dpi < 72 || g_dpi > 480) g_dpi = 96;
        ReleaseDC(nullptr, hdc);
    }

    CreateWizardFonts();
    g_whiteBrush = CreateSolidBrush(RGB(255, 255, 255));
    g_iconBig = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_APPICON),
                                              IMAGE_ICON, S(48), S(48), LR_DEFAULTCOLOR));
    g_iconSmall = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_APPICON),
                                                IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                                GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    const wchar_t* kClassName = L"VAGGuestToolsSetupWizard";
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = SetupWndProc;
    wc.hInstance = hInstance;
    wc.hIcon = g_iconBig;
    wc.hIconSm = g_iconSmall;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT rc = { 0, 0, S(520), S(390) };
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    int winW = rc.right - rc.left;
    int winH = rc.bottom - rc.top;

    RECT work = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left + ((work.right - work.left) - winW) / 2;
    int y = work.top + ((work.bottom - work.top) - winH) / 2;

    g_mainHwnd = CreateWindowExW(
        0, kClassName,
        L(L"Virtual Aero Glass Guest Tools Setup", L"Virtual Aero Glass 客户机工具安装程序"),
        style, x, y, winW, winH, nullptr, nullptr, hInstance, nullptr);

    if (!g_mainHwnd) {
        ReleaseInstallerMutex();
        return 1;
    }

    if (g_iconBig) SendMessageW(g_mainHwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(g_iconBig));
    if (g_iconSmall) SendMessageW(g_mainHwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(g_iconSmall));

    ShowWindow(g_mainHwnd, nCmdShow ? nCmdShow : SW_SHOW);
    UpdateWindow(g_mainHwnd);

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(g_mainHwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    ReleaseInstallerMutex();
    if (g_fontNormal) DeleteObject(g_fontNormal);
    if (g_fontTitle) DeleteObject(g_fontTitle);
    if (g_fontSmall) DeleteObject(g_fontSmall);
    if (g_fontLog) DeleteObject(g_fontLog);
    if (g_whiteBrush) DeleteObject(g_whiteBrush);
    if (g_iconBig) DestroyIcon(g_iconBig);
    if (g_iconSmall) DestroyIcon(g_iconSmall);

    if (g_page == WizardPage::Complete) {
        if (!g_outcome.succeeded) return 1;
        return g_outcome.needsReboot ? ERROR_SUCCESS_REBOOT_REQUIRED : 0;
    }
    return 0;
}
