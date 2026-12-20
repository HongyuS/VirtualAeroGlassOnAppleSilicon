#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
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
#include <sddl.h>
#include <aclapi.h>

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
std::atomic<bool> g_gdiplusReady{false};
std::atomic<bool> g_serviceMode{false};
std::atomic<bool> g_devRpcCliFlag{false};
bool g_usingClipboardViewer = false;
bool g_clipViewerReady = false;
HWND g_nextClipboardViewer = nullptr;
HWND g_hwnd = nullptr;

UINT g_pngFormat = 0;
DWORD g_lastAppliedSeq = 0;
std::atomic<bool> g_applyingClipboard{false};
std::atomic<uint64_t> g_clipSeq{0};

std::mutex g_statusSigMutex;
std::string g_lastStatusSignature;

void ResetStatusSignature() {
    std::lock_guard<std::mutex> lock(g_statusSigMutex);
    g_lastStatusSignature.clear();
}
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

std::string CurrentWebDavDrive() {
    wchar_t remote[1024] = {};
    DWORD len = 1024;
    DWORD rc = WNetGetConnectionW(L"Z:", remote, &len);
    if (rc == NO_ERROR || rc == ERROR_CONNECTION_UNAVAIL) return "Z:";
    if (GetDriveTypeW(L"Z:\\") == DRIVE_REMOTE) return "Z:";
    return "";
}

std::string CurrentMountedDrive() {
    return CurrentWebDavDrive();
}

static constexpr const char* kAgentVersion = "2.1";

// ---------------- DPI (U14), Mouse Accel & TLS 1.2 (U15) helpers ----------------

int ClampDpiForCurrentOs(int dpi);
bool HasVistaKernelCurrentOs();

void EnableProcessDpiAwareness() {
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (!hUser32) hUser32 = LoadLibraryW(L"user32.dll");
    if (hUser32) {
        typedef BOOL(WINAPI* PFN_SetProcessDpiAwarenessContext)(HANDLE);
        auto fnCtx = reinterpret_cast<PFN_SetProcessDpiAwarenessContext>(
            GetProcAddress(hUser32, "SetProcessDpiAwarenessContext"));
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)-4 (Win10 1703+)
        if (fnCtx && fnCtx(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)))) {
            return;
        }
    }
    HMODULE hShcore = LoadLibraryW(L"shcore.dll");
    if (hShcore) {
        typedef HRESULT(WINAPI* PFN_SetProcessDpiAwareness)(int);
        auto fnSh = reinterpret_cast<PFN_SetProcessDpiAwareness>(
            GetProcAddress(hShcore, "SetProcessDpiAwareness"));
        // PROCESS_PER_MONITOR_DPI_AWARE = 2 (Win8.1+)
        bool ok = (fnSh && SUCCEEDED(fnSh(2)));
        FreeLibrary(hShcore);
        if (ok) return;
    }
    if (hUser32) {
        typedef BOOL(WINAPI* PFN_SetProcessDPIAware)(void);
        auto fn = reinterpret_cast<PFN_SetProcessDPIAware>(GetProcAddress(hUser32, "SetProcessDPIAware"));
        if (fn) fn();
    }
}

int ReadActiveSessionDpi() {
    // Prefer Win8.1+ per-monitor effective DPI (tracks live Settings changes on Win8.1/10/11).
    HMODULE hShcore = LoadLibraryW(L"shcore.dll");
    if (hShcore) {
        typedef HRESULT(WINAPI* PFN_GetDpiForMonitor)(HMONITOR, int, UINT*, UINT*);
        auto fnMon = reinterpret_cast<PFN_GetDpiForMonitor>(GetProcAddress(hShcore, "GetDpiForMonitor"));
        if (fnMon) {
            POINT origin = {0, 0};
            HMONITOR hMon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
            UINT dpiX = 0, dpiY = 0;
            if (hMon && SUCCEEDED(fnMon(hMon, 0 /* MDT_EFFECTIVE_DPI */, &dpiX, &dpiY)) &&
                dpiX >= 72 && dpiX <= 480) {
                FreeLibrary(hShcore);
                return (int)dpiX;
            }
        }
        FreeLibrary(hShcore);
    }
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

bool ReadSmbiosOemStringValue(const char* prefix, std::string& outVal) {
    outVal.clear();
    if (!prefix || !*prefix) return false;
    size_t prefixLen = strlen(prefix);
    typedef UINT(WINAPI* PFN_GetSystemFirmwareTable)(DWORD, DWORD, PVOID, DWORD);
    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto pGetFirmwareTable = hKernel32
        ? reinterpret_cast<PFN_GetSystemFirmwareTable>(GetProcAddress(hKernel32, "GetSystemFirmwareTable"))
        : nullptr;
    if (!pGetFirmwareTable) return false; // Not exported on Windows XP x86 (5.1.2600) / Win2000
    static constexpr DWORD kRsmbSignature = 0x52534D42u; // 'RSMB'
    UINT needed = pGetFirmwareTable(kRsmbSignature, 0, nullptr, 0);
    if (needed < 12 || needed > 4 * 1024 * 1024) return false;
    std::vector<BYTE> buf(needed);
    UINT got = pGetFirmwareTable(kRsmbSignature, 0, buf.data(), needed);
    if (got < 12 || got > needed) return false;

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
                if (s.size() > prefixLen && s.compare(0, prefixLen, prefix) == 0) {
                    outVal = s.substr(prefixLen);
                    return true;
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
    return false;
}

int ReadSmbiosDesiredDpi() {
    std::string valStr;
    if (!ReadSmbiosOemStringValue("VAG_DPI=", valStr)) return 0;
    int val = atoi(valStr.c_str());
    if (val == 96 || val == 120 || val == 144 || val == 192) return val;
    return 0;
}

// Returns -1 when absent, 0 to disable Windows "Enhance pointer precision", 1 to enable.
int ReadSmbiosDesiredMouseAccel() {
    std::string valStr;
    if (!ReadSmbiosOemStringValue("VAG_MOUSE_ACCEL=", valStr)) return -1;
    if (valStr == "0") return 0;
    if (valStr == "1") return 1;
    return -1;
}

bool ApplyGuestMouseAccel(bool enableAccel) {
    // Windows SPI_SETMOUSE {threshold1, threshold2, accel}: {0,0,0} = OFF, {6,10,1} = standard ON.
    int params[3] = { enableAccel ? 6 : 0, enableAccel ? 10 : 0, enableAccel ? 1 : 0 };
    return SystemParametersInfoW(SPI_SETMOUSE, 0, params, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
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
    DWORD existingWin8 = 0, w8Type = 0, w8Cb = sizeof(existingWin8);
    bool hasWin8 = (RegQueryValueExW(hk, L"Win8DpiScaling", nullptr, &w8Type,
                                     reinterpret_cast<LPBYTE>(&existingWin8), &w8Cb) == ERROR_SUCCESS &&
                    w8Type == REG_DWORD);
    DWORD dwDpi = (DWORD)dpi;
    DWORD dwWin8 = (dpi != 96) ? 1u : 0u;
    bool ok = true;
    if (!hasExisting || existing != dwDpi || !hasWin8 || existingWin8 != dwWin8) {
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
    if (!HasVistaKernelCurrentOs()) {
        return true;
    }
    int desiredDpi = ReadSmbiosDesiredDpi();
    if (desiredDpi != 96 && desiredDpi != 120 && desiredDpi != 144 && desiredDpi != 192) {
        return true;
    }
    desiredDpi = ClampDpiForCurrentOs(desiredDpi);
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

bool ApplyWellKnownProgramDataAcl(const std::wstring& dirPath) {
    // Well-Known SIDs (OS-language independent, works on XP SP3 -> Win10 22H2):
    // SY = LocalSystem (Full), BA = Builtin Administrators (Full), BU = Builtin Users (Modify: 0x1301bf)
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;BU)",
            SDDL_REVISION_1, &sd, nullptr) || !sd) {
        return false;
    }
    BOOL daclPresent = FALSE;
    BOOL daclDefaulted = FALSE;
    PACL dacl = nullptr;
    bool ok = false;
    if (GetSecurityDescriptorDacl(sd, &daclPresent, &dacl, &daclDefaulted) && daclPresent && dacl) {
        DWORD rc = SetNamedSecurityInfoW(
            const_cast<LPWSTR>(dirPath.c_str()), SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
            nullptr, nullptr, dacl, nullptr);
        ok = (rc == ERROR_SUCCESS);
    }
    LocalFree(sd);
    return ok;
}

static SERVICE_STATUS_HANDLE g_agentServiceStatusHandle = nullptr;
static const wchar_t* const kGlobalInteractiveMutexName = L"Global\\VAGGuestAgentInteractiveMutex";
static const wchar_t* const kGlobalYieldEventName = L"Global\\VAGGuestAgentYieldToInteractive";
static HANDLE g_interactiveMutex = nullptr;
static HANDLE g_yieldToInteractiveEvent = nullptr;
static bool g_ownsInteractiveMutex = false;
static std::atomic<uint64_t> g_stageTmpSeq{0};

PSECURITY_DESCRIPTOR CreateCrossSessionSyncSd(const wchar_t* daclSddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    std::wstring withMic = std::wstring(daclSddl) + L"S:(ML;;NW;;;ME)";
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(withMic.c_str(), SDDL_REVISION_1, &sd, nullptr) && sd) {
        return sd;
    }
    sd = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(daclSddl, SDDL_REVISION_1, &sd, nullptr) && sd) {
        return sd;
    }
    return nullptr;
}

HANDLE CreateOrOpenGlobalInteractiveMutex(bool createIfMissing) {
    HANDLE h = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, kGlobalInteractiveMutexName);
    if (h || !createIfMissing) return h;
    PSECURITY_DESCRIPTOR sd = CreateCrossSessionSyncSd(L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100001;;;AU)");
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;
    h = CreateMutexW(sd ? &sa : nullptr, FALSE, kGlobalInteractiveMutexName);
    if (sd) LocalFree(sd);
    return h;
}

HANDLE CreateOrOpenGlobalYieldEvent(bool createIfMissing) {
    HANDLE h = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, kGlobalYieldEventName);
    if (h || !createIfMissing) return h;
    PSECURITY_DESCRIPTOR sd = CreateCrossSessionSyncSd(L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100002;;;AU)");
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;
    h = CreateEventW(sd ? &sa : nullptr, TRUE, FALSE, kGlobalYieldEventName);
    if (sd) LocalFree(sd);
    return h;
}

// Called exclusively on the interactive agent's Com2TransportLoop thread (Win32 mutex thread affinity).
void AcquireInteractiveCom2Priority() {
    if (!g_interactiveMutex) {
        g_interactiveMutex = CreateOrOpenGlobalInteractiveMutex(true);
    }
    if (g_interactiveMutex && !g_ownsInteractiveMutex) {
        DWORD w = WaitForSingleObject(g_interactiveMutex, 100);
        if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) {
            g_ownsInteractiveMutex = true;
        }
    }
    if (!g_yieldToInteractiveEvent) {
        g_yieldToInteractiveEvent = CreateOrOpenGlobalYieldEvent(true);
    }
    if (g_ownsInteractiveMutex && g_yieldToInteractiveEvent) {
        SetEvent(g_yieldToInteractiveEvent);
    }
}

// Called exclusively on the interactive agent's Com2TransportLoop thread AFTER closing COM2.
void ReleaseInteractiveCom2Priority() {
    if (g_yieldToInteractiveEvent) {
        if (g_ownsInteractiveMutex) ResetEvent(g_yieldToInteractiveEvent);
        CloseHandle(g_yieldToInteractiveEvent);
        g_yieldToInteractiveEvent = nullptr;
    }
    if (g_interactiveMutex) {
        if (g_ownsInteractiveMutex) {
            ReleaseMutex(g_interactiveMutex);
            g_ownsInteractiveMutex = false;
        }
        CloseHandle(g_interactiveMutex);
        g_interactiveMutex = nullptr;
    }
}

void Com2TransportLoop();
bool IsDevRpcEnabled();
void DevExecServicePipeLoop();

VOID WINAPI AgentServiceCtrlHandler(DWORD ctrlCode) {
    if ((ctrlCode == SERVICE_CONTROL_STOP || ctrlCode == SERVICE_CONTROL_SHUTDOWN) && g_agentServiceStatusHandle) {
        SERVICE_STATUS st = {};
        st.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
        st.dwCurrentState = SERVICE_STOP_PENDING;
        st.dwWaitHint = 5000;
        SetServiceStatus(g_agentServiceStatusHandle, &st);
        g_stopping.store(true);
        if (g_stopEvent) SetEvent(g_stopEvent);
    }
}

VOID WINAPI AgentServiceMain(DWORD, LPWSTR*) {
    g_agentServiceStatusHandle = RegisterServiceCtrlHandlerW(L"VAGGuestAgentService", AgentServiceCtrlHandler);
    if (!g_agentServiceStatusHandle) return;

    SERVICE_STATUS st = {};
    st.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    st.dwCurrentState = SERVICE_START_PENDING;
    st.dwWaitHint = 5000;
    SetServiceStatus(g_agentServiceStatusHandle, &st);

    g_serviceMode.store(true);
    std::wstring dataDir = GetProgramDataVagDir();
    SHCreateDirectoryExW(nullptr, dataDir.c_str(), nullptr);
    ApplyWellKnownProgramDataAcl(dataDir);
    ApplyPreLogonDpiFromSmbios();

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    WSADATA wsa = {};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    g_sendEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_interactiveMutex = CreateOrOpenGlobalInteractiveMutex(true);
    g_yieldToInteractiveEvent = CreateOrOpenGlobalYieldEvent(true);
    g_stopping.store(false);

    st.dwCurrentState = SERVICE_RUNNING;
    st.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    st.dwWaitHint = 0;
    SetServiceStatus(g_agentServiceStatusHandle, &st);

    std::thread devPipeThread;
    if (IsDevRpcEnabled()) {
        devPipeThread = std::thread(DevExecServicePipeLoop);
    }

    Com2TransportLoop();

    if (devPipeThread.joinable()) devPipeThread.join();

    if (g_yieldToInteractiveEvent) { CloseHandle(g_yieldToInteractiveEvent); g_yieldToInteractiveEvent = nullptr; }
    if (g_interactiveMutex) { CloseHandle(g_interactiveMutex); g_interactiveMutex = nullptr; }
    if (g_sendEvent) { CloseHandle(g_sendEvent); g_sendEvent = nullptr; }
    if (g_stopEvent) { CloseHandle(g_stopEvent); g_stopEvent = nullptr; }
    WSACleanup();
    CoUninitialize();

    st.dwCurrentState = SERVICE_STOPPED;
    st.dwControlsAccepted = 0;
    st.dwWin32ExitCode = NO_ERROR;
    SetServiceStatus(g_agentServiceStatusHandle, &st);
}

bool RunAgentService() {
    wchar_t svcName[] = L"VAGGuestAgentService";
    SERVICE_TABLE_ENTRYW table[] = {
        {svcName, AgentServiceMain},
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
    WORD  servicePackMajor = 0;
    BYTE  productType = VER_NT_WORKSTATION;
    std::string versionString;
};

bool HasVistaKernel(const WindowsNTVersion& nt) {
    // Longhorn pre-reset (6.0.3683..4093) uses XPDM / pre-Vista kernel; post-reset >= 5219 introduces Vista+ subsystems.
    return nt.major > 6 || (nt.major == 6 && (nt.minor > 0 || nt.build >= 5219));
}

bool IsLegacyTlsOs(const WindowsNTVersion& nt) {
    // Vista RTM+ / Server 2008 (6.0 >= 6000) and Win7 / Server 2008 R2 (6.1) need Schannel/WinHTTP TLS 1.2 opt-in.
    return (nt.major == 6 && nt.minor == 0 && nt.build >= 6000) || (nt.major == 6 && nt.minor == 1);
}

WindowsNTVersion GetWindowsNTVersion() {
    static const WindowsNTVersion cached = []() {
        WindowsNTVersion v;
        OSVERSIONINFOEXW osvx = {};
        osvx.dwOSVersionInfoSize = sizeof(osvx);
        bool got = false;
        HMODULE hNtDll = GetModuleHandleW(L"ntdll.dll");
        if (hNtDll) {
            typedef LONG(WINAPI* PFN_RtlGetVersionEx)(OSVERSIONINFOEXW*);
            auto fn = reinterpret_cast<PFN_RtlGetVersionEx>(GetProcAddress(hNtDll, "RtlGetVersion"));
            if (fn) {
                if (fn(&osvx) == 0) {
                    got = true;
                } else {
                    osvx.dwOSVersionInfoSize = sizeof(OSVERSIONINFOW);
                    if (fn(&osvx) == 0) {
                        got = true;
                        osvx.wProductType = VER_NT_WORKSTATION;
                    }
                }
            }
        }
        if (!got) {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
            osvx.dwOSVersionInfoSize = sizeof(osvx);
            if (!GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&osvx))) {
                osvx.dwOSVersionInfoSize = sizeof(OSVERSIONINFOW);
                GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&osvx));
                osvx.wProductType = VER_NT_WORKSTATION;
            }
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        }
        v.major = osvx.dwMajorVersion;
        v.minor = osvx.dwMinorVersion;
        v.build = osvx.dwBuildNumber;
        v.servicePackMajor = osvx.wServicePackMajor;
        v.productType = osvx.wProductType ? osvx.wProductType : VER_NT_WORKSTATION;
        v.versionString = std::to_string(v.major) + "." + std::to_string(v.minor);
        return v;
    }();
    return cached;
}

bool HasVistaKernelCurrentOs() {
    return HasVistaKernel(GetWindowsNTVersion());
}

