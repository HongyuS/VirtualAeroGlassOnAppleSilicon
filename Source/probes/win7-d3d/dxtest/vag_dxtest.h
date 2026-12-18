/*
 * vag_dxtest.h - Shared test runner, pixel-differential oracle, minimal
 * self-contained PNG writer, CRC32, and JSON reporter for vag-dxtest.
 *
 * Targets bare stock Windows 7 SP1 (x86 & x64) with zero non-stock DLLs.
 */
#ifndef VAG_DXTEST_H
#define VAG_DXTEST_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>

/* Placement new (used with -nostdinc++ on MinGW; guard against MSVC <new>). */
#if !defined(__PLACEMENT_NEW_INLINE)
#define __PLACEMENT_NEW_INLINE
inline void *operator new(size_t, void *p) noexcept { return p; }
#endif

#if defined(_MSC_VER)
#define VAG_NOINLINE __declspec(noinline)
#else
#define VAG_NOINLINE __attribute__((noinline))
#endif

namespace vag {

/* ---------- Minimal Self-Contained Str & Vec (Zero libstdc++ / Zero UCRT) ---------- */
struct Str {
    char  *buf = nullptr;
    size_t len = 0;
    size_t cap = 0;

    Str() = default;
    Str(const char *s) { assign(s ? s : "", s ? strlen(s) : 0); }
    Str(const char *s, size_t n) { assign(s, n); }
    Str(const Str &o) { assign(o.c_str(), o.len); }
    Str(Str &&o) noexcept : buf(o.buf), len(o.len), cap(o.cap) { o.buf = nullptr; o.len = o.cap = 0; }
    ~Str() { free(buf); }

    Str &operator=(const Str &o) {
        if (this != &o) assign(o.c_str(), o.len);
        return *this;
    }
    Str &operator=(Str &&o) noexcept {
        if (this != &o) { free(buf); buf = o.buf; len = o.len; cap = o.cap; o.buf = nullptr; o.len = o.cap = 0; }
        return *this;
    }
    Str &operator=(const char *s) { assign(s ? s : "", s ? strlen(s) : 0); return *this; }

    VAG_NOINLINE void reserve(size_t n) {
        if (n >= 0x10000000u || n + 1 <= cap) return;
        size_t nc = cap ? cap * 2 : 32;
        while (nc < n + 1) nc *= 2;
        char *nb = (char *)malloc(nc);
        if (!nb) abort();
        if (buf && len) memcpy(nb, buf, len);
        nb[len] = '\0';
        free(buf);
        buf = nb; cap = nc;
    }
    void assign(const char *s, size_t n) {
        if (!s || n == 0 || n >= 0x10000000u) { len = 0; if (buf) buf[0] = '\0'; return; }
        reserve(n);
        memcpy(buf, s, n);
        len = n;
        buf[len] = '\0';
    }
    void append(const char *s, size_t n) {
        if (!s || !n || n >= 0x10000000u || len >= 0x10000000u) return;
        reserve(len + n);
        memcpy(buf + len, s, n);
        len += n;
        buf[len] = '\0';
    }
    void push_back(char c) { append(&c, 1); }
    Str &operator+=(const char *s) { if (s) append(s, strlen(s)); return *this; }
    Str &operator+=(const Str &o) { append(o.c_str(), o.len); return *this; }
    const char *c_str() const { return buf ? buf : ""; }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    char operator[](size_t i) const { return (buf && i < len) ? buf[i] : '\0'; }
    char back() const { return (buf && len) ? buf[len - 1] : '\0'; }
    const char *begin() const { return c_str(); }
    const char *end() const { return c_str() + len; }

    static constexpr size_t npos = (size_t)-1;
    size_t find(const Str &sub) const {
        if (sub.empty()) return 0;
        const char *p = strstr(c_str(), sub.c_str());
        return p ? (size_t)(p - c_str()) : npos;
    }
    size_t find_last_of(const char *chars) const {
        for (size_t i = len; i > 0; --i)
            if (strchr(chars, buf[i - 1])) return i - 1;
        return npos;
    }
    Str substr(size_t pos, size_t count = npos) const {
        if (pos >= len) return Str();
        size_t n = len - pos;
        if (count < n) n = count;
        return Str(buf + pos, n);
    }
    bool operator==(const char *s) const { return strcmp(c_str(), s ? s : "") == 0; }
    bool operator==(const Str &o) const { return len == o.len && memcmp(c_str(), o.c_str(), len) == 0; }
    bool operator!=(const Str &o) const { return !(*this == o); }
};

inline Str operator+(const Str &a, const Str &b) { Str r = a; r += b; return r; }
inline Str operator+(const Str &a, const char *b) { Str r = a; r += b; return r; }
inline Str operator+(const char *a, const Str &b) { Str r(a); r += b; return r; }

template <typename T>
struct Vec {
    T     *ptr = nullptr;
    size_t len = 0;
    size_t cap = 0;

