#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <objbase.h>
#include <gdiplus.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <winhttp.h>
#include <winnetwk.h>
#include <iphlpapi.h>
#include <wincrypt.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "mpr.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "version.lib")

namespace {

constexpr UINT WM_APP_APPLY_CLIPBOARD = WM_APP + 1;
constexpr UINT WM_APP_QUIT_AGENT = WM_APP + 2;
constexpr size_t kMaxClipTextBytes = 1024 * 1024;
constexpr size_t kMaxClipImageBytes = 4 * 1024 * 1024;
constexpr size_t kMaxIncomingLineBytes = 12 * 1024 * 1024;

// ---------------- UTF-8 / UTF-16 helpers ----------------

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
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

std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

// ---------------- Base64 ----------------

std::string Base64Encode(const uint8_t* data, size_t len) {
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < len) v |= (uint32_t)data[i + 2];
        out.push_back(kTbl[(v >> 18) & 0x3F]);
        out.push_back(kTbl[(v >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? kTbl[(v >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? kTbl[v & 0x3F] : '=');
    }
    return out;
}

bool Base64Decode(const std::string& in, std::vector<uint8_t>& out) {
    static int kRev[256];
    static bool init = false;
    if (!init) {
        std::fill(std::begin(kRev), std::end(kRev), -1);
        const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) kRev[(unsigned char)tbl[i]] = i;
        init = true;
    }
    out.clear();
    out.reserve((in.size() / 4) * 3);
    uint32_t val = 0;
    int bits = -8;
    for (unsigned char c : in) {
        if (c == '=' || c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        int d = kRev[c];
        if (d < 0) return false;
        val = (val << 6) | (uint32_t)d;
        bits += 6;
        if (bits >= 0) {
            out.push_back((uint8_t)((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return true;
}

// ---------------- Minimal RFC 8259 JSON parser ----------------

struct JsonValue {
    enum Type { JNull, JBool, JNumber, JString, JArray, JObject };
    Type type = JNull;
    bool boolVal = false;
    double numVal = 0.0;
    int64_t intVal = 0;
    std::string strVal;
    std::vector<JsonValue> arrVal;
    std::map<std::string, JsonValue> objVal;

    const JsonValue* Get(const char* key) const {
        if (type != JObject) return nullptr;
        auto it = objVal.find(key);
        return it == objVal.end() ? nullptr : &it->second;
    }
    std::string Str(const char* key, const std::string& def = "") const {
        const JsonValue* v = Get(key);
        return (v && v->type == JString) ? v->strVal : def;
    }
    bool Bool(const char* key, bool def = false) const {
        const JsonValue* v = Get(key);
        return (v && v->type == JBool) ? v->boolVal : def;
    }
    int64_t Int(const char* key, int64_t def = 0) const {
        const JsonValue* v = Get(key);
        return (v && v->type == JNumber) ? v->intVal : def;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src) {}
    bool Parse(JsonValue& out) {
        SkipWs();
        if (!ParseValue(out)) return false;
        SkipWs();
        return pos_ == s_.size();
    }
private:
    const std::string& s_;
    size_t pos_ = 0;

    void SkipWs() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n'))
            ++pos_;
    }
    bool Consume(char c) {
        SkipWs();
        if (pos_ < s_.size() && s_[pos_] == c) { ++pos_; return true; }
        return false;
    }
    static void AppendCodePoint(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back((char)cp);
        } else if (cp <= 0x7FF) {
            out.push_back((char)(0xC0 | (cp >> 6)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back((char)(0xE0 | (cp >> 12)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else {
            out.push_back((char)(0xF0 | (cp >> 18)));
            out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }
    bool ParseHex4(uint32_t& val) {
        if (pos_ + 4 > s_.size()) return false;
        val = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_++];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') val |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= (uint32_t)(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool ParseString(std::string& out) {
        SkipWs();
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if ((unsigned char)c < 0x20) return false;
            if (c != '\\') { out.push_back(c); continue; }
            if (pos_ >= s_.size()) return false;
            char esc = s_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!ParseHex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 6 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        uint32_t lo = 0;
                        if (!ParseHex4(lo)) return false;
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                        } else {
                            AppendCodePoint(out, cp);
                            cp = lo;
                        }
                    }
                    AppendCodePoint(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool ParseNumber(JsonValue& out) {
        SkipWs();
        size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || !std::isdigit((unsigned char)s_[pos_])) return false;
        while (pos_ < s_.size() && std::isdigit((unsigned char)s_[pos_])) ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit((unsigned char)s_[pos_])) return false;
            while (pos_ < s_.size() && std::isdigit((unsigned char)s_[pos_])) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit((unsigned char)s_[pos_])) return false;
            while (pos_ < s_.size() && std::isdigit((unsigned char)s_[pos_])) ++pos_;
        }
        std::string sub = s_.substr(start, pos_ - start);
        out.type = JsonValue::JNumber;
        out.numVal = std::strtod(sub.c_str(), nullptr);
        out.intVal = std::strtoll(sub.c_str(), nullptr, 10);
        return true;
    }
    bool ParseValue(JsonValue& out) {
        SkipWs();
        if (pos_ >= s_.size()) return false;
        char c = s_[pos_];
        if (c == '"') {
            out.type = JsonValue::JString;
            return ParseString(out.strVal);
        }
        if (c == '{') {
            ++pos_;
            out.type = JsonValue::JObject;
            out.objVal.clear();
            if (Consume('}')) return true;
            while (true) {
                std::string key;
                if (!ParseString(key)) return false;
                if (!Consume(':')) return false;
                JsonValue val;
                if (!ParseValue(val)) return false;
                out.objVal[std::move(key)] = std::move(val);
                if (Consume('}')) return true;
                if (!Consume(',')) return false;
            }
        }
        if (c == '[') {
            ++pos_;
            out.type = JsonValue::JArray;
            out.arrVal.clear();
            if (Consume(']')) return true;
            while (true) {
                JsonValue val;
                if (!ParseValue(val)) return false;
                out.arrVal.push_back(std::move(val));
                if (Consume(']')) return true;
                if (!Consume(',')) return false;
            }
        }
        if (s_.compare(pos_, 4, "true") == 0) { pos_ += 4; out.type = JsonValue::JBool; out.boolVal = true; return true; }
        if (s_.compare(pos_, 5, "false") == 0) { pos_ += 5; out.type = JsonValue::JBool; out.boolVal = false; return true; }
        if (s_.compare(pos_, 4, "null") == 0) { pos_ += 4; out.type = JsonValue::JNull; return true; }
        return ParseNumber(out);
    }
};

// ---------------- Global agent state ----------------

struct ClipboardApplyPayload {
    bool isImage = false;
    std::wstring text;
    std::vector<uint8_t> pngData;
};

struct InlineDropState {
    std::string dropId;
    std::wstring destDir;
    std::wstring topLevelPath;
    std::wstring targetPath;
    std::string displayName;
    uint64_t totalBytes = 0;
    uint64_t bytesWritten = 0;
    uint64_t lastReportBytes = 0;
    ULONGLONG lastReportTick = 0;
    HANDLE file = INVALID_HANDLE_VALUE;
    bool active = false;
};

struct ActiveWebDavDrop {
    std::atomic<bool> cancelled{false};
};

std::mutex g_sendMutex;
std::deque<std::string> g_sendQueue;
HANDLE g_sendEvent = nullptr;
HANDLE g_stopEvent = nullptr;
std::atomic<bool> g_stopping{false};
std::atomic<bool> g_comConnected{false};
HWND g_hwnd = nullptr;

UINT g_pngFormat = 0;
DWORD g_lastAppliedSeq = 0;
std::atomic<bool> g_applyingClipboard{false};
std::atomic<uint64_t> g_clipSeq{0};

std::string g_lastStatusSignature;
std::mutex g_inlineDropMutex;
InlineDropState g_inlineDrop;
std::mutex g_activeDropsMutex;
std::map<std::string, std::shared_ptr<ActiveWebDavDrop>> g_activeWebDavDrops;
std::deque<std::string> g_cancelledDropIds;

void EnqueueMessage(const std::string& jsonLine) {
    if (!g_comConnected.load()) return;
    {
        std::lock_guard<std::mutex> lock(g_sendMutex);
        if (g_sendQueue.size() >= 256) {
            // Avoid unbounded memory growth if host stops reading.
            g_sendQueue.pop_front();
        }
        g_sendQueue.push_back(jsonLine + "\n");
    }
    if (g_sendEvent) SetEvent(g_sendEvent);
}

void EnqueueProgressMessage(const std::string& jsonLine) {
    if (!g_comConnected.load()) return;
    {
        std::lock_guard<std::mutex> lock(g_sendMutex);
        if (g_sendQueue.size() >= 32) {
            return;
        }
        g_sendQueue.push_back(jsonLine + "\n");
    }
    if (g_sendEvent) SetEvent(g_sendEvent);
}

// ---------------- System status & IP enumeration ----------------

std::vector<std::string> CollectGuestIPv4s() {
    std::vector<std::string> result;
    ULONG size = 16384;
    std::vector<uint8_t> buf(size);
    PIP_ADAPTER_ADDRESSES addrs = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
    DWORD rc = GetAdaptersAddresses(AF_INET,
        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
        nullptr, addrs, &size);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        addrs = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
        rc = GetAdaptersAddresses(AF_INET,
            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            nullptr, addrs, &size);
    }
    if (rc != NO_ERROR) return result;
    for (PIP_ADAPTER_ADDRESSES a = addrs; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (PIP_ADAPTER_UNICAST_ADDRESS u = a->FirstUnicastAddress; u; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
            wchar_t ipBuf[64] = {};
            if (!InetNtopW(AF_INET, &sin->sin_addr, ipBuf, 64)) continue;
            std::string ip = WideToUtf8(ipBuf);
            if (ip.rfind("127.", 0) == 0 || ip.rfind("169.254.", 0) == 0 || ip == "0.0.0.0") continue;
            if (std::find(result.begin(), result.end(), ip) == result.end()) result.push_back(ip);
        }
    }
    return result;
}

std::string CurrentMountedDrive() {
    wchar_t remote[1024] = {};
    DWORD len = 1024;
    DWORD rc = WNetGetConnectionW(L"Z:", remote, &len);
    if (rc == NO_ERROR || rc == ERROR_CONNECTION_UNAVAIL) return "Z:";
    if (GetDriveTypeW(L"Z:\\") == DRIVE_REMOTE) return "Z:";
    return "";
}

static constexpr const char* kAgentVersion = "1.4";

// ---------------- DPI (U14) & TLS 1.2 (U15) helpers ----------------

void EnableProcessDpiAwareness() {
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (!hUser32) hUser32 = LoadLibraryW(L"user32.dll");
    if (!hUser32) return;
    typedef BOOL(WINAPI* PFN_SetProcessDPIAware)(void);
    auto fn = reinterpret_cast<PFN_SetProcessDPIAware>(GetProcAddress(hUser32, "SetProcessDPIAware"));
    if (fn) fn();
}

int ReadActiveSessionDpi() {
    HDC hdc = GetDC(nullptr);
    if (!hdc) return 96;
    int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
    ReleaseDC(nullptr, hdc);
    return (dpi >= 72 && dpi <= 480) ? dpi : 96;
}

int ReadGuestDpi() {
    HKEY hk = nullptr;
    DWORD dpi = 96;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        DWORD type = 0, val = 0, cb = sizeof(val);
        if (RegQueryValueExW(hk, L"LogPixels", nullptr, &type, reinterpret_cast<LPBYTE>(&val), &cb) == ERROR_SUCCESS &&
            type == REG_DWORD && val >= 72 && val <= 480) {
            dpi = val;
        }
        RegCloseKey(hk);
    }
    return (int)dpi;
}

int ReadSmbiosDesiredDpi() {
    static constexpr DWORD kRsmbSignature = 0x52534D42u; // 'RSMB'
    UINT needed = GetSystemFirmwareTable(kRsmbSignature, 0, nullptr, 0);
    if (needed < 12 || needed > 4 * 1024 * 1024) return 0;
    std::vector<BYTE> buf(needed);
    UINT got = GetSystemFirmwareTable(kRsmbSignature, 0, buf.data(), needed);
    if (got < 12 || got > needed) return 0;

    DWORD tableLen = 0;
    memcpy(&tableLen, buf.data() + 4, sizeof(tableLen));
    size_t tableOff = 8;
    size_t tableEnd = std::min<size_t>(got, tableOff + (size_t)tableLen);
    size_t pos = tableOff;
    while (pos + 4 <= tableEnd) {
        BYTE type = buf[pos];
        BYTE len = buf[pos + 1];
        if (len < 4 || pos + len > tableEnd) break;
        size_t strPos = pos + len;
        if (type == 11) {
            while (strPos < tableEnd) {
                if (buf[strPos] == 0) {
                    strPos++;
                    break;
                }
                size_t sStart = strPos;
                while (strPos < tableEnd && buf[strPos] != 0) strPos++;
                std::string s(reinterpret_cast<const char*>(buf.data() + sStart), strPos - sStart);
                if (s.rfind("VAG_DPI=", 0) == 0) {
                    int val = atoi(s.c_str() + 8);
                    if (val == 96 || val == 120 || val == 144 || val == 192) return val;
                }
                if (strPos < tableEnd && buf[strPos] == 0) strPos++;
            }
        } else {
            while (strPos + 1 < tableEnd) {
                if (buf[strPos] == 0 && buf[strPos + 1] == 0) {
                    strPos += 2;
                    break;
                }
                strPos++;
            }
            if (strPos >= tableEnd) break;
        }
        // Advance past double-NUL terminator for type 11 as well
        if (type == 11) {
            if (strPos < tableEnd && buf[strPos] == 0) strPos++;
        }
        pos = strPos;
        if (type == 127) break; // End-of-Table
    }
    return 0;
}

bool EnablePrivilegeByName(const wchar_t* privName) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
    LUID luid = {};
    bool ok = false;
    if (LookupPrivilegeValueW(nullptr, privName, &luid)) {
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        ok = (GetLastError() == ERROR_SUCCESS);
    }
    CloseHandle(token);
    return ok;
}

bool WriteDpiToUserHive(HKEY hUserRoot, int dpi, bool& outChanged) {
    outChanged = false;
    HKEY hk = nullptr;
    if (RegCreateKeyExW(hUserRoot, L"Control Panel\\Desktop", 0, nullptr, 0,
                        KEY_READ | KEY_SET_VALUE, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    DWORD existing = 0, type = 0, cb = sizeof(existing);
    bool hasExisting = (RegQueryValueExW(hk, L"LogPixels", nullptr, &type,
                                         reinterpret_cast<LPBYTE>(&existing), &cb) == ERROR_SUCCESS &&
                        type == REG_DWORD);
    DWORD dwDpi = (DWORD)dpi;
    DWORD dwWin8 = (dpi != 96) ? 1u : 0u;
    bool ok = true;
    if (!hasExisting || existing != dwDpi) {
        LONG w1 = RegSetValueExW(hk, L"LogPixels", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&dwDpi), sizeof(dwDpi));
        RegSetValueExW(hk, L"Win8DpiScaling", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&dwWin8), sizeof(dwWin8));
        ok = (w1 == ERROR_SUCCESS);
        if (ok) outChanged = true;
    }
    RegCloseKey(hk);
    if (ok && outChanged) {
        HKEY hkMetrics = nullptr;
        if (RegCreateKeyExW(hUserRoot, L"Control Panel\\Desktop\\WindowMetrics", 0, nullptr, 0,
                            KEY_SET_VALUE, nullptr, &hkMetrics, nullptr) == ERROR_SUCCESS) {
            RegSetValueExW(hkMetrics, L"AppliedDPI", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&dwDpi), sizeof(dwDpi));
            RegCloseKey(hkMetrics);
        }
    }
    return ok;
}

std::wstring GetProgramDataVagDir();

bool ApplyPreLogonDpiFromSmbios() {
    int desiredDpi = ReadSmbiosDesiredDpi();
    if (desiredDpi != 96 && desiredDpi != 120 && desiredDpi != 144 && desiredDpi != 192) {
        return true;
    }
    EnablePrivilegeByName(SE_BACKUP_NAME);
    EnablePrivilegeByName(SE_RESTORE_NAME);

    HKEY hProfiles = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList",
                      0, KEY_READ, &hProfiles) != ERROR_SUCCESS) {
        return false;
    }

    int loadedUpdates = 0, offlineUpdates = 0, skipped = 0, errors = 0;
    for (DWORD idx = 0; ; ++idx) {
        wchar_t sidName[256] = {};
        DWORD sidLen = 256;
        LONG rc = RegEnumKeyExW(hProfiles, idx, sidName, &sidLen, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        if (wcsncmp(sidName, L"S-1-5-21-", 9) != 0) continue;

        HKEY hLiveUser = nullptr;
        if (RegOpenKeyExW(HKEY_USERS, sidName, 0, KEY_READ | KEY_WRITE, &hLiveUser) == ERROR_SUCCESS) {
            bool changed = false;
            if (WriteDpiToUserHive(hLiveUser, desiredDpi, changed)) {
                if (changed) loadedUpdates++;
                else skipped++;
            } else {
                errors++;
            }
            RegCloseKey(hLiveUser);
            continue;
        }

        HKEY hProfile = nullptr;
        if (RegOpenKeyExW(hProfiles, sidName, 0, KEY_READ, &hProfile) != ERROR_SUCCESS) continue;
        wchar_t rawPath[MAX_PATH] = {};
        DWORD pType = 0, pBytes = sizeof(rawPath) - sizeof(wchar_t);
        LONG prc = RegQueryValueExW(hProfile, L"ProfileImagePath", nullptr, &pType,
                                    reinterpret_cast<LPBYTE>(rawPath), &pBytes);
        RegCloseKey(hProfile);
        if (prc != ERROR_SUCCESS || (pType != REG_SZ && pType != REG_EXPAND_SZ)) continue;

        wchar_t expanded[MAX_PATH] = {};
        if (ExpandEnvironmentStringsW(rawPath, expanded, MAX_PATH) == 0) continue;
        std::wstring ntuser = std::wstring(expanded) + L"\\NTUSER.DAT";
        if (GetFileAttributesW(ntuser.c_str()) == INVALID_FILE_ATTRIBUTES) continue;

        static const wchar_t* kTmpMount = L"VAG_PRELOGON_DPI";
        RegUnLoadKeyW(HKEY_USERS, kTmpMount);
        LONG lrc = RegLoadKeyW(HKEY_USERS, kTmpMount, ntuser.c_str());
        if (lrc != ERROR_SUCCESS) {
            errors++;
            continue;
        }
        HKEY hTmp = nullptr;
        if (RegOpenKeyExW(HKEY_USERS, kTmpMount, 0, KEY_READ | KEY_WRITE, &hTmp) == ERROR_SUCCESS) {
            bool changed = false;
            if (WriteDpiToUserHive(hTmp, desiredDpi, changed)) {
                if (changed) {
                    RegFlushKey(hTmp);
                    offlineUpdates++;
                } else {
                    skipped++;
                }
            } else {
                errors++;
            }
            RegCloseKey(hTmp);
        } else {
            errors++;
        }
        RegUnLoadKeyW(HKEY_USERS, kTmpMount);
    }
    RegCloseKey(hProfiles);

    // Best-effort diagnostic breadcrumb in %ProgramData%\VirtualAeroGlass\prelogon_dpi.log
    std::wstring dataDir = GetProgramDataVagDir();
    CreateDirectoryW(dataDir.c_str(), nullptr);
    std::wstring logPath = dataDir + L"\\prelogon_dpi.log";
    HANDLE hf = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        std::string line = "desiredDpi=" + std::to_string(desiredDpi) +
                           " offlineUpdates=" + std::to_string(offlineUpdates) +
                           " loadedUpdates=" + std::to_string(loadedUpdates) +
                           " skipped=" + std::to_string(skipped) +
                           " errors=" + std::to_string(errors) + "\r\n";
        DWORD written = 0;
        WriteFile(hf, line.data(), (DWORD)line.size(), &written, nullptr);
        CloseHandle(hf);
    }
    return errors == 0;
}

static SERVICE_STATUS_HANDLE g_dpiServiceStatusHandle = nullptr;

VOID WINAPI DpiServiceCtrlHandler(DWORD ctrlCode) {
    if (ctrlCode == SERVICE_CONTROL_STOP && g_dpiServiceStatusHandle) {
        SERVICE_STATUS st = {};
        st.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
        st.dwCurrentState = SERVICE_STOPPED;
        SetServiceStatus(g_dpiServiceStatusHandle, &st);
    }
}

VOID WINAPI DpiServiceMain(DWORD, LPWSTR*) {
    g_dpiServiceStatusHandle = RegisterServiceCtrlHandlerW(L"VAGPreLogonDPI", DpiServiceCtrlHandler);
    if (!g_dpiServiceStatusHandle) return;
    SERVICE_STATUS st = {};
    st.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    st.dwCurrentState = SERVICE_RUNNING;
    st.dwControlsAccepted = SERVICE_ACCEPT_STOP;
    SetServiceStatus(g_dpiServiceStatusHandle, &st);

    ApplyPreLogonDpiFromSmbios();

    st.dwCurrentState = SERVICE_STOPPED;
    st.dwControlsAccepted = 0;
    st.dwWin32ExitCode = NO_ERROR;
    SetServiceStatus(g_dpiServiceStatusHandle, &st);
}

bool RunPreLogonDpiService() {
    wchar_t svcName[] = L"VAGPreLogonDPI";
    SERVICE_TABLE_ENTRYW table[] = {
        {svcName, DpiServiceMain},
        {nullptr, nullptr}
    };
    return StartServiceCtrlDispatcherW(table) != FALSE;
}

bool Is64BitWindows() {
#if defined(_WIN64)
    return true;
#else
    typedef BOOL(WINAPI* PFN_IsWow64Process)(HANDLE, PBOOL);
    auto fn = reinterpret_cast<PFN_IsWow64Process>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process"));
    BOOL wow64 = FALSE;
    return fn && fn(GetCurrentProcess(), &wow64) && wow64 != FALSE;
#endif
}

REGSAM Native64RegFlag() {
    return Is64BitWindows() ? KEY_WOW64_64KEY : 0;
}

struct WindowsNTVersion {
    DWORD major = 0;
    DWORD minor = 0;
    DWORD build = 0;
    std::string versionString;
};

WindowsNTVersion GetWindowsNTVersion() {
    static WindowsNTVersion cached;
    static bool initialized = false;
    if (initialized) return cached;

    OSVERSIONINFOW osv = {};
    osv.dwOSVersionInfoSize = sizeof(osv);
    bool got = false;
    HMODULE hNtDll = GetModuleHandleW(L"ntdll.dll");
    if (hNtDll) {
        typedef LONG(WINAPI* PFN_RtlGetVersion)(OSVERSIONINFOW*);
        auto fn = reinterpret_cast<PFN_RtlGetVersion>(GetProcAddress(hNtDll, "RtlGetVersion"));
        if (fn && fn(&osv) == 0) {
            got = true;
        }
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
    cached.versionString = std::to_string(cached.major) + "." + std::to_string(cached.minor);
    initialized = true;
    return cached;
}

std::wstring GetNativeSystem32Path(const wchar_t* leaf) {
#if !defined(_WIN64)
    if (Is64BitWindows()) {
        wchar_t winDir[MAX_PATH] = {};
        if (GetWindowsDirectoryW(winDir, MAX_PATH) > 0) {
            std::wstring candidate = std::wstring(winDir) + L"\\Sysnative\\" + leaf;
            if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
                return candidate;
            }
        }
    }
#endif
    wchar_t sysDir[MAX_PATH] = {};
    if (GetSystemDirectoryW(sysDir, MAX_PATH) > 0) {
        return std::wstring(sysDir) + L"\\" + leaf;
    }
    return std::wstring(L"C:\\Windows\\System32\\") + leaf;
}

WORD GetWinHttpFileVersionRevision() {
    std::wstring path = GetNativeSystem32Path(L"winhttp.dll");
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

bool HasCbsPackageContainingAny(const wchar_t* const* lowerNeedles, size_t needleCount) {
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
        for (size_t i = 0; i < needleCount; ++i) {
            if (low.find(lowerNeedles[i]) != std::wstring::npos) {
                found = true;
                break;
            }
        }
    }
    RegCloseKey(hk);
    return found;
}

struct KbStatusCache {
    bool kb3140245 = false;
    bool kb4019276 = false;
    ULONGLONG lastCheckTick = 0;
    bool initialized = false;
};
std::mutex g_kbCacheMutex;
KbStatusCache g_kbCache;

void QueryTlsKbStatus(bool forceRefresh, bool& outKb3140245, bool& outKb4019276) {
    std::lock_guard<std::mutex> lock(g_kbCacheMutex);
    ULONGLONG now = GetTickCount64();
    if (!forceRefresh && g_kbCache.initialized && (now - g_kbCache.lastCheckTick) < 30000ULL) {
        outKb3140245 = g_kbCache.kb3140245;
        outKb4019276 = g_kbCache.kb4019276;
        return;
    }
    WindowsNTVersion nt = GetWindowsNTVersion();
    bool kb7 = false;
    bool kbVista = false;
    if (nt.major == 6 && nt.minor == 1) {
        static const wchar_t* kWin7Needles[] = { L"kb3140245", L"kb3125574" };
        kb7 = HasCbsPackageContainingAny(kWin7Needles, 2) || (GetWinHttpFileVersionRevision() >= 23375);
    } else if (nt.major == 6 && nt.minor == 0) {
        static const wchar_t* kVistaNeedles[] = { L"kb4019276" };
        kbVista = HasCbsPackageContainingAny(kVistaNeedles, 1) || (GetWinHttpFileVersionRevision() >= 24088);
    }
    g_kbCache.kb3140245 = kb7;
    g_kbCache.kb4019276 = kbVista;
    g_kbCache.lastCheckTick = now;
    g_kbCache.initialized = true;
    outKb3140245 = kb7;
    outKb4019276 = kbVista;
}

bool IsKB3140245Present(bool forceRefresh = false) {
    bool kb7 = false, kbVista = false;
    QueryTlsKbStatus(forceRefresh, kb7, kbVista);
    return kb7;
}

bool IsKB4019276Present(bool forceRefresh = false) {
    bool kb7 = false, kbVista = false;
    QueryTlsKbStatus(forceRefresh, kb7, kbVista);
    return kbVista;
}

std::string TrimAsciiWhitespace(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) ++start;
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) --end;
    return s.substr(start, end - start);
}