// Mirror canonical Windows DPI capability milestones (VIMWindowsProfiles.h):
//   - Pre-WDDM (< 6000: XP / Win2k): 96 DPI (100%)
//   - WDDM 1.0..1.2 (6000..9599: Vista / Win7 / Win8.0): cap at 144 DPI (150%)
//   - WDDM 1.3+ HiDPI (>= 9600: Win8.1 / Win10 / Win11+): full 192 DPI (200%)
int ClampDpiForCurrentOs(int dpi) {
    WindowsNTVersion nt = GetWindowsNTVersion();
    bool isWddm = (nt.major > 6) || (nt.major == 6 && (nt.minor > 0 || nt.build >= 6000));
    if (!isWddm) return 96;
    bool supports200 = (nt.major >= 10) || (nt.major == 6 && (nt.minor > 3 || (nt.minor == 3 && nt.build >= 9600)));
    int maxDpi = supports200 ? 192 : 144;
    if (dpi > maxDpi) return maxDpi;
    if (dpi != 96 && dpi != 120 && dpi != 144 && dpi != 192) return 96;
    return dpi;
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

bool GetSystemFileQuadVersion(const wchar_t* leaf, uint16_t outVer[4]) {
    if (!outVer) return false;
    outVer[0] = outVer[1] = outVer[2] = outVer[3] = 0;
    std::wstring path = GetNativeSystem32Path(leaf);
    DWORD dummy = 0;
    DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (sz == 0 || sz > 2 * 1024 * 1024) return false;
    std::vector<uint8_t> buf(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) return false;
    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<LPVOID*>(&ffi), &len) || !ffi || len < sizeof(VS_FIXEDFILEINFO)) {
        return false;
    }
    outVer[0] = HIWORD(ffi->dwFileVersionMS);
    outVer[1] = LOWORD(ffi->dwFileVersionMS);
    outVer[2] = HIWORD(ffi->dwFileVersionLS);
    outVer[3] = LOWORD(ffi->dwFileVersionLS);
    return true;
}

bool IsQuadVersionAtLeast(const uint16_t v[4], uint16_t a, uint16_t b, uint16_t c, uint16_t d) {
    const uint16_t target[4] = { a, b, c, d };
    for (int i = 0; i < 4; ++i) {
        if (v[i] < target[i]) return false;
        if (v[i] > target[i]) return true;
    }
    return true;
}

WORD GetWinHttpFileVersionRevision() {
    uint16_t ver[4] = {};
    if (!GetSystemFileQuadVersion(L"winhttp.dll", ver)) return 0;
    return ver[3];
}

// Strict CBS installed check: requires CurrentState == 0x70 (Installed, post-reboot active)
// to prevent false positives on pre-reboot InstallPending (0x40) / Staged (0x60) packages.
bool HasCbsPackageInstalled(const wchar_t* const* lowerNeedles, size_t needleCount) {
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
        bool matched = false;
        for (size_t i = 0; i < needleCount; ++i) {
            if (low.find(lowerNeedles[i]) != std::wstring::npos) {
                matched = true;
                break;
            }
        }
        if (!matched) continue;
        HKEY hPkg = nullptr;
        if (RegOpenKeyExW(hk, name, 0, KEY_READ | Native64RegFlag(), &hPkg) == ERROR_SUCCESS) {
            DWORD type = 0, state = 0, cb = sizeof(state);
            if (RegQueryValueExW(hPkg, L"CurrentState", nullptr, &type,
                                 reinterpret_cast<LPBYTE>(&state), &cb) == ERROR_SUCCESS &&
                type == REG_DWORD && state == 0x70u) {
                found = true;
            }
            RegCloseKey(hPkg);
        }
    }
    RegCloseKey(hk);
    return found;
}

struct KbStatusCache {
    bool kb3140245 = false;
    bool kb4019276 = false;
    bool kb4474419 = false;
    bool kb4490628 = false;
    ULONGLONG lastCheckTick = 0;
    bool initialized = false;
};
std::mutex g_kbCacheMutex;
KbStatusCache g_kbCache;

void QueryAllKbStatus(bool forceRefresh, bool& outKb3140245, bool& outKb4019276,
                      bool& outKb4474419, bool& outKb4490628) {
    std::lock_guard<std::mutex> lock(g_kbCacheMutex);
    ULONGLONG now = GetTickCount64();
    if (!forceRefresh && g_kbCache.initialized && (now - g_kbCache.lastCheckTick) < 30000ULL) {
        outKb3140245 = g_kbCache.kb3140245;
        outKb4019276 = g_kbCache.kb4019276;
        outKb4474419 = g_kbCache.kb4474419;
        outKb4490628 = g_kbCache.kb4490628;
        return;
    }
    WindowsNTVersion nt = GetWindowsNTVersion();
    bool kb7 = false;
    bool kbVista = false;
    bool kbSha2 = false;
    bool kbSsu = false;
    if (nt.major > 6 || (nt.major == 6 && nt.minor >= 2)) {
        // Win8.0+ / Win10+ natively support SHA-2 kernel code signing, servicing stack, and TLS 1.2.
        kb7 = true;
        kbSha2 = true;
        kbSsu = true;
    } else if (nt.major == 6 && nt.minor == 1) {
        static const wchar_t* kWin7TlsNeedles[] = { L"kb3140245", L"kb3125574" };
        kb7 = HasCbsPackageInstalled(kWin7TlsNeedles, 2) || (GetWinHttpFileVersionRevision() >= 23375);
        if (nt.build == 7601) {
            static const wchar_t* kWin7SsuNeedles[] = { L"kb4490628", L"kb4536952", L"kb4575903" };
            static const wchar_t* kWin7Sha2Needles[] = { L"kb4474419" };
            kbSsu = HasCbsPackageInstalled(kWin7SsuNeedles, 3);
            // Official Microsoft KB4474419-v3 (x64 & x86) VS_FIXEDFILEINFO floors:
            // ci.dll = 6.1.7601.24158 (manifest 24384), wintrust.dll = 6.1.7601.24382 (RTM = 17514).
            uint16_t ciVer[4] = {}, wtVer[4] = {};
            bool ciOk = GetSystemFileQuadVersion(L"ci.dll", ciVer) && IsQuadVersionAtLeast(ciVer, 6, 1, 7601, 24158);
            bool wtOk = GetSystemFileQuadVersion(L"wintrust.dll", wtVer) && IsQuadVersionAtLeast(wtVer, 6, 1, 7601, 24382);
            kbSha2 = HasCbsPackageInstalled(kWin7Sha2Needles, 1) && ciOk && wtOk;
        }
    } else if (nt.major == 6 && nt.minor == 0) {
        static const wchar_t* kVistaNeedles[] = { L"kb4019276" };
        // KB4019276 updates schannel.dll (and ncrypt/bcrypt/crypt32/secur32) to >= 6.0.6002.24088
        // (24216 on client refresh) while leaving winhttp.dll at RTM 6.0.6002.18005.
        uint16_t schVer[4] = {};
        bool schOk = GetSystemFileQuadVersion(L"schannel.dll", schVer) &&
                     IsQuadVersionAtLeast(schVer, 6, 0, 6002, 24088);
        kbVista = HasCbsPackageInstalled(kVistaNeedles, 1) || schOk;
    }
    g_kbCache.kb3140245 = kb7;
    g_kbCache.kb4019276 = kbVista;
    g_kbCache.kb4474419 = kbSha2;
    g_kbCache.kb4490628 = kbSsu;
    g_kbCache.lastCheckTick = now;
    g_kbCache.initialized = true;
    outKb3140245 = kb7;
    outKb4019276 = kbVista;
    outKb4474419 = kbSha2;
    outKb4490628 = kbSsu;
}

void QueryTlsKbStatus(bool forceRefresh, bool& outKb3140245, bool& outKb4019276) {
    bool sha2 = false, ssu = false;
    QueryAllKbStatus(forceRefresh, outKb3140245, outKb4019276, sha2, ssu);
}

bool IsKB3140245Present(bool forceRefresh = false) {
    bool kb7 = false, kbVista = false, sha2 = false, ssu = false;
    QueryAllKbStatus(forceRefresh, kb7, kbVista, sha2, ssu);
    return kb7;
}

bool IsKB4019276Present(bool forceRefresh = false) {
    bool kb7 = false, kbVista = false, sha2 = false, ssu = false;
    QueryAllKbStatus(forceRefresh, kb7, kbVista, sha2, ssu);
    return kbVista;
}

bool IsKB4474419Present(bool forceRefresh = false) {
    bool kb7 = false, kbVista = false, sha2 = false, ssu = false;
    QueryAllKbStatus(forceRefresh, kb7, kbVista, sha2, ssu);
    return sha2;
}

bool IsKB4490628Present(bool forceRefresh = false) {
    bool kb7 = false, kbVista = false, sha2 = false, ssu = false;
    QueryAllKbStatus(forceRefresh, kb7, kbVista, sha2, ssu);
    return ssu;
}

// ---------------- VirtIO-FS & Offline Updates Status Helpers ----------------

static const wchar_t* const kVirtioFsControlPipeName = L"\\\\.\\pipe\\VAGVirtioFsControl";
static const wchar_t* const kInstallUpdatesMutexName = L"Global\\VAGInstallUpdatesRunning";

struct VirtioFsStatus {
    std::string state = "unavailable";
    std::string reason;
    int shareCount = 0;
    std::string mountPoint = "Z:";
    bool deviceReady = false;
};

std::mutex g_virtioFsSyncMutex;
std::string g_lastVirtioFsState;
int g_lastVirtioFsShareCount = 0;
std::atomic<bool> g_installUpdatesInFlight{false};

bool FileExistsNormal(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool IsWinFspInstalled() {
    const bool is64 = Is64BitWindows();
    const wchar_t* dllLeaf = is64 ? L"\\bin\\winfsp-x64.dll" : L"\\bin\\winfsp-x86.dll";
    REGSAM views[2] = { is64 ? KEY_WOW64_32KEY : (REGSAM)0, Native64RegFlag() };
    for (int i = 0; i < 2; ++i) {
        HKEY hk = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WinFsp", 0, KEY_READ | views[i], &hk) == ERROR_SUCCESS) {
            wchar_t dirBuf[MAX_PATH] = {};
            DWORD type = 0, cb = sizeof(dirBuf) - sizeof(wchar_t);
            LONG rc = RegQueryValueExW(hk, L"InstallDir", nullptr, &type, reinterpret_cast<LPBYTE>(dirBuf), &cb);
            RegCloseKey(hk);
            if (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && dirBuf[0]) {
                std::wstring base(dirBuf);
                while (!base.empty() && base.back() == L'\\') base.pop_back();
                if (FileExistsNormal(base + dllLeaf)) return true;
            }
        }
    }
    wchar_t pf[MAX_PATH] = {};
    if (is64 && GetEnvironmentVariableW(L"ProgramFiles(x86)", pf, MAX_PATH) > 0) {
        std::wstring base(pf);
        while (!base.empty() && base.back() == L'\\') base.pop_back();
        if (FileExistsNormal(base + L"\\WinFsp" + dllLeaf)) return true;
    }
    if (GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH) > 0) {
        std::wstring base(pf);
        while (!base.empty() && base.back() == L'\\') base.pop_back();
        if (FileExistsNormal(base + L"\\WinFsp" + dllLeaf)) return true;
    }
    return false;
}

bool IsVioFsDriverRegistered() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\VirtioFsDrv",
                      0, KEY_READ | Native64RegFlag(), &hk) == ERROR_SUCCESS) {
        RegCloseKey(hk);
        return true;
    }
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\viofs",
                      0, KEY_READ | Native64RegFlag(), &hk) == ERROR_SUCCESS) {
        RegCloseKey(hk);
        return true;
    }
    return false;
}

bool QueryVirtioFsControlPipe(const char* commandLine, VirtioFsStatus& out) {
    HANDLE hPipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 6; ++attempt) {
        hPipe = CreateFileW(
            kVirtioFsControlPipeName,
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
            nullptr);
        if (hPipe != INVALID_HANDLE_VALUE) break;
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(kVirtioFsControlPipeName, 500);
            continue;
        }
        return false;
    }
    if (hPipe == INVALID_HANDLE_VALUE) return false;

    HANDLE hEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hEv) {
        CloseHandle(hPipe);
        return false;
    }

    std::string wire = commandLine ? commandLine : "QUERY_STATE\n";
    if (wire.empty() || wire.back() != '\n') wire.push_back('\n');

    OVERLAPPED ov = {};
    ov.hEvent = hEv;
    DWORD written = 0;
    BOOL wrOk = WriteFile(hPipe, wire.data(), (DWORD)wire.size(), &written, &ov);
    if (!wrOk) {
        if (GetLastError() == ERROR_IO_PENDING) {
            if (WaitForSingleObject(hEv, 3000) == WAIT_OBJECT_0) {
                wrOk = GetOverlappedResult(hPipe, &ov, &written, FALSE);
            } else {
                CancelIo(hPipe);
                DWORD ignored = 0;
                GetOverlappedResult(hPipe, &ov, &ignored, TRUE);
            }
        }
    }
    if (!wrOk || written != wire.size()) {
        CloseHandle(hEv);
        CloseHandle(hPipe);
        return false;
    }

    std::string resp;
    char buf[1024];
    ULONGLONG deadline = GetTickCount64() + 8000ULL;
    while (resp.size() < 8192) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) break;
        DWORD remainMs = (DWORD)(deadline - now);
        ResetEvent(hEv);
        ov = {};
        ov.hEvent = hEv;
        DWORD got = 0;
        BOOL rdOk = ReadFile(hPipe, buf, sizeof(buf), &got, &ov);
        if (!rdOk) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                if (WaitForSingleObject(hEv, remainMs) == WAIT_OBJECT_0) {
                    rdOk = GetOverlappedResult(hPipe, &ov, &got, FALSE);
                } else {
                    CancelIo(hPipe);
                    DWORD ignored = 0;
                    GetOverlappedResult(hPipe, &ov, &ignored, TRUE);
                    break;
                }
            } else {
                break;
            }
        }
        if (!rdOk || got == 0) break;
        resp.append(buf, got);
        size_t nl = resp.find('\n');
        if (nl != std::string::npos) {
            resp.resize(nl);
            break;
        }
    }
    CloseHandle(hEv);
    CloseHandle(hPipe);

    if (!resp.empty() && resp.back() == '\r') resp.pop_back();
    if (resp.empty()) return false;

    JsonValue jv;
    JsonParser jp(resp);
    if (!jp.Parse(jv) || jv.type != JsonValue::JObject) return false;
    std::string st = jv.Str("state");
    if (st.empty()) return false;
    out.state = st;
    out.reason = jv.Str("reason");
    out.shareCount = (int)jv.Int("shareCount", 0);
    std::string mp = jv.Str("mountPoint");
    if (!mp.empty()) out.mountPoint = mp;
    out.deviceReady = jv.Bool("deviceReady", false);
    return true;
}

VirtioFsStatus QueryVirtioFsStatus(bool syncFirst, bool forceKbRefresh) {
    VirtioFsStatus st;
    WindowsNTVersion nt = GetWindowsNTVersion();
    const bool supportsVirtioFs =
        (nt.major > 6) ||
        (nt.major == 6 && nt.minor >= 2) ||
        (nt.major == 6 && nt.minor == 1 && nt.build >= 7601);
    if (!supportsVirtioFs) {
        st.state = "unavailable";
        st.reason = "unsupported-os";
        return st;
    }

    bool kb7 = false, kbVista = false, kbSha2 = false, kbSsu = false;
    QueryAllKbStatus(forceKbRefresh, kb7, kbVista, kbSha2, kbSsu);
    if (nt.major == 6 && nt.minor == 1 && nt.build == 7601 && !kbSha2) {
        st.state = "unavailable";
        st.reason = "missing-kb4474419";
        return st;
    }

    if (!IsWinFspInstalled()) {
        st.state = "unavailable";
        st.reason = "winfsp-not-installed";
        return st;
    }

    DWORD svcState = 0;
    bool svcInstalled = false;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm) {
        SC_HANDLE svc = OpenServiceW(scm, L"VirtioFsSvc", SERVICE_QUERY_STATUS);
        if (svc) {
            svcInstalled = true;
            SERVICE_STATUS_PROCESS ssp = {};
            DWORD needed = 0;
            if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO,
                                     reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)) {
                svcState = ssp.dwCurrentState;
            }
            CloseServiceHandle(svc);
        }
        CloseServiceHandle(scm);
    }
    if (!svcInstalled) {
        st.state = "unavailable";
        st.reason = "service-not-installed";
        return st;
    }

    if (!IsVioFsDriverRegistered()) {
        st.state = "unavailable";
        st.reason = "viofs-driver-missing";
        return st;
    }

    if (svcState == SERVICE_START_PENDING) {
        st.state = "starting";
        st.reason = "";
        return st;
    }
    if (svcState != SERVICE_RUNNING) {
        st.state = "unavailable";
        st.reason = "service-stopped";
        return st;
    }

    if (!QueryVirtioFsControlPipe(syncFirst ? "SYNC_SHARES\n" : "QUERY_STATE\n", st)) {
        st.state = "unavailable";
        st.reason = "pipe-unavailable";
        st.shareCount = 0;
    }
    return st;
}

bool ClearStaleWebDavZDrive() {
    if (GetDriveTypeW(L"Z:\\") != DRIVE_REMOTE) {
        return false;
    }
    DWORD rc = WNetCancelConnection2W(L"Z:", CONNECT_UPDATE_PROFILE, TRUE);
    if (rc != NO_ERROR && rc != ERROR_NOT_CONNECTED) {
        rc = WNetCancelConnection2W(L"Z:", 0, TRUE);
    }
    return rc == NO_ERROR;
}

void NotifyComputerFolderUpdated() {
    LPITEMIDLIST pidl = nullptr;
    if (SUCCEEDED(SHGetSpecialFolderLocation(nullptr, CSIDL_DRIVES, &pidl)) && pidl) {
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_IDLIST | SHCNF_FLUSHNOWAIT, pidl, nullptr);
        CoTaskMemFree(pidl);
    }
}