    Vec() = default;
    Vec(size_t n, const T &val = T()) { resize(n, val); }
    Vec(const T *first, const T *last) { insert_range(first, last); }
    Vec(const Vec &o) {
        reserve(o.len);
        for (size_t i = 0; i < o.len; ++i) new (ptr + i) T(o.ptr[i]);
        len = o.len;
    }
    Vec(Vec &&o) noexcept : ptr(o.ptr), len(o.len), cap(o.cap) { o.ptr = nullptr; o.len = o.cap = 0; }
    ~Vec() { clear(); free(ptr); }

    Vec &operator=(const Vec &o) {
        if (this != &o) {
            clear();
            reserve(o.len);
            for (size_t i = 0; i < o.len; ++i) new (ptr + i) T(o.ptr[i]);
            len = o.len;
        }
        return *this;
    }
    Vec &operator=(Vec &&o) noexcept {
        if (this != &o) { clear(); free(ptr); ptr = o.ptr; len = o.len; cap = o.cap; o.ptr = nullptr; o.len = o.cap = 0; }
        return *this;
    }

    void clear() {
        for (size_t i = 0; i < len; ++i) ptr[i].~T();
        len = 0;
    }
    void reserve(size_t n) {
        if (n <= cap) return;
        size_t nc = cap ? cap * 2 : 16;
        while (nc < n) nc *= 2;
        T *np = (T *)malloc(nc * sizeof(T));
        for (size_t i = 0; i < len; ++i) {
            new (np + i) T(static_cast<T &&>(ptr[i]));
            ptr[i].~T();
        }
        free(ptr);
        ptr = np; cap = nc;
    }
    void resize(size_t n, const T &val = T()) {
        if (n > cap) reserve(n);
        for (size_t i = len; i < n; ++i) new (ptr + i) T(val);
        for (size_t i = n; i < len; ++i) ptr[i].~T();
        len = n;
    }
    void push_back(const T &v) { reserve(len + 1); new (ptr + len) T(v); ++len; }
    void push_back(T &&v) { reserve(len + 1); new (ptr + len) T(static_cast<T &&>(v)); ++len; }
    void insert_range(const T *first, const T *last) {
        size_t n = (size_t)(last - first);
        if (!n) return;
        reserve(len + n);
        for (size_t i = 0; i < n; ++i) new (ptr + len + i) T(first[i]);
        len += n;
    }
    T *data() { return ptr; }
    const T *data() const { return ptr; }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    T &operator[](size_t i) { return ptr[i]; }
    const T &operator[](size_t i) const { return ptr[i]; }
    T *begin() { return ptr; }
    T *end() { return ptr + len; }
    const T *begin() const { return ptr; }
    const T *end() const { return ptr + len; }
};

/* ---------- CRC32 (IEEE 802.3) ---------- */
inline uint32_t crc32_bytes(const void *data, size_t len, uint32_t seed = 0) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    uint32_t c = ~seed;
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; ++i)
        c = table[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return ~c;
}

/* ---------- RGBA8 Image ---------- */
struct Image {
    uint32_t width = 0;
    uint32_t height = 0;
    Vec<uint8_t> rgba; // top-down, 4 bytes/pixel (R, G, B, A)

    Image() = default;
    Image(uint32_t w, uint32_t h) : width(w), height(h), rgba((size_t)w * h * 4, 0) {}

    bool empty() const { return width == 0 || height == 0 || rgba.size() != (size_t)width * height * 4; }

    uint8_t *px(uint32_t x, uint32_t y) { return &rgba[((size_t)y * width + x) * 4]; }
    const uint8_t *px(uint32_t x, uint32_t y) const { return &rgba[((size_t)y * width + x) * 4]; }