std::string ReadSmallUtf8File(const std::wstring& path, size_t maxBytes = 65536) {
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return "";
    LARGE_INTEGER sz = {};
    std::string out;
    if (GetFileSizeEx(hf, &sz) && sz.QuadPart > 0 && (uint64_t)sz.QuadPart <= maxBytes) {
        out.resize((size_t)sz.QuadPart);
        DWORD readBytes = 0;
        if (!ReadFile(hf, &out[0], (DWORD)out.size(), &readBytes, nullptr)) {
            out.clear();
        } else {
            out.resize(readBytes);
        }
    }
    CloseHandle(hf);
    return out;
}

std::string ReadRootCertBundleVersion() {
    std::wstring path = GetProgramDataVagDir() + L"\\root_certs.version";
    std::string raw = ReadSmallUtf8File(path, 512);
    // Strip UTF-8 BOM if present
    if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF) {
        raw.erase(0, 3);
    }
    return TrimAsciiWhitespace(raw);
}

bool IsGuestToolsInstallerRunning() {
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\VAGGuestToolsInstaller");
    if (h) {
        CloseHandle(h);
        return true;
    }
    return GetLastError() == ERROR_ACCESS_DENIED;
}

bool IsTlsRebootPending() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\VirtualAeroGlass\\Session",
                      0, KEY_READ | Native64RegFlag(), &hk) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0, val = 0, cb = sizeof(val);
    bool pending = (RegQueryValueExW(hk, L"TLSRebootPending", nullptr, &type,
                                     reinterpret_cast<LPBYTE>(&val), &cb) == ERROR_SUCCESS &&
                    type == REG_DWORD && val == 1);
    RegCloseKey(hk);
    return pending;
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