void NotifyExplorerVirtioFsDriveChange(const std::string& prevState, int prevCount,
                                       const std::string& newState, int newCount,
                                       const std::string& mountPoint) {
    if (g_serviceMode.load()) return;
    std::wstring root = L"Z:\\";
    if (mountPoint.size() >= 2 && mountPoint[1] == ':') {
        root = std::wstring(1, (wchar_t)towupper((unsigned char)mountPoint[0])) + L":\\";
    }
    if (newState == "active" && (prevState != "active" || prevCount == 0)) {
        SHChangeNotify(SHCNE_DRIVEADD, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, root.c_str(), nullptr);
        NotifyComputerFolderUpdated();
    } else if (prevState == "active" && newState != "active") {
        SHChangeNotify(SHCNE_DRIVEREMOVED, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, root.c_str(), nullptr);
        NotifyComputerFolderUpdated();
    } else if (newState == "active" && prevState == "active" && newCount > 0) {
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, root.c_str(), nullptr);
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, root.c_str(), nullptr);
        NotifyComputerFolderUpdated();
    }
}

bool IsUpdatesRebootPending() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\VirtualAeroGlass\\Session",
                      0, KEY_READ | Native64RegFlag(), &hk) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0, val = 0, cb = sizeof(val);
    bool pending = (RegQueryValueExW(hk, L"UpdatesRebootPending", nullptr, &type,
                                     reinterpret_cast<LPBYTE>(&val), &cb) == ERROR_SUCCESS &&
                    type == REG_DWORD && val == 1);
    RegCloseKey(hk);
    return pending;
}

bool SetUpdatesRebootPendingVolatile() {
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
    rc = RegSetValueExW(hSession, L"UpdatesRebootPending", 0, REG_DWORD,
                        reinterpret_cast<const BYTE*>(&one), sizeof(one));
    RegCloseKey(hSession);
    return rc == ERROR_SUCCESS;
}

bool IsGuestUpdatesPending() {
    if (g_installUpdatesInFlight.load()) return true;
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, kInstallUpdatesMutexName);
    if (h) {
        CloseHandle(h);
        return true;
    }
    if (GetLastError() == ERROR_ACCESS_DENIED) return true;
    if (IsUpdatesRebootPending()) return true;
    wchar_t sysDrive[16] = {};
    std::wstring vagDir = L"C:\\vag";
    if (GetEnvironmentVariableW(L"SystemDrive", sysDrive, 16) > 0 && sysDrive[0]) {
        vagDir = std::wstring(sysDrive) + L"\\vag";
    }
    if (FileExistsNormal(vagDir + L"\\express-state.cfg") &&
        !FileExistsNormal(vagDir + L"\\express-complete.txt")) {
        return true;
    }
    return false;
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

std::string FormatOsFriendlyName(const WindowsNTVersion& nt) {
    const bool isServer = (nt.productType != VER_NT_WORKSTATION);
    if (nt.major == 5) {
        if (nt.minor == 0) return isServer ? "Windows 2000 Server" : "Windows 2000";
        if (nt.minor == 1) return (nt.build < 2600) ? "Windows Whistler Preview" : "Windows XP";
        if (nt.minor == 2) return isServer ? "Windows Server 2003" : "Windows XP x64";
    }
    if (nt.major == 6) {
        if (nt.minor == 0) {
            if (nt.build < 5000) return "Windows Longhorn (Pre-Reset)";
            if (nt.build < 6000) return "Windows Longhorn / Vista Preview";
            return isServer ? "Windows Server 2008" : "Windows Vista";
        }
        if (nt.minor == 1) {
            if (nt.build < 7600) return "Windows 7 Preview";
            return isServer ? "Windows Server 2008 R2" : "Windows 7";
        }
        if (nt.minor == 2) {
            if (nt.build < 9200) return "Windows 8 Preview";
            return isServer ? "Windows Server 2012" : "Windows 8";
        }
        if (nt.minor == 3) {
            if (nt.build < 9600) return "Windows 8.1 Preview";
            return isServer ? "Windows Server 2012 R2" : "Windows 8.1";
        }
        if (nt.minor == 4) {
            return "Windows 10 Technical Preview (NT 6.4)";
        }
    }
    if (nt.major == 10 && nt.minor == 0) {
        if (nt.build < 10240) return "Windows 10 Technical Preview";
        if (isServer) {
            if (nt.build >= 26000) return "Windows Server 2025";
            if (nt.build >= 20348) return "Windows Server 2022";
            if (nt.build >= 17763) return "Windows Server 2019";
            return "Windows Server 2016";
        }
        if (nt.build >= 21996) return "Windows 11";
        return "Windows 10";
    }
    return "Windows NT " + nt.versionString + " (Build " + std::to_string(nt.build) + ")";
}

bool IsDevRpcEnabled() {
    if (g_devRpcCliFlag.load()) return true;
    // Production-safe dual gate: requires BOTH HKLM registry opt-in AND ProgramData marker file.
    HKEY hKey = nullptr;
    DWORD val = 0, type = 0, cb = sizeof(val);
    bool regOk = false;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\VirtualAeroGlass\\DevHarness", 0,
                      KEY_READ | Native64RegFlag(), &hKey) == ERROR_SUCCESS) {
        if (RegQueryValueExW(hKey, L"EnableDevRpc", nullptr, &type, reinterpret_cast<LPBYTE>(&val), &cb) == ERROR_SUCCESS &&
            type == REG_DWORD && val == 1) {
            regOk = true;
        }
        RegCloseKey(hKey);
    }
    if (!regOk) return false;
    std::wstring marker = GetProgramDataVagDir() + L"\\dev_harness.enabled";
    DWORD attr = GetFileAttributesW(marker.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::string ReadInstalledDisplayDriverVersion();

std::string BuildStatusJson(bool& outChanged, bool forceKbRefresh = false) {
    auto ips = CollectGuestIPv4s();
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    int dpi = ReadGuestDpi();
    int activeDpi = ReadActiveSessionDpi();
    std::string drvVer = ReadInstalledDisplayDriverVersion();
    WindowsNTVersion nt = GetWindowsNTVersion();
    bool isVistaPlus = HasVistaKernel(nt);
    bool tls12 = isVistaPlus ? IsTls12Enabled() : false;
    bool kb7 = false, kbVista = false, kb4474419 = false, kb4490628 = false;
    QueryAllKbStatus(forceKbRefresh, kb7, kbVista, kb4474419, kb4490628);
    VirtioFsStatus vfs;
    {
        // Serialize pipe query, stale WebDAV cleanup, and SHChangeNotify transitions with HandleVirtioFsSharesUpdatedWorker
        // so an older snapshot can never rewind g_lastVirtioFsState or emit a spurious SHCNE_DRIVEREMOVED.
        std::lock_guard<std::mutex> lock(g_virtioFsSyncMutex);
        vfs = QueryVirtioFsStatus(false, false);
        if (!g_serviceMode.load() && (vfs.state == "active" || vfs.state == "idle")) {
            ClearStaleWebDavZDrive();
        }
        if (!g_lastVirtioFsState.empty() &&
            (g_lastVirtioFsState != vfs.state || g_lastVirtioFsShareCount != vfs.shareCount)) {
            NotifyExplorerVirtioFsDriveChange(g_lastVirtioFsState, g_lastVirtioFsShareCount,
                                              vfs.state, vfs.shareCount, vfs.mountPoint);
        }
        g_lastVirtioFsState = vfs.state;
        g_lastVirtioFsShareCount = vfs.shareCount;
    }
    std::string drive;
    std::string transport = "none";
    if (vfs.state == "active") {
        drive = vfs.mountPoint.empty() ? "Z:" : vfs.mountPoint;
        transport = "virtiofs";
    } else if (vfs.state == "idle") {
        drive = "";
        transport = "virtiofs";
    } else {
        drive = CurrentWebDavDrive();
        if (!drive.empty()) transport = "webdav";
    }
    std::string certBundleVer = ReadRootCertBundleVersion();
    bool tlsReboot = isVistaPlus ? IsTlsRebootPending() : false;
    bool installerRunning = IsGuestToolsInstallerRunning();
    bool updatesPending = IsGuestUpdatesPending();
    bool svcMode = g_serviceMode.load();
    bool devRpc = IsDevRpcEnabled();
    const char* osArch = Is64BitWindows() ? "x64" : "x86";
    const char* osProductType = (nt.productType != VER_NT_WORKSTATION) ? "server" : "workstation";

    std::string sig;
    for (const auto& ip : ips) { sig += ip; sig.push_back(','); }
    sig += "|" + std::to_string(w) + "x" + std::to_string(h) + "|" + drive +
           "|" + std::to_string(dpi) + "/" + std::to_string(activeDpi) +
           "|" + drvVer +
           "|" + nt.versionString + "." + std::to_string(nt.build) + "/" + osArch +
           "|" + (tls12 ? "1" : "0") +
           "|" + (kb7 ? "1" : "0") + (kbVista ? "1" : "0") + (kb4474419 ? "1" : "0") + (kb4490628 ? "1" : "0") +
           "|" + certBundleVer +
           "|" + (tlsReboot ? "1" : "0") +
           "|" + (installerRunning ? "1" : "0") +
           "|" + (updatesPending ? "1" : "0") +
           "|" + vfs.state + "/" + vfs.reason + "/" + std::to_string(vfs.shareCount) + "/" + transport +
           "|" + (svcMode ? "1" : "0") + (devRpc ? "1" : "0");
    {
        std::lock_guard<std::mutex> lock(g_statusSigMutex);
        outChanged = (sig != g_lastStatusSignature);
        if (outChanged) g_lastStatusSignature = sig;
    }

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
    j += ",\"os\":" + JsonEscape(FormatOsFriendlyName(nt));
    j += ",\"osVersion\":" + JsonEscape(nt.versionString);
    j += ",\"osMajor\":" + std::to_string(nt.major);
    j += ",\"osMinor\":" + std::to_string(nt.minor);
    j += ",\"osBuild\":" + std::to_string(nt.build);
    j += ",\"osServicePack\":" + std::to_string(nt.servicePackMajor);
    j += ",\"osProductType\":" + JsonEscape(osProductType);
    j += ",\"osArch\":" + JsonEscape(osArch);
    j += ",\"serviceMode\":" + std::string(svcMode ? "true" : "false");
    j += ",\"devRpcEnabled\":" + std::string(devRpc ? "true" : "false");
    j += ",\"tls12Enabled\":" + std::string(tls12 ? "true" : "false");
    j += ",\"tls12RegistryEnabled\":" + std::string(tls12 ? "true" : "false");
    j += ",\"kb3140245Present\":" + std::string(kb7 ? "true" : "false");
    j += ",\"kb4019276Present\":" + std::string(kbVista ? "true" : "false");
    j += ",\"kb4474419Present\":" + std::string(kb4474419 ? "true" : "false");
    j += ",\"kb4490628Present\":" + std::string(kb4490628 ? "true" : "false");
    j += ",\"guestUpdatesPending\":" + std::string(updatesPending ? "true" : "false");
    j += ",\"virtioFsState\":" + JsonEscape(vfs.state);
    j += ",\"virtioFsReason\":" + JsonEscape(vfs.reason);
    j += ",\"virtioFsShareCount\":" + std::to_string(vfs.shareCount);
    j += ",\"sharedFolderTransport\":" + JsonEscape(transport);
    j += ",\"rootCertBundleVersion\":" + JsonEscape(certBundleVer);
    j += ",\"tlsRebootRequired\":" + std::string(tlsReboot ? "true" : "false");
    j += ",\"installerRunning\":" + std::string(installerRunning ? "true" : "false") + "}";
    return j;
}

std::string ReadInstalledDisplayDriverVersion() {
    static const wchar_t* kDisplayClass =
        L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    static const GUID kGuidDevClassDisplay = {
        0x4d36e968u, 0xe325u, 0x11ceu, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}
    };
    const REGSAM regRead = KEY_READ | Native64RegFlag();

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
    auto toLowerCopy = [](const std::wstring& s) -> std::wstring {
        std::wstring low = s;
        for (auto& ch : low) ch = (wchar_t)towlower(ch);
        return low;
    };
    auto containsInsensitive = [&](const std::wstring& hay, const wchar_t* needle) -> bool {
        if (hay.empty()) return false;
        return toLowerCopy(hay).find(needle) != std::wstring::npos;
    };
    auto isInboxFallbackDriver = [&](const std::wstring& svc, const std::wstring& infPath) -> bool {
        std::wstring lowSvc = toLowerCopy(svc);
        std::wstring lowInf = toLowerCopy(infPath);
        if (lowSvc == L"vga" || lowSvc == L"vgasave" || lowSvc == L"basicdisplay") return true;
        if (lowInf == L"display.inf" || lowInf == L"basicdisplay.inf" || lowInf == L"vga.inf") return true;
        return false;
    };
    auto isVagDisplayDriver = [&](const std::wstring& svc,
                                  const std::wstring& infPath,
                                  const std::wstring& infSec,
                                  const std::wstring& matchId,
                                  const std::wstring& desc) -> bool {
        if (isInboxFallbackDriver(svc, infPath)) return false;
        std::wstring lowSvc = toLowerCopy(svc);
        std::wstring lowSec = toLowerCopy(infSec);
        if (lowSvc == L"viogpu3d" || lowSvc == L"vagvbe") return true;
        if (lowSec.rfind(L"viogpu3d_inst", 0) == 0 || lowSec.rfind(L"vagvbe", 0) == 0) return true;
        if (containsInsensitive(infPath, L"viogpu3d") || containsInsensitive(infPath, L"viogpu_xp")) return true;
        if (containsInsensitive(matchId, L"ven_1af4&dev_1050")) return true;
        if (containsInsensitive(desc, L"virtio") || containsInsensitive(desc, L"virtual aero glass")) return true;
        return false;
    };
    struct QuadVer {
        uint32_t p[4] = {0, 0, 0, 0};
        bool valid = false;
    };
    auto parseQuad = [](const std::wstring& s) -> QuadVer {
        QuadVer q;
        size_t i = 0;
        int part = 0;
        while (i < s.size() && (s[i] == L' ' || s[i] == L'\t')) ++i;
        if (i >= s.size()) return q;
        while (i < s.size() && part < 4) {
            if (s[i] < L'0' || s[i] > L'9') return QuadVer{};
            uint64_t val = 0;
            while (i < s.size() && s[i] >= L'0' && s[i] <= L'9') {
                val = val * 10u + (uint64_t)(s[i] - L'0');
                if (val > 0xFFFFFFFFULL) val = 0xFFFFFFFFULL;
                ++i;
            }
            q.p[part++] = (uint32_t)val;
            if (i < s.size()) {
                if (s[i] == L'.') {
                    ++i;
                    if (i >= s.size() || part >= 4) return QuadVer{};
                } else {
                    while (i < s.size() && (s[i] == L' ' || s[i] == L'\t')) ++i;
                    if (i < s.size()) return QuadVer{};
                }
            }
        }
        q.valid = (part > 0);
        return q;
    };
    auto isNewerQuad = [](const QuadVer& cand, const QuadVer& best) -> bool {
        if (!best.valid) return true;
        if (!cand.valid) return false;
        for (int k = 0; k < 4; ++k) {
            if (cand.p[k] != best.p[k]) return cand.p[k] > best.p[k];
        }
        return false;
    };
    auto updateBest = [&](std::string& bestStr, QuadVer& bestQ, const std::wstring& verW) {
        if (verW.empty()) return;
        QuadVer cq = parseQuad(verW);
        if (bestStr.empty() || isNewerQuad(cq, bestQ)) {
            bestStr = WideToUtf8(verW);
            bestQ = cq;
        }
    };
    auto readClassKeyDriverInfo = [&](const std::wstring& driverKey,
                                      std::wstring& outVer,
                                      std::wstring& outInf,
                                      std::wstring& outSec,
                                      std::wstring& outMatch,
                                      std::wstring& outDesc) -> bool {
        if (driverKey.empty()) return false;
        std::wstring path = L"SYSTEM\\CurrentControlSet\\Control\\Class\\" + driverKey;
        HKEY hClass = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, regRead, &hClass) != ERROR_SUCCESS) {
            return false;
        }
        outVer = readRegStr(hClass, L"DriverVersion");
        outInf = readRegStr(hClass, L"InfPath");
        outSec = readRegStr(hClass, L"InfSection");
        outMatch = readRegStr(hClass, L"MatchingDeviceId");
        outDesc = readRegStr(hClass, L"DriverDesc");
        RegCloseKey(hClass);
        return !outVer.empty();
    };

    // Tier 1: Query live physically-present Display devices via dynamically resolved
    // SetupAPI + CfgMgr32 (keeps static DLL import allowlist intact on XP..Win11).
    {
        struct VagSpDevInfoData {
            DWORD cbSize;
            GUID ClassGuid;
            DWORD DevInst;
            ULONG_PTR Reserved;
        };
        static_assert(sizeof(VagSpDevInfoData) == (sizeof(void*) == 8 ? 32 : 28),
                      "SP_DEVINFO_DATA ABI mismatch");

        typedef HANDLE(WINAPI *PFN_SetupDiGetClassDevsW)(const GUID*, PCWSTR, HWND, DWORD);
        typedef BOOL(WINAPI *PFN_SetupDiEnumDeviceInfo)(HANDLE, DWORD, VagSpDevInfoData*);
        typedef BOOL(WINAPI *PFN_SetupDiGetDeviceRegistryPropertyW)(
            HANDLE, const VagSpDevInfoData*, DWORD, PDWORD, PBYTE, DWORD, PDWORD);
        typedef BOOL(WINAPI *PFN_SetupDiGetDeviceInstanceIdW)(
            HANDLE, const VagSpDevInfoData*, PWSTR, DWORD, PDWORD);
        typedef BOOL(WINAPI *PFN_SetupDiDestroyDeviceInfoList)(HANDLE);
        typedef DWORD(WINAPI *PFN_CM_Get_DevNode_Status)(PULONG, PULONG, DWORD, ULONG);

        struct SetupApiFns {
            PFN_SetupDiGetClassDevsW getClassDevs = nullptr;
            PFN_SetupDiEnumDeviceInfo enumDeviceInfo = nullptr;
            PFN_SetupDiGetDeviceRegistryPropertyW getRegProp = nullptr;
            PFN_SetupDiGetDeviceInstanceIdW getInstId = nullptr;
            PFN_SetupDiDestroyDeviceInfoList destroyList = nullptr;
            PFN_CM_Get_DevNode_Status getDevNodeStatus = nullptr;
            bool ok = false;
        };
        static const SetupApiFns kApi = []() {
            SetupApiFns fn;
            HMODULE hSetup = LoadLibraryW(L"setupapi.dll");
            if (hSetup) {
                fn.getClassDevs = reinterpret_cast<PFN_SetupDiGetClassDevsW>(
                    GetProcAddress(hSetup, "SetupDiGetClassDevsW"));
                fn.enumDeviceInfo = reinterpret_cast<PFN_SetupDiEnumDeviceInfo>(
                    GetProcAddress(hSetup, "SetupDiEnumDeviceInfo"));
                fn.getRegProp = reinterpret_cast<PFN_SetupDiGetDeviceRegistryPropertyW>(
                    GetProcAddress(hSetup, "SetupDiGetDeviceRegistryPropertyW"));
                fn.getInstId = reinterpret_cast<PFN_SetupDiGetDeviceInstanceIdW>(
                    GetProcAddress(hSetup, "SetupDiGetDeviceInstanceIdW"));
                fn.destroyList = reinterpret_cast<PFN_SetupDiDestroyDeviceInfoList>(
                    GetProcAddress(hSetup, "SetupDiDestroyDeviceInfoList"));
                fn.ok = (fn.getClassDevs && fn.enumDeviceInfo && fn.getRegProp && fn.destroyList);
            }
            HMODULE hCfg = LoadLibraryW(L"cfgmgr32.dll");
            if (hCfg) {
                fn.getDevNodeStatus = reinterpret_cast<PFN_CM_Get_DevNode_Status>(
                    GetProcAddress(hCfg, "CM_Get_DevNode_Status"));
            }
            return fn;
        }();

        if (kApi.ok) {
            constexpr DWORD kDigcfPresent = 0x00000002u;
            constexpr DWORD kSpdrpService = 4u;
            constexpr DWORD kSpdrpDriver = 9u;
            constexpr ULONG kDnStarted = 0x00000008u;

            HANDLE hDevInfo = kApi.getClassDevs(&kGuidDevClassDisplay, nullptr, nullptr, kDigcfPresent);
            if (hDevInfo != INVALID_HANDLE_VALUE) {
                auto getDevPropStr = [&](const VagSpDevInfoData& d, DWORD prop) -> std::wstring {
                    DWORD type = 0, reqBytes = 0;
                    kApi.getRegProp(hDevInfo, &d, prop, &type, nullptr, 0, &reqBytes);
                    if (reqBytes < sizeof(wchar_t) || reqBytes > 4096) return L"";
                    std::wstring buf(reqBytes / sizeof(wchar_t), L'\0');
                    if (!kApi.getRegProp(hDevInfo, &d, prop, &type,
                                         reinterpret_cast<PBYTE>(buf.data()), reqBytes, nullptr)) {
                        return L"";
                    }
                    size_t nul = buf.find(L'\0');
                    if (nul != std::wstring::npos) buf.resize(nul);
                    return buf;
                };

                std::string bestActive, bestPresent;
                QuadVer bestActiveQ, bestPresentQ;
                VagSpDevInfoData devData = {};
                devData.cbSize = sizeof(devData);
                for (DWORD idx = 0; kApi.enumDeviceInfo(hDevInfo, idx, &devData); ++idx) {
                    std::wstring svc = getDevPropStr(devData, kSpdrpService);
                    std::wstring drvKey = getDevPropStr(devData, kSpdrpDriver);
                    if ((svc.empty() || drvKey.empty()) && kApi.getInstId) {
                        wchar_t instBuf[512] = {};
                        if (kApi.getInstId(hDevInfo, &devData, instBuf, 512, nullptr)) {
                            HKEY hEnum = nullptr;
                            std::wstring enumPath = std::wstring(L"SYSTEM\\CurrentControlSet\\Enum\\") + instBuf;
                            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, enumPath.c_str(), 0, regRead, &hEnum) == ERROR_SUCCESS) {
                                if (svc.empty()) svc = readRegStr(hEnum, L"Service");
                                if (drvKey.empty()) drvKey = readRegStr(hEnum, L"Driver");
                                RegCloseKey(hEnum);
                            }
                        }
                    }

                    std::wstring ver, infPath, infSec, matchId, desc;
                    if (!readClassKeyDriverInfo(drvKey, ver, infPath, infSec, matchId, desc)) continue;
                    if (!isVagDisplayDriver(svc, infPath, infSec, matchId, desc)) continue;

                    bool isStarted = false;
                    if (kApi.getDevNodeStatus) {
                        ULONG dnStatus = 0, dnProblem = 0;
                        if (kApi.getDevNodeStatus(&dnStatus, &dnProblem, devData.DevInst, 0) == 0 &&
                            (dnStatus & kDnStarted) != 0 && dnProblem == 0) {
                            isStarted = true;
                        }
                    }
                    if (isStarted) {
                        updateBest(bestActive, bestActiveQ, ver);
                    }
                    updateBest(bestPresent, bestPresentQ, ver);
                }
                kApi.destroyList(hDevInfo);
                if (!bestActive.empty()) return bestActive;
                if (!bestPresent.empty()) return bestPresent;
            }
        }
    }

    // Tier 2: Active kernel PnP service Enum bindings (volatile per-boot, excludes phantom class entries).
    {
        static const wchar_t* const kSvcNames[] = { L"VioGpu3D", L"vagvbe" };
        std::string bestSvcVer;
        QuadVer bestSvcQ;
        for (const wchar_t* svcName : kSvcNames) {
            std::wstring enumKeyPath = std::wstring(L"SYSTEM\\CurrentControlSet\\Services\\") + svcName + L"\\Enum";
            HKEY hSvcEnum = nullptr;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, enumKeyPath.c_str(), 0, regRead, &hSvcEnum) != ERROR_SUCCESS) {
                continue;
            }
            DWORD count = 0, type = 0, cb = sizeof(count);
            if (RegQueryValueExW(hSvcEnum, L"Count", nullptr, &type,
                                 reinterpret_cast<LPBYTE>(&count), &cb) == ERROR_SUCCESS &&
                type == REG_DWORD) {
                if (count > 32) count = 32;
                for (DWORD i = 0; i < count; ++i) {
                    wchar_t idxName[16] = {};
                    swprintf(idxName, 16, L"%lu", (unsigned long)i);
                    std::wstring instId = readRegStr(hSvcEnum, idxName);
                    if (instId.empty()) continue;
                    HKEY hInst = nullptr;
                    std::wstring instPath = L"SYSTEM\\CurrentControlSet\\Enum\\" + instId;
                    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, instPath.c_str(), 0, regRead, &hInst) != ERROR_SUCCESS) {
                        continue;
                    }
                    std::wstring drvKey = readRegStr(hInst, L"Driver");
                    RegCloseKey(hInst);
                    std::wstring ver, infPath, infSec, matchId, desc;
                    if (readClassKeyDriverInfo(drvKey, ver, infPath, infSec, matchId, desc) &&
                        isVagDisplayDriver(svcName, infPath, infSec, matchId, desc)) {
                        updateBest(bestSvcVer, bestSvcQ, ver);
                    }
                }
            }
            RegCloseKey(hSvcEnum);
        }
        if (!bestSvcVer.empty()) return bestSvcVer;
    }

    // Tier 3: Registry Display class fallback - enumerate all subkeys and pick the newest matching
    // version instead of stopping at a stale phantom 0000 subkey.
    HKEY rootKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDisplayClass, 0, regRead, &rootKey) != ERROR_SUCCESS) {
        return "";
    }
    std::string bestVersion;
    QuadVer bestQ;
    for (DWORD idx = 0; ; ++idx) {
        wchar_t sub[64] = {};
        DWORD subLen = 64;
        LONG rc = RegEnumKeyExW(rootKey, idx, sub, &subLen, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        HKEY subKey = nullptr;
        if (RegOpenKeyExW(rootKey, sub, 0, regRead, &subKey) != ERROR_SUCCESS) continue;
        std::wstring matchId = readRegStr(subKey, L"MatchingDeviceId");
        std::wstring infPath = readRegStr(subKey, L"InfPath");
        std::wstring infSec = readRegStr(subKey, L"InfSection");
        std::wstring desc = readRegStr(subKey, L"DriverDesc");
        std::wstring ver = readRegStr(subKey, L"DriverVersion");
        RegCloseKey(subKey);
        if (!ver.empty() && isVagDisplayDriver(L"", infPath, infSec, matchId, desc)) {
            updateBest(bestVersion, bestQ, ver);
        }
    }
    RegCloseKey(rootKey);
    return bestVersion;
}