    void set(uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        if (x >= width || y >= height) return;
        uint8_t *p = px(x, y);
        p[0] = r; p[1] = g; p[2] = b; p[3] = a;
    }

    void fill(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
                set(x, y, r, g, b, a);
    }

    void fill_rect(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                   uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        if (x1 > width) x1 = width;
        if (y1 > height) y1 = height;
        for (uint32_t y = y0; y < y1; ++y)
            for (uint32_t x = x0; x < x1; ++x)
                set(x, y, r, g, b, a);
    }

    uint32_t crc32() const {
        return rgba.empty() ? 0u : crc32_bytes(rgba.data(), rgba.size());
    }
};

/* ---------- Minimal Self-Contained PNG Writer (Uncompressed Zlib Stored Blocks) ---------- */
inline void png_put_be32(Vec<uint8_t> &v, uint32_t x) {
    v.push_back((uint8_t)((x >> 24) & 0xFF));
    v.push_back((uint8_t)((x >> 16) & 0xFF));
    v.push_back((uint8_t)((x >>  8) & 0xFF));
    v.push_back((uint8_t)((x >>  0) & 0xFF));
}

inline void png_append_chunk(Vec<uint8_t> &out, const char type[4],
                             const uint8_t *data, size_t len) {
    png_put_be32(out, (uint32_t)len);
    size_t typePos = out.size();
    out.insert_range((const uint8_t *)type, (const uint8_t *)type + 4);
    if (len > 0) out.insert_range(data, data + len);
    uint32_t crc = crc32_bytes(out.data() + typePos, 4 + len);
    png_put_be32(out, crc);
}

inline bool write_png_rgba(const Str &path, const Image &img) {
    if (img.empty()) return false;

    // Build raw filtered scanlines: 1 filter byte (0=None) + W*4 RGBA bytes per row.
    const size_t rowBytes = 1 + (size_t)img.width * 4;
    Vec<uint8_t> raw(rowBytes * img.height);
    for (uint32_t y = 0; y < img.height; ++y) {
        raw[y * rowBytes] = 0;
        memcpy(raw.data() + y * rowBytes + 1,
               img.rgba.data() + (size_t)y * img.width * 4,
               (size_t)img.width * 4);
    }

    // Wrap raw scanlines in RFC 1950 zlib stream using uncompressed DEFLATE stored blocks.
    Vec<uint8_t> z;
    z.reserve(raw.size() + 64);
    z.push_back(0x78); // CMF: deflate, 32K window
    z.push_back(0x01); // FLG: no preset dict, FCHECK valid (0x7801 % 31 == 0)

    uint32_t s1 = 1, s2 = 0;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }

    size_t pos = 0;
    while (pos < raw.size()) {
        size_t chunk = raw.size() - pos;
        if (chunk > 65535u) chunk = 65535u;
        uint8_t bfinal = (pos + chunk == raw.size()) ? 1u : 0u;
        z.push_back(bfinal); // BFINAL | BTYPE=00 (stored)
        uint16_t len16 = (uint16_t)chunk;
        uint16_t nlen16 = (uint16_t)(~len16);
        z.push_back((uint8_t)(len16 & 0xFF));
        z.push_back((uint8_t)((len16 >> 8) & 0xFF));
        z.push_back((uint8_t)(nlen16 & 0xFF));
        z.push_back((uint8_t)((nlen16 >> 8) & 0xFF));
        z.insert_range(raw.data() + pos, raw.data() + pos + chunk);
        pos += chunk;
    }
    png_put_be32(z, (s2 << 16) | s1);

    // Assemble PNG file
    static const uint8_t kSig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    Vec<uint8_t> png(kSig, kSig + 8);
    Vec<uint8_t> ihdr;
    png_put_be32(ihdr, img.width);
    png_put_be32(ihdr, img.height);
    ihdr.push_back(8); // bit depth
    ihdr.push_back(6); // color type RGBA
    ihdr.push_back(0); // compression
    ihdr.push_back(0); // filter
    ihdr.push_back(0); // interlace
    png_append_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    png_append_chunk(png, "IDAT", z.data(), z.size());
    png_append_chunk(png, "IEND", nullptr, 0);

    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(png.data(), 1, png.size(), f) == png.size();
    fclose(f);
    return ok;
}

