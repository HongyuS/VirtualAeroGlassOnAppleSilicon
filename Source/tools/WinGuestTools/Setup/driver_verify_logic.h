#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vag_driver_verify {

inline constexpr uint32_t kDnNeedRestart = 0x00000400u;
inline constexpr uint32_t kCmProbNeedRestart = 14u;
inline constexpr uint32_t kCmProbFailedInstall = 28u;
inline constexpr uint32_t kCmProbDriverBlocked = 48u;
inline constexpr uint32_t kCmProbUnsignedDriver = 52u;

inline wchar_t AsciiLower(wchar_t ch) {
    return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch - L'A' + L'a') : ch;
}

inline std::wstring TrimWide(const std::wstring& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
    return s.substr(a, b - a);
}

inline bool EqualsInsensitiveAscii(const std::wstring& a, const wchar_t* b) {
    if (!b) return a.empty();
    size_t i = 0;
    while (i < a.size() && b[i] != L'\0') {
        if (AsciiLower(a[i]) != AsciiLower(b[i])) return false;
        ++i;
    }
    return i == a.size() && b[i] == L'\0';
}

inline bool StartsWithInsensitiveAscii(const std::wstring& s, const wchar_t* prefix) {
    if (!prefix) return true;
    size_t i = 0;
    while (prefix[i] != L'\0') {
        if (i >= s.size() || AsciiLower(s[i]) != AsciiLower(prefix[i])) return false;
        ++i;
    }
    return true;
}

struct QuadVersion {
    uint32_t p[4] = {0, 0, 0, 0};
    bool valid = false;
};

inline QuadVersion ParseQuadVersion(const std::wstring& s) {
    QuadVersion v;
    std::wstring t = TrimWide(s);
    if (t.empty() || t.back() == L'.') return v;
    size_t pos = 0;
    int parts = 0;
    while (pos < t.size() && parts < 4) {
        size_t dot = t.find(L'.', pos);
        std::wstring seg = TrimWide(dot == std::wstring::npos ? t.substr(pos) : t.substr(pos, dot - pos));
        if (seg.empty()) return QuadVersion{};
        uint64_t num = 0;
        for (wchar_t ch : seg) {
            if (ch < L'0' || ch > L'9') return QuadVersion{};
            num = num * 10 + static_cast<uint64_t>(ch - L'0');
            if (num > 0xFFFFFFFFull) return QuadVersion{};
        }
        v.p[parts++] = static_cast<uint32_t>(num);
        if (dot == std::wstring::npos) {
            pos = t.size();
            break;
        }
        pos = dot + 1;
    }
    if (parts == 0 || pos < t.size()) return QuadVersion{};
    v.valid = true;
    return v;
}

inline int CompareQuadVersion(const QuadVersion& a, const QuadVersion& b) {
    for (int i = 0; i < 4; ++i) {
        if (a.p[i] < b.p[i]) return -1;
        if (a.p[i] > b.p[i]) return 1;
    }
    return 0;
}

inline std::wstring DecodeInfBytesToWide(const std::vector<uint8_t>& raw) {
    if (raw.empty()) return L"";
    if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        size_t chars = (raw.size() - 2) / 2;
        std::wstring w;
        w.reserve(chars);
        for (size_t i = 0; i < chars; ++i) {
            uint16_t codeUnit = static_cast<uint16_t>(raw[2 + i * 2]) |
                                (static_cast<uint16_t>(raw[2 + i * 2 + 1]) << 8);
            w.push_back(static_cast<wchar_t>(codeUnit));
        }
        return w;
    }
    size_t offset = 0;
    if (raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        offset = 3;
    }
    // INF directives and DriverVer are ASCII; widen bytes cleanly for cross-platform parsing.
    std::wstring w;
    w.reserve(raw.size() - offset);
    for (size_t i = offset; i < raw.size(); ++i) {
        w.push_back(static_cast<wchar_t>(raw[i]));
    }
    return w;
}