void SendHelloAndStatus() {
    ResetStatusSignature();
    wchar_t host[256] = {}, user[256] = {};
    DWORD hLen = 256, uLen = 256;
    GetComputerNameW(host, &hLen);
    GetUserNameW(user, &uLen);

    WindowsNTVersion nt = GetWindowsNTVersion();
    std::string osName = FormatOsFriendlyName(nt);
    const char* osArch = Is64BitWindows() ? "x64" : "x86";
    const char* osProductType = (nt.productType != VER_NT_WORKSTATION) ? "server" : "workstation";
    bool isVistaPlus = HasVistaKernel(nt);

    std::string drvVer = ReadInstalledDisplayDriverVersion();
    int dpi = ReadGuestDpi();
    int activeDpi = ReadActiveSessionDpi();
    bool tls12 = isVistaPlus ? IsTls12Enabled() : false;
    bool kb7 = false, kbVista = false, kb4474419 = false, kb4490628 = false;
    QueryAllKbStatus(true, kb7, kbVista, kb4474419, kb4490628);
    VirtioFsStatus vfs;
    {
        std::lock_guard<std::mutex> lock(g_virtioFsSyncMutex);
        vfs = QueryVirtioFsStatus(false, false);
        if (!g_serviceMode.load() && (vfs.state == "active" || vfs.state == "idle")) {
            ClearStaleWebDavZDrive();
        }
        g_lastVirtioFsState = vfs.state;
        g_lastVirtioFsShareCount = vfs.shareCount;
    }
    std::string transport = (vfs.state == "active" || vfs.state == "idle")
                                ? "virtiofs"
                                : (!CurrentWebDavDrive().empty() ? "webdav" : "none");
    std::string certBundleVer = ReadRootCertBundleVersion();
    bool tlsReboot = isVistaPlus ? IsTlsRebootPending() : false;
    bool installerRunning = IsGuestToolsInstallerRunning();
    bool updatesPending = IsGuestUpdatesPending();

    std::string hello = "{\"type\":\"hello\",\"protocol\":1,\"version\":" +
        JsonEscape(kAgentVersion) + ",\"agentVersion\":" + JsonEscape(kAgentVersion) +
        ",\"driverVersion\":" + JsonEscape(drvVer) +
        ",\"os\":" + JsonEscape(osName) +
        ",\"osVersion\":" + JsonEscape(nt.versionString) +
        ",\"osMajor\":" + std::to_string(nt.major) +
        ",\"osMinor\":" + std::to_string(nt.minor) +
        ",\"osBuild\":" + std::to_string(nt.build) +
        ",\"osServicePack\":" + std::to_string(nt.servicePackMajor) +
        ",\"osProductType\":" + JsonEscape(osProductType) +
        ",\"osArch\":" + JsonEscape(osArch) +
        ",\"serviceMode\":" + std::string(g_serviceMode.load() ? "true" : "false") +
        ",\"devRpcEnabled\":" + std::string(IsDevRpcEnabled() ? "true" : "false") +
        ",\"hostname\":" + JsonEscape(WideToUtf8(host)) +
        ",\"user\":" + JsonEscape(WideToUtf8(user)) +
        ",\"dpi\":" + std::to_string(dpi) +
        ",\"activeDpi\":" + std::to_string(activeDpi) +
        ",\"tls12Enabled\":" + std::string(tls12 ? "true" : "false") +
        ",\"tls12RegistryEnabled\":" + std::string(tls12 ? "true" : "false") +
        ",\"kb3140245Present\":" + std::string(kb7 ? "true" : "false") +
        ",\"kb4019276Present\":" + std::string(kbVista ? "true" : "false") +
        ",\"kb4474419Present\":" + std::string(kb4474419 ? "true" : "false") +
        ",\"kb4490628Present\":" + std::string(kb4490628 ? "true" : "false") +
        ",\"guestUpdatesPending\":" + std::string(updatesPending ? "true" : "false") +
        ",\"virtioFsState\":" + JsonEscape(vfs.state) +
        ",\"virtioFsReason\":" + JsonEscape(vfs.reason) +
        ",\"virtioFsShareCount\":" + std::to_string(vfs.shareCount) +
        ",\"sharedFolderTransport\":" + JsonEscape(transport) +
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
    if (!g_gdiplusReady.load()) return false;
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
            // Convert PNG to bottom-up 32bpp CF_DIB for universal Windows app compatibility (Paint, WordPad, etc.)
            if (g_gdiplusReady.load()) {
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

std::wstring ResolveLocalizedWebDavLabel() {
    LANGID langId = GetUserDefaultUILanguage();
    if (langId == 0) langId = GetSystemDefaultUILanguage();
    switch (PRIMARYLANGID(langId)) {
        case LANG_CHINESE: {
            WORD sub = SUBLANGID(langId);
            if (sub == SUBLANG_CHINESE_TRADITIONAL ||
                sub == SUBLANG_CHINESE_HONGKONG ||
                sub == SUBLANG_CHINESE_MACAU) {
                return L"Mac \x5171\x4EAB\x8CC7\x6599\x593E";
            }
            return L"Mac \x5171\x4EAB\x6587\x4EF6\x5939";
        }
        case LANG_JAPANESE:   return L"Mac \x5171\x6709\x30D5\x30A9\x30EB\x30C0";
        case LANG_KOREAN:     return L"Mac \xACF5\xC720 \xD3F4\xB354";
        case LANG_GERMAN:     return L"Mac-Freigaben";
        case LANG_FRENCH:     return L"Partages Mac";
        case LANG_SPANISH:    return L"Archivos de Mac";
        case LANG_PORTUGUESE: return L"Pastas do Mac";
        case LANG_ITALIAN:    return L"Condivisioni Mac";
        case LANG_RUSSIAN:    return L"\x041E\x0431\x0449\x0438\x0435 \x043F\x0430\x043F\x043A\x0438 Mac";
        default:              return L"Mac Shared Folders";
    }
}

void ApplyWebDavLocalizedDriveLabel(const std::wstring& uncTarget) {
    if (g_serviceMode.load() || uncTarget.size() < 4 || uncTarget[0] != L'\\' || uncTarget[1] != L'\\') {
        return;
    }
    std::wstring mpKey = uncTarget;
    for (auto& ch : mpKey) {
        if (ch == L'\\') ch = L'#';
    }
    std::wstring regPath =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\MountPoints2\\" + mpKey;
    HKEY hk = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, regPath.c_str(), 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &hk, nullptr) == ERROR_SUCCESS) {
        std::wstring label = ResolveLocalizedWebDavLabel();
        RegSetValueExW(hk, L"_LabelFromReg", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(label.c_str()),
                       static_cast<DWORD>((label.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(hk);
    }
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, L"Z:\\", nullptr);
    NotifyComputerFolderUpdated();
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
        if (GetDriveTypeW(L"Z:\\") == DRIVE_REMOTE || !CurrentWebDavDrive().empty()) {
            DWORD rc = WNetCancelConnection2W(L"Z:", CONNECT_UPDATE_PROFILE, TRUE);
            if (rc != NO_ERROR && rc != ERROR_NOT_CONNECTED) {
                rc = WNetCancelConnection2W(L"Z:", 0, TRUE);
            }
            if (rc != NO_ERROR && rc != ERROR_NOT_CONNECTED) {
                ok = false;
                errMsg = "WNetCancelConnection2W error " + std::to_string(rc);
            } else {
                for (int i = 0; i < 10 && !CurrentWebDavDrive().empty(); ++i) {
                    Sleep(30);
                }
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
                ApplyWebDavLocalizedDriveLabel(uncTarget);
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
        } else {
            ApplyWebDavLocalizedDriveLabel(uncTarget);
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

void HandleVirtioFsSharesUpdatedWorker(uint64_t generation, int64_t expectedCount) {
    (void)expectedCount;
    VirtioFsStatus st;
    std::string prevState;
    int prevCount = 0;
    {
        std::lock_guard<std::mutex> lock(g_virtioFsSyncMutex);
        prevState = g_lastVirtioFsState;
        prevCount = g_lastVirtioFsShareCount;
        // Query/sync VirtioFsSvc FIRST (LocalSystem \GLOBAL??\Z: never collides with per-session WebDAV Z:)
        // so we NEVER tear down a working WebDAV fallback when VirtIO-FS is unavailable.
        st = QueryVirtioFsStatus(/*syncFirst=*/true, /*forceKbRefresh=*/false);
        if (!g_serviceMode.load() && (st.state == "active" || st.state == "idle")) {
            ClearStaleWebDavZDrive();
        }
        NotifyExplorerVirtioFsDriveChange(prevState, prevCount, st.state, st.shareCount, st.mountPoint);
        g_lastVirtioFsState = st.state;
        g_lastVirtioFsShareCount = st.shareCount;
    }

    bool ok = (st.state == "active" || st.state == "idle");
    std::string drive = (st.state == "active") ? (st.mountPoint.empty() ? "Z:" : st.mountPoint) : "";
    std::string transport = ok ? "virtiofs" : (!CurrentWebDavDrive().empty() ? "webdav" : "none");
    std::string errMsg = ok ? "" : (st.reason.empty() ? "virtiofs-unavailable" : st.reason);

    EnqueueMessage("{\"type\":\"virtiofs-shares-updated-result\",\"ok\":" + std::string(ok ? "true" : "false") +
                   ",\"generation\":" + std::to_string(generation) +
                   ",\"state\":" + JsonEscape(st.state) +
                   ",\"reason\":" + JsonEscape(st.reason) +
                   ",\"shareCount\":" + std::to_string(st.shareCount) +
                   ",\"virtioFsState\":" + JsonEscape(st.state) +
                   ",\"virtioFsReason\":" + JsonEscape(st.reason) +
                   ",\"virtioFsShareCount\":" + std::to_string(st.shareCount) +
                   ",\"sharedFolderTransport\":" + JsonEscape(transport) +
                   ",\"drive\":" + JsonEscape(drive) +
                   ",\"error\":" + JsonEscape(errMsg) + "}");

    ResetStatusSignature();
    bool changed = false;
    EnqueueMessage(BuildStatusJson(changed, false));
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
    dpi = ClampDpiForCurrentOs(dpi);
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

// ---------------- Gated Dev Harness RPC (OFF by default in production) ----------------

std::string DecodeConsoleBytesToUtf8(const std::string& raw, std::string& outEncoding) {
    if (raw.empty()) {
        outEncoding = "utf8";
        return "";
    }
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), (int)raw.size(), nullptr, 0);
    if (wlen > 0) {
        outEncoding = "utf8";
        return raw;
    }
    UINT cp = GetOEMCP();
    wlen = MultiByteToWideChar(cp, 0, raw.data(), (int)raw.size(), nullptr, 0);
    if (wlen <= 0) {
        cp = CP_ACP;
        wlen = MultiByteToWideChar(cp, 0, raw.data(), (int)raw.size(), nullptr, 0);
    }
    if (wlen <= 0) {
        outEncoding = "raw";
        return raw;
    }
    std::wstring w(wlen, L'\0');
    MultiByteToWideChar(cp, 0, raw.data(), (int)raw.size(), &w[0], wlen);
    outEncoding = "oem";
    return WideToUtf8(w);
}

struct Sha256Ctx {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t data[64];
    size_t datalen;

    void Init() {
        datalen = 0;
        bitlen = 0;
        state[0] = 0x6a09e667u; state[1] = 0xbb67ae85u; state[2] = 0x3c6ef372u; state[3] = 0xa54ff53au;
        state[4] = 0x510e527fu; state[5] = 0x9b05688cu; state[6] = 0x1f83d9abu; state[7] = 0x5be0cd19u;
    }

    static inline uint32_t Rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

    void Transform() {
        static const uint32_t k[64] = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
        };
        uint32_t m[64];
        for (int i = 0, j = 0; i < 16; ++i, j += 4) {
            m[i] = ((uint32_t)data[j] << 24) | ((uint32_t)data[j + 1] << 16) |
                   ((uint32_t)data[j + 2] << 8) | ((uint32_t)data[j + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = Rotr(m[i - 15], 7) ^ Rotr(m[i - 15], 18) ^ (m[i - 15] >> 3);
            uint32_t s1 = Rotr(m[i - 2], 17) ^ Rotr(m[i - 2], 19) ^ (m[i - 2] >> 10);
            m[i] = m[i - 16] + s0 + m[i - 7] + s1;
        }
        uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t s1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = h + s1 + ch + k[i] + m[i];
            uint32_t s0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = s0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    }

    void Update(const uint8_t* bytes, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            data[datalen++] = bytes[i];
            if (datalen == 64) {
                Transform();
                bitlen += 512;
                datalen = 0;
            }
        }
    }

    std::string FinalHex() {
        size_t i = datalen;
        if (datalen < 56) {
            data[i++] = 0x80;
            while (i < 56) data[i++] = 0x00;
        } else {
            data[i++] = 0x80;
            while (i < 64) data[i++] = 0x00;
            Transform();
            memset(data, 0, 56);
        }
        bitlen += (uint64_t)datalen * 8ULL;
        for (int k = 0; k < 8; ++k) {
            data[63 - k] = (uint8_t)((bitlen >> (k * 8)) & 0xFFu);
        }
        Transform();
        static const char hex[] = "0123456789abcdef";
        std::string out(64, '0');
        for (int w = 0; w < 8; ++w) {
            for (int b = 0; b < 4; ++b) {
                uint8_t byteVal = (uint8_t)((state[w] >> (24 - b * 8)) & 0xFFu);
                out[(w * 4 + b) * 2] = hex[byteVal >> 4];
                out[(w * 4 + b) * 2 + 1] = hex[byteVal & 0x0Fu];
            }
        }
        return out;
    }
};

void ReadPipeToStringBounded(HANDLE hPipe, std::string* out, size_t maxBytes) {
    char buf[4096];
    DWORD readBytes = 0;
    while (ReadFile(hPipe, buf, sizeof(buf), &readBytes, nullptr) && readBytes > 0) {
        if (out->size() < maxBytes) {
            size_t take = std::min<size_t>((size_t)readBytes, maxBytes - out->size());
            out->append(buf, take);
        }
    }
}

struct CapturedProcessResult {
    bool started = false;
    DWORD startError = 0;
    bool timedOut = false;
    DWORD exitCode = 1;
    std::string rawOut;
    std::string rawErr;
};

CapturedProcessResult RunCapturedProcessWithJob(
    const std::wstring& commandLine,
    const std::wstring& cwd,
    DWORD timeoutMs,
    bool mergeStderrToStdout,
    size_t maxPipeBytes) {
    CapturedProcessResult res;
    if (commandLine.empty()) {
        res.startError = ERROR_INVALID_PARAMETER;
        return res;
    }

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE outRd = nullptr, outWr = nullptr, errRd = nullptr, errWr = nullptr;
    if (!CreatePipe(&outRd, &outWr, &sa, 0)) {
        res.startError = GetLastError();
        return res;
    }
    SetHandleInformation(outRd, HANDLE_FLAG_INHERIT, 0);
    if (!mergeStderrToStdout) {
        if (!CreatePipe(&errRd, &errWr, &sa, 0)) {
            res.startError = GetLastError();
            CloseHandle(outRd);
            CloseHandle(outWr);
            return res;
        }
        SetHandleInformation(errRd, HANDLE_FLAG_INHERIT, 0);
    }

    HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
    if (hJob) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    // Bind stdin to a closed anonymous pipe (FILE_TYPE_PIPE -> immediate EOF)
    // so .NET / PowerShell children see Console.IsInputRedirected == true and
    // never hang (L"NUL" reports FILE_TYPE_CHAR, which still blocks bare
    // `powershell -Command ...` without `-InputFormat None` / piped stdin).
    HANDLE hStdinIn = INVALID_HANDLE_VALUE;
    HANDLE hStdinWr = nullptr;
    if (CreatePipe(&hStdinIn, &hStdinWr, &sa, 0)) {
        SetHandleInformation(hStdinWr, HANDLE_FLAG_INHERIT, 0);
        CloseHandle(hStdinWr);
        hStdinWr = nullptr;
    } else {
        hStdinIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = outWr;
    si.hStdError = mergeStderrToStdout ? outWr : errWr;
    si.hStdInput = (hStdinIn != INVALID_HANDLE_VALUE) ? hStdinIn : INVALID_HANDLE_VALUE;

    PROCESS_INFORMATION pi = {};
    std::wstring mutableCmd = commandLine;
    DWORD createFlags = CREATE_NO_WINDOW | CREATE_SUSPENDED | (hJob ? CREATE_BREAKAWAY_FROM_JOB : 0);
    BOOL started = CreateProcessW(
        nullptr, &mutableCmd[0], nullptr, nullptr, TRUE, createFlags,
        nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    if (!started && (createFlags & CREATE_BREAKAWAY_FROM_JOB)) {
        // Pre-Win8 parent jobs without BREAKAWAY_OK reject CREATE_BREAKAWAY_FROM_JOB; retry without it.
        mutableCmd = commandLine;
        started = CreateProcessW(
            nullptr, &mutableCmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
            nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    }
    if (hStdinIn != INVALID_HANDLE_VALUE) CloseHandle(hStdinIn);
    CloseHandle(outWr);
    if (errWr) CloseHandle(errWr);

    if (!started) {
        res.startError = GetLastError();
        if (hJob) CloseHandle(hJob);
        CloseHandle(outRd);
        if (errRd) CloseHandle(errRd);
        return res;
    }

    res.started = true;
    bool inJob = false;
    if (hJob) {
        inJob = (AssignProcessToJobObject(hJob, pi.hProcess) != FALSE);
    }
    ResumeThread(pi.hThread);

    std::thread tOut(ReadPipeToStringBounded, outRd, &res.rawOut, maxPipeBytes);
    std::thread tErr;
    if (errRd) {
        tErr = std::thread(ReadPipeToStringBounded, errRd, &res.rawErr, maxPipeBytes);
    }

    DWORD waitRc = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (waitRc == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &res.exitCode);
    } else {
        res.timedOut = true;
        res.exitCode = 124;
        if (inJob && hJob) {
            TerminateJobObject(hJob, 124);
        }
        TerminateProcess(pi.hProcess, 124);
        WaitForSingleObject(pi.hProcess, 5000);
    }

    // Closing hJob (KILL_ON_JOB_CLOSE) terminates any surviving detached grandchildren still
    // holding inherited pipe handles so reader threads never deadlock in ReadFile.
    if (hJob) CloseHandle(hJob);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (tOut.joinable()) tOut.join();
    if (tErr.joinable()) tErr.join();
    CloseHandle(outRd);
    if (errRd) CloseHandle(errRd);
    return res;
}

static const wchar_t* const kDevExecPipeName = L"\\\\.\\pipe\\VAGDevExecSvc";
static constexpr DWORD kPipeRejectRemoteClientsFlag = 0x00000008u; // PIPE_REJECT_REMOTE_CLIENTS (Vista+)

bool IsCurrentProcessElevated() {
    if (g_serviceMode.load()) return true;
    HANDLE hTok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hTok)) return false;
    bool elevated = false;
    if (HasVistaKernel(GetWindowsNTVersion())) {
        TOKEN_ELEVATION te = {};
        DWORD retLen = 0;
        if (GetTokenInformation(hTok, TokenElevation, &te, sizeof(te), &retLen)) {
            elevated = (te.TokenIsElevated != 0);
        }
    } else {
        // Pre-Vista (XP / Win2k): no UAC split tokens; check local Administrators membership.
        SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
        PSID adminSid = nullptr;
        if (AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                     DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminSid)) {
            BOOL isMember = FALSE;
            if (CheckTokenMembership(nullptr, adminSid, &isMember) && isMember) {
                elevated = true;
            }
            FreeSid(adminSid);
        }
    }
    CloseHandle(hTok);
    return elevated;
}

std::string ExecuteDevExecJson(const std::string& id, const std::string& command, const std::string& cwd,
                               bool shell, int64_t rawTimeoutMs) {
    if (command.empty()) {
        return "{\"type\":\"exec-result\",\"id\":" + JsonEscape(id) +
               ",\"ok\":false,\"error\":\"Empty command\"}";
    }
    DWORD timeoutMs = 60000;
    if (rawTimeoutMs > 0) {
        timeoutMs = (rawTimeoutMs > 600000) ? 600000u : (DWORD)rawTimeoutMs;
    }
    static constexpr size_t kMaxPipeBytes = 256 * 1024;

    std::wstring cmdW = Utf8ToWide(command);
    if (shell) {
        cmdW = L"\"" + GetNativeSystem32Path(L"cmd.exe") + L"\" /c " + cmdW;
    }
    std::wstring cwdW = cwd.empty() ? std::wstring() : Utf8ToWide(cwd);

    CapturedProcessResult res = RunCapturedProcessWithJob(cmdW, cwdW, timeoutMs, false, kMaxPipeBytes);
    if (!res.started) {
        return "{\"type\":\"exec-result\",\"id\":" + JsonEscape(id) +
               ",\"ok\":false,\"error\":\"CreateProcessW failed (" + std::to_string(res.startError) + ")\"}";
    }

    std::string encOut, encErr;
    std::string utf8Out = DecodeConsoleBytesToUtf8(res.rawOut, encOut);
    std::string utf8Err = DecodeConsoleBytesToUtf8(res.rawErr, encErr);

    return "{\"type\":\"exec-result\",\"id\":" + JsonEscape(id) +
           ",\"ok\":" + std::string(res.timedOut ? "false" : "true") +
           ",\"exitCode\":" + std::to_string(res.exitCode) +
           ",\"timedOut\":" + std::string(res.timedOut ? "true" : "false") +
           ",\"stdoutEncoding\":" + JsonEscape(encOut) +
           ",\"stderrEncoding\":" + JsonEscape(encErr) +
           ",\"stdout\":" + JsonEscape(utf8Out) +
           ",\"stderr\":" + JsonEscape(utf8Err) + "}";
}

bool ForwardDevRpcToElevatedService(const std::string& reqJsonLine, std::string& outRespLine, std::string& outErr) {
    HANDLE hPipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 15; ++attempt) {
        hPipe = CreateFileW(
            kDevExecPipeName,
            FILE_GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES,
            0,
            nullptr,
            OPEN_EXISTING,
            SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
            nullptr);
        if (hPipe != INVALID_HANDLE_VALUE) break;
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(kDevExecPipeName, 200);
            continue;
        }
        outErr = "Elevated DevExec service unavailable (VAGGuestAgentService pipe err=" + std::to_string(err) + ")";
        return false;
    }
    if (hPipe == INVALID_HANDLE_VALUE) {
        outErr = "Elevated DevExec service busy/unavailable";
        return false;
    }

    std::string wire = reqJsonLine;
    if (wire.empty() || wire.back() != '\n') wire.push_back('\n');
    size_t off = 0;
    while (off < wire.size()) {
        DWORD written = 0;
        if (!WriteFile(hPipe, wire.data() + off, (DWORD)(wire.size() - off), &written, nullptr) || written == 0) {
            DWORD err = GetLastError();
            CloseHandle(hPipe);
            outErr = "Write to elevated DevExec pipe failed (" + std::to_string(err) + ")";
            return false;
        }
        off += written;
    }
    FlushFileBuffers(hPipe);

    std::string resp;
    char buf[4096];
    static constexpr size_t kMaxPipeRespBytes = 1024 * 1024;
    while (resp.size() < kMaxPipeRespBytes) {
        DWORD got = 0;
        if (!ReadFile(hPipe, buf, sizeof(buf), &got, nullptr) || got == 0) break;
        resp.append(buf, got);
        size_t nl = resp.find('\n');
        if (nl != std::string::npos) {
            resp.resize(nl);
            break;
        }
    }
    CloseHandle(hPipe);
    if (!resp.empty() && resp.back() == '\r') resp.pop_back();
    if (resp.empty()) {
        outErr = "Empty response from elevated DevExec service";
        return false;
    }
    outRespLine = std::move(resp);
    return true;
}

void HandleDevExecWorker(std::string id, std::string command, std::string cwd, bool shell,
                         bool elevated, int64_t rawTimeoutMs) {
    if (elevated && !IsCurrentProcessElevated()) {
        std::string req = "{\"type\":\"dev-exec\",\"id\":" + JsonEscape(id) +
                          ",\"command\":" + JsonEscape(command) +
                          ",\"cwd\":" + JsonEscape(cwd) +
                          ",\"shell\":" + std::string(shell ? "true" : "false") +
                          ",\"timeoutMs\":" + std::to_string(rawTimeoutMs) + "}";
        std::string resp, err;
        if (ForwardDevRpcToElevatedService(req, resp, err)) {
            EnqueueMessage(resp);
        } else {
            EnqueueMessage("{\"type\":\"exec-result\",\"id\":" + JsonEscape(id) +
                           ",\"ok\":false,\"error\":" + JsonEscape(err) + "}");
        }
        return;
    }
    EnqueueMessage(ExecuteDevExecJson(id, command, cwd, shell, rawTimeoutMs));
}

void HandleStageHttpWorker(std::string id, std::string urlUtf8, std::string destUtf8, std::string expectedSha256) {
    std::wstring urlW = Utf8ToWide(urlUtf8);
    std::wstring destW = Utf8ToWide(destUtf8);
    URL_COMPONENTS uc = {};
    wchar_t host[256] = {};
    wchar_t path[2048] = {};
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(urlW.c_str(), (DWORD)urlW.size(), 0, &uc) || !host[0] || destW.empty() ||
        (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS)) {
        EnqueueMessage("{\"type\":\"stage-result\",\"id\":" + JsonEscape(id) +
                       ",\"ok\":false,\"error\":\"Invalid http/https url or dest\"}");
        return;
    }

    HINTERNET hSession = WinHttpOpen(L"VAGGuestAgent/2.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (hSession) {
        WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 60000);
    }
    HINTERNET hConnect = hSession ? WinHttpConnect(hSession, host, uc.nPort, 0) : nullptr;
    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = hConnect ? WinHttpOpenRequest(hConnect, L"GET", path[0] ? path : L"/",
                                                   nullptr, WINHTTP_NO_REFERER,
                                                   WINHTTP_DEFAULT_ACCEPT_TYPES, flags) : nullptr;
    bool ok = false;
    std::string err;
    uint64_t totalBytes = 0;
    std::string actualSha;

    if (!hReq) {
        err = "WinHttp init failed (" + std::to_string(GetLastError()) + ")";
    } else if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
               !WinHttpReceiveResponse(hReq, nullptr)) {
        err = "WinHttp request failed (" + std::to_string(GetLastError()) + ")";
    } else {
        DWORD status = 0, statusSize = sizeof(status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        if (status < 200 || status >= 300) {
            err = "HTTP " + std::to_string(status);
        } else {
            size_t slash = destW.rfind(L'\\');
            if (slash != std::wstring::npos) EnsureDirectories(destW.substr(0, slash));
            uint64_t tmpSeq = g_stageTmpSeq.fetch_add(1) + 1;
            std::wstring tmpPath = destW + L".vagtmp." + std::to_wstring(GetCurrentProcessId()) +
                                   L"." + std::to_wstring(tmpSeq);
            HANDLE hFile = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hFile == INVALID_HANDLE_VALUE) {
                err = "CreateFileW failed (" + std::to_string(GetLastError()) + ")";
            } else {
                Sha256Ctx sha;
                sha.Init();
                std::vector<uint8_t> buf(65536);
                ok = true;
                while (true) {
                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(hReq, &avail)) { err = "WinHttpQueryDataAvailable failed"; ok = false; break; }
                    if (avail == 0) break;
                    DWORD toRead = (DWORD)std::min<size_t>((size_t)avail, buf.size());
                    DWORD readBytes = 0;
                    if (!WinHttpReadData(hReq, buf.data(), toRead, &readBytes)) { err = "WinHttpReadData failed"; ok = false; break; }
                    if (readBytes == 0) break;
                    DWORD written = 0;
                    if (!WriteFile(hFile, buf.data(), readBytes, &written, nullptr) || written != readBytes) {
                        err = "WriteFile failed"; ok = false; break;
                    }
                    sha.Update(buf.data(), readBytes);
                    totalBytes += written;
                }
                CloseHandle(hFile);
                if (ok) {
                    actualSha = sha.FinalHex();
                    if (!expectedSha256.empty()) {
                        std::string wantLow = expectedSha256;
                        for (char& c : wantLow) c = (char)tolower((unsigned char)c);
                        if (wantLow != actualSha) {
                            ok = false;
                            err = "SHA-256 mismatch (expected " + wantLow + ", got " + actualSha + ")";
                        }
                    }
                }
                if (ok) {
                    if (!MoveFileExW(tmpPath.c_str(), destW.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                        ok = false;
                        err = "MoveFileExW failed (" + std::to_string(GetLastError()) + ")";
                        DeleteFileW(tmpPath.c_str());
                    }
                } else {
                    DeleteFileW(tmpPath.c_str());
                }
            }
        }
    }

    if (hReq) WinHttpCloseHandle(hReq);
    if (hConnect) WinHttpCloseHandle(hConnect);
    if (hSession) WinHttpCloseHandle(hSession);

    EnqueueMessage("{\"type\":\"stage-result\",\"id\":" + JsonEscape(id) +
                   ",\"ok\":" + std::string(ok ? "true" : "false") +
                   ",\"bytes\":" + std::to_string(totalBytes) +
                   ",\"sha256\":" + JsonEscape(actualSha) +
                   ",\"dest\":" + JsonEscape(destUtf8) +
                   ",\"error\":" + JsonEscape(err) + "}");
}