/* ---------- 3-Panel Side-by-Side Diff PNG: [HAL | REF/WARP/EXPECTED | 10x Amplified Diff] ---------- */
inline bool write_diff_png(const Str &path, const Image &hal, const Image &ref) {
    if (hal.empty() || ref.empty() || hal.width != ref.width || hal.height != ref.height)
        return false;
    const uint32_t w = hal.width, h = hal.height;
    Image out(w * 3, h);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t *a = hal.px(x, y);
            const uint8_t *b = ref.px(x, y);
            out.set(x,         y, a[0], a[1], a[2], 255);
            out.set(x + w,     y, b[0], b[1], b[2], 255);
            int dr = abs((int)a[0] - (int)b[0]) * 10;
            int dg = abs((int)a[1] - (int)b[1]) * 10;
            int db = abs((int)a[2] - (int)b[2]) * 10;
            int da = abs((int)a[3] - (int)b[3]) * 10;
            // Make alpha-only diffs visible as bright magenta in diff panel
            if (dr == 0 && dg == 0 && db == 0 && da > 0) { dr = da; db = da; }
            out.set(x + w * 2, y,
                    (uint8_t)(dr > 255 ? 255 : dr),
                    (uint8_t)(dg > 255 ? 255 : dg),
                    (uint8_t)(db > 255 ? 255 : db),
                    255);
        }
    }
    return write_png_rgba(path, out);
}

/* ---------- Pixel Comparison ---------- */
struct DiffStats {
    uint32_t max_diff = 0;
    uint32_t mismatch_pixels = 0;
    uint32_t first_x = 0;
    uint32_t first_y = 0;
    uint8_t  hal_first[4] = {};
    uint8_t  ref_first[4] = {};
    uint32_t hal_crc = 0;
    uint32_t ref_crc = 0;
};

inline DiffStats compare_images(const Image &hal, const Image &ref, uint32_t tol, bool check_alpha = false) {
    DiffStats s;
    s.hal_crc = hal.crc32();
    s.ref_crc = ref.crc32();
    if (hal.empty() || ref.empty() || hal.width != ref.width || hal.height != ref.height) {
        s.max_diff = 255;
        s.mismatch_pixels = 1;
        return s;
    }
    const int nCh = check_alpha ? 4 : 3;
    for (uint32_t y = 0; y < hal.height; ++y) {
        for (uint32_t x = 0; x < hal.width; ++x) {
            const uint8_t *a = hal.px(x, y);
            const uint8_t *b = ref.px(x, y);
            uint32_t md = 0;
            for (int c = 0; c < nCh; ++c) {
                uint32_t d = (uint32_t)abs((int)a[c] - (int)b[c]);
                if (d > md) md = d;
            }
            if (md > s.max_diff) s.max_diff = md;
            if (md > tol) {
                if (s.mismatch_pixels == 0) {
                    s.first_x = x; s.first_y = y;
                    memcpy(s.hal_first, a, 4);
                    memcpy(s.ref_first, b, 4);
                }
                s.mismatch_pixels++;
            }
        }
    }
    return s;
}

/* ---------- Directory / Path Helpers ---------- */
inline void ensure_dir_recursive(const Str &dir) {
    if (dir.empty()) return;
    Str cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        char c = dir[i];
        cur.push_back(c);
        if ((c == '\\' || c == '/') && cur.size() > 1) {
            if (!(cur.size() == 3 && cur[1] == ':'))
                CreateDirectoryA(cur.c_str(), nullptr);
        }
    }
    CreateDirectoryA(dir.c_str(), nullptr);
}

inline Str sanitize_filename(const Str &s) {
    Str out;
    out.reserve(s.size());
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-')
            out.push_back(c);
        else
            out.push_back('_');
    }
    return out;
}

inline Str join_path(const Str &dir, const Str &file) {
    if (dir.empty()) return file;
    char last = dir.back();
    if (last == '\\' || last == '/') return dir + file;
    return dir + "\\" + file;
}

inline Str fmt_str(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return Str(buf);
}