bool IsTls12Enabled() {
    WindowsNTVersion nt = GetWindowsNTVersion();
    if (nt.major >= 10 || (nt.major == 6 && nt.minor >= 2)) {
        // Windows 10/11 enables TLS 1.2 natively unless explicitly disabled in Schannel.
        HKEY hk = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.2\\Client",
                          0, KEY_READ | Native64RegFlag(), &hk) == ERROR_SUCCESS) {
            DWORD type = 0, enabled = 1, disabledByDef = 0, cb = sizeof(DWORD);
            bool hasEnabled = (RegQueryValueExW(hk, L"Enabled", nullptr, &type,
                                                reinterpret_cast<LPBYTE>(&enabled), &cb) == ERROR_SUCCESS &&
                               type == REG_DWORD);
            cb = sizeof(DWORD);
            bool hasDisabled = (RegQueryValueExW(hk, L"DisabledByDefault", nullptr, &type,
                                                 reinterpret_cast<LPBYTE>(&disabledByDef), &cb) == ERROR_SUCCESS &&
                                type == REG_DWORD);
            RegCloseKey(hk);
            if ((hasEnabled && enabled == 0) || (hasDisabled && disabledByDef == 1)) {
                return false;
            }
        }
        return true;
    }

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

std::wstring GetProgramDataVagDir() {
    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, SHGFP_TYPE_CURRENT, path))) {
        return std::wstring(path) + L"\\VirtualAeroGlass";
    }
    wchar_t env[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"ProgramData", env, MAX_PATH) > 0) {
        return std::wstring(env) + L"\\VirtualAeroGlass";
    }
    return L"C:\\ProgramData\\VirtualAeroGlass";
}

bool RunHiddenProcessAndWait(const std::wstring& commandLine, DWORD timeoutMs, DWORD* outExitCode = nullptr) {
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::wstring mutableCmd = commandLine;
    if (!CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        return false;
    }
    DWORD waitRc = WaitForSingleObject(pi.hProcess, timeoutMs);
    DWORD exitCode = 0;
    if (waitRc == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (outExitCode) *outExitCode = exitCode;
    return waitRc == WAIT_OBJECT_0;
}

std::string ReadInstalledDisplayDriverVersion();

std::string BuildStatusJson(bool& outChanged, bool forceKbRefresh = false) {
    auto ips = CollectGuestIPv4s();
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    std::string drive = CurrentMountedDrive();
    int dpi = ReadGuestDpi();
    int activeDpi = ReadActiveSessionDpi();
    std::string drvVer = ReadInstalledDisplayDriverVersion();
    WindowsNTVersion nt = GetWindowsNTVersion();
    bool tls12 = IsTls12Enabled();
    bool kb7 = IsKB3140245Present(forceKbRefresh);
    bool kbVista = IsKB4019276Present(false);
    std::string certBundleVer = ReadRootCertBundleVersion();
    bool tlsReboot = IsTlsRebootPending();
    bool installerRunning = IsGuestToolsInstallerRunning();

    std::string sig;
    for (const auto& ip : ips) { sig += ip; sig.push_back(','); }
    sig += "|" + std::to_string(w) + "x" + std::to_string(h) + "|" + drive +
           "|" + std::to_string(dpi) + "/" + std::to_string(activeDpi) +
           "|" + drvVer +
           "|" + nt.versionString + "." + std::to_string(nt.build) +
           "|" + (tls12 ? "1" : "0") +
           "|" + (kb7 ? "1" : "0") + (kbVista ? "1" : "0") +
           "|" + certBundleVer +
           "|" + (tlsReboot ? "1" : "0") +
           "|" + (installerRunning ? "1" : "0");
    outChanged = (sig != g_lastStatusSignature);
    if (outChanged) g_lastStatusSignature = sig;

    std::string j = "{\"type\":\"status\",\"ips\":[";
    for (size_t i = 0; i < ips.size(); ++i) {
        if (i) j.push_back(',');
        j += JsonEscape(ips[i]);
    }
    j += "],\"screen\":[" + std::to_string(w) + "," + std::to_string(h) + "]";
    j += ",\"mountedDrive\":" + JsonEscape(drive);
    j += ",\"dpi\":" + std::to_string(dpi);
    j += ",\"activeDpi\":" + std::to_string(activeDpi);
    j += ",\"agentVersion\":" + JsonEscape(kAgentVersion);
    j += ",\"driverVersion\":" + JsonEscape(drvVer);
    j += ",\"osVersion\":" + JsonEscape(nt.versionString);
    j += ",\"osBuild\":" + std::to_string(nt.build);
    j += ",\"tls12Enabled\":" + std::string(tls12 ? "true" : "false");
    j += ",\"tls12RegistryEnabled\":" + std::string(tls12 ? "true" : "false");
    j += ",\"kb3140245Present\":" + std::string(kb7 ? "true" : "false");
    j += ",\"kb4019276Present\":" + std::string(kbVista ? "true" : "false");
    j += ",\"rootCertBundleVersion\":" + JsonEscape(certBundleVer);
    j += ",\"tlsRebootRequired\":" + std::string(tlsReboot ? "true" : "false");
    j += ",\"installerRunning\":" + std::string(installerRunning ? "true" : "false") + "}";
    return j;
}

std::string ReadInstalledDisplayDriverVersion() {
    static const wchar_t* kDisplayClass =
        L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    HKEY rootKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDisplayClass, 0, KEY_READ, &rootKey) != ERROR_SUCCESS) {
        return "";
    }
    auto readRegStr = [](HKEY k, const wchar_t* name) -> std::wstring {
        DWORD type = 0, bytes = 0;
        if (RegQueryValueExW(k, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
            (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t) || bytes > 4096) {
            return L"";
        }
        std::wstring buf(bytes / sizeof(wchar_t), L'\0');
        if (RegQueryValueExW(k, name, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &bytes) != ERROR_SUCCESS) {
            return L"";
        }
        size_t nul = buf.find(L'\0');
        if (nul != std::wstring::npos) buf.resize(nul);
        return buf;
    };
    auto containsInsensitive = [](const std::wstring& hay, const wchar_t* needle) -> bool {
        if (hay.empty()) return false;
        std::wstring low = hay;
        for (auto& ch : low) ch = (wchar_t)towlower(ch);
        return low.find(needle) != std::wstring::npos;
    };

    std::string foundVersion;
    for (int i = 0; i < 32; ++i) {
        wchar_t sub[16] = {};
        swprintf(sub, 16, L"%04d", i);
        HKEY subKey = nullptr;
        if (RegOpenKeyExW(rootKey, sub, 0, KEY_READ, &subKey) != ERROR_SUCCESS) continue;
        std::wstring matchId = readRegStr(subKey, L"MatchingDeviceId");
        std::wstring infPath = readRegStr(subKey, L"InfPath");
        std::wstring desc = readRegStr(subKey, L"DriverDesc");
        std::wstring ver = readRegStr(subKey, L"DriverVersion");
        RegCloseKey(subKey);
        if (!ver.empty() &&
            (containsInsensitive(matchId, L"ven_1af4&dev_1050") ||
             containsInsensitive(infPath, L"viogpu3d") ||
             containsInsensitive(desc, L"virtio") ||
             containsInsensitive(desc, L"virtual aero glass"))) {
            foundVersion = WideToUtf8(ver);
            break;
        }
    }
    RegCloseKey(rootKey);
    return foundVersion;
}

void SendHelloAndStatus() {
    g_lastStatusSignature.clear();
    wchar_t host[256] = {}, user[256] = {};
    DWORD hLen = 256, uLen = 256;
    GetComputerNameW(host, &hLen);
    GetUserNameW(user, &uLen);

    WindowsNTVersion nt = GetWindowsNTVersion();
    std::string osName = "Windows";
    if (nt.major == 6 && nt.minor == 1) osName = "Windows 7";
    else if (nt.major == 6 && nt.minor == 0) osName = "Windows Vista";
    else if (nt.major >= 10) osName = "Windows 10/11";
    else if (nt.major == 6) osName = "Windows 8";

    std::string drvVer = ReadInstalledDisplayDriverVersion();
    int dpi = ReadGuestDpi();
    int activeDpi = ReadActiveSessionDpi();
    bool tls12 = IsTls12Enabled();
    bool kb7 = IsKB3140245Present(true);
    bool kbVista = IsKB4019276Present(false);
    std::string certBundleVer = ReadRootCertBundleVersion();
    bool tlsReboot = IsTlsRebootPending();
    bool installerRunning = IsGuestToolsInstallerRunning();

    std::string hello = "{\"type\":\"hello\",\"protocol\":1,\"version\":" +
        JsonEscape(kAgentVersion) + ",\"agentVersion\":" + JsonEscape(kAgentVersion) +
        ",\"driverVersion\":" + JsonEscape(drvVer) +
        ",\"os\":" + JsonEscape(osName) +
        ",\"osVersion\":" + JsonEscape(nt.versionString) +
        ",\"osBuild\":" + std::to_string(nt.build) +
        ",\"hostname\":" + JsonEscape(WideToUtf8(host)) +
        ",\"user\":" + JsonEscape(WideToUtf8(user)) +
        ",\"dpi\":" + std::to_string(dpi) +
        ",\"activeDpi\":" + std::to_string(activeDpi) +
        ",\"tls12Enabled\":" + std::string(tls12 ? "true" : "false") +
        ",\"tls12RegistryEnabled\":" + std::string(tls12 ? "true" : "false") +
        ",\"kb3140245Present\":" + std::string(kb7 ? "true" : "false") +
        ",\"kb4019276Present\":" + std::string(kbVista ? "true" : "false") +
        ",\"rootCertBundleVersion\":" + JsonEscape(certBundleVer) +
        ",\"tlsRebootRequired\":" + std::string(tlsReboot ? "true" : "false") +
        ",\"installerRunning\":" + std::string(installerRunning ? "true" : "false") + "}";
    EnqueueMessage(hello);
    bool dummy = false;
    EnqueueMessage(BuildStatusJson(dummy, false));
}

// ---------------- GDI+ / Clipboard helpers ----------------

bool GetPngEncoderClsid(CLSID& clsidOut) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0) return false;
    std::vector<uint8_t> buf(size);
    auto* info = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    if (Gdiplus::GetImageEncoders(num, size, info) != Gdiplus::Ok) return false;
    for (UINT i = 0; i < num; ++i) {
        if (wcscmp(info[i].MimeType, L"image/png") == 0) {
            clsidOut = info[i].Clsid;
            return true;
        }
    }
    return false;
}

bool EncodeDibToPng(const uint8_t* dibBytes, size_t dibSize, std::vector<uint8_t>& pngOut) {
    if (dibSize < sizeof(BITMAPINFOHEADER)) return false;
    const auto* bih = reinterpret_cast<const BITMAPINFOHEADER*>(dibBytes);
    if (bih->biSize < sizeof(BITMAPINFOHEADER) || bih->biSize > dibSize) return false;
    size_t paletteBytes = 0;
    if (bih->biBitCount <= 8) {
        DWORD colors = bih->biClrUsed ? bih->biClrUsed : (1u << bih->biBitCount);
        paletteBytes = (size_t)colors * sizeof(RGBQUAD);
    } else if (bih->biCompression == BI_BITFIELDS && bih->biSize == sizeof(BITMAPINFOHEADER)) {
        paletteBytes = 3 * sizeof(DWORD);
    }
    size_t offset = bih->biSize + paletteBytes;
    if (offset >= dibSize) return false;
    const BITMAPINFO* bmi = reinterpret_cast<const BITMAPINFO*>(dibBytes);
    void* bits = const_cast<uint8_t*>(dibBytes + offset);
    Gdiplus::Bitmap bmp(bmi, bits);
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;

    CLSID pngClsid;
    if (!GetPngEncoderClsid(pngClsid)) return false;
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) return false;
    bool ok = (bmp.Save(stream, &pngClsid, nullptr) == Gdiplus::Ok);
    if (ok) {
        STATSTG st = {};
        if (SUCCEEDED(stream->Stat(&st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0 && st.cbSize.QuadPart <= kMaxClipImageBytes) {
            LARGE_INTEGER zero = {};
            stream->Seek(zero, STREAM_SEEK_SET, nullptr);
            pngOut.resize((size_t)st.cbSize.QuadPart);
            ULONG readBytes = 0;
            ok = SUCCEEDED(stream->Read(pngOut.data(), (ULONG)pngOut.size(), &readBytes)) && readBytes == pngOut.size();
        } else {
            ok = false;
        }
    }
    stream->Release();
    return ok;
}

void HandleGuestClipboardUpdate(HWND hwnd) {
    if (g_applyingClipboard.load()) return;
    DWORD seq = GetClipboardSequenceNumber();
    if (seq != 0 && seq == g_lastAppliedSeq) return;

    if (!OpenClipboard(hwnd)) return;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h));
            if (p) {
                std::wstring ws(p);
                GlobalUnlock(h);
                CloseClipboard();
                std::string utf8 = WideToUtf8(ws);
                if (!utf8.empty() && utf8.size() <= kMaxClipTextBytes) {
                    uint64_t n = ++g_clipSeq;
                    EnqueueMessage("{\"type\":\"clipboard-text\",\"seq\":" + std::to_string(n) +
                                   ",\"text\":" + JsonEscape(utf8) + "}");
                }
                return;
            }
        }
    } else if (g_pngFormat && IsClipboardFormatAvailable(g_pngFormat)) {
        HANDLE h = GetClipboardData(g_pngFormat);
        if (h) {
            SIZE_T sz = GlobalSize(h);
            const uint8_t* p = static_cast<const uint8_t*>(GlobalLock(h));
            if (p && sz > 8 && sz <= kMaxClipImageBytes) {
                std::vector<uint8_t> png(p, p + sz);
                GlobalUnlock(h);
                CloseClipboard();
                uint64_t n = ++g_clipSeq;
                EnqueueMessage("{\"type\":\"clipboard-image\",\"seq\":" + std::to_string(n) +
                               ",\"mime\":\"image/png\",\"data\":" +
                               JsonEscape(Base64Encode(png.data(), png.size())) + "}");
                return;
            }
            if (p) GlobalUnlock(h);
        }
    } else if (IsClipboardFormatAvailable(CF_DIB)) {
        HANDLE h = GetClipboardData(CF_DIB);
        if (h) {
            SIZE_T sz = GlobalSize(h);
            const uint8_t* p = static_cast<const uint8_t*>(GlobalLock(h));
            if (p && sz >= sizeof(BITMAPINFOHEADER)) {
                std::vector<uint8_t> dib(p, p + sz);
                GlobalUnlock(h);
                CloseClipboard();
                std::vector<uint8_t> png;
                if (EncodeDibToPng(dib.data(), dib.size(), png) && !png.empty()) {
                    uint64_t n = ++g_clipSeq;
                    EnqueueMessage("{\"type\":\"clipboard-image\",\"seq\":" + std::to_string(n) +
                                   ",\"mime\":\"image/png\",\"data\":" +
                                   JsonEscape(Base64Encode(png.data(), png.size())) + "}");
                }
                return;
            }
            if (p) GlobalUnlock(h);
        }
    }
    CloseClipboard();
}