void HandleQueryEventsWorker(std::string id, std::string logName, int maxCount) {
    if (logName.empty()) logName = "System";
    if (maxCount <= 0) maxCount = 20;
    if (maxCount > 100) maxCount = 100;

    HANDLE hLog = OpenEventLogW(nullptr, Utf8ToWide(logName).c_str());
    if (!hLog) {
        EnqueueMessage("{\"type\":\"events-result\",\"id\":" + JsonEscape(id) +
                       ",\"ok\":false,\"error\":\"OpenEventLogW failed (" + std::to_string(GetLastError()) + ")\"}");
        return;
    }

    std::vector<uint8_t> buf(64 * 1024);
    std::string eventsJson = "[";
    int collected = 0;
    DWORD readBytes = 0, minBytes = 0;
    while (collected < maxCount &&
           ReadEventLogW(hLog, EVENTLOG_BACKWARDS_READ | EVENTLOG_SEQUENTIAL_READ, 0,
                         buf.data(), (DWORD)buf.size(), &readBytes, &minBytes)) {
        DWORD offset = 0;
        while (offset + sizeof(EVENTLOGRECORD) <= readBytes && collected < maxCount) {
            const auto* rec = reinterpret_cast<const EVENTLOGRECORD*>(buf.data() + offset);
            if (rec->Length < sizeof(EVENTLOGRECORD) || offset + rec->Length > readBytes) break;
            const wchar_t* srcW = reinterpret_cast<const wchar_t*>(buf.data() + offset + sizeof(EVENTLOGRECORD));
            size_t maxChars = (rec->Length - sizeof(EVENTLOGRECORD)) / sizeof(wchar_t);
            size_t srcLen = wcsnlen(srcW, maxChars);
            std::string srcUtf8 = WideToUtf8(std::wstring(srcW, srcLen));
            if (collected > 0) eventsJson.push_back(',');
            eventsJson += "{\"record\":" + std::to_string(rec->RecordNumber) +
                          ",\"eventId\":" + std::to_string(rec->EventID & 0xFFFFu) +
                          ",\"type\":" + std::to_string(rec->EventType) +
                          ",\"time\":" + std::to_string(rec->TimeGenerated) +
                          ",\"source\":" + JsonEscape(srcUtf8) + "}";
            ++collected;
            offset += rec->Length;
        }
    }
    eventsJson.push_back(']');
    CloseEventLog(hLog);

    EnqueueMessage("{\"type\":\"events-result\",\"id\":" + JsonEscape(id) +
                   ",\"ok\":true,\"log\":" + JsonEscape(logName) +
                   ",\"count\":" + std::to_string(collected) +
                   ",\"events\":" + eventsJson + "}");
}