/* ---------- Hidden Win32 Window RAII ---------- */
struct HiddenWindow {
    HWND hwnd = nullptr;
    bool create(int w = 64, int h = 64) {
        static bool clsReg = false;
        static const char *kCls = "VagDxTestHiddenWnd";
        if (!clsReg) {
            WNDCLASSA wc = {};
            wc.lpfnWndProc = DefWindowProcA;
            wc.hInstance = GetModuleHandleA(nullptr);
            wc.lpszClassName = kCls;
            RegisterClassA(&wc);
            clsReg = true;
        }
        hwnd = CreateWindowExA(0, kCls, "vag-dxtest", WS_POPUP,
                               0, 0, w, h, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr);
        return hwnd != nullptr;
    }
    ~HiddenWindow() {
        if (hwnd) DestroyWindow(hwnd);
    }
};

/* ---------- Dynamic DLL Guard RAII (Declare BEFORE COM/Device Objects) ---------- */
struct DllGuard {
    HMODULE h = nullptr;
    explicit DllGuard(const char *name) : h(LoadLibraryA(name)) {}
    ~DllGuard() { if (h) FreeLibrary(h); }
    DllGuard(const DllGuard &) = delete;
    DllGuard &operator=(const DllGuard &) = delete;
    explicit operator bool() const { return h != nullptr; }
    template <typename Fn>
    Fn sym(const char *name) const {
        return h ? (Fn)(void *)GetProcAddress(h, name) : nullptr;
    }
};

/* ---------- Test Config, Result & Registry ---------- */
enum class TestStatus { PASS, FAIL, SKIP };

struct TestConfig {
    Str      suite = "all"; // all|dx8|dx9|dx9ex|dx10|dx11
    Str      filter;
    Str      out_dir;
    Str      json_path;
    Str      ref_dll;
    uint32_t tol = 2;
    bool     list_only = false;
};

struct TestResult {
    Str         name;
    Str         suite;
    TestStatus  status = TestStatus::FAIL;
    Str         oracle = "NONE"; // WARP | REF | GOLDEN | NONE
    double      duration_ms = 0.0;
    uint32_t    hal_crc = 0;
    uint32_t    ref_crc = 0;
    bool        has_crc = false;
    uint32_t    max_diff = 0;
    uint32_t    mismatch_pixels = 0;
    Str         diff_png;
    Str         detail;
};

struct TestContext {
    const TestConfig &cfg;

    // Evaluate a pixel-differential test and emit 3-panel diff PNG on mismatch.
    TestResult check_pixels(const Str &name, const Str &suite,
                            const Str &oracle,
                            const Image &hal, const Image &ref,
                            uint32_t tol_override, bool check_alpha = false) const {
        TestResult r;
        r.name = name;
        r.suite = suite;
        r.oracle = oracle;
        DiffStats ds = compare_images(hal, ref, tol_override, check_alpha);
        r.hal_crc = ds.hal_crc;
        r.ref_crc = ds.ref_crc;
        r.has_crc = true;
        r.max_diff = ds.max_diff;
        r.mismatch_pixels = ds.mismatch_pixels;
        if (ds.mismatch_pixels == 0) {
            r.status = TestStatus::PASS;
            r.detail = fmt_str("exact/within tol=%u (max_diff=%u)", tol_override, ds.max_diff);
        } else {
            r.status = TestStatus::FAIL;
            r.detail = fmt_str("mismatch=%u px (max_diff=%u, tol=%u) first@(%u,%u) hal=(%u,%u,%u,%u) ref=(%u,%u,%u,%u)",
                               ds.mismatch_pixels, ds.max_diff, tol_override,
                               ds.first_x, ds.first_y,
                               ds.hal_first[0], ds.hal_first[1], ds.hal_first[2], ds.hal_first[3],
                               ds.ref_first[0], ds.ref_first[1], ds.ref_first[2], ds.ref_first[3]);
            if (!cfg.out_dir.empty()) {
                ensure_dir_recursive(cfg.out_dir);
                Str pngPath = join_path(cfg.out_dir, sanitize_filename(name) + "_diff.png");
                if (write_diff_png(pngPath, hal, ref))
                    r.diff_png = pngPath;
            }
        }
        return r;
    }

    TestResult pass(const Str &name, const Str &suite,
                    const Str &oracle, const Str &detail = "") const {
        TestResult r;
        r.name = name; r.suite = suite; r.oracle = oracle;
        r.status = TestStatus::PASS; r.detail = detail;
        return r;
    }