inline std::wstring ParseDriverVersionFromInfText(const std::wstring& text) {
    if (text.empty()) return L"";
    bool inVersionSection = false;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find(L'\n', pos);
        std::wstring line = (nl == std::wstring::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        size_t semi = line.find(L';');
        if (semi != std::wstring::npos) line.resize(semi);
        line = TrimWide(line);
        if (line.size() >= 2 && line.front() == L'[' && line.back() == L']') {
            std::wstring sec = TrimWide(line.substr(1, line.size() - 2));
            inVersionSection = EqualsInsensitiveAscii(sec, L"Version");
        } else if (inVersionSection && !line.empty()) {
            size_t eq = line.find(L'=');
            if (eq != std::wstring::npos) {
                std::wstring key = TrimWide(line.substr(0, eq));
                if (EqualsInsensitiveAscii(key, L"DriverVer")) {
                    std::wstring val = TrimWide(line.substr(eq + 1));
                    size_t comma = val.find(L',');
                    std::wstring ver = TrimWide(comma == std::wstring::npos ? val : val.substr(comma + 1));
                    if (ParseQuadVersion(ver).valid) {
                        return ver;
                    }
                }
            }
        }
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }
    return L"";
}

struct VirtioGpuDeviceInfo {
    std::wstring instanceId;
    std::wstring service;
    std::wstring driverKey;
    std::wstring infPath;
    std::wstring infSection;
    std::wstring driverVersion;
    std::wstring matchingDeviceId;
    uint32_t devNodeStatus = 0;
    uint32_t problemNumber = 0;
    bool hasStatus = false;
};

inline bool IsVioGpu3dBoundDevice(const VirtioGpuDeviceInfo& d) {
    if (!EqualsInsensitiveAscii(d.service, L"VioGpu3D")) return false;
    if (d.infPath.empty() ||
        EqualsInsensitiveAscii(d.infPath, L"display.inf") ||
        EqualsInsensitiveAscii(d.infPath, L"basicdisplay.inf")) {
        return false;
    }
    if (!StartsWithInsensitiveAscii(d.infSection, L"VioGpu3D_Inst")) return false;
    return ParseQuadVersion(d.driverVersion).valid;
}

enum class BindingVerdict {
    Ok,
    NeedsReboot,
    NotBound,
    VersionTooOld,
    VersionMismatch,
    TrackMismatch,
    UnsignedDriverInTestMode,
    FatalProblemCode,
};

struct DeviceEvalResult {
    BindingVerdict verdict = BindingVerdict::Ok;
    uint32_t problemNumber = 0;
};

inline DeviceEvalResult EvaluateVirtioGpuDevice(const VirtioGpuDeviceInfo& d,
                                                const QuadVersion& targetQuad,
                                                bool testSigningActive) {
    if (!IsVioGpu3dBoundDevice(d)) {
        return {BindingVerdict::NotBound, d.problemNumber};
    }
    QuadVersion boundQuad = ParseQuadVersion(d.driverVersion);
    if (targetQuad.valid && CompareQuadVersion(boundQuad, targetQuad) < 0) {
        return {BindingVerdict::VersionTooOld, d.problemNumber};
    }
    if (d.hasStatus) {
        if (d.problemNumber == kCmProbUnsignedDriver) {
            if (!testSigningActive) {
                return {BindingVerdict::NeedsReboot, d.problemNumber};
            }
            return {BindingVerdict::UnsignedDriverInTestMode, d.problemNumber};
        }
        if (d.problemNumber == kCmProbFailedInstall || d.problemNumber == kCmProbDriverBlocked) {
            return {BindingVerdict::FatalProblemCode, d.problemNumber};
        }
        if ((d.devNodeStatus & kDnNeedRestart) != 0 || d.problemNumber == kCmProbNeedRestart) {
            return {BindingVerdict::NeedsReboot, d.problemNumber};
        }
    }
    return {BindingVerdict::Ok, d.problemNumber};
}