bool IsSafeQuotedWinPathUtf8(const std::string& s) {
    if (s.empty() || s.size() > 32767) return false;
    for (unsigned char c : s) {
        if (c < 0x20 || c == '"' || c == 0x7f) return false;
    }
    if (s.back() == '\\') return false;
    return true;
}

std::string ExecuteInstallDriverJson(const std::string& id, const std::string& infUtf8, const std::string& certUtf8) {
    if (!IsSafeQuotedWinPathUtf8(infUtf8)) {
        return "{\"type\":\"install-driver-result\",\"id\":" + JsonEscape(id) +
               ",\"ok\":false,\"error\":\"Invalid or missing inf path\"}";
    }
    if (!certUtf8.empty() && !IsSafeQuotedWinPathUtf8(certUtf8)) {
        return "{\"type\":\"install-driver-result\",\"id\":" + JsonEscape(id) +
               ",\"ok\":false,\"error\":\"Invalid cert path\"}";
    }
    if (!certUtf8.empty()) {
        std::vector<uint8_t> raw;
        if (ReadBinaryFile(Utf8ToWide(certUtf8), raw) && !raw.empty()) {
            for (const wchar_t* storeName : {L"ROOT", L"TrustedPublisher"}) {
                HCERTSTORE st = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                              CERT_SYSTEM_STORE_LOCAL_MACHINE, storeName);
                if (st) {
                    AddDerOrPemCertToStore(st, raw);
                    CertCloseStore(st, 0);
                }
            }
        }
    }

    std::wstring pnpUtil = GetNativeSystem32Path(L"pnputil.exe");
    DWORD pnpAttr = GetFileAttributesW(pnpUtil.c_str());
    bool hasPnpUtil = (pnpAttr != INVALID_FILE_ATTRIBUTES && !(pnpAttr & FILE_ATTRIBUTE_DIRECTORY));
    std::wstring cmdW;
    if (hasPnpUtil) {
        cmdW = L"\"" + pnpUtil + L"\" -i -a \"" + Utf8ToWide(infUtf8) + L"\"";
    } else {
        cmdW = L"\"" + GetNativeSystem32Path(L"rundll32.exe") + L"\" setupapi.dll,InstallHinfSection DefaultInstall 132 \"" +
               Utf8ToWide(infUtf8) + L"\"";
    }

    CapturedProcessResult res = RunCapturedProcessWithJob(cmdW, std::wstring(), 180000, true, 128 * 1024);
    if (!res.started) {
        return "{\"type\":\"install-driver-result\",\"id\":" + JsonEscape(id) +
               ",\"ok\":false,\"error\":\"CreateProcessW failed (" + std::to_string(res.startError) + ")\"}";
    }

    std::string enc;
    std::string utf8Out = DecodeConsoleBytesToUtf8(res.rawOut, enc);
    bool ok = !res.timedOut && (res.exitCode == 0 || res.exitCode == 259 || res.exitCode == 3010);
    bool needsReboot = !res.timedOut && (res.exitCode == 3010);
    return "{\"type\":\"install-driver-result\",\"id\":" + JsonEscape(id) +
           ",\"ok\":" + std::string(ok ? "true" : "false") +
           ",\"exitCode\":" + std::to_string(res.exitCode) +
           ",\"timedOut\":" + std::string(res.timedOut ? "true" : "false") +
           ",\"needsReboot\":" + std::string(needsReboot ? "true" : "false") +
           ",\"output\":" + JsonEscape(utf8Out) + "}";
}

void HandleInstallDriverWorker(std::string id, std::string infUtf8, std::string certUtf8, bool elevated) {
    if (elevated && !IsCurrentProcessElevated()) {
        std::string req = "{\"type\":\"install_driver\",\"id\":" + JsonEscape(id) +
                          ",\"inf\":" + JsonEscape(infUtf8) +
                          ",\"cert\":" + JsonEscape(certUtf8) + "}";
        std::string resp, err;
        if (ForwardDevRpcToElevatedService(req, resp, err)) {
            EnqueueMessage(resp);
        } else {
            EnqueueMessage("{\"type\":\"install-driver-result\",\"id\":" + JsonEscape(id) +
                           ",\"ok\":false,\"error\":" + JsonEscape(err) + "}");
        }
        return;
    }
    EnqueueMessage(ExecuteInstallDriverJson(id, infUtf8, certUtf8));
}

bool PipeReadChunkOverlapped(HANDLE hPipe, HANDLE hEv, void* buf, DWORD bufSize, DWORD timeoutMs, DWORD& outGot) {
    outGot = 0;
    ResetEvent(hEv);
    OVERLAPPED ov = {};
    ov.hEvent = hEv;
    DWORD got = 0;
    if (ReadFile(hPipe, buf, bufSize, &got, &ov)) {
        outGot = got;
        return got > 0;
    }
    if (GetLastError() != ERROR_IO_PENDING) return false;
    HANDLE waits[2] = {hEv, g_stopEvent};
    DWORD waitCount = g_stopEvent ? 2 : 1;
    DWORD w = WaitForMultipleObjects(waitCount, waits, FALSE, timeoutMs);
    if (w != WAIT_OBJECT_0) {
        CancelIo(hPipe);
        DWORD ignored = 0;
        GetOverlappedResult(hPipe, &ov, &ignored, TRUE);
        return false;
    }
    if (!GetOverlappedResult(hPipe, &ov, &got, FALSE) || got == 0) return false;
    outGot = got;
    return true;
}

bool PipeWriteAllOverlapped(HANDLE hPipe, HANDLE hEv, const std::string& data, DWORD timeoutMs) {
    size_t off = 0;
    while (off < data.size()) {
        ResetEvent(hEv);
        OVERLAPPED ov = {};
        ov.hEvent = hEv;
        DWORD written = 0;
        if (!WriteFile(hPipe, data.data() + off, (DWORD)(data.size() - off), &written, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            HANDLE waits[2] = {hEv, g_stopEvent};
            DWORD waitCount = g_stopEvent ? 2 : 1;
            DWORD w = WaitForMultipleObjects(waitCount, waits, FALSE, timeoutMs);
            if (w != WAIT_OBJECT_0) {
                CancelIo(hPipe);
                DWORD ignored = 0;
                GetOverlappedResult(hPipe, &ov, &ignored, TRUE);
                return false;
            }
            if (!GetOverlappedResult(hPipe, &ov, &written, FALSE) || written == 0) return false;
        }
        off += written;
    }
    return true;
}

static std::atomic<int> g_devPipeActiveClients{0};

bool VerifyDevPipeClientIdentity(HANDLE hPipe) {
    HMODULE hK32 = GetModuleHandleW(L"kernel32.dll");
    if (!hK32) return false;
    using GetNamedPipeClientProcessIdFn = BOOL (WINAPI*)(HANDLE, PULONG);
    using QueryFullProcessImageNameWFn = BOOL (WINAPI*)(HANDLE, DWORD, LPWSTR, PDWORD);
    auto pGetClientPid = reinterpret_cast<GetNamedPipeClientProcessIdFn>(
        GetProcAddress(hK32, "GetNamedPipeClientProcessId"));
    auto pQueryImageName = reinterpret_cast<QueryFullProcessImageNameWFn>(
        GetProcAddress(hK32, "QueryFullProcessImageNameW"));
    if (!pGetClientPid || !pQueryImageName) return false;

    ULONG clientPid = 0;
    if (!pGetClientPid(hPipe, &clientPid) || clientPid == 0) return false;

    // 0x1000 = PROCESS_QUERY_LIMITED_INFORMATION (Vista+)
    HANDLE hClient = OpenProcess(0x1000u, FALSE, clientPid);
    if (!hClient) return false;

    std::wstring clientPath(4096, L'\0');
    DWORD clientLen = (DWORD)clientPath.size();
    BOOL gotClient = pQueryImageName(hClient, 0, &clientPath[0], &clientLen);
    CloseHandle(hClient);
    if (!gotClient || clientLen == 0 || clientLen >= clientPath.size()) return false;
    clientPath.resize(clientLen);

    std::wstring selfPath(4096, L'\0');
    DWORD selfLen = (DWORD)selfPath.size();
    if (!pQueryImageName(GetCurrentProcess(), 0, &selfPath[0], &selfLen) ||
        selfLen == 0 || selfLen >= selfPath.size()) {
        return false;
    }
    selfPath.resize(selfLen);

    return _wcsicmp(clientPath.c_str(), selfPath.c_str()) == 0;
}

HANDLE CreateHardenedDevExecPipeInstance(DWORD pipeMode, bool firstInstance) {
    // Local-only dev-gated fail-closed DACL + Medium Mandatory Label:
    // - SYSTEM & Administrators: GA (full control)
    // - Interactive Users (IU): 0x0012018b (FILE_GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES),
    //   explicitly omitting FILE_CREATE_PIPE_INSTANCE (0x0004) so non-admins cannot create rogue instances.
    // - Medium integrity No-Write-Up (S:(ML;;NW;;;ME)) blocks Low-IL / AppContainer callers.
    static const wchar_t* const kDevPipeSddl =
        L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x0012018b;;;IU)S:(ML;;NW;;;ME)";
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            kDevPipeSddl, SDDL_REVISION_1, &sd, nullptr) || !sd) {
        return INVALID_HANDLE_VALUE; // Fail closed: never fall back to a default/null DACL.
    }
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;
    DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
    if (firstInstance) {
        openMode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
    }
    HANDLE hPipe = CreateNamedPipeW(
        kDevExecPipeName,
        openMode,
        pipeMode,
        8,
        65536, 65536, 0,
        &sa);
    LocalFree(sd);
    return hPipe;
}

void HandleDevPipeClient(HANDLE hPipe) {
    // Authenticate caller image path BEFORE reading or writing a single byte.
    if (!IsDevRpcEnabled() || !VerifyDevPipeClientIdentity(hPipe)) {
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }
    HANDLE hEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hEv) {
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }
    std::string req;
    char buf[4096];
    static constexpr size_t kMaxPipeReqBytes = 64 * 1024;
    while (req.size() < kMaxPipeReqBytes) {
        DWORD got = 0;
        if (!PipeReadChunkOverlapped(hPipe, hEv, buf, sizeof(buf), 15000, got)) break;
        req.append(buf, got);
        size_t nl = req.find('\n');
        if (nl != std::string::npos) {
            req.resize(nl);
            break;
        }
    }
    if (!req.empty() && req.back() == '\r') req.pop_back();

    std::string resp;
    JsonValue msg;
    JsonParser parser(req);
    if (!IsDevRpcEnabled()) {
        resp = "{\"type\":\"rpc-result\",\"ok\":false,\"error\":\"dev-rpc-disabled\"}";
    } else if (!parser.Parse(msg) || msg.type != JsonValue::JObject) {
        resp = "{\"type\":\"rpc-result\",\"ok\":false,\"error\":\"invalid-json\"}";
    } else {
        std::string type = msg.Str("type");
        std::string id = msg.Str("id");
        if (type == "exec" || type == "dev-exec") {
            std::string cmd = msg.Str("command");
            if (cmd.empty()) cmd = msg.Str("cmdLine");
            resp = ExecuteDevExecJson(id, cmd, msg.Str("cwd"), msg.Bool("shell", true), msg.Int("timeoutMs", 60000));
        } else if (type == "install_driver") {
            resp = ExecuteInstallDriverJson(id, msg.Str("inf"), msg.Str("cert"));
        } else {
            resp = "{\"type\":\"rpc-result\",\"id\":" + JsonEscape(id) +
                   ",\"ok\":false,\"error\":\"unsupported-elevated-rpc\"}";
        }
    }

    resp.push_back('\n');
    PipeWriteAllOverlapped(hPipe, hEv, resp, 30000);
    FlushFileBuffers(hPipe);
    CloseHandle(hEv);
    DisconnectNamedPipe(hPipe);
    CloseHandle(hPipe);
}