    TestResult fail(const Str &name, const Str &suite,
                    const Str &oracle, const Str &detail) const {
        TestResult r;
        r.name = name; r.suite = suite; r.oracle = oracle;
        r.status = TestStatus::FAIL; r.detail = detail;
        return r;
    }

    TestResult skip(const Str &name, const Str &suite,
                    const Str &oracle, const Str &reason) const {
        TestResult r;
        r.name = name; r.suite = suite; r.oracle = oracle;
        r.status = TestStatus::SKIP; r.detail = reason;
        return r;
    }
};

using TestFn = TestResult (*)(const TestContext &ctx);

struct TestCase {
    Str    name;
    Str    suite;
    TestFn fn;
};

/* ---------- JSON Reporter ---------- */
inline Str json_escape(const Str &s) {
    Str o;
    o.reserve(s.size() + 8);
    for (char ch : s) {
        unsigned char c = (unsigned char)ch;
        switch (c) {
        case '"':  o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n";  break;
        case '\r': o += "\\r";  break;
        case '\t': o += "\\t";  break;
        default:
            if (c < 0x20) {
                char buf[8]; snprintf(buf, sizeof(buf), "\\u%04x", c); o += buf;
            } else {
                o.push_back((char)c);
            }
            break;
        }
    }
    return o;
}

inline bool write_json_report(const Str &path, const Vec<TestResult> &results) {
    size_t slash = path.find_last_of("\\/");
    if (slash != Str::npos)
        ensure_dir_recursive(path.substr(0, slash));

    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;

    uint32_t passed = 0, failed = 0, skipped = 0;
    for (const auto &r : results) {
        if (r.status == TestStatus::PASS) passed++;
        else if (r.status == TestStatus::FAIL) failed++;
        else skipped++;
    }

#ifdef _WIN64
    const char *arch = "x64";
#else
    const char *arch = "x86";
#endif

    fprintf(f, "{\n");
    fprintf(f, "  \"tool\": \"vag-dxtest\",\n");
    fprintf(f, "  \"arch\": \"%s\",\n", arch);
    fprintf(f, "  \"summary\": {\n");
    fprintf(f, "    \"total\": %u,\n", (unsigned)results.size());
    fprintf(f, "    \"passed\": %u,\n", passed);
    fprintf(f, "    \"failed\": %u,\n", failed);
    fprintf(f, "    \"skipped\": %u\n", skipped);
    fprintf(f, "  },\n");
    fprintf(f, "  \"tests\": [\n");
    for (size_t i = 0; i < results.size(); ++i) {
        const auto &r = results[i];
        const char *st = r.status == TestStatus::PASS ? "PASS" :
                         r.status == TestStatus::FAIL ? "FAIL" : "SKIP";
        fprintf(f, "    {\n");
        fprintf(f, "      \"name\": \"%s\",\n", json_escape(r.name).c_str());
        fprintf(f, "      \"suite\": \"%s\",\n", json_escape(r.suite).c_str());
        fprintf(f, "      \"status\": \"%s\",\n", st);
        fprintf(f, "      \"oracle\": \"%s\",\n", json_escape(r.oracle).c_str());
        fprintf(f, "      \"duration_ms\": %.2f,\n", r.duration_ms);
        if (r.has_crc) {
            fprintf(f, "      \"hal_crc\": \"0x%08x\",\n", r.hal_crc);
            fprintf(f, "      \"ref_crc\": \"0x%08x\",\n", r.ref_crc);
        }
        fprintf(f, "      \"max_diff\": %u,\n", r.max_diff);
        fprintf(f, "      \"mismatch_pixels\": %u,\n", r.mismatch_pixels);
        fprintf(f, "      \"diff_png\": \"%s\",\n", json_escape(r.diff_png).c_str());
        fprintf(f, "      \"detail\": \"%s\"\n", json_escape(r.detail).c_str());
        fprintf(f, "    }%s\n", (i + 1 < results.size()) ? "," : "");
    }
    fprintf(f, "  ]\n");
    fprintf(f, "}\n");
    fclose(f);
    return true;
}

/* ---------- Suite Registration Entry Points ---------- */
void register_dx8_tests(Vec<TestCase> &out);
void register_dx9_align_tests(Vec<TestCase> &out);
void register_dx9ex_tests(Vec<TestCase> &out);
void register_dx10_11_tests(Vec<TestCase> &out);

} // namespace vag

#endif /* VAG_DXTEST_H */