void ApplyHostClipboardOnWindowThread(HWND hwnd, ClipboardApplyPayload* payload) {
    if (!payload) return;
    g_applyingClipboard.store(true);
    bool opened = false;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (OpenClipboard(hwnd)) { opened = true; break; }
        Sleep(20);
    }
    if (opened) {
        EmptyClipboard();
        if (!payload->isImage) {
            SIZE_T bytes = (payload->text.size() + 1) * sizeof(wchar_t);
            HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (hMem) {
                void* dst = GlobalLock(hMem);
                if (dst) {
                    memcpy(dst, payload->text.c_str(), bytes);
                    GlobalUnlock(hMem);
                    if (!SetClipboardData(CF_UNICODETEXT, hMem)) GlobalFree(hMem);
                } else {
                    GlobalFree(hMem);
                }
            }
        } else if (!payload->pngData.empty()) {
            // Set registered "PNG" format
            if (g_pngFormat) {
                HGLOBAL hPng = GlobalAlloc(GMEM_MOVEABLE, payload->pngData.size());
                if (hPng) {
                    void* dst = GlobalLock(hPng);
                    if (dst) {
                        memcpy(dst, payload->pngData.data(), payload->pngData.size());
                        GlobalUnlock(hPng);
                        if (!SetClipboardData(g_pngFormat, hPng)) GlobalFree(hPng);
                    } else {
                        GlobalFree(hPng);
                    }
                }
            }
            // Convert PNG to bottom-up 32bpp CF_DIB for universal Win7 app compatibility (Paint, WordPad, etc.)
            HGLOBAL hSrc = GlobalAlloc(GMEM_MOVEABLE, payload->pngData.size());
            if (hSrc) {
                void* pSrc = GlobalLock(hSrc);
                if (pSrc) memcpy(pSrc, payload->pngData.data(), payload->pngData.size());
                GlobalUnlock(hSrc);
                IStream* stream = nullptr;
                if (SUCCEEDED(CreateStreamOnHGlobal(hSrc, TRUE, &stream)) && stream) {
                    Gdiplus::Bitmap* bmp = Gdiplus::Bitmap::FromStream(stream);
                    if (bmp && bmp->GetLastStatus() == Gdiplus::Ok) {
                        UINT w = bmp->GetWidth(), h = bmp->GetHeight();
                        if (w > 0 && h > 0 && w <= 16384 && h <= 16384) {
                            Gdiplus::Rect rect(0, 0, (INT)w, (INT)h);
                            Gdiplus::BitmapData bd = {};
                            if (bmp->LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) == Gdiplus::Ok) {
                                size_t rowBytes = (size_t)w * 4;
                                size_t dibBytes = sizeof(BITMAPINFOHEADER) + rowBytes * h;
                                HGLOBAL hDib = GlobalAlloc(GMEM_MOVEABLE, dibBytes);
                                if (hDib) {
                                    uint8_t* dst = static_cast<uint8_t*>(GlobalLock(hDib));
                                    if (dst) {
                                        auto* bih = reinterpret_cast<BITMAPINFOHEADER*>(dst);
                                        memset(bih, 0, sizeof(BITMAPINFOHEADER));
                                        bih->biSize = sizeof(BITMAPINFOHEADER);
                                        bih->biWidth = (LONG)w;
                                        bih->biHeight = (LONG)h; // positive = bottom-up DIB
                                        bih->biPlanes = 1;
                                        bih->biBitCount = 32;
                                        bih->biCompression = BI_RGB;
                                        bih->biSizeImage = (DWORD)(rowBytes * h);
                                        uint8_t* dstPixels = dst + sizeof(BITMAPINFOHEADER);
                                        const uint8_t* srcPixels = static_cast<const uint8_t*>(bd.Scan0);
                                        for (UINT y = 0; y < h; ++y) {
                                            const uint8_t* srcRow = srcPixels + (size_t)(h - 1 - y) * bd.Stride;
                                            memcpy(dstPixels + (size_t)y * rowBytes, srcRow, rowBytes);
                                        }
                                        GlobalUnlock(hDib);
                                        if (!SetClipboardData(CF_DIB, hDib)) GlobalFree(hDib);
                                    } else {
                                        GlobalFree(hDib);
                                    }
                                }
                                bmp->UnlockBits(&bd);
                            }
                        }
                    }
                    delete bmp;
                    stream->Release();
                } else {
                    GlobalFree(hSrc);
                }
            }
        }
        CloseClipboard();
        g_lastAppliedSeq = GetClipboardSequenceNumber();
    }
    g_applyingClipboard.store(false);
    delete payload;
}

// ---------------- Shutdown (U8) ----------------

void ExecuteGuestShutdown() {
    HANDLE tok = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        TOKEN_PRIVILEGES tp = {};
        if (LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid)) {
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
        }
        CloseHandle(tok);
    }
    if (InitiateSystemShutdownExW(nullptr, nullptr, 0, FALSE, FALSE,
            SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED)) {
        return;
    }
    if (ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF, SHTDN_REASON_MAJOR_OTHER)) {
        return;
    }
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    wchar_t cmd[] = L"shutdown.exe /s /t 0";
    if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

void HandleRestartWorker() {
    EnablePrivilegeByName(SE_SHUTDOWN_NAME);
    bool ok = false;
    std::string errMsg;
    if (InitiateSystemShutdownExW(
            nullptr, nullptr, 1, FALSE, TRUE,
            SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_INSTALLATION | SHTDN_REASON_FLAG_PLANNED)) {
        ok = true;
    } else {
        DWORD shutdownErr = GetLastError();
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi = {};
        wchar_t cmd[] = L"shutdown.exe /r /t 1";
        if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            ok = true;
        } else {
            errMsg = "InitiateSystemShutdownExW error " + std::to_string(shutdownErr) +
                     "; shutdown.exe error " + std::to_string(GetLastError());
        }
    }
    EnqueueMessage("{\"type\":\"restart-result\",\"ok\":" + std::string(ok ? "true" : "false") +
                   ",\"error\":" + JsonEscape(errMsg) + "}");
}

// ---------------- WebClient & Shared Drive Mount (U10) ----------------

void ConfigureAndStartWebClient() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\WebClient\\Parameters",
                      0, KEY_SET_VALUE, &hk) == ERROR_SUCCESS) {
        DWORD auth = 2;
        DWORD limit = 0xFFFFFFFFu;
        RegSetValueExW(hk, L"BasicAuthLevel", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&auth), sizeof(auth));
        RegSetValueExW(hk, L"FileSizeLimitInBytes", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&limit), sizeof(limit));
        RegCloseKey(hk);
    }
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return;
    SC_HANDLE svc = OpenServiceW(scm, L"WebClient", SERVICE_QUERY_STATUS | SERVICE_START | SERVICE_CHANGE_CONFIG | SERVICE_QUERY_CONFIG);
    if (svc) {
        DWORD needed = 0;
        QueryServiceConfigW(svc, nullptr, 0, &needed);
        if (needed > 0) {
            std::vector<uint8_t> cfgBuf(needed);
            auto* cfg = reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfgBuf.data());
            if (QueryServiceConfigW(svc, cfg, needed, &needed) && cfg->dwStartType != SERVICE_AUTO_START) {
                ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE,
                                     nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
            }
        }
    } else {
        svc = OpenServiceW(scm, L"WebClient", SERVICE_QUERY_STATUS | SERVICE_START);
    }
    if (svc) {
        SERVICE_STATUS_PROCESS ssp = {};
        DWORD bytes = 0;
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes)) {
            if (ssp.dwCurrentState != SERVICE_RUNNING) {
                StartServiceW(svc, 0, nullptr);
                for (int i = 0; i < 25; ++i) {
                    Sleep(200);
                    if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes) &&
                        ssp.dwCurrentState == SERVICE_RUNNING) {
                        break;
                    }
                }
            }
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

std::wstring HttpUrlToDavUnc(const std::wstring& url) {
    // Convert "http://10.0.2.2:12345" -> "\\10.0.2.2@12345\DavWWWRoot"
    URL_COMPONENTSW uc = {};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc) || !host[0]) return L"";
    return L"\\\\" + std::wstring(host) + L"@" + std::to_wstring(uc.nPort) + L"\\DavWWWRoot";
}

void HandleMountSharesWorker(std::string urlUtf8, bool enabled) {
    bool ok = true;
    std::string errMsg;
    if (!enabled || urlUtf8.empty()) {
        DWORD rc = WNetCancelConnection2W(L"Z:", CONNECT_UPDATE_PROFILE, TRUE);
        if (rc != NO_ERROR && rc != ERROR_NOT_CONNECTED) {
            rc = WNetCancelConnection2W(L"Z:", 0, TRUE);
        }
        if (rc != NO_ERROR && rc != ERROR_NOT_CONNECTED) {
            ok = false;
            errMsg = "WNetCancelConnection2W error " + std::to_string(rc);
        } else {
            for (int i = 0; i < 10 && !CurrentMountedDrive().empty(); ++i) {
                Sleep(30);
            }
        }
    } else {
        ConfigureAndStartWebClient();
        while (!urlUtf8.empty() && urlUtf8.back() == '/') urlUtf8.pop_back();
        std::wstring httpTarget = Utf8ToWide(urlUtf8);
        std::wstring uncTarget = HttpUrlToDavUnc(httpTarget);

        wchar_t existing[1024] = {};
        DWORD len = 1024;
        if (WNetGetConnectionW(L"Z:", existing, &len) == NO_ERROR) {
            if (_wcsicmp(existing, httpTarget.c_str()) == 0 ||
                (!uncTarget.empty() && _wcsicmp(existing, uncTarget.c_str()) == 0)) {
                EnqueueMessage("{\"type\":\"mount-result\",\"ok\":true,\"drive\":\"Z:\",\"error\":\"\"}");
                bool ch = false;
                std::string st = BuildStatusJson(ch);
                if (ch) EnqueueMessage(st);
                return;
            }
            WNetCancelConnection2W(L"Z:", CONNECT_UPDATE_PROFILE, TRUE);
        }

        auto tryConnect = [](const std::wstring& remote) -> DWORD {
            NETRESOURCEW nr = {};
            nr.dwType = RESOURCETYPE_DISK;
            nr.lpLocalName = const_cast<LPWSTR>(L"Z:");
            nr.lpRemoteName = const_cast<LPWSTR>(remote.c_str());
            return WNetAddConnection2W(&nr, nullptr, nullptr, 0);
        };

        DWORD rc = tryConnect(httpTarget);
        if (rc != NO_ERROR && !uncTarget.empty()) {
            rc = tryConnect(uncTarget);
        }
        if (rc != NO_ERROR) {
            Sleep(1000);
            rc = tryConnect(httpTarget);
            if (rc != NO_ERROR && !uncTarget.empty()) rc = tryConnect(uncTarget);
        }
        if (rc != NO_ERROR) {
            ok = false;
            errMsg = "WNetAddConnection2W error " + std::to_string(rc);
        }
    }

    std::string drive = (!enabled || urlUtf8.empty())
                            ? (ok ? "" : CurrentMountedDrive())
                            : (ok ? "Z:" : CurrentMountedDrive());
    EnqueueMessage("{\"type\":\"mount-result\",\"ok\":" + std::string(ok ? "true" : "false") +
                   ",\"drive\":" + JsonEscape(drive) +
                   ",\"error\":" + JsonEscape(errMsg) + "}");
    bool changed = false;
    std::string status = BuildStatusJson(changed);
    if (changed) EnqueueMessage(status);
}

// ---------------- Clock Sync (U23), DPI Setter (U14), TLS 1.2 (U15) ----------------

static constexpr uint64_t kUnixEpochFileTime100ns = 116444736000000000ULL;
static constexpr int64_t kMinValidUtcMs = 946684800000LL;   // 2000-01-01T00:00:00Z
static constexpr int64_t kMaxValidUtcMs = 4102444800000LL;  // 2100-01-01T00:00:00Z

int64_t CurrentGuestUtcMs() {
    FILETIME ft = {};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli = {};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    if (uli.QuadPart < kUnixEpochFileTime100ns) return 0;
    return (int64_t)((uli.QuadPart - kUnixEpochFileTime100ns) / 10000ULL);
}