// Strict track-switch verification: requires BOTH exact target track match
// (e.g. "signed" vs "custom") AND exact QuadVersion match so switching from
// custom 100.6.101.58233 to WHCP 100.6.101.58000 can NEVER false-pass if the
// newer custom version remained bound.
inline DeviceEvalResult EvaluateVirtioGpuTrackSwitch(const VirtioGpuDeviceInfo& d,
                                                     const QuadVersion& targetQuad,
                                                     const std::wstring& targetTrack,
                                                     const std::wstring& detectedTrack,
                                                     bool testSigningActive) {
    if (!IsVioGpu3dBoundDevice(d)) {
        return {BindingVerdict::NotBound, d.problemNumber};
    }
    if (!targetTrack.empty() && !EqualsInsensitiveAscii(detectedTrack, targetTrack.c_str())) {
        return {BindingVerdict::TrackMismatch, d.problemNumber};
    }
    QuadVersion boundQuad = ParseQuadVersion(d.driverVersion);
    if (targetQuad.valid && CompareQuadVersion(boundQuad, targetQuad) != 0) {
        return {BindingVerdict::VersionMismatch, d.problemNumber};
    }
    return EvaluateVirtioGpuDevice(d, targetQuad, testSigningActive);
}

struct VirtioFsDeviceInfo {
    std::wstring instanceId;
    std::wstring service;
    std::wstring driverVersion;
    std::wstring track; // "signed", "custom", or "none"
    uint32_t devNodeStatus = 0;
    uint32_t problemNumber = 0;
    bool hasStatus = false;
};

inline DeviceEvalResult EvaluateVirtioFsTrackSwitch(const VirtioFsDeviceInfo& d,
                                                    const QuadVersion& targetQuad,
                                                    const std::wstring& targetTrack,
                                                    bool testSigningActive) {
    if (!EqualsInsensitiveAscii(d.service, L"VirtioFsDrv")) {
        return {BindingVerdict::NotBound, d.problemNumber};
    }
    if (!targetTrack.empty() && !EqualsInsensitiveAscii(d.track, targetTrack.c_str())) {
        return {BindingVerdict::TrackMismatch, d.problemNumber};
    }
    QuadVersion boundQuad = ParseQuadVersion(d.driverVersion);
    if (!boundQuad.valid) {
        return {BindingVerdict::NotBound, d.problemNumber};
    }
    if (targetQuad.valid && CompareQuadVersion(boundQuad, targetQuad) != 0) {
        return {BindingVerdict::VersionMismatch, d.problemNumber};
    }
    if (d.hasStatus) {
        if (d.problemNumber == kCmProbUnsignedDriver) {
            if (!testSigningActive) {
                return {BindingVerdict::NeedsReboot, d.problemNumber};
            }
            return {BindingVerdict::UnsignedDriverInTestMode, d.problemNumber};
        }
        if (d.problemNumber == kCmProbFailedInstall || d.problemNumber == kCmProbDriverBlocked) {
            return {BindingVerdict::FatalProblemCode, d.problemNumber};
        }
        if ((d.devNodeStatus & kDnNeedRestart) != 0 || d.problemNumber == kCmProbNeedRestart) {
            return {BindingVerdict::NeedsReboot, d.problemNumber};
        }
    }
    return {BindingVerdict::Ok, d.problemNumber};
}