void DevExecServicePipeLoop() {
    if (!HasVistaKernel(GetWindowsNTVersion())) {
        // Pre-Vista (XP / Win2003): no UAC split token (interactive Admin runs elevated directly)
        // and GetNamedPipeClientProcessId / QueryFullProcessImageNameW are Vista+ APIs.
        return;
    }
    HANDLE hConnectEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hConnectEvent) return;
    DWORD pipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | kPipeRejectRemoteClientsFlag;
    HANDLE hPipe = INVALID_HANDLE_VALUE;
    while (!g_stopping.load()) {
        if (!IsDevRpcEnabled()) {
            if (hPipe != INVALID_HANDLE_VALUE) {
                CloseHandle(hPipe);
                hPipe = INVALID_HANDLE_VALUE;
            }
            WaitForSingleObject(g_stopEvent, 2000);
            continue;
        }
        if (hPipe == INVALID_HANDLE_VALUE) {
            bool firstInst = (g_devPipeActiveClients.load() == 0);
            hPipe = CreateHardenedDevExecPipeInstance(pipeMode, firstInst);
            if (hPipe == INVALID_HANDLE_VALUE) {
                WaitForSingleObject(g_stopEvent, 1000);
                continue;
            }
        }

        ResetEvent(hConnectEvent);
        OVERLAPPED ov = {};
        ov.hEvent = hConnectEvent;
        BOOL connected = ConnectNamedPipe(hPipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {hConnectEvent, g_stopEvent};
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    DWORD ignored = 0;
                    connected = GetOverlappedResult(hPipe, &ov, &ignored, FALSE);
                } else {
                    CancelIo(hPipe);
                    CloseHandle(hPipe);
                    hPipe = INVALID_HANDLE_VALUE;
                    break;
                }
            }
        }
        if (connected) {
            HANDLE hNextPipe = IsDevRpcEnabled()
                ? CreateHardenedDevExecPipeInstance(pipeMode, false)
                : INVALID_HANDLE_VALUE;
            HANDLE hClientPipe = hPipe;
            hPipe = hNextPipe;
            g_devPipeActiveClients.fetch_add(1);
            std::thread([hClientPipe]() {
                HandleDevPipeClient(hClientPipe);
                g_devPipeActiveClients.fetch_sub(1);
            }).detach();
        } else {
            CloseHandle(hPipe);
            hPipe = INVALID_HANDLE_VALUE;
        }
    }
    if (hPipe != INVALID_HANDLE_VALUE) {
        CloseHandle(hPipe);
    }
    CloseHandle(hConnectEvent);
}

void HandleSetDisplayMode(const std::string& id, int width, int height, int bpp) {
    if (width < 640 || width > 4096 || height < 480 || height > 2560) {
        EnqueueMessage("{\"type\":\"display-mode-result\",\"id\":" + JsonEscape(id) +
                       ",\"ok\":false,\"error\":\"Resolution out of range\"}");
        return;
    }
    if (bpp != 16 && bpp != 24 && bpp != 32) bpp = 32;
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    bool matched = false;
    DEVMODEW cand = {};
    cand.dmSize = sizeof(cand);
    for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &cand); ++i) {
        if ((int)cand.dmPelsWidth == width && (int)cand.dmPelsHeight == height &&
            (int)cand.dmBitsPerPel == bpp) {
            dm = cand;
            matched = true;
            break;
        }
    }
    if (!matched) {
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
        dm.dmPelsWidth = (DWORD)width;
        dm.dmPelsHeight = (DWORD)height;
        dm.dmBitsPerPel = (DWORD)bpp;
    }
    LONG rc = ChangeDisplaySettingsExW(nullptr, &dm, nullptr, CDS_UPDATEREGISTRY, nullptr);
    bool ok = (rc == DISP_CHANGE_SUCCESSFUL);
    EnqueueMessage("{\"type\":\"display-mode-result\",\"id\":" + JsonEscape(id) +
                   ",\"ok\":" + std::string(ok ? "true" : "false") +
                   ",\"width\":" + std::to_string(width) +
                   ",\"height\":" + std::to_string(height) +
                   ",\"bpp\":" + std::to_string(bpp) +
                   ",\"dispChange\":" + std::to_string(rc) + "}");
}

// ---------------- Offline Windows Updates Installer (Path B Repair) ----------------

struct StagedMsuEntry {
    int64_t order = 0;
    std::string kb;
    std::string isoFilename;
    std::string sha256;
    uint64_t bytes = 0;
};

bool IsSafeUpdateIsoFilename(const std::string& name) {
    if (name.empty() || name.size() > 60) return false;
    if (name.find("..") != std::string::npos) return false;
    for (unsigned char c : name) {
        if (c == '\\' || c == '/' || c == ':' || c < 0x20 || c >= 0x7F) return false;
        if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    }
    if (name.size() < 5) return false;
    std::string ext = name.substr(name.size() - 4);
    for (char& ch : ext) ch = (char)std::tolower((unsigned char)ch);
    return ext == ".msu";
}

bool IsValidHexSha256(const std::string& s) {
    if (s.size() != 64) return false;
    for (unsigned char c : s) {
        if (!std::isxdigit(c)) return false;
    }
    return true;
}

bool ComputeFileSha256AndSize(const std::wstring& path, uint64_t& outSize, std::string& outSha256) {
    outSize = 0;
    outSha256.clear();
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(hf, &sz) || sz.QuadPart <= 0) {
        CloseHandle(hf);
        return false;
    }
    outSize = (uint64_t)sz.QuadPart;
    Sha256Ctx ctx;
    ctx.Init();
    std::vector<uint8_t> buf(65536);
    uint64_t total = 0;
    bool ok = true;
    while (total < outSize) {
        DWORD got = 0;
        if (!ReadFile(hf, buf.data(), (DWORD)buf.size(), &got, nullptr)) {
            ok = false;
            break;
        }
        if (got == 0) break;
        ctx.Update(buf.data(), got);
        total += got;
    }
    CloseHandle(hf);
    if (!ok || total != outSize) return false;
    outSha256 = ctx.FinalHex();
    return true;
}

bool IsKbAlreadyActive(const std::string& kb) {
    std::string up = kb;
    for (char& ch : up) ch = (char)std::toupper((unsigned char)ch);
    bool kb7 = false, kbVista = false, kbSha2 = false, kbSsu = false;
    QueryAllKbStatus(true, kb7, kbVista, kbSha2, kbSsu);
    if (up == "KB4490628") return kbSsu;
    if (up == "KB4474419") return kbSha2;
    if (up == "KB3140245") return kb7;
    if (up == "KB4019276") return kbVista;
    std::wstring low = Utf8ToWide(kb);
    for (wchar_t& ch : low) ch = (wchar_t)towlower(ch);
    const wchar_t* needles[1] = { low.c_str() };
    return HasCbsPackageInstalled(needles, 1);
}

std::wstring FindVagUpdatesCdRoot() {
    wchar_t drives[512] = {};
    DWORD len = GetLogicalDriveStringsW(511, drives);
    if (len == 0 || len >= 512) return L"";
    for (const wchar_t* p = drives; *p; p += wcslen(p) + 1) {
        if (GetDriveTypeW(p) != DRIVE_CDROM) continue;
        std::wstring root(p);
        if (FileExistsNormal(root + L"VAG_UPDATES.TAG") &&
            FileExistsNormal(root + L"updates\\manifest.json")) {
            return root;
        }
    }
    return L"";
}

bool RunInstallUpdatesElevated() {
    std::wstring dataDir = GetProgramDataVagDir();
    SHCreateDirectoryExW(nullptr, dataDir.c_str(), nullptr);
    std::wstring resultPath = dataDir + L"\\install_updates.result";
    std::wstring donePath = dataDir + L"\\install_updates.done";

    auto writeResult = [&](bool ok, bool rebootReq, const std::vector<std::string>& installed, const std::string& err) {
        bool kb7 = false, kbVista = false, kbSha2 = false, kbSsu = false;
        QueryAllKbStatus(true, kb7, kbVista, kbSha2, kbSsu);
        std::string json = "{\"ok\":" + std::string(ok ? "true" : "false") +
                           ",\"rebootRequired\":" + std::string(rebootReq ? "true" : "false") +
                           ",\"installed\":[";
        for (size_t i = 0; i < installed.size(); ++i) {
            if (i) json.push_back(',');
            json += JsonEscape(installed[i]);
        }
        json += "],\"kb3140245Present\":" + std::string(kb7 ? "true" : "false") +
                ",\"kb4019276Present\":" + std::string(kbVista ? "true" : "false") +
                ",\"kb4474419Present\":" + std::string(kbSha2 ? "true" : "false") +
                ",\"kb4490628Present\":" + std::string(kbSsu ? "true" : "false") +
                ",\"error\":" + JsonEscape(err) + "}\n";
        WriteUtf8FileAtomic(resultPath, json);
        WriteUtf8FileAtomic(donePath, ok ? "OK\r\n" : "FAIL\r\n");
    };

    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kInstallUpdatesMutexName);
    if (!hMutex) {
        writeResult(false, false, {}, "Failed to create VAGInstallUpdates mutex");
        return false;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Never overwrite the active run's install_updates.result / .done files.
        CloseHandle(hMutex);
        return false;
    }

    std::vector<std::string> installed;
    bool ok = false;
    bool rebootRequired = false;
    std::string errMsg;
    std::wstring workDir;

    do {
        // Bounded poll for hot-plugged USB/SATA CD-ROM arrival (usbstor/cdrom/MountMgr takes ~1-8s on Win7 SP1).
        std::wstring cdRoot;
        for (int poll = 0; poll < 80; ++poll) {
            cdRoot = FindVagUpdatesCdRoot();
            if (!cdRoot.empty() || g_stopping.load()) break;
            Sleep(250);
        }
        if (cdRoot.empty()) {
            errMsg = "VAG_UPDATES media with updates\\manifest.json not found in optical drives";
            break;
        }
        std::string manifestRaw = ReadSmallUtf8File(cdRoot + L"updates\\manifest.json", 1024 * 1024);
        if (manifestRaw.empty()) {
            errMsg = "Failed to read updates\\manifest.json";
            break;
        }
        JsonValue manifest;
        JsonParser jp(manifestRaw);
        if (!jp.Parse(manifest) || manifest.type != JsonValue::JObject) {
            errMsg = "Invalid JSON in updates\\manifest.json";
            break;
        }

        WindowsNTVersion nt = GetWindowsNTVersion();
        const std::string localArch = Is64BitWindows() ? "x64" : "x86";
        std::string manifestArch = manifest.Str("arch");
        if (!manifestArch.empty() && manifestArch != localArch) {
            errMsg = "Updates ISO architecture mismatch (ISO=" + manifestArch + ", guest=" + localArch + ")";
            break;
        }
        int64_t manifestBuild = manifest.Int("build", 0);
        if (manifestBuild > 0 && (DWORD)manifestBuild != nt.build) {
            errMsg = "Updates ISO build mismatch (ISO=" + std::to_string(manifestBuild) +
                     ", guest=" + std::to_string(nt.build) + ")";
            break;
        }

        const JsonValue* arr = manifest.Get("updates");
        if (!arr || arr->type != JsonValue::JArray || arr->arrVal.empty()) {
            errMsg = "updates\\manifest.json contains no update entries";
            break;
        }

        std::vector<StagedMsuEntry> entries;
        bool parseOk = true;
        for (const auto& item : arr->arrVal) {
            if (item.type != JsonValue::JObject) { parseOk = false; break; }
            StagedMsuEntry e;
            e.order = item.Int("order", 0);
            e.kb = item.Str("kb");
            e.isoFilename = item.Str("isoFilename");
            e.sha256 = item.Str("sha256");
            for (char& ch : e.sha256) ch = (char)std::tolower((unsigned char)ch);
            int64_t b = item.Int("bytes", 0);
            e.bytes = (b > 0) ? (uint64_t)b : 0ULL;
            if (e.kb.empty() || !IsSafeUpdateIsoFilename(e.isoFilename) ||
                !IsValidHexSha256(e.sha256) || e.bytes == 0 || e.bytes > 512ULL * 1024ULL * 1024ULL) {
                errMsg = "Invalid update manifest entry for " + (e.kb.empty() ? "<unknown>" : e.kb);
                parseOk = false;
                break;
            }
            entries.push_back(std::move(e));
        }
        if (!parseOk) break;

        std::sort(entries.begin(), entries.end(), [](const StagedMsuEntry& a, const StagedMsuEntry& b) {
            if (a.order != b.order) return a.order < b.order;
            return a.isoFilename < b.isoFilename;
        });

        // Fail-closed: verify EVERY .msu exact byte length and SHA-256 before invoking expand/dism.
        bool verifiedAll = true;
        for (const auto& e : entries) {
            std::wstring msuPath = cdRoot + L"updates\\" + Utf8ToWide(e.isoFilename);
            uint64_t actualBytes = 0;
            std::string actualSha;
            if (!ComputeFileSha256AndSize(msuPath, actualBytes, actualSha)) {
                errMsg = "Failed to read update package " + e.isoFilename;
                verifiedAll = false;
                break;
            }
            if (actualBytes != e.bytes || actualSha != e.sha256) {
                errMsg = "SHA-256 or size verification failed for " + e.isoFilename;
                verifiedAll = false;
                break;
            }
        }
        if (!verifiedAll) break;

        wchar_t tmpBase[MAX_PATH] = {};
        if (GetTempPathW(MAX_PATH, tmpBase) == 0) {
            wcscpy_s(tmpBase, L"C:\\Windows\\Temp\\");
        }
        workDir = std::wstring(tmpBase) + L"vag_updates_" + std::to_wstring(GetCurrentProcessId()) +
                  L"_" + std::to_wstring((uint64_t)GetTickCount64());
        SHCreateDirectoryExW(nullptr, workDir.c_str(), nullptr);

        std::wstring expandExe = GetNativeSystem32Path(L"expand.exe");
        std::wstring dismExe = GetNativeSystem32Path(L"dism.exe");
        std::wstring pkgmgrExe = GetNativeSystem32Path(L"pkgmgr.exe");
        const bool hasDism = FileExistsNormal(dismExe);
        const bool usePkgMgr = !hasDism && FileExistsNormal(pkgmgrExe);
        if (!hasDism && !usePkgMgr) {
            errMsg = "Neither dism.exe nor pkgmgr.exe is available on this Windows image";
            break;
        }
        const std::string toolName = usePkgMgr ? "pkgmgr.exe" : "dism.exe";

        ok = true;
        for (size_t idx = 0; idx < entries.size(); ++idx) {
            const auto& e = entries[idx];
            if (IsKbAlreadyActive(e.kb)) {
                installed.push_back(e.kb);
                continue;
            }
            std::wstring srcMsu = cdRoot + L"updates\\" + Utf8ToWide(e.isoFilename);
            std::wstring localMsu = workDir + L"\\" + Utf8ToWide(e.isoFilename);
            if (!CopyFileW(srcMsu.c_str(), localMsu.c_str(), FALSE)) {
                ok = false;
                errMsg = "CopyFileW failed for " + e.isoFilename + " (" + std::to_string(GetLastError()) + ")";
                break;
            }

            std::wstring cabDir = workDir + L"\\cab_" + std::to_wstring(idx);
            CreateDirectoryW(cabDir.c_str(), nullptr);

            std::wstring expandCmd = L"\"" + expandExe + L"\" -F:Windows*.cab \"" + localMsu + L"\" \"" + cabDir + L"\"";
            CapturedProcessResult expRes = RunCapturedProcessWithJob(expandCmd, workDir, 180000, true, 65536);
            if (!expRes.started || expRes.timedOut || expRes.exitCode != 0) {
                ok = false;
                errMsg = "expand.exe failed for " + e.kb + " (rc=" + std::to_string(expRes.exitCode) + ")";
                break;
            }

            std::vector<std::wstring> cabs;
            WIN32_FIND_DATAW fd = {};
            HANDLE hFind = FindFirstFileW((cabDir + L"\\*.cab").c_str(), &fd);
            if (hFind != INVALID_HANDLE_VALUE) {
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    // Explicitly skip WSUSSCAN.cab (DISM rejects it with 0x800F081E).
                    if (_wcsicmp(fd.cFileName, L"WSUSSCAN.cab") == 0) continue;
                    cabs.push_back(cabDir + L"\\" + fd.cFileName);
                } while (FindNextFileW(hFind, &fd));
                FindClose(hFind);
            }
            if (cabs.empty()) {
                ok = false;
                errMsg = "No installable Windows*.cab extracted from " + e.isoFilename;
                break;
            }

            bool needSsuRebootBreak = false;
            for (const auto& cabPath : cabs) {
                std::wstring installCmd = usePkgMgr
                    ? (L"\"" + pkgmgrExe + L"\" /ip /m:\"" + cabPath + L"\" /quiet /norestart")
                    : (L"\"" + dismExe + L"\" /Online /Add-Package /PackagePath:\"" +
                       cabPath + L"\" /Quiet /NoRestart");
                CapturedProcessResult installRes = RunCapturedProcessWithJob(installCmd, workDir, 600000, true, 65536);
                if (!installRes.started || installRes.timedOut) {
                    ok = false;
                    errMsg = toolName + " timed out or failed to start for " + e.kb;
                    break;
                }
                DWORD rc = installRes.exitCode;
                if (rc == 0) {
                    // Installed cleanly without immediate reboot requirement.
                } else if (rc == 3010u || rc == 0x80070BC2u) {
                    rebootRequired = true;
                } else if (rc == 0x800F081Eu) {
                    // CBS_E_NOT_APPLICABLE: only acceptable if KB is already active.
                    if (!IsKbAlreadyActive(e.kb)) {
                        ok = false;
                        errMsg = e.kb + " not applicable to this Windows image (0x800F081E)";
                        break;
                    }
                } else if (rc == 0x800F0823u) {
                    // CBS_E_PENDING: servicing stack update requires reboot before continuing.
                    rebootRequired = true;
                    needSsuRebootBreak = true;
                    if (installed.empty()) {
                        ok = false;
                        errMsg = e.kb + " requires a pending reboot before installation (0x800F0823)";
                    }
                    break;
                } else {
                    char hexBuf[32];
                    std::snprintf(hexBuf, sizeof(hexBuf), "0x%08X", (unsigned)rc);
                    ok = false;
                    errMsg = toolName + " failed for " + e.kb + " (exit " + hexBuf + ")";
                    break;
                }
            }
            DeletePathRecursively(cabDir);
            DeleteFileW(localMsu.c_str());
            if (!ok) break;
            if (needSsuRebootBreak) break;
            installed.push_back(e.kb);
        }
        if (ok && rebootRequired) {
            SetUpdatesRebootPendingVolatile();
        }
    } while (false);

    if (!workDir.empty()) {
        DeletePathRecursively(workDir);
    }

    writeResult(ok, rebootRequired, installed, errMsg);
    ReleaseMutex(hMutex);
    CloseHandle(hMutex);
    return ok;
}