bool TrySetSystemTimeFromUtcMs(int64_t utcMs, DWORD& outErr) {
    outErr = ERROR_SUCCESS;
    if (utcMs < kMinValidUtcMs || utcMs > kMaxValidUtcMs) {
        outErr = ERROR_INVALID_PARAMETER;
        return false;
    }
    HANDLE tok = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        TOKEN_PRIVILEGES tp = {};
        if (LookupPrivilegeValueW(nullptr, SE_SYSTEMTIME_NAME, &tp.Privileges[0].Luid)) {
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
        }
        CloseHandle(tok);
    }
    ULARGE_INTEGER uli = {};
    uli.QuadPart = (uint64_t)utcMs * 10000ULL + kUnixEpochFileTime100ns;
    FILETIME ft = {};
    ft.dwLowDateTime = uli.LowPart;
    ft.dwHighDateTime = uli.HighPart;
    SYSTEMTIME st = {};
    if (!FileTimeToSystemTime(&ft, &st)) {
        outErr = GetLastError();
        return false;
    }
    if (!SetSystemTime(&st)) {
        outErr = GetLastError();
        return false;
    }
    return true;
}

bool ApplyClockSyncFile() {
    std::wstring dir = GetProgramDataVagDir();
    std::wstring path = dir + L"\\clock_sync.txt";
    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        return false;
    }
    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!GetFileInformationByHandle(hFile, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        info.nFileSizeHigh != 0 || info.nFileSizeLow == 0 || info.nFileSizeLow > 128) {
        CloseHandle(hFile);
        return false;
    }
    char buf[160] = {};
    DWORD readBytes = 0;
    BOOL readOk = ReadFile(hFile, buf, sizeof(buf) - 1, &readBytes, nullptr);
    CloseHandle(hFile);
    DeleteFileW(path.c_str());
    if (!readOk || readBytes == 0) return false;
    buf[readBytes] = '\0';

    char* endPtr = nullptr;
    int64_t hostUtcMs = std::strtoll(buf, &endPtr, 10);
    if (endPtr == buf || hostUtcMs < kMinValidUtcMs || hostUtcMs > kMaxValidUtcMs) return false;
    if (endPtr && (*endPtr == ' ' || *endPtr == '\t')) {
        char* endTick = nullptr;
        uint64_t writeTick = std::strtoull(endPtr, &endTick, 10);
        if (endTick != endPtr && writeTick > 0) {
            ULONGLONG nowTick = GetTickCount64();
            if (nowTick >= writeTick) {
                ULONGLONG elapsed = nowTick - writeTick;
                if (elapsed <= 15000ULL) {
                    hostUtcMs += (int64_t)elapsed;
                }
            }
        }
    }
    DWORD err = 0;
    return TrySetSystemTimeFromUtcMs(hostUtcMs, err);
}

void HandleSyncClockWorker(int64_t hostUtcMs) {
    if (hostUtcMs < kMinValidUtcMs || hostUtcMs > kMaxValidUtcMs) {
        EnqueueMessage("{\"type\":\"clock-synced\",\"ok\":false,\"driftMs\":0,\"applied\":false,\"error\":\"Invalid UTC timestamp\"}");
        return;
    }
    int64_t guestUtcMs = CurrentGuestUtcMs();
    int64_t driftMs = hostUtcMs - guestUtcMs;
    int64_t absDrift = driftMs < 0 ? -driftMs : driftMs;
    if (absDrift <= 2000) {
        EnqueueMessage("{\"type\":\"clock-synced\",\"ok\":true,\"driftMs\":" + std::to_string(driftMs) +
                       ",\"applied\":false,\"error\":\"\"}");
        return;
    }

    DWORD err = 0;
    if (TrySetSystemTimeFromUtcMs(hostUtcMs, err)) {
        EnqueueMessage("{\"type\":\"clock-synced\",\"ok\":true,\"driftMs\":" + std::to_string(driftMs) +
                       ",\"applied\":true,\"error\":\"\"}");
        return;
    }

    if (err == ERROR_PRIVILEGE_NOT_HELD || err == ERROR_ACCESS_DENIED) {
        std::wstring dir = GetProgramDataVagDir();
        SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
        std::wstring filePath = dir + L"\\clock_sync.txt";
        ULONGLONG writeTick = GetTickCount64();
        std::string payload = std::to_string(hostUtcMs) + " " + std::to_string(writeTick) + "\n";

        HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            BOOL wrote = WriteFile(hFile, payload.data(), (DWORD)payload.size(), &written, nullptr) &&
                         written == payload.size();
            CloseHandle(hFile);
            if (wrote) {
                DWORD taskRc = 1;
                if (RunHiddenProcessAndWait(L"schtasks.exe /Run /TN \"VAGClockSync\"", 4000, &taskRc) && taskRc == 0) {
                    bool synced = false;
                    for (int i = 0; i < 30; ++i) {
                        Sleep(100);
                        ULONGLONG elapsed = GetTickCount64() - writeTick;
                        int64_t expectedUtcMs = hostUtcMs + (int64_t)elapsed;
                        int64_t newDrift = expectedUtcMs - CurrentGuestUtcMs();
                        if (newDrift < 0) newDrift = -newDrift;
                        if (newDrift <= 2000) {
                            synced = true;
                            break;
                        }
                        if (GetFileAttributesW(filePath.c_str()) == INVALID_FILE_ATTRIBUTES && i >= 3) {
                            // Task consumed the file; re-check drift once more.
                            newDrift = (hostUtcMs + (int64_t)(GetTickCount64() - writeTick)) - CurrentGuestUtcMs();
                            if (newDrift < 0) newDrift = -newDrift;
                            synced = (newDrift <= 2000);
                            break;
                        }
                    }
                    if (synced) {
                        EnqueueMessage("{\"type\":\"clock-synced\",\"ok\":true,\"driftMs\":" + std::to_string(driftMs) +
                                       ",\"applied\":true,\"error\":\"\"}");
                        return;
                    }
                    EnqueueMessage("{\"type\":\"clock-synced\",\"ok\":false,\"driftMs\":" + std::to_string(driftMs) +
                                   ",\"applied\":false,\"error\":\"VAGClockSync task did not update system time\"}");
                    return;
                }
                EnqueueMessage("{\"type\":\"clock-synced\",\"ok\":false,\"driftMs\":" + std::to_string(driftMs) +
                               ",\"applied\":false,\"error\":\"VAGClockSync task unavailable; reinstall Guest Tools\"}");
                return;
            }
        }
    }

    EnqueueMessage("{\"type\":\"clock-synced\",\"ok\":false,\"driftMs\":" + std::to_string(driftMs) +
                   ",\"applied\":false,\"error\":" + JsonEscape("SetSystemTime error " + std::to_string(err)) + "}");
}

void HandleSetDpi(int dpi) {
    if (dpi != 96 && dpi != 120 && dpi != 144 && dpi != 192) {
        EnqueueMessage("{\"type\":\"dpi-updated\",\"ok\":false,\"dpi\":" + std::to_string(ReadGuestDpi()) +
                       ",\"activeDpi\":" + std::to_string(ReadActiveSessionDpi()) +
                       ",\"signOutRequired\":false,\"error\":\"Unsupported DPI value (expected 96, 120, 144, or 192)\"}");
        return;
    }
    HKEY hk = nullptr;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, nullptr, 0,
                              KEY_SET_VALUE, nullptr, &hk, nullptr);
    if (rc != ERROR_SUCCESS) {
        EnqueueMessage("{\"type\":\"dpi-updated\",\"ok\":false,\"dpi\":" + std::to_string(ReadGuestDpi()) +
                       ",\"activeDpi\":" + std::to_string(ReadActiveSessionDpi()) +
                       ",\"signOutRequired\":false,\"error\":" + JsonEscape("RegCreateKeyExW error " + std::to_string(rc)) + "}");
        return;
    }
    DWORD dwDpi = (DWORD)dpi;
    DWORD dwWin8 = (dpi != 96) ? 1u : 0u;
    LONG w1 = RegSetValueExW(hk, L"LogPixels", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&dwDpi), sizeof(dwDpi));
    RegSetValueExW(hk, L"Win8DpiScaling", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&dwWin8), sizeof(dwWin8));
    RegCloseKey(hk);
    if (w1 != ERROR_SUCCESS) {
        EnqueueMessage("{\"type\":\"dpi-updated\",\"ok\":false,\"dpi\":" + std::to_string(ReadGuestDpi()) +
                       ",\"activeDpi\":" + std::to_string(ReadActiveSessionDpi()) +
                       ",\"signOutRequired\":false,\"error\":" + JsonEscape("RegSetValueExW LogPixels error " + std::to_string(w1)) + "}");
        return;
    }
    HKEY hkMetrics = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop\\WindowMetrics", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &hkMetrics, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(hkMetrics, L"AppliedDPI", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&dwDpi), sizeof(dwDpi));
        RegCloseKey(hkMetrics);
    }
    int activeDpi = ReadActiveSessionDpi();
    bool needsSignOut = (activeDpi != dpi);
    EnqueueMessage("{\"type\":\"dpi-updated\",\"ok\":true,\"dpi\":" + std::to_string(dpi) +
                   ",\"activeDpi\":" + std::to_string(activeDpi) +
                   ",\"signOutRequired\":" + std::string(needsSignOut ? "true" : "false") + ",\"error\":\"\"}");
    bool changed = false;
    std::string st = BuildStatusJson(changed);
    if (changed) EnqueueMessage(st);
}

void HandleLogoffWorker() {
    Sleep(120);
    ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_RECONFIG);
}