// Parse an SMBIOS Type 11 OEM string value from a raw GetSystemFirmwareTable('RSMB', 0) buffer.
// Per SMBIOS 3.x §6.1.3, unformatted sections with 0 strings terminate with two NUL bytes (\0\0),
// whereas non-empty string sets terminate with the final string's NUL followed by one extra NUL.
inline bool ParseSmbiosOemStringValue(const uint8_t* buf, size_t bufSize,
                                      const char* prefix, std::string& outVal) {
    outVal.clear();
    if (!buf || bufSize < 12 || !prefix || !*prefix) return false;
    size_t prefixLen = 0;
    while (prefix[prefixLen] != '\0') ++prefixLen;

    uint32_t tableLen = static_cast<uint32_t>(buf[4]) |
                        (static_cast<uint32_t>(buf[5]) << 8) |
                        (static_cast<uint32_t>(buf[6]) << 16) |
                        (static_cast<uint32_t>(buf[7]) << 24);
    size_t tableEnd = 8 + static_cast<size_t>(tableLen);
    if (tableEnd > bufSize) tableEnd = bufSize;

    size_t pos = 8;
    while (pos + 4 <= tableEnd) {
        uint8_t type = buf[pos];
        uint8_t len = buf[pos + 1];
        if (len < 4 || pos + len > tableEnd) break;
        size_t strPos = pos + len;
        if (type == 11) {
            bool hadStrings = false;
            while (strPos < tableEnd && buf[strPos] != 0) {
                hadStrings = true;
                size_t sStart = strPos;
                while (strPos < tableEnd && buf[strPos] != 0) ++strPos;
                size_t sLen = strPos - sStart;
                if (sLen > prefixLen) {
                    bool match = true;
                    for (size_t i = 0; i < prefixLen; ++i) {
                        char a = static_cast<char>(buf[sStart + i]);
                        char b = prefix[i];
                        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
                        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
                        if (a != b) { match = false; break; }
                    }
                    if (match) {
                        outVal.assign(reinterpret_cast<const char*>(buf + sStart + prefixLen), sLen - prefixLen);
                        return true;
                    }
                }
                if (strPos < tableEnd && buf[strPos] == 0) ++strPos;
            }
            if (hadStrings) {
                if (strPos < tableEnd && buf[strPos] == 0) ++strPos;
            } else {
                if (strPos + 1 < tableEnd && buf[strPos] == 0 && buf[strPos + 1] == 0) {
                    strPos += 2;
                } else {
                    break;
                }
            }
        } else {
            bool foundEnd = false;
            while (strPos + 1 < tableEnd) {
                if (buf[strPos] == 0 && buf[strPos + 1] == 0) {
                    strPos += 2;
                    foundEnd = true;
                    break;
                }
                ++strPos;
            }
            if (!foundEnd) break;
        }
        if (type == 127) break;
        pos = strPos;
    }
    return false;
}

// ---------------- Rebootless Driver Hot-Reload & Pending Rename Helpers ----------------

inline bool ShouldMoveAsideDisplayDriverFiles(const VirtioGpuDeviceInfo* boundDevice,
                                              const QuadVersion& targetQuad,
                                              bool isSignedTrack) {
    if (isSignedTrack) return false;
    if (!boundDevice || !IsVioGpu3dBoundDevice(*boundDevice)) return false;
    if (!targetQuad.valid) return false;
    QuadVersion installedQuad = ParseQuadVersion(boundDevice->driverVersion);
    if (!installedQuad.valid) return false;
    return CompareQuadVersion(targetQuad, installedQuad) > 0;
}

struct MovedDriverFile {
    std::wstring originalPath;
    std::wstring movedPath;
};

// Unconditionally reconciles moved-aside driver files after pnputil finishes:
// - If pnputil failed OR pnputil did not recreate originalPath (e.g. rc=259),
//   restores movedPath back to originalPath so the guest is never left missing
//   a display UMD/helper binary.
// - Only schedules delayed delete-on-reboot on movedPath AFTER confirming
//   pnputil succeeded AND originalPath exists on disk.
template <typename ExistsFn, typename MoveFn, typename ScheduleDeleteFn>
inline void FinalizeMovedDriverFiles(const std::vector<MovedDriverFile>& movedFiles,
                                     bool pnpSucceeded,
                                     ExistsFn&& existsFn,
                                     MoveFn&& moveFn,
                                     ScheduleDeleteFn&& scheduleDeleteFn,
                                     std::vector<std::wstring>* outRestored = nullptr,
                                     std::vector<std::wstring>* outDeferredDeletes = nullptr) {
    for (const auto& entry : movedFiles) {
        const bool origExists = existsFn(entry.originalPath);
        if (!pnpSucceeded || !origExists) {
            if (existsFn(entry.movedPath)) {
                if (moveFn(entry.movedPath, entry.originalPath) && outRestored) {
                    outRestored->push_back(entry.originalPath);
                }
            }
        } else {
            if (existsFn(entry.movedPath)) {
                scheduleDeleteFn(entry.movedPath);
                if (outDeferredDeletes) {
                    outDeferredDeletes->push_back(entry.movedPath);
                }
            }
        }
    }
}