void HandleInstallUpdatesWorker(std::string reqId) {
    bool expected = false;
    if (!g_installUpdatesInFlight.compare_exchange_strong(expected, true)) {
        EnqueueMessage("{\"type\":\"install-updates-result\",\"id\":" + JsonEscape(reqId) +
                       ",\"ok\":false,\"rebootRequired\":false,\"installed\":[]"
                       ",\"error\":\"Update installation already in progress\"}");
        return;
    }

    std::wstring dir = GetProgramDataVagDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    std::wstring resultPath = dir + L"\\install_updates.result";
    std::wstring donePath = dir + L"\\install_updates.done";
    DeleteFileW(resultPath.c_str());
    DeleteFileW(donePath.c_str());

    bool ok = false;
    bool rebootReq = false;
    std::vector<std::string> installed;
    std::string errMsg;

    auto parseResultFile = [&]() -> bool {
        std::string raw = ReadSmallUtf8File(resultPath, 65536);
        if (raw.empty()) return false;
        JsonValue rv;
        JsonParser jp(raw);
        if (!jp.Parse(rv) || rv.type != JsonValue::JObject) return false;
        ok = rv.Bool("ok", false);
        rebootReq = rv.Bool("rebootRequired", false);
        errMsg = rv.Str("error", "");
        installed.clear();
        const JsonValue* arr = rv.Get("installed");
        if (arr && arr->type == JsonValue::JArray) {
            for (const auto& item : arr->arrVal) {
                if (item.type == JsonValue::JString) installed.push_back(item.strVal);
            }
        }
        return true;
    };

    if (IsCurrentProcessElevated()) {
        ok = RunInstallUpdatesElevated();
        parseResultFile();
    } else {
        DWORD taskRc = 1;
        std::wstring schtasksCmd = L"\"" + GetNativeSystem32Path(L"schtasks.exe") + L"\" /Run /TN \"VAGInstallUpdates\"";
        if (RunHiddenProcessAndWait(schtasksCmd, 5000, &taskRc) && taskRc == 0) {
            bool sawDone = false;
            for (int i = 0; i < 1180; ++i) { // up to ~590s (within Host 600s timeout)
                if (g_stopping.load()) break;
                Sleep(500);
                // Wait strictly for donePath (written AFTER resultPath) so resultPath is guaranteed complete.
                if (GetFileAttributesW(donePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    sawDone = true;
                    break;
                }
            }
            if (!sawDone || !parseResultFile()) {
                ok = false;
                errMsg = "VAGInstallUpdates task timed out before reporting status";
            }
        } else {
            ok = false;
            errMsg = "VAGInstallUpdates scheduled task unavailable; reinstall Guest Tools";
        }
    }

    g_installUpdatesInFlight.store(false);

    bool kb7 = false, kbVista = false, kbSha2 = false, kbSsu = false;
    QueryAllKbStatus(true, kb7, kbVista, kbSha2, kbSsu);
    bool updatesPending = IsGuestUpdatesPending();

    std::string reply = "{\"type\":\"install-updates-result\",\"id\":" + JsonEscape(reqId) +
                        ",\"ok\":" + std::string(ok ? "true" : "false") +
                        ",\"rebootRequired\":" + std::string(rebootReq ? "true" : "false") +
                        ",\"installed\":[";
    for (size_t i = 0; i < installed.size(); ++i) {
        if (i) reply.push_back(',');
        reply += JsonEscape(installed[i]);
    }
    reply += "],\"kb3140245Present\":" + std::string(kb7 ? "true" : "false") +
             ",\"kb4019276Present\":" + std::string(kbVista ? "true" : "false") +
             ",\"kb4474419Present\":" + std::string(kbSha2 ? "true" : "false") +
             ",\"kb4490628Present\":" + std::string(kbSsu ? "true" : "false") +
             ",\"guestUpdatesPending\":" + std::string(updatesPending ? "true" : "false") +
             ",\"error\":" + JsonEscape(errMsg) + "}";
    EnqueueMessage(reply);

    ResetStatusSignature();
    bool changed = false;
    EnqueueMessage(BuildStatusJson(changed, true));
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
        ResetStatusSignature();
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
    } else if (type == "virtiofs-shares-updated") {
        int64_t genVal = msg.Int("generation", 0);
        uint64_t generation = genVal > 0 ? (uint64_t)genVal : 0ULL;
        int64_t count = msg.Int("count", 0);
        std::thread(HandleVirtioFsSharesUpdatedWorker, generation, count).detach();
    } else if (type == "install-updates") {
        std::string id = msg.Str("id");
        std::thread(HandleInstallUpdatesWorker, std::move(id)).detach();
    } else if (type == "sync-clock") {
        int64_t utcMs = msg.Int("utcMs", 0);
        std::thread(HandleSyncClockWorker, utcMs).detach();
    } else if (type == "set-dpi") {
        int dpi = (int)msg.Int("dpi", 0);
        HandleSetDpi(dpi);
    } else if (type == "set-mouse-accel") {
        bool enabled = msg.Bool("enabled", true);
        bool ok = !g_serviceMode.load() && ApplyGuestMouseAccel(enabled);
        EnqueueMessage("{\"type\":\"mouse-accel-updated\",\"ok\":" + std::string(ok ? "true" : "false") +
                       ",\"enabled\":" + std::string(enabled ? "true" : "false") + "}");
    } else if (type == "set-display-mode") {
        std::string id = msg.Str("id");
        int w = (int)msg.Int("width", 0);
        int h = (int)msg.Int("height", 0);
        int bpp = (int)msg.Int("bpp", 32);
        std::thread(HandleSetDisplayMode, std::move(id), w, h, bpp).detach();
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
    } else if (type == "exec" || type == "dev-exec" || type == "stage_http" ||
               type == "query_events" || type == "install_driver") {
        std::string id = msg.Str("id");
        if (!IsDevRpcEnabled()) {
            EnqueueMessage("{\"type\":\"rpc-result\",\"id\":" + JsonEscape(id) +
                           ",\"cmd\":" + JsonEscape(type) +
                           ",\"ok\":false,\"error\":\"dev-rpc-disabled\"}");
            return;
        }
        if (type == "exec" || type == "dev-exec") {
            std::string cmd = msg.Str("command");
            if (cmd.empty()) cmd = msg.Str("cmdLine");
            std::string cwd = msg.Str("cwd");
            bool shell = msg.Bool("shell", true);
            bool elevated = msg.Bool("elevated", false);
            int64_t timeoutMs = msg.Int("timeoutMs", 60000);
            std::thread(HandleDevExecWorker, std::move(id), std::move(cmd), std::move(cwd), shell, elevated, timeoutMs).detach();
        } else if (type == "stage_http") {
            std::string url = msg.Str("url");
            std::string dest = msg.Str("dest");
            std::string sha256 = msg.Str("sha256");
            std::thread(HandleStageHttpWorker, std::move(id), std::move(url), std::move(dest), std::move(sha256)).detach();
        } else if (type == "query_events") {
            std::string logName = msg.Str("log");
            int maxCount = (int)msg.Int("maxCount", 20);
            std::thread(HandleQueryEventsWorker, std::move(id), std::move(logName), maxCount).detach();
        } else if (type == "install_driver") {
            std::string inf = msg.Str("inf");
            std::string cert = msg.Str("cert");
            bool elevated = msg.Bool("elevated", true);
            std::thread(HandleInstallDriverWorker, std::move(id), std::move(inf), std::move(cert), elevated).detach();
        }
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
        if (g_serviceMode.load() && g_yieldToInteractiveEvent &&
            WaitForSingleObject(g_yieldToInteractiveEvent, 0) == WAIT_OBJECT_0) {
            return false;
        }
        OVERLAPPED ov = {};
        ov.hEvent = hWriteEvent;
        ResetEvent(hWriteEvent);
        DWORD toWrite = (DWORD)std::min<size_t>(data.size() - offset, 4096);
        DWORD written = 0;
        if (!WriteFile(hCom, data.data() + offset, toWrite, &written, &ov)) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return false;
            HANDLE waits[3] = {hWriteEvent, g_stopEvent, g_yieldToInteractiveEvent};
            DWORD waitCount = (g_serviceMode.load() && g_yieldToInteractiveEvent) ? 3 : 2;
            DWORD w = WaitForMultipleObjects(waitCount, waits, FALSE, 10000);
            if (w != WAIT_OBJECT_0) {
                CancelIo(hCom);
                DWORD ignored = 0;
                GetOverlappedResult(hCom, &ov, &ignored, TRUE);
                return false;
            }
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

    if (!g_serviceMode.load()) {
        AcquireInteractiveCom2Priority();
    }

    while (!g_stopping.load()) {
        if (g_serviceMode.load() && g_interactiveMutex) {
            // Park with 0% CPU while an interactive session agent holds COM2 priority.
            HANDLE ownerWaits[2] = {g_stopEvent, g_interactiveMutex};
            DWORD ow = WaitForMultipleObjects(2, ownerWaits, FALSE, INFINITE);
            if (ow == WAIT_OBJECT_0 || g_stopping.load()) break;
            if (ow == WAIT_OBJECT_0 + 1 || ow == WAIT_ABANDONED_0 + 1) {
                if (g_yieldToInteractiveEvent) ResetEvent(g_yieldToInteractiveEvent);
                ReleaseMutex(g_interactiveMutex);
            }
        } else if (!g_serviceMode.load() && !g_ownsInteractiveMutex) {
            AcquireInteractiveCom2Priority();
        }

        HANDLE hCom = OpenCom2Port();
        if (hCom == INVALID_HANDLE_VALUE) {
            g_comConnected.store(false);
            WaitForSingleObject(g_stopEvent, g_serviceMode.load() ? 2000 : 250);
            continue;
        }

        bool yieldedToInteractive = false;
        if (g_serviceMode.load() && g_yieldToInteractiveEvent &&
            WaitForSingleObject(g_yieldToInteractiveEvent, 0) == WAIT_OBJECT_0) {
            yieldedToInteractive = true;
        }

        if (!yieldedToInteractive) {
            g_comConnected.store(true);
            {
                std::lock_guard<std::mutex> lock(g_sendMutex);
                g_sendQueue.clear();
            }
            SendHelloAndStatus();
        }

        std::string rxBuffer;
        OVERLAPPED readOv = {};
        readOv.hEvent = hReadEvent;
        bool readPending = false;
        DWORD lastStatusCheck = GetTickCount();

        while (!g_stopping.load() && !yieldedToInteractive) {
            if (g_serviceMode.load() && g_yieldToInteractiveEvent &&
                WaitForSingleObject(g_yieldToInteractiveEvent, 0) == WAIT_OBJECT_0) {
                yieldedToInteractive = true;
                break;
            }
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
                    if (g_serviceMode.load() && g_yieldToInteractiveEvent &&
                        WaitForSingleObject(g_yieldToInteractiveEvent, 0) == WAIT_OBJECT_0) {
                        yieldedToInteractive = true;
                    }
                    g_comConnected.store(false);
                    break;
                }
            }
            if (!g_comConnected.load() || yieldedToInteractive) break;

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
                HANDLE waits[4] = {hReadEvent, g_sendEvent, g_stopEvent, g_yieldToInteractiveEvent};
                DWORD waitCount = (g_serviceMode.load() && g_yieldToInteractiveEvent) ? 4 : 3;
                DWORD w = WaitForMultipleObjects(waitCount, waits, FALSE, 1000);
                if (w == WAIT_OBJECT_0 + 2) break;
                if (w == WAIT_OBJECT_0 + 3) {
                    yieldedToInteractive = true;
                    break;
                }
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
                if (!g_serviceMode.load() && !g_ownsInteractiveMutex) {
                    AcquireInteractiveCom2Priority();
                }
                bool changed = false;
                std::string st = BuildStatusJson(changed);
                if (changed) EnqueueMessage(st);
            }
        }

        if (readPending) {
            CancelIo(hCom);
            DWORD ignored = 0;
            GetOverlappedResult(hCom, &readOv, &ignored, TRUE);
        }
        g_comConnected.store(false);
        CloseHandle(hCom);
        if (!g_stopping.load() && !yieldedToInteractive) {
            WaitForSingleObject(g_stopEvent, 1000);
        }
    }

    if (!g_serviceMode.load()) {
        ReleaseInteractiveCom2Priority();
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
        case WM_DRAWCLIPBOARD:
            if (g_clipViewerReady && !g_applyingClipboard.load()) {
                SetTimer(hwnd, kClipDebounceTimerId, kClipDebounceDelayMs, nullptr);
            }
            if (g_nextClipboardViewer && IsWindow(g_nextClipboardViewer)) {
                SendMessageW(g_nextClipboardViewer, msg, wParam, lParam);
            }
            return 0;
        case WM_CHANGECBCHAIN:
            if (reinterpret_cast<HWND>(wParam) == g_nextClipboardViewer) {
                g_nextClipboardViewer = reinterpret_cast<HWND>(lParam);
            } else if (g_nextClipboardViewer && IsWindow(g_nextClipboardViewer)) {
                SendMessageW(g_nextClipboardViewer, msg, wParam, lParam);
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

void RegisterClipboardListenerCompat(HWND hwnd) {
    if (!hwnd) return;
    typedef BOOL(WINAPI* PFN_AddClipboardFormatListener)(HWND);
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    auto fnAdd = hUser ? reinterpret_cast<PFN_AddClipboardFormatListener>(
                             GetProcAddress(hUser, "AddClipboardFormatListener"))
                       : nullptr;
    if (fnAdd && fnAdd(hwnd)) {
        g_usingClipboardViewer = false;
        return;
    }
    // Windows XP SP3 fallback: SetClipboardViewer chain
    g_clipViewerReady = false;
    g_nextClipboardViewer = SetClipboardViewer(hwnd);
    g_clipViewerReady = true;
    g_usingClipboardViewer = true;
}

void UnregisterClipboardListenerCompat(HWND hwnd) {
    if (!hwnd) return;
    if (g_usingClipboardViewer) {
        ChangeClipboardChain(hwnd, g_nextClipboardViewer);
        g_nextClipboardViewer = nullptr;
        g_usingClipboardViewer = false;
        g_clipViewerReady = false;
        return;
    }
    typedef BOOL(WINAPI* PFN_RemoveClipboardFormatListener)(HWND);
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    auto fnRemove = hUser ? reinterpret_cast<PFN_RemoveClipboardFormatListener>(
                                GetProcAddress(hUser, "RemoveClipboardFormatListener"))
                          : nullptr;
    if (fnRemove) fnRemove(hwnd);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    // Lightweight elevated helper modes (run before single-instance mutex so VAGClockSync never collides with session agent).
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool runAsService = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            if (wcscmp(argv[i], L"--dev-rpc") == 0 || wcscmp(argv[i], L"--enable-dev-rpc") == 0) {
                g_devRpcCliFlag.store(true);
            } else if (wcscmp(argv[i], L"--service") == 0) {
                runAsService = true;
            }
        }
        if (runAsService) {
            bool ok = RunAgentService();
            LocalFree(argv);
            return ok ? 0 : 1;
        }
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
        if (argc >= 2 && wcscmp(argv[1], L"--install-updates") == 0) {
            bool ok = RunInstallUpdatesElevated();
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

    int desiredMouseAccel = ReadSmbiosDesiredMouseAccel();
    if (desiredMouseAccel == 0 || desiredMouseAccel == 1) {
        ApplyGuestMouseAccel(desiredMouseAccel != 0);
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WSADATA wsa = {};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    // Delay-loaded gdiplus.dll guard: safe on XP SP3 even if WinSxS GdiPlus assembly is absent.
    ULONG_PTR gdiToken = 0;
    HMODULE hGdip = LoadLibraryW(L"gdiplus.dll");
    if (hGdip) {
        Gdiplus::GdiplusStartupInput gdiInput;
        if (Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, nullptr) == Gdiplus::Ok) {
            g_gdiplusReady.store(true);
        }
    }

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
        RegisterClipboardListenerCompat(g_hwnd);
    }

    std::thread comThread(Com2TransportLoop);

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_stopping.store(true);
    if (g_stopEvent) SetEvent(g_stopEvent);
    if (g_hwnd) UnregisterClipboardListenerCompat(g_hwnd);
    if (comThread.joinable()) comThread.join();

    if (g_hwnd) DestroyWindow(g_hwnd);
    CloseHandle(g_sendEvent);
    CloseHandle(g_stopEvent);
    if (g_gdiplusReady.load()) {
        Gdiplus::GdiplusShutdown(gdiToken);
        g_gdiplusReady.store(false);
    }
    if (hGdip) FreeLibrary(hGdip);
    WSACleanup();
    CoUninitialize();
    CloseHandle(mutex);
    return 0;
}