bool WriteRegistryDword(HKEY root, const wchar_t* subKey, const wchar_t* valueName, DWORD value, REGSAM extraSam = 0) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE | extraSam, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = RegSetValueExW(hk, valueName, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(hk);
    return rc == ERROR_SUCCESS;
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
        // Fallback direct write if replace fails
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

bool AddDerOrPemCertToStore(HCERTSTORE hStore, const std::vector<uint8_t>& raw) {
    if (raw.empty()) return false;
    if (CertAddEncodedCertificateToStore(hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                         raw.data(), (DWORD)raw.size(),
                                         CERT_STORE_ADD_REPLACE_EXISTING, nullptr)) {
        return true;
    }
    // Fallback: PEM/Base64-encoded certificate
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

void ImportRootCertsFromDirectory(const std::wstring& certsDir, int& outImported, int& outFailed, std::string& outError) {
    outImported = 0;
    outFailed = 0;
    DWORD attrs = GetFileAttributesW(certsDir.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        return;
    }

    // Open Local Machine ROOT store directly (zero interactive confirmation dialogs, machine-wide trust).
    HCERTSTORE hRoot = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                     CERT_SYSTEM_STORE_LOCAL_MACHINE, L"ROOT");
    if (!hRoot) {
        hRoot = CertOpenSystemStoreW(0, L"ROOT");
    }
    if (!hRoot) {
        outError = "Failed to open ROOT certificate store (error " + std::to_string(GetLastError()) + ")";
        return;
    }

    // 1) Serialized store roots.sst if present
    std::wstring sstPath = certsDir + L"\\roots.sst";
    if (GetFileAttributesW(sstPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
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

    // 2) Individual *.cer / *.crt DER (or PEM) certificates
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
}

bool ApplyTlsRegistryLocalMachineDirect() {
    bool is64 = Is64BitWindows();
    REGSAM view64 = is64 ? KEY_WOW64_64KEY : 0;
    bool ok = true;
    ok &= WriteRegistryDword(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.1\\Client",
        L"DisabledByDefault", 0, view64);
    ok &= WriteRegistryDword(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.1\\Client",
        L"Enabled", 1, view64);
    ok &= WriteRegistryDword(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.2\\Client",
        L"DisabledByDefault", 0, view64);
    ok &= WriteRegistryDword(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\SecurityProviders\\SCHANNEL\\Protocols\\TLS 1.2\\Client",
        L"Enabled", 1, view64);
    ok &= WriteRegistryDword(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\WinHttp",
        L"DefaultSecureProtocols", 0x00000A80u, view64);
    ok &= WriteRegistryDword(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
        L"SecureProtocols", 0x00000A80u, view64);
    if (is64) {
        WriteRegistryDword(HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\WinHttp",
            L"DefaultSecureProtocols", 0x00000A80u, KEY_WOW64_32KEY);
        WriteRegistryDword(HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
            L"SecureProtocols", 0x00000A80u, KEY_WOW64_32KEY);
    }
    WriteRegistryDword(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
        L"SecureProtocols", 0x00000A80u);
    return ok;
}

std::wstring GetExeDirectory() {
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) return L"";
    std::wstring s(exePath);
    size_t sl = s.rfind(L'\\');
    return (sl == std::wstring::npos) ? L"" : s.substr(0, sl);
}

bool ApplyTlsFixElevated() {
    std::wstring dataDir = GetProgramDataVagDir();
    SHCreateDirectoryExW(nullptr, dataDir.c_str(), nullptr);
    std::wstring resultPath = dataDir + L"\\tls_fix.result";
    std::wstring donePath = dataDir + L"\\tls_fix.done";

    WindowsNTVersion nt = GetWindowsNTVersion();
    if (nt.major >= 10) {
        std::string certVer = ReadRootCertBundleVersion();
        std::string json = "{\"ok\":true,\"skipped\":true,\"tls12Enabled\":true,\"tls12RegistryEnabled\":true"
                           ",\"kb3140245Present\":false,\"kb4019276Present\":false"
                           ",\"certsImported\":0,\"certsFailed\":0"
                           ",\"rootCertBundleVersion\":" + JsonEscape(certVer) +
                           ",\"rebootRequired\":false,\"error\":\"\"}\n";
        WriteUtf8FileAtomic(resultPath, json);
        WriteUtf8FileAtomic(donePath, "OK\r\n");
        return true;
    }

    bool ok = true;
    bool rebootRequired = IsTlsRebootPending();
    std::string errMsg;

    if (nt.major == 6 && (nt.minor == 0 || nt.minor == 1)) {
        bool wasEnabled = IsTls12Enabled();
        if (!ApplyTlsRegistryLocalMachineDirect()) {
            ok = false;
            errMsg = "Failed to write Schannel/WinHTTP TLS 1.2 registry keys";
        } else if (!wasEnabled) {
            SetTlsRebootPendingVolatile();
            rebootRequired = true;
        }
    }

    int certsImported = 0;
    int certsFailed = 0;
    std::wstring exeDir = GetExeDirectory();
    if (!exeDir.empty()) {
        std::wstring certsDir = exeDir + L"\\certs";
        std::string certErr;
        ImportRootCertsFromDirectory(certsDir, certsImported, certsFailed, certErr);
        if (!certErr.empty()) {
            if (!errMsg.empty()) errMsg += "; ";
            errMsg += certErr;
            ok = false;
        }
        std::wstring bundleVerSrc = certsDir + L"\\BUNDLE_VERSION.txt";
        if (certsImported > 0 && GetFileAttributesW(bundleVerSrc.c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::string rawVer = ReadSmallUtf8File(bundleVerSrc, 512);
            std::string trimmed = TrimAsciiWhitespace(rawVer);
            if (!trimmed.empty()) {
                WriteUtf8FileAtomic(dataDir + L"\\root_certs.version", trimmed + "\n");
            }
        }
    }

    bool nowEnabled = IsTls12Enabled();
    if (nt.major == 6 && (nt.minor == 0 || nt.minor == 1) && !nowEnabled) {
        ok = false;
        if (errMsg.empty()) errMsg = "TLS 1.2 registry keys were not enabled";
    }
    if (IsTlsRebootPending()) rebootRequired = true;

    bool kb7 = IsKB3140245Present(true);
    bool kbVista = IsKB4019276Present(false);
    std::string certBundleVer = ReadRootCertBundleVersion();

    std::string json = "{\"ok\":" + std::string(ok ? "true" : "false") +
                       ",\"skipped\":false" +
                       ",\"tls12Enabled\":" + std::string(nowEnabled ? "true" : "false") +
                       ",\"tls12RegistryEnabled\":" + std::string(nowEnabled ? "true" : "false") +
                       ",\"kb3140245Present\":" + std::string(kb7 ? "true" : "false") +
                       ",\"kb4019276Present\":" + std::string(kbVista ? "true" : "false") +
                       ",\"certsImported\":" + std::to_string(certsImported) +
                       ",\"certsFailed\":" + std::to_string(certsFailed) +
                       ",\"rootCertBundleVersion\":" + JsonEscape(certBundleVer) +
                       ",\"rebootRequired\":" + std::string(rebootRequired ? "true" : "false") +
                       ",\"error\":" + JsonEscape(errMsg) + "}\n";
    WriteUtf8FileAtomic(resultPath, json);
    WriteUtf8FileAtomic(donePath, ok ? "OK\r\n" : "FAIL\r\n");
    return ok;
}

void HandleApplyTlsFixWorker() {
    WindowsNTVersion nt = GetWindowsNTVersion();
    if (nt.major >= 10) {
        std::string certVer = ReadRootCertBundleVersion();
        EnqueueMessage("{\"type\":\"tls-fix-result\",\"ok\":true,\"skipped\":true"
                       ",\"tls12Enabled\":true,\"tls12RegistryEnabled\":true"
                       ",\"kb3140245Present\":false,\"kb4019276Present\":false"
                       ",\"certsImported\":0"
                       ",\"rootCertBundleVersion\":" + JsonEscape(certVer) +
                       ",\"rebootRequired\":false,\"error\":\"\"}");
        return;
    }

    bool wasEnabled = IsTls12Enabled();
    if (nt.major == 6 && (nt.minor == 0 || nt.minor == 1)) {
        // Always update HKCU Internet Settings for the active interactive user.
        WriteRegistryDword(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
            L"SecureProtocols", 0x00000A80u);
    }

    std::wstring dir = GetProgramDataVagDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    std::wstring resultPath = dir + L"\\tls_fix.result";
    std::wstring donePath = dir + L"\\tls_fix.done";
    DeleteFileW(resultPath.c_str());
    DeleteFileW(donePath.c_str());

    bool ok = false;
    bool skipped = false;
    bool nowEnabled = IsTls12Enabled();
    bool kb7 = IsKB3140245Present(true);
    bool kbVista = IsKB4019276Present(false);
    int64_t certsImported = 0;
    std::string certBundleVer = ReadRootCertBundleVersion();
    bool rebootRequired = IsTlsRebootPending();
    std::string errMsg;

    auto parseResultFile = [&]() -> bool {
        std::string raw = ReadSmallUtf8File(resultPath, 65536);
        if (raw.empty()) return false;
        JsonValue rv;
        JsonParser jp(raw);
        if (!jp.Parse(rv) || rv.type != JsonValue::JObject) return false;
        ok = rv.Bool("ok", false);
        skipped = rv.Bool("skipped", false);
        nowEnabled = rv.Bool("tls12Enabled", IsTls12Enabled());
        kb7 = rv.Bool("kb3140245Present", kb7);
        kbVista = rv.Bool("kb4019276Present", kbVista);
        certsImported = rv.Int("certsImported", 0);
        certBundleVer = rv.Str("rootCertBundleVersion", ReadRootCertBundleVersion());
        rebootRequired = rv.Bool("rebootRequired", IsTlsRebootPending());
        errMsg = rv.Str("error", "");
        return true;
    };

    DWORD taskRc = 1;
    if (RunHiddenProcessAndWait(L"schtasks.exe /Run /TN \"VAGApplyTLSFix\"", 5000, &taskRc) && taskRc == 0) {
        bool sawResult = false;
        bool sawDone = false;
        for (int i = 0; i < 125; ++i) {
            Sleep(200);
            if (GetFileAttributesW(resultPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                sawResult = true;
                break;
            }
            if (GetFileAttributesW(donePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                sawDone = true;
                // Wait briefly in case native --apply-tls-fix wrote resultPath right before donePath
                Sleep(100);
                if (GetFileAttributesW(resultPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    sawResult = true;
                }
                break;
            }
        }
        if (sawResult && parseResultFile()) {
            // Parsed full native result
        } else if (sawDone) {
            // Fallback for legacy VAGApplyTLSFix task pointing to InstallTLSFix.bat
            nowEnabled = IsTls12Enabled();
            ok = nowEnabled;
            QueryTlsKbStatus(true, kb7, kbVista);
            certBundleVer = ReadRootCertBundleVersion();
            rebootRequired = IsTlsRebootPending() || (ok && !wasEnabled);
            if (!ok) errMsg = "VAGApplyTLSFix task completed but TLS 1.2 registry keys were not enabled";
        } else {
            nowEnabled = IsTls12Enabled();
            ok = false;
            errMsg = "VAGApplyTLSFix task timed out before reporting status";
        }
    } else if (ApplyTlsFixElevated()) {
        if (!parseResultFile()) {
            ok = IsTls12Enabled();
            nowEnabled = ok;
            QueryTlsKbStatus(true, kb7, kbVista);
            certBundleVer = ReadRootCertBundleVersion();
            rebootRequired = IsTlsRebootPending() || (ok && !wasEnabled);
        }
    } else {
        nowEnabled = IsTls12Enabled();
        ok = false;
        errMsg = "Administrator privileges or VAGApplyTLSFix task required; reinstall Guest Tools or run Setup.exe";
    }

    EnqueueMessage("{\"type\":\"tls-fix-result\",\"ok\":" + std::string(ok ? "true" : "false") +
                   ",\"skipped\":" + std::string(skipped ? "true" : "false") +
                   ",\"tls12Enabled\":" + std::string(nowEnabled ? "true" : "false") +
                   ",\"tls12RegistryEnabled\":" + std::string(nowEnabled ? "true" : "false") +
                   ",\"kb3140245Present\":" + std::string(kb7 ? "true" : "false") +
                   ",\"kb4019276Present\":" + std::string(kbVista ? "true" : "false") +
                   ",\"certsImported\":" + std::to_string(certsImported) +
                   ",\"rootCertBundleVersion\":" + JsonEscape(certBundleVer) +
                   ",\"rebootRequired\":" + std::string(rebootRequired ? "true" : "false") +
                   ",\"error\":" + JsonEscape(errMsg) + "}");
    bool changed = false;
    std::string st = BuildStatusJson(changed, true);
    if (changed) EnqueueMessage(st);
}

// ---------------- Desktop Drop Helpers (U10 / U24) ----------------

std::wstring GetDesktopDir() {
    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, SHGFP_TYPE_CURRENT, path))) {
        return std::wstring(path);
    }
    wchar_t prof[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH) > 0) {
        return std::wstring(prof) + L"\\Desktop";
    }
    return L"C:\\";
}

bool IsReservedDosName(const std::wstring& name) {
    size_t dot = name.find(L'.');
    std::wstring base = (dot == std::wstring::npos) ? name : name.substr(0, dot);
    std::wstring up;
    up.reserve(base.size());
    for (wchar_t ch : base) up.push_back((wchar_t)towupper(ch));
    if (up == L"CON" || up == L"PRN" || up == L"AUX" || up == L"NUL") return true;
    if (up.size() == 4 && (up.compare(0, 3, L"COM") == 0 || up.compare(0, 3, L"LPT") == 0) &&
        up[3] >= L'1' && up[3] <= L'9') {
        return true;
    }
    return false;
}

std::wstring SanitizeWindowsComponent(const std::wstring& raw) {
    std::wstring out;
    out.reserve(raw.size());
    for (wchar_t ch : raw) {
        if (ch < 0x20) continue;
        switch (ch) {
            case L'?':  out.push_back(0xFF1F); break;
            case L':':  out.push_back(0xFF1A); break;
            case L'*':  out.push_back(0xFF0A); break;
            case L'"':  out.push_back(0xFF02); break;
            case L'<':  out.push_back(0xFF1C); break;
            case L'>':  out.push_back(0xFF1E); break;
            case L'|':  out.push_back(0xFF5C); break;
            case L'\\': out.push_back(0xFF3C); break;
            default:    out.push_back(ch); break;
        }
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) {
        out.pop_back();
    }
    if (out.empty() || out == L"." || out == L"..") return L"";
    if (IsReservedDosName(out)) out.insert(out.begin(), L'_');
    return out;
}

bool SplitSafeRelativePath(const std::string& relUtf8, std::vector<std::wstring>& parts) {
    parts.clear();
    if (relUtf8.empty() || relUtf8[0] == '/') return false;
    std::string cur;
    auto flushPart = [&]() -> bool {
        if (cur.empty()) return true;
        if (cur == "." || cur == "..") return false;
        std::wstring w = Utf8ToWide(cur);
        if (w.empty()) return false;
        std::wstring safe = SanitizeWindowsComponent(w);
        if (safe.empty()) return false;
        parts.push_back(std::move(safe));
        cur.clear();
        return true;
    };
    for (char c : relUtf8) {
        if (c == '/') {
            if (!flushPart()) return false;
        } else {
            cur.push_back(c);
        }
    }
    if (!flushPart()) return false;
    return !parts.empty();
}

void DeletePathRecursively(const std::wstring& path) {
    if (path.empty()) return;
    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if (attrs & FILE_ATTRIBUTE_READONLY) {
        SetFileAttributesW(path.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        WIN32_FIND_DATAW fd = {};
        HANDLE hFind = FindFirstFileW((path + L"\\*").c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                DeletePathRecursively(path + L"\\" + fd.cFileName);
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
        RemoveDirectoryW(path.c_str());
    } else {
        DeleteFileW(path.c_str());
    }
}

void EmitDropProgress(const std::string& dropId, uint64_t bytesTransferred, uint64_t totalBytes, const std::string& currentName) {
    EnqueueProgressMessage("{\"type\":\"drop-progress\",\"id\":" + JsonEscape(dropId) +
                           ",\"bytes\":" + std::to_string(bytesTransferred) +
                           ",\"total\":" + std::to_string(totalBytes) +
                           ",\"name\":" + JsonEscape(currentName) + "}");
}

bool IsDropIdMarkedCancelled(const std::string& dropId) {
    std::lock_guard<std::mutex> lock(g_activeDropsMutex);
    return std::find(g_cancelledDropIds.begin(), g_cancelledDropIds.end(), dropId) != g_cancelledDropIds.end();
}

std::wstring UniqueChildName(const std::wstring& parentDir, const std::wstring& name, bool isDir) {
    std::wstring candidate = parentDir + L"\\" + name;
    if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) return name;
    std::wstring stem = name, ext;
    if (!isDir) {
        size_t dot = name.rfind(L'.');
        if (dot != std::wstring::npos && dot > 0) {
            stem = name.substr(0, dot);
            ext = name.substr(dot);
        }
    }
    for (int i = 2; i <= 9999; ++i) {
        std::wstring alt = stem + L" (" + std::to_wstring(i) + L")" + ext;
        std::wstring full = parentDir + L"\\" + alt;
        if (GetFileAttributesW(full.c_str()) == INVALID_FILE_ATTRIBUTES) return alt;
    }
    return name;
}

void EnsureDirectories(const std::wstring& dirPath) {
    if (dirPath.empty()) return;
    SHCreateDirectoryExW(nullptr, dirPath.c_str(), nullptr);
}

std::wstring ResolveDesktopTarget(const std::wstring& desktop, const std::vector<std::wstring>& parts,
                                  bool leafIsDir, std::map<std::wstring, std::wstring>& topMap,
                                  std::vector<std::wstring>* outCreatedTopPaths = nullptr) {
    auto it = topMap.find(parts[0]);
    if (it == topMap.end()) {
        bool topIsDir = (parts.size() > 1) || leafIsDir;
        std::wstring resolved = UniqueChildName(desktop, parts[0], topIsDir);
        it = topMap.emplace(parts[0], resolved).first;
        if (outCreatedTopPaths) {
            outCreatedTopPaths->push_back(desktop + L"\\" + resolved);
        }
    }
    std::wstring full = desktop + L"\\" + it->second;
    for (size_t i = 1; i < parts.size(); ++i) {
        full += L"\\" + parts[i];
    }
    return full;
}

std::string UrlPathEncodeUtf8(const std::string& rel) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : rel) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '/') {
            out.push_back((char)c);
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

struct DropManifestItem {
    std::string rel;
    bool isDir = false;
    uint64_t size = 0;
};

struct DropProgressTracker {
    std::string dropId;
    uint64_t totalBytes = 0;
    uint64_t bytesTransferred = 0;
    uint64_t lastReportBytes = 0;
    ULONGLONG lastReportTick = 0;
    std::string currentName;

    void MaybeEmit(bool force = false) {
        ULONGLONG now = GetTickCount64();
        if (force ||
            (bytesTransferred - lastReportBytes) >= 262144ULL ||
            (now - lastReportTick) >= 150ULL) {
            lastReportBytes = bytesTransferred;
            lastReportTick = now;
            EmitDropProgress(dropId, bytesTransferred, totalBytes, currentName);
        }
    }
};

bool DownloadHttpFileToDisk(HINTERNET hConnect, const std::wstring& basePath, const std::string& relUtf8,
                            const std::wstring& destPath, std::atomic<bool>& cancelFlag,
                            DropProgressTracker& progress, bool& outCancelled, std::string& errOut) {
    if (cancelFlag.load()) {
        outCancelled = true;
        errOut = "Cancelled";
        return false;
    }
    std::string encodedRel = UrlPathEncodeUtf8(relUtf8);
    std::wstring fullObjectPath = basePath;
    if (!fullObjectPath.empty() && fullObjectPath.back() != L'/') fullObjectPath.push_back(L'/');
    fullObjectPath += Utf8ToWide(encodedRel);

    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", fullObjectPath.c_str(),
                                        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!hReq) {
        errOut = "WinHttpOpenRequest failed (" + std::to_string(GetLastError()) + ")";
        return false;
    }
    BOOL sent = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hReq, nullptr);
    if (!sent) {
        if (cancelFlag.load()) {
            outCancelled = true;
            errOut = "Cancelled";
        } else {
            errOut = "WinHttpSendRequest/ReceiveResponse failed (" + std::to_string(GetLastError()) + ")";
        }
        WinHttpCloseHandle(hReq);
        return false;
    }
    DWORD status = 0, statusSize = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        if (cancelFlag.load()) {
            outCancelled = true;
            errOut = "Cancelled";
        } else {
            errOut = "HTTP " + std::to_string(status);
        }
        WinHttpCloseHandle(hReq);
        return false;
    }

    size_t slash = destPath.rfind(L'\\');
    if (slash != std::wstring::npos) EnsureDirectories(destPath.substr(0, slash));
    HANDLE hFile = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        errOut = "CreateFileW failed (" + std::to_string(GetLastError()) + ")";
        WinHttpCloseHandle(hReq);
        return false;
    }

    std::vector<uint8_t> buf(65536);
    bool ok = true;
    while (true) {
        if (cancelFlag.load()) {
            outCancelled = true;
            errOut = "Cancelled";
            ok = false;
            break;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) {
            if (cancelFlag.load()) { outCancelled = true; errOut = "Cancelled"; }
            else errOut = "WinHttpQueryDataAvailable failed";
            ok = false;
            break;
        }
        if (avail == 0) break;
        DWORD toRead = (DWORD)std::min<size_t>((size_t)avail, buf.size());
        DWORD readBytes = 0;
        if (!WinHttpReadData(hReq, buf.data(), toRead, &readBytes)) {
            if (cancelFlag.load()) { outCancelled = true; errOut = "Cancelled"; }
            else errOut = "WinHttpReadData failed";
            ok = false;
            break;
        }
        if (readBytes == 0) break;
        if (cancelFlag.load()) {
            outCancelled = true;
            errOut = "Cancelled";
            ok = false;
            break;
        }
        DWORD written = 0;
        if (!WriteFile(hFile, buf.data(), readBytes, &written, nullptr) || written != readBytes) {
            errOut = "WriteFile failed";
            ok = false;
            break;
        }
        progress.bytesTransferred += written;
        progress.MaybeEmit(false);
    }
    CloseHandle(hFile);
    WinHttpCloseHandle(hReq);
    if (!ok) DeleteFileW(destPath.c_str());
    return ok;
}