// Returns deduplicated PIDs present in BOTH prePnpPids and postPnpPids so
// caller terminates ONLY stale pre-upgrade processes and never kills a newly
// respawned instance (e.g. dwm.exe restarted by Winlogon during pnputil).
inline std::vector<uint32_t> FindStaleProcessIds(const std::vector<uint32_t>& prePnpPids,
                                                 const std::vector<uint32_t>& postPnpPids) {
    std::vector<uint32_t> stale;
    for (uint32_t pid : postPnpPids) {
        if (pid == 0) continue;
        bool inPre = false;
        for (uint32_t pre : prePnpPids) {
            if (pre == pid) {
                inPre = true;
                break;
            }
        }
        if (!inPre) continue;
        bool alreadyAdded = false;
        for (uint32_t s : stale) {
            if (s == pid) {
                alreadyAdded = true;
                break;
            }
        }
        if (!alreadyAdded) {
            stale.push_back(pid);
        }
    }
    return stale;
}

inline bool IsTrackedDisplayDriverFileName(const std::wstring& path) {
    size_t sl = path.find_last_of(L"\\/");
    std::wstring leaf = (sl == std::wstring::npos) ? path : path.substr(sl + 1);
    static const wchar_t* const kTrackedNames[] = {
        L"neptune_umd.dll",
        L"neptune_umd_x86.dll",
        L"viogpu3d.sys",
        L"vgpusrv.exe",
        L"viogpuap.exe",
        L"libgallium_wgl.dll",
        L"libgallium_wgl_x86.dll",
        L"vulkan_virtio.dll",
        L"vulkan_virtio_x86.dll",
    };
    for (const wchar_t* name : kTrackedNames) {
        if (EqualsInsensitiveAscii(leaf, name)) {
            return true;
        }
    }
    return false;
}

// Parses HKLM\...\Session Manager\PendingFileRenameOperations raw REG_MULTI_SZ
// buffer into (src, dst) pairs. Note that delete-on-reboot entries (such as
// *.vag-old.* cleanup) encode an EMPTY dst string (`src\0\0`) inside the
// REG_MULTI_SZ buffer, so we advance by character count rather than stopping
// at the first embedded empty string, and ignore all empty-dst delete entries.
inline std::vector<std::wstring> FindPendingDriverRenames(const wchar_t* multiSzBuf, size_t wcharCount) {
    std::vector<std::wstring> matches;
    if (!multiSzBuf || wcharCount == 0) return matches;

    size_t pos = 0;
    while (pos < wcharCount) {
        if (multiSzBuf[pos] == L'\0') {
            // Empty source string terminates the REG_MULTI_SZ sequence.
            break;
        }
        size_t srcEnd = pos;
        while (srcEnd < wcharCount && multiSzBuf[srcEnd] != L'\0') ++srcEnd;
        pos = (srcEnd < wcharCount) ? (srcEnd + 1) : wcharCount;
        if (pos >= wcharCount) break;

        size_t dstStart = pos;
        size_t dstEnd = dstStart;
        while (dstEnd < wcharCount && multiSzBuf[dstEnd] != L'\0') ++dstEnd;
        pos = (dstEnd < wcharCount) ? (dstEnd + 1) : wcharCount;

        if (dstEnd == dstStart) {
            // Empty destination => delayed delete (e.g. *.vag-old.*), not a pending driver replacement.
            continue;
        }

        std::wstring dst(multiSzBuf + dstStart, dstEnd - dstStart);
        std::wstring cleanDst = dst;
        if (!cleanDst.empty() && cleanDst[0] == L'!') {
            cleanDst.erase(0, 1);
        }
        if (StartsWithInsensitiveAscii(cleanDst, L"\\??\\")) {
            cleanDst.erase(0, 4);
        }
        if (IsTrackedDisplayDriverFileName(cleanDst)) {
            bool dup = false;
            for (const auto& existing : matches) {
                if (EqualsInsensitiveAscii(existing, cleanDst.c_str())) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                matches.push_back(std::move(cleanDst));
            }
        }
    }
    return matches;
}

} // namespace vag_driver_verify