void HandleDropFilesWorker(std::string dropId, std::string baseUrlUtf8, std::vector<DropManifestItem> items) {
    auto state = std::make_shared<ActiveWebDavDrop>();
    {
        std::lock_guard<std::mutex> lock(g_activeDropsMutex);
        if (std::find(g_cancelledDropIds.begin(), g_cancelledDropIds.end(), dropId) != g_cancelledDropIds.end()) {
            state->cancelled.store(true);
        }
        g_activeWebDavDrops[dropId] = state;
    }

    uint64_t totalBytes = 0;
    for (const auto& entry : items) {
        if (!entry.isDir) totalBytes += entry.size;
    }
    DropProgressTracker progress;
    progress.dropId = dropId;
    progress.totalBytes = totalBytes;
    progress.lastReportTick = GetTickCount64();

    std::wstring baseUrlW = Utf8ToWide(baseUrlUtf8);
    URL_COMPONENTSW uc = {};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[1024] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1024;
    bool ok = true;
    bool cancelled = state->cancelled.load();
    std::string err;
    std::vector<std::string> savedNames;
    std::wstring desktop = GetDesktopDir();
    std::vector<std::wstring> createdTopPaths;

    if (cancelled) {
        ok = false;
        err = "Cancelled";
    } else if (!WinHttpCrackUrl(baseUrlW.c_str(), (DWORD)baseUrlW.size(), 0, &uc) || !host[0]) {
        ok = false;
        err = "Invalid drop baseUrl";
    } else {
        HINTERNET hSession = WinHttpOpen(L"VAGGuestAgent/1.4", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        HINTERNET hConnect = hSession ? WinHttpConnect(hSession, host, uc.nPort, 0) : nullptr;
        if (!hSession || !hConnect) {
            ok = false;
            err = "WinHttpConnect failed";
        } else {
            std::map<std::wstring, std::wstring> topMap;
            for (const auto& entry : items) {
                if (state->cancelled.load()) {
                    cancelled = true;
                    ok = false;
                    err = "Cancelled";
                    break;
                }
                std::vector<std::wstring> parts;
                if (!SplitSafeRelativePath(entry.rel, parts)) {
                    ok = false;
                    err = "Unsafe relative path: " + entry.rel;
                    break;
                }
                std::wstring destPath = ResolveDesktopTarget(desktop, parts, entry.isDir, topMap, &createdTopPaths);
                progress.currentName = WideToUtf8(parts.back());
                if (entry.isDir) {
                    EnsureDirectories(destPath);
                } else {
                    if (!DownloadHttpFileToDisk(hConnect, path, entry.rel, destPath, state->cancelled, progress, cancelled, err)) {
                        ok = false;
                        break;
                    }
                }
            }
            if (cancelled) {
                for (const auto& created : createdTopPaths) {
                    DeletePathRecursively(created);
                }
                savedNames.clear();
            } else if (ok) {
                progress.MaybeEmit(true);
                for (const auto& kv : topMap) savedNames.push_back(WideToUtf8(kv.second));
            }
            SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, desktop.c_str(), nullptr);
        }
        if (hConnect) WinHttpCloseHandle(hConnect);
        if (hSession) WinHttpCloseHandle(hSession);
    }

    {
        std::lock_guard<std::mutex> lock(g_activeDropsMutex);
        auto it = g_activeWebDavDrops.find(dropId);
        if (it != g_activeWebDavDrops.end() && it->second == state) {
            g_activeWebDavDrops.erase(it);
        }
    }

    std::string reply = "{\"type\":\"drop-result\",\"id\":" + JsonEscape(dropId) +
                        ",\"ok\":" + (ok ? "true" : "false") +
                        ",\"cancelled\":" + (cancelled ? "true" : "false") + ",\"saved\":[";
    for (size_t i = 0; i < savedNames.size(); ++i) {
        if (i) reply.push_back(',');
        reply += JsonEscape(savedNames[i]);
    }
    reply += "],\"error\":" + JsonEscape(err) + "}";
    EnqueueMessage(reply);
}

void HandleInlineDropMessage(const std::string& type, const JsonValue& msg) {
    std::lock_guard<std::mutex> lock(g_inlineDropMutex);
    std::string dropId = msg.Str("id");
    if (type == "drop-inline-begin") {
        if (g_inlineDrop.file != INVALID_HANDLE_VALUE) {
            CloseHandle(g_inlineDrop.file);
            g_inlineDrop.file = INVALID_HANDLE_VALUE;
        }
        g_inlineDrop = {};
        if (IsDropIdMarkedCancelled(dropId)) {
            EnqueueMessage("{\"type\":\"drop-result\",\"id\":" + JsonEscape(dropId) +
                           ",\"ok\":false,\"cancelled\":true,\"saved\":[],\"error\":\"Cancelled\"}");
            return;
        }
        std::vector<std::wstring> parts;
        if (!SplitSafeRelativePath(msg.Str("rel"), parts)) {
            EnqueueMessage("{\"type\":\"drop-result\",\"id\":" + JsonEscape(dropId) + ",\"ok\":false,\"cancelled\":false,\"saved\":[],\"error\":\"Unsafe path\"}");
            return;
        }
        std::wstring desktop = GetDesktopDir();
        std::map<std::wstring, std::wstring> topMap;
        std::vector<std::wstring> createdTop;
        std::wstring destPath = ResolveDesktopTarget(desktop, parts, false, topMap, &createdTop);
        size_t slash = destPath.rfind(L'\\');
        if (slash != std::wstring::npos) EnsureDirectories(destPath.substr(0, slash));
        HANDLE hFile = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile == INVALID_HANDLE_VALUE) {
            if (!createdTop.empty()) DeletePathRecursively(createdTop[0]);
            EnqueueMessage("{\"type\":\"drop-result\",\"id\":" + JsonEscape(dropId) + ",\"ok\":false,\"cancelled\":false,\"saved\":[],\"error\":\"CreateFileW failed\"}");
            return;
        }
        g_inlineDrop.dropId = dropId;
        g_inlineDrop.destDir = desktop;
        g_inlineDrop.topLevelPath = createdTop.empty() ? destPath : createdTop[0];
        g_inlineDrop.targetPath = destPath;
        g_inlineDrop.displayName = WideToUtf8(parts.back());
        int64_t sz = msg.Int("size", 0);
        g_inlineDrop.totalBytes = sz > 0 ? (uint64_t)sz : 0ULL;
        g_inlineDrop.bytesWritten = 0;
        g_inlineDrop.lastReportBytes = 0;
        g_inlineDrop.lastReportTick = GetTickCount64();
        g_inlineDrop.file = hFile;
        g_inlineDrop.active = true;
    } else if (type == "drop-inline-chunk") {
        if (!g_inlineDrop.active || g_inlineDrop.dropId != dropId || g_inlineDrop.file == INVALID_HANDLE_VALUE) return;
        std::vector<uint8_t> raw;
        if (!Base64Decode(msg.Str("data"), raw)) {
            CloseHandle(g_inlineDrop.file);
            g_inlineDrop.file = INVALID_HANDLE_VALUE;
            g_inlineDrop.active = false;
            DeletePathRecursively(g_inlineDrop.topLevelPath);
            EnqueueMessage("{\"type\":\"drop-result\",\"id\":" + JsonEscape(dropId) + ",\"ok\":false,\"cancelled\":false,\"saved\":[],\"error\":\"Invalid base64 chunk\"}");
            return;
        }
        if (!raw.empty()) {
            DWORD written = 0;
            if (!WriteFile(g_inlineDrop.file, raw.data(), (DWORD)raw.size(), &written, nullptr) || written != raw.size()) {
                CloseHandle(g_inlineDrop.file);
                g_inlineDrop.file = INVALID_HANDLE_VALUE;
                g_inlineDrop.active = false;
                DeletePathRecursively(g_inlineDrop.topLevelPath);
                EnqueueMessage("{\"type\":\"drop-result\",\"id\":" + JsonEscape(dropId) + ",\"ok\":false,\"cancelled\":false,\"saved\":[],\"error\":\"WriteFile failed\"}");
                return;
            }
            g_inlineDrop.bytesWritten += written;
            ULONGLONG now = GetTickCount64();
            if ((g_inlineDrop.bytesWritten - g_inlineDrop.lastReportBytes) >= 262144ULL ||
                (now - g_inlineDrop.lastReportTick) >= 150ULL) {
                g_inlineDrop.lastReportBytes = g_inlineDrop.bytesWritten;
                g_inlineDrop.lastReportTick = now;
                EmitDropProgress(dropId, g_inlineDrop.bytesWritten, g_inlineDrop.totalBytes, g_inlineDrop.displayName);
            }
        }
    } else if (type == "drop-inline-end") {
        if (!g_inlineDrop.active || g_inlineDrop.dropId != dropId) return;
        if (g_inlineDrop.file != INVALID_HANDLE_VALUE) {
            CloseHandle(g_inlineDrop.file);
            g_inlineDrop.file = INVALID_HANDLE_VALUE;
        }
        g_inlineDrop.active = false;
        EmitDropProgress(dropId, g_inlineDrop.bytesWritten,
                         g_inlineDrop.totalBytes > 0 ? g_inlineDrop.totalBytes : g_inlineDrop.bytesWritten,
                         g_inlineDrop.displayName);
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, g_inlineDrop.destDir.c_str(), nullptr);
        std::wstring fileName = PathFindFileNameW(g_inlineDrop.targetPath.c_str());
        EnqueueMessage("{\"type\":\"drop-result\",\"id\":" + JsonEscape(dropId) + ",\"ok\":true,\"cancelled\":false,\"saved\":[" +
                       JsonEscape(WideToUtf8(fileName)) + "],\"error\":\"\"}");
    }
}

void HandleDropCancel(const std::string& dropId) {
    if (!dropId.empty()) {
        std::lock_guard<std::mutex> lock(g_activeDropsMutex);
        if (g_cancelledDropIds.size() >= 32) g_cancelledDropIds.pop_front();
        g_cancelledDropIds.push_back(dropId);
        auto it = g_activeWebDavDrops.find(dropId);
        if (it != g_activeWebDavDrops.end() && it->second) {
            it->second->cancelled.store(true);
        }
    }
    std::lock_guard<std::mutex> lock(g_inlineDropMutex);
    if (g_inlineDrop.active && (dropId.empty() || g_inlineDrop.dropId == dropId)) {
        std::string cancelledId = g_inlineDrop.dropId;
        std::wstring topPath = g_inlineDrop.topLevelPath;
        std::wstring destDir = g_inlineDrop.destDir;
        if (g_inlineDrop.file != INVALID_HANDLE_VALUE) {
            CloseHandle(g_inlineDrop.file);
            g_inlineDrop.file = INVALID_HANDLE_VALUE;
        }
        g_inlineDrop.active = false;
        DeletePathRecursively(topPath);
        if (!destDir.empty()) {
            SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, destDir.c_str(), nullptr);
        }
        EnqueueMessage("{\"type\":\"drop-result\",\"id\":" + JsonEscape(cancelledId) +
                       ",\"ok\":false,\"cancelled\":true,\"saved\":[],\"error\":\"Cancelled\"}");
    }
}

// ---------------- Host JSON message dispatch ----------------

void DispatchIncomingLine(const std::string& line) {
    if (line.empty()) return;
    JsonValue msg;
    JsonParser parser(line);
    if (!parser.Parse(msg) || msg.type != JsonValue::JObject) return;
    std::string type = msg.Str("type");
    if (type.empty()) type = msg.Str("cmd");
    if (type == "ping") {
        EnqueueMessage("{\"type\":\"pong\",\"seq\":" + std::to_string(msg.Int("seq", 0)) + "}");
    } else if (type == "query-status") {
        g_lastStatusSignature.clear();
        bool ch = false;
        EnqueueMessage(BuildStatusJson(ch, true));
    } else if (type == "shutdown") {
        EnqueueMessage("{\"type\":\"shutdown-ack\",\"ok\":true}");
        std::thread([]() { Sleep(100); ExecuteGuestShutdown(); }).detach();
    } else if (type == "restart") {
        std::thread(HandleRestartWorker).detach();
    } else if (type == "clipboard-text") {
        std::string text = msg.Str("text");
        if (text.size() <= kMaxClipTextBytes && g_hwnd) {
            auto* payload = new ClipboardApplyPayload();
            payload->isImage = false;
            payload->text = Utf8ToWide(text);
            PostMessageW(g_hwnd, WM_APP_APPLY_CLIPBOARD, 0, reinterpret_cast<LPARAM>(payload));
        }
    } else if (type == "clipboard-image") {
        std::string b64 = msg.Str("data");
        std::vector<uint8_t> raw;
        if (!b64.empty() && b64.size() <= (kMaxClipImageBytes * 4 / 3 + 16) &&
            Base64Decode(b64, raw) && raw.size() > 8 && raw.size() <= kMaxClipImageBytes && g_hwnd) {
            auto* payload = new ClipboardApplyPayload();
            payload->isImage = true;
            payload->pngData = std::move(raw);
            PostMessageW(g_hwnd, WM_APP_APPLY_CLIPBOARD, 0, reinterpret_cast<LPARAM>(payload));
        }
    } else if (type == "mount-shares") {
        std::string url = msg.Str("url");
        bool enabled = msg.Bool("enabled", false);
        std::thread(HandleMountSharesWorker, std::move(url), enabled).detach();
    } else if (type == "sync-clock") {
        int64_t utcMs = msg.Int("utcMs", 0);
        std::thread(HandleSyncClockWorker, utcMs).detach();
    } else if (type == "set-dpi") {
        int dpi = (int)msg.Int("dpi", 0);
        HandleSetDpi(dpi);
    } else if (type == "logoff") {
        EnqueueMessage("{\"type\":\"logoff-ack\",\"ok\":true}");
        std::thread(HandleLogoffWorker).detach();
    } else if (type == "apply-tls-fix") {
        std::thread(HandleApplyTlsFixWorker).detach();
    } else if (type == "drop-cancel") {
        HandleDropCancel(msg.Str("id"));
    } else if (type == "drop-files") {
        std::string id = msg.Str("id");
        std::string baseUrl = msg.Str("baseUrl");
        std::vector<DropManifestItem> items;
        const JsonValue* arr = msg.Get("files");
        if (arr && arr->type == JsonValue::JArray) {
            for (const auto& item : arr->arrVal) {
                DropManifestItem di;
                di.rel = item.Str("rel");
                di.isDir = item.Bool("dir", false);
                int64_t sz = item.Int("size", 0);
                di.size = sz > 0 ? (uint64_t)sz : 0ULL;
                if (!di.rel.empty()) items.push_back(std::move(di));
            }
        }
        std::thread(HandleDropFilesWorker, std::move(id), std::move(baseUrl), std::move(items)).detach();
    } else if (type == "drop-inline-begin" || type == "drop-inline-chunk" || type == "drop-inline-end") {
        HandleInlineDropMessage(type, msg);
    }
}

// ---------------- COM2 Serial Transport Thread ----------------

HANDLE OpenCom2Port() {
    HANDLE h = CreateFileW(L"\\\\.\\COM2", GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    SetupComm(h, 65536, 65536);
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT);

    DCB dcb = {};
    dcb.DCBlength = sizeof(dcb);
    if (GetCommState(h, &dcb)) {
        dcb.BaudRate = CBR_115200;
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = TRUE;
        dcb.fParity = FALSE;
        dcb.fOutxCtsFlow = FALSE;
        dcb.fOutxDsrFlow = FALSE;
        dcb.fDtrControl = DTR_CONTROL_ENABLE;
        dcb.fRtsControl = RTS_CONTROL_ENABLE;
        dcb.fOutX = FALSE;
        dcb.fInX = FALSE;
        dcb.fNull = FALSE;
        SetCommState(h, &dcb);
    }
    COMMTIMEOUTS to = {};
    to.ReadIntervalTimeout = 10;
    to.ReadTotalTimeoutMultiplier = 0;
    to.ReadTotalTimeoutConstant = 100;
    to.WriteTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant = 5000;
    SetCommTimeouts(h, &to);
    return h;
}

bool WriteAllOverlapped(HANDLE hCom, HANDLE hWriteEvent, const std::string& data) {
    size_t offset = 0;
    while (offset < data.size() && !g_stopping.load()) {
        OVERLAPPED ov = {};
        ov.hEvent = hWriteEvent;
        ResetEvent(hWriteEvent);
        DWORD toWrite = (DWORD)std::min<size_t>(data.size() - offset, 4096);
        DWORD written = 0;
        if (!WriteFile(hCom, data.data() + offset, toWrite, &written, &ov)) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return false;
            HANDLE waits[2] = {hWriteEvent, g_stopEvent};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, 10000);
            if (w != WAIT_OBJECT_0) return false;
            if (!GetOverlappedResult(hCom, &ov, &written, FALSE)) return false;
        }
        offset += written;
    }
    return offset == data.size();
}

void Com2TransportLoop() {
    HANDLE hReadEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE hWriteEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::vector<uint8_t> rxChunk(16384);

    while (!g_stopping.load()) {
        HANDLE hCom = OpenCom2Port();
        if (hCom == INVALID_HANDLE_VALUE) {
            g_comConnected.store(false);
            WaitForSingleObject(g_stopEvent, 2000);
            continue;
        }

        g_comConnected.store(true);
        {
            std::lock_guard<std::mutex> lock(g_sendMutex);
            g_sendQueue.clear();
        }
        SendHelloAndStatus();

        std::string rxBuffer;
        OVERLAPPED readOv = {};
        readOv.hEvent = hReadEvent;
        bool readPending = false;
        DWORD lastStatusCheck = GetTickCount();

        while (!g_stopping.load()) {
            // Drain outgoing queue
            while (!g_stopping.load()) {
                std::string outgoing;
                {
                    std::lock_guard<std::mutex> lock(g_sendMutex);
                    if (g_sendQueue.empty()) break;
                    outgoing = std::move(g_sendQueue.front());
                    g_sendQueue.pop_front();
                }
                if (!WriteAllOverlapped(hCom, hWriteEvent, outgoing)) {
                    g_comConnected.store(false);
                    break;
                }
            }
            if (!g_comConnected.load()) break;

            // Issue overlapped read if none active
            if (!readPending) {
                ResetEvent(hReadEvent);
                readOv = {};
                readOv.hEvent = hReadEvent;
                DWORD bytesRead = 0;
                if (ReadFile(hCom, rxChunk.data(), (DWORD)rxChunk.size(), &bytesRead, &readOv)) {
                    if (bytesRead > 0) {
                        rxBuffer.append(reinterpret_cast<const char*>(rxChunk.data()), bytesRead);
                    }
                } else {
                    DWORD err = GetLastError();
                    if (err == ERROR_IO_PENDING) {
                        readPending = true;
                    } else {
                        break;
                    }
                }
            }

            if (readPending) {
                HANDLE waits[3] = {hReadEvent, g_sendEvent, g_stopEvent};
                DWORD w = WaitForMultipleObjects(3, waits, FALSE, 1000);
                if (w == WAIT_OBJECT_0 + 2) break;
                if (w == WAIT_OBJECT_0) {
                    DWORD bytesRead = 0;
                    if (!GetOverlappedResult(hCom, &readOv, &bytesRead, FALSE)) break;
                    readPending = false;
                    if (bytesRead > 0) {
                        rxBuffer.append(reinterpret_cast<const char*>(rxChunk.data()), bytesRead);
                    }
                } else if (w == WAIT_FAILED) {
                    break;
                }
            }

            if (rxBuffer.size() > kMaxIncomingLineBytes) {
                rxBuffer.clear();
            }
            size_t nl = std::string::npos;
            while ((nl = rxBuffer.find('\n')) != std::string::npos) {
                std::string line = rxBuffer.substr(0, nl);
                rxBuffer.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                DispatchIncomingLine(line);
            }

            DWORD now = GetTickCount();
            if (now - lastStatusCheck >= 5000) {
                lastStatusCheck = now;
                bool changed = false;
                std::string st = BuildStatusJson(changed);
                if (changed) EnqueueMessage(st);
            }
        }

        if (readPending) CancelIo(hCom);
        g_comConnected.store(false);
        CloseHandle(hCom);
        if (!g_stopping.load()) WaitForSingleObject(g_stopEvent, 1000);
    }

    CloseHandle(hReadEvent);
    CloseHandle(hWriteEvent);
}

// ---------------- Hidden Clipboard Window ----------------

static constexpr UINT_PTR kClipDebounceTimerId = 1;
static constexpr UINT kClipDebounceDelayMs = 60;

LRESULT CALLBACK AgentWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CLIPBOARDUPDATE:
            if (!g_applyingClipboard.load()) {
                SetTimer(hwnd, kClipDebounceTimerId, kClipDebounceDelayMs, nullptr);
            }
            return 0;
        case WM_TIMER:
            if (wParam == kClipDebounceTimerId) {
                KillTimer(hwnd, kClipDebounceTimerId);
                HandleGuestClipboardUpdate(hwnd);
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        case WM_APP_APPLY_CLIPBOARD:
            ApplyHostClipboardOnWindowThread(hwnd, reinterpret_cast<ClipboardApplyPayload*>(lParam));
            return 0;
        case WM_APP_QUIT_AGENT:
            PostQuitMessage(0);
            return 0;
        case WM_ENDSESSION:
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    // Lightweight elevated helper modes (run before single-instance mutex so VAGClockSync never collides with session agent).
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        if (argc >= 2 && wcscmp(argv[1], L"--dpi-service") == 0) {
            bool ok = RunPreLogonDpiService();
            LocalFree(argv);
            return ok ? 0 : 1;
        }
        if (argc >= 2 && wcscmp(argv[1], L"--prelogon-dpi") == 0) {
            bool ok = ApplyPreLogonDpiFromSmbios();
            LocalFree(argv);
            return ok ? 0 : 1;
        }
        if (argc >= 2 && wcscmp(argv[1], L"--apply-clock-file") == 0) {
            bool ok = ApplyClockSyncFile();
            LocalFree(argv);
            return ok ? 0 : 1;
        }
        if (argc >= 2 && wcscmp(argv[1], L"--apply-tls-fix") == 0) {
            bool ok = ApplyTlsFixElevated();
            LocalFree(argv);
            return ok ? 0 : 1;
        }
        if (argc >= 3 && wcscmp(argv[1], L"--set-clock-utc") == 0) {
            int64_t utcMs = _wcstoi64(argv[2], nullptr, 10);
            DWORD err = 0;
            bool ok = TrySetSystemTimeFromUtcMs(utcMs, err);
            LocalFree(argv);
            return ok ? 0 : 1;
        }
        LocalFree(argv);
    }

    EnableProcessDpiAwareness();

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\VAGGuestAgentSingleInstance");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WSADATA wsa = {};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    ULONG_PTR gdiToken = 0;
    Gdiplus::GdiplusStartupInput gdiInput;
    Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, nullptr);

    g_pngFormat = RegisterClipboardFormatW(L"PNG");
    g_sendEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = AgentWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"VAGGuestAgentWindowClass";
    RegisterClassW(&wc);

    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"VAGGuestAgent", 0, 0, 0, 0, 0,
                             HWND_MESSAGE, nullptr, hInstance, nullptr);
    if (g_hwnd) {
        AddClipboardFormatListener(g_hwnd);
    }

    std::thread comThread(Com2TransportLoop);

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_stopping.store(true);
    if (g_stopEvent) SetEvent(g_stopEvent);
    if (g_hwnd) RemoveClipboardFormatListener(g_hwnd);
    if (comThread.joinable()) comThread.join();

    if (g_hwnd) DestroyWindow(g_hwnd);
    CloseHandle(g_sendEvent);
    CloseHandle(g_stopEvent);
    Gdiplus::GdiplusShutdown(gdiToken);
    WSACleanup();
    CoUninitialize();
    CloseHandle(mutex);
    return 0;
}
