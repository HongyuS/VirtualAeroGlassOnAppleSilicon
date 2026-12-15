/*
 * Layer 0: Backend-agnostic pure-arm64 host native D3D11/DXGI conformance gate.
 *
 * Dynamically dlopen()s either libdxmt-native.dylib or libd3dmetal-native.dylib
 * (no link-time dependency on either backend) and validates:
 *   1. DirectX-Native embedder ABI contract (DXN_ABI_VERSION == 1, events, DXGI).
 *   2. All 181 upstream DXMT native offscreen D3D11 smoke checks (with async
 *      query_event polling fix and backend capability gating on dynamic_external).
 *   3. Win7 / Neptune regression guards:
 *      - R32G32B32_{FLOAT,UINT,SINT,TYPELESS} Texture1D/2D + typed buffer SRV
 *      - Stream Output: VS-only (single-slot, multi-slot + NULL hole, indexed),
 *        real GS PointStream + SO, real GS TriangleStream + SO (no-rast & rast=0)
 *      - D3D11_QUERY_TIMESTAMP / TIMESTAMP_DISJOINT / SO_STATISTICS
 *      - DXN_MISC_LINEAR_EXPORT (0x40000000) + MISC_SHARED cross-device import
 *      - Representative tritonDDI9_ff.c SM4.0 DXBC pipeline (cb0[105], cb2[11])
 *      - Rapid N-iteration device create/draw/teardown stress (async UAF guard)
 *
 * Output is line-oriented ([PASS]/[FAIL]/[SKIP]/[CRC]/[INFO]/[SUMMARY]) with
 * optional structured JSON via --json. Exit code is 0 on 0 failures.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_4.h>

#include <directx-native/dxn_embedder.h>
#include <directx-native/dxn_event.h>
#include <directx-native/dxn_shared.h>
#include <directx-native/dxn_version.h>

#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <map>
#include <poll.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "shaders_dxbc.h"

/* ============================ Dynamic Backend API ============================ */

typedef HRESULT (*PFN_D3D11CreateDevice)(
    IDXGIAdapter *pAdapter, D3D_DRIVER_TYPE DriverType, HMODULE Software, UINT Flags,
    const D3D_FEATURE_LEVEL *pFeatureLevels, UINT FeatureLevels, UINT SDKVersion,
    ID3D11Device **ppDevice, D3D_FEATURE_LEVEL *pFeatureLevel, ID3D11DeviceContext **ppImmediateContext);

typedef HRESULT (*PFN_CreateDXGIFactory1)(REFIID riid, void **ppFactory);
typedef dxn_wait_status (*PFN_dxn_event_wait)(void *handle, uint64_t timeout_ns);

struct BackendAPI {
  void *dl = nullptr;
  std::string backend_name;
  std::string lib_path;
  std::string prefix;
  uint32_t abi_version = 0;

  PFN_D3D11CreateDevice D3D11CreateDevice = nullptr;
  PFN_CreateDXGIFactory1 CreateDXGIFactory1 = nullptr;
  PFN_dxn_native_abi_version native_abi_version = nullptr;
  PFN_dxn_event_create event_create = nullptr;
  PFN_dxn_event_close event_close = nullptr;
  PFN_dxn_event_dup_fd event_dup_fd = nullptr;
  PFN_dxn_event_wait event_wait = nullptr;
  PFN_dxn_shared_handle_close shared_handle_close = nullptr;
  PFN_dxn_d3d11_buffer_bind_external_fd buffer_bind_external_fd = nullptr;
  PFN_dxn_d3d11_buffer_external_cookie buffer_external_cookie = nullptr;
  bool has_d3d12 = false;
};

static BackendAPI g_api;

/* ============================ Output & Recording ============================ */

struct CheckRecord {
  std::string test;
  std::string status; /* PASS, FAIL, SKIP */
  std::string detail;
};

static FILE *g_out = nullptr;
static int g_passes = 0;
static int g_fails = 0;
static int g_skips = 0;
static std::vector<CheckRecord> g_records;
static std::map<std::string, std::string> g_crcs;

static void
emit(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  char line[1024];
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  fprintf(g_out, "%s\n", line);
  fflush(g_out);
  if (g_out != stdout) {
    fprintf(stdout, "%s\n", line);
    fflush(stdout);
  }
}

static void
record_check(const char *test, const char *status, const char *detail) {
  g_records.push_back({test, status, detail ? detail : ""});
  if (strcmp(status, "PASS") == 0) {
    g_passes++;
    emit("[PASS] %s: %s", test, detail);
  } else if (strcmp(status, "SKIP") == 0) {
    g_skips++;
    emit("[SKIP] %s: %s", test, detail);
  } else {
    g_fails++;
    emit("[FAIL] %s: %s", test, detail);
  }
}

static void
record_crc(const char *test, const char *image, uint32_t crc) {
  char key[128], val[32];
  snprintf(key, sizeof(key), "%s.%s", test, image);
  snprintf(val, sizeof(val), "0x%08x", crc);
  g_crcs[key] = val;
  emit("[CRC] %s = %s", key, val);
}

#define CHECK(test, cond, ...)                                                                                         \
  do {                                                                                                                 \
    if (cond) {                                                                                                        \
      record_check(test, "PASS", #cond);                                                                               \
    } else {                                                                                                           \
      record_check(test, "FAIL", #cond);                                                                               \
      __VA_ARGS__;                                                                                                     \
    }                                                                                                                  \
  } while (0)

#define CHECK_HR(test, expr)                                                                                           \
  do {                                                                                                                 \
    HRESULT hr_ = (expr);                                                                                              \
    if (SUCCEEDED(hr_)) {                                                                                              \
      record_check(test, "PASS", #expr);                                                                               \
    } else {                                                                                                           \
      char msg_[256];                                                                                                  \
      snprintf(msg_, sizeof(msg_), "%s -> hr=0x%08x", #expr, (unsigned)hr_);                                           \
      record_check(test, "FAIL", msg_);                                                                                \
      return;                                                                                                          \
    }                                                                                                                  \
  } while (0)

#define CHECK_HR_CONT(test, expr)                                                                                      \
  do {                                                                                                                 \
    HRESULT hr_ = (expr);                                                                                              \
    if (SUCCEEDED(hr_)) {                                                                                              \
      record_check(test, "PASS", #expr);                                                                               \
    } else {                                                                                                           \
      char msg_[256];                                                                                                  \
      snprintf(msg_, sizeof(msg_), "%s -> hr=0x%08x", #expr, (unsigned)hr_);                                           \
      record_check(test, "FAIL", msg_);                                                                                \
    }                                                                                                                  \
  } while (0)

static uint32_t
crc32_of(const void *data, size_t len) {
  static uint32_t table[256];
  static bool init = false;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++)
        c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
    init = true;
  }
  uint32_t crc = 0xFFFFFFFFu;
  const uint8_t *p = (const uint8_t *)data;
  while (len--)
    crc = table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
  return crc ^ 0xFFFFFFFFu;
}

template <typename T> struct Com {
  T *p = nullptr;
  ~Com() {
    if (p)
      p->Release();
  }
  T *operator->() const { return p; }
  T **operator&() { return &p; }
  operator T *() const { return p; }
  explicit operator bool() const { return p != nullptr; }
  void reset() {
    if (p) {
      p->Release();
      p = nullptr;
    }
  }
};

struct Vertex {
  float pos[2];
  float uv[2];
  float color[4];
};

static const D3D11_INPUT_ELEMENT_DESC kLayout[] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
};

struct Ctx {
  Com<ID3D11Device> device;
  Com<ID3D11DeviceContext> ctx;
  D3D_FEATURE_LEVEL fl = (D3D_FEATURE_LEVEL)0;
};

static bool
create_device(Ctx &c) {
  const D3D_FEATURE_LEVEL levels[] = {
      D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
  };
  HRESULT hr = g_api.D3D11CreateDevice(
      nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 4, D3D11_SDK_VERSION, &c.device, &c.fl, &c.ctx
  );
  if (FAILED(hr)) {
    char msg[128];
    snprintf(msg, sizeof(msg), "D3D11CreateDevice -> hr=0x%08x", (unsigned)hr);
    record_check("device_create", "FAIL", msg);
    return false;
  }
  return true;
}

static std::vector<uint8_t>
readback_tex2d(Ctx &c, ID3D11Texture2D *tex, UINT subresource, UINT bytes_per_pixel) {
  D3D11_TEXTURE2D_DESC desc;
  tex->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  Com<ID3D11Texture2D> staging;
  if (FAILED(c.device->CreateTexture2D(&desc, nullptr, &staging)))
    return {};
  c.ctx->CopyResource(staging, tex);
  D3D11_MAPPED_SUBRESOURCE map = {};
  if (FAILED(c.ctx->Map(staging, subresource, D3D11_MAP_READ, 0, &map)))
    return {};
  UINT mip = subresource % desc.MipLevels;
  UINT w = (desc.Width >> mip) ? (desc.Width >> mip) : 1;
  UINT h = (desc.Height >> mip) ? (desc.Height >> mip) : 1;
  std::vector<uint8_t> out(w * h * bytes_per_pixel);
  for (UINT y = 0; y < h; y++)
    memcpy(&out[y * w * bytes_per_pixel], (const uint8_t *)map.pData + y * map.RowPitch, w * bytes_per_pixel);
  c.ctx->Unmap(staging, subresource);
  return out;
}

static std::vector<uint8_t>
readback_buffer(Ctx &c, ID3D11Buffer *buf) {
  D3D11_BUFFER_DESC desc;
  buf->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  desc.StructureByteStride = 0;
  Com<ID3D11Buffer> staging;
  if (FAILED(c.device->CreateBuffer(&desc, nullptr, &staging)))
    return {};
  c.ctx->CopyResource(staging, buf);
  D3D11_MAPPED_SUBRESOURCE map = {};
  if (FAILED(c.ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)))
    return {};
  std::vector<uint8_t> out((const uint8_t *)map.pData, (const uint8_t *)map.pData + desc.ByteWidth);
  c.ctx->Unmap(staging, 0);
  return out;
}

static bool
px_eq(const std::vector<uint8_t> &img, UINT w, UINT x, UINT y, uint8_t r, uint8_t g, uint8_t b, uint8_t a, int tol) {
  const uint8_t *p = &img[(y * w + x) * 4];
  return abs((int)p[0] - (int)r) <= tol && abs((int)p[1] - (int)g) <= tol &&
         abs((int)p[2] - (int)b) <= tol && abs((int)p[3] - (int)a) <= tol;
}

static bool g_allow_crash_probes = false;

static void
log_px(const std::vector<uint8_t> &img, UINT w, UINT x, UINT y, const char *tag) {
  const uint8_t *p = &img[(y * w + x) * 4];
  emit("[INFO]   %s px(%u,%u) = %u,%u,%u,%u", tag, x, y, p[0], p[1], p[2], p[3]);
}

/* ============================ Section A: Embedder ABI ============================ */

static void
test_embedder_abi(Ctx &) {
  const char *T = "embedder_abi";
  CHECK(T, g_api.native_abi_version != nullptr);
  CHECK(T, g_api.abi_version == DXN_ABI_VERSION);
  CHECK(T, g_api.D3D11CreateDevice != nullptr);
  CHECK(T, g_api.CreateDXGIFactory1 != nullptr);
  CHECK(T, g_api.event_create != nullptr && g_api.event_dup_fd != nullptr && g_api.event_close != nullptr);

  /* Verify CreateDXGIFactory1 + EnumAdapters1 */
  Com<IDXGIFactory1> fac;
  CHECK_HR(T, g_api.CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&fac));
  Com<IDXGIAdapter1> ad;
  CHECK_HR(T, fac->EnumAdapters1(0, &ad));
  DXGI_ADAPTER_DESC1 ad1 = {};
  CHECK_HR(T, ad->GetDesc1(&ad1));

  /* Verify embedder event create -> dup_fd poll (unsignaled) -> close */
  void *ev = g_api.event_create(1, 0);
  CHECK(T, ev != nullptr, return);
  int fd = g_api.event_dup_fd(ev);
  CHECK(T, fd >= 0);
  if (fd >= 0) {
    struct pollfd pfd = {fd, POLLIN, 0};
    int pr = poll(&pfd, 1, 0);
    CHECK(T, pr == 0);
    close(fd);
  }
  g_api.event_close(ev);

  emit("[INFO] embedder: prefix=%s abi=%u shared_handle_close=%d ext_dyn_buf=%d d3d12=%d",
       g_api.prefix.c_str(), g_api.abi_version,
       g_api.shared_handle_close != nullptr ? 1 : 0,
       g_api.buffer_bind_external_fd != nullptr ? 1 : 0,
       g_api.has_d3d12 ? 1 : 0);
}

/* ============================ Section B: 181 Upstream DXMT Checks ============================ */

static void
test_device_info(Ctx &c) {
  const char *T = "device_info";
  emit("[INFO] feature_level = 0x%x", c.fl);
  CHECK(T, c.fl >= D3D_FEATURE_LEVEL_11_0);

  Com<IDXGIDevice> dxgi_dev;
  CHECK_HR(T, c.device->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgi_dev));
  Com<IDXGIAdapter> adapter;
  CHECK_HR(T, dxgi_dev->GetAdapter(&adapter));
  DXGI_ADAPTER_DESC ad = {};
  CHECK_HR(T, adapter->GetDesc(&ad));
  char name[129] = {};
  for (int i = 0; i < 128 && ad.Description[i]; i++)
    name[i] = (char)(ad.Description[i] < 128 ? ad.Description[i] : '?');
  emit("[INFO] adapter = '%s' vid=0x%04x vram=%zu MB", name, ad.VendorId, (size_t)(ad.DedicatedVideoMemory >> 20));

  D3D11_FEATURE_DATA_THREADING th = {};
  CHECK_HR(T, c.device->CheckFeatureSupport(D3D11_FEATURE_THREADING, &th, sizeof(th)));
  emit("[INFO] threading: concurrent_creates=%d command_lists=%d", th.DriverConcurrentCreates, th.DriverCommandLists);

  Com<ID3D11Device5> dev5;
  CHECK(T, SUCCEEDED(c.device->QueryInterface(__uuidof(ID3D11Device5), (void **)&dev5)));
}

static void
test_format_support(Ctx &c) {
  const char *T = "format_support";
  struct {
    DXGI_FORMAT fmt;
    const char *name;
    UINT required;
  } formats[] = {
      {DXGI_FORMAT_R8G8B8A8_UNORM, "RGBA8", D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_RENDER_TARGET},
      {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, "RGBA8_SRGB", D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_RENDER_TARGET},
      {DXGI_FORMAT_B8G8R8A8_UNORM, "BGRA8", D3D11_FORMAT_SUPPORT_TEXTURE2D},
      {DXGI_FORMAT_R32G32B32A32_FLOAT, "RGBA32F", D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_RENDER_TARGET},
      {DXGI_FORMAT_R16G16B16A16_FLOAT, "RGBA16F", D3D11_FORMAT_SUPPORT_TEXTURE2D},
      {DXGI_FORMAT_D32_FLOAT, "D32F", D3D11_FORMAT_SUPPORT_DEPTH_STENCIL},
      {DXGI_FORMAT_D24_UNORM_S8_UINT, "D24S8", D3D11_FORMAT_SUPPORT_DEPTH_STENCIL},
      {DXGI_FORMAT_BC1_UNORM, "BC1", 0},
      {DXGI_FORMAT_BC3_UNORM, "BC3", 0},
      {DXGI_FORMAT_BC7_UNORM, "BC7", 0},
  };
  for (auto &f : formats) {
    UINT support = 0;
    HRESULT hr = c.device->CheckFormatSupport(f.fmt, &support);
    emit("[INFO] format %s: hr=0x%08x support=0x%08x", f.name, (unsigned)hr, support);
    if (f.required) {
      char tn[64];
      snprintf(tn, sizeof(tn), "%s.%s", T, f.name);
      CHECK(tn, SUCCEEDED(hr) && (support & f.required) == f.required);
    }
  }
}

static void
test_buffer_roundtrip(Ctx &c) {
  const char *T = "buffer_roundtrip";
  const UINT N = 65536;
  std::vector<uint8_t> pattern(N);
  for (UINT i = 0; i < N; i++)
    pattern[i] = (uint8_t)(i * 2654435761u >> 13);

  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = N;
  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  Com<ID3D11Buffer> buf;
  CHECK_HR(T, c.device->CreateBuffer(&bd, nullptr, &buf));
  c.ctx->UpdateSubresource(buf, 0, nullptr, pattern.data(), 0, 0);
  auto rb = readback_buffer(c, buf);
  CHECK(T, rb == pattern);

  bd.Usage = D3D11_USAGE_IMMUTABLE;
  D3D11_SUBRESOURCE_DATA init = {pattern.data(), 0, 0};
  Com<ID3D11Buffer> ibuf;
  CHECK_HR(T, c.device->CreateBuffer(&bd, &init, &ibuf));
  rb = readback_buffer(c, ibuf);
  CHECK(T, rb == pattern);

  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  Com<ID3D11Buffer> dbuf;
  CHECK_HR(T, c.device->CreateBuffer(&bd, nullptr, &dbuf));
  D3D11_MAPPED_SUBRESOURCE map = {};
  CHECK_HR(T, c.ctx->Map(dbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &map));
  memcpy(map.pData, pattern.data(), N);
  c.ctx->Unmap(dbuf, 0);
  rb = readback_buffer(c, dbuf);
  CHECK(T, rb == pattern);

  Com<ID3D11Buffer> half;
  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.CPUAccessFlags = 0;
  bd.ByteWidth = N / 2;
  CHECK_HR(T, c.device->CreateBuffer(&bd, nullptr, &half));
  D3D11_BOX box = {N / 4, 0, 0, N / 4 + N / 2, 1, 1};
  c.ctx->CopySubresourceRegion(half, 0, 0, 0, 0, buf, 0, &box);
  rb = readback_buffer(c, half);
  CHECK(T, rb.size() == N / 2 && memcmp(rb.data(), pattern.data() + N / 4, N / 2) == 0);
}

static void
test_texture_roundtrip(Ctx &c) {
  const char *T = "texture_roundtrip";
  const UINT W = 64, H = 64;
  std::vector<uint8_t> mip0(W * H * 4), mip1(W / 2 * H / 2 * 4);
  for (size_t i = 0; i < mip0.size(); i++)
    mip0[i] = (uint8_t)(i * 40503u >> 9);
  for (size_t i = 0; i < mip1.size(); i++)
    mip1[i] = (uint8_t)(i * 2246822519u >> 17);

  D3D11_TEXTURE2D_DESC td = {};
  td.Width = W;
  td.Height = H;
  td.MipLevels = 2;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc = {1, 0};
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA init[2] = {
      {mip0.data(), W * 4, 0},
      {mip1.data(), W / 2 * 4, 0},
  };
  Com<ID3D11Texture2D> tex;
  CHECK_HR(T, c.device->CreateTexture2D(&td, init, &tex));

  auto rb0 = readback_tex2d(c, tex, 0, 4);
  auto rb1 = readback_tex2d(c, tex, 1, 4);
  CHECK(T, rb0 == mip0);
  CHECK(T, rb1 == mip1);

  td.MipLevels = 1;
  Com<ID3D11Texture2D> tex2;
  CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &tex2));
  D3D11_BOX box = {8, 8, 0, 40, 40, 1};
  c.ctx->CopySubresourceRegion(tex2, 0, 4, 4, 0, tex, 0, &box);
  auto rb2 = readback_tex2d(c, tex2, 0, 4);
  bool region_ok = true;
  for (UINT y = 0; y < 32 && region_ok; y++)
    region_ok = memcmp(&rb2[((y + 4) * W + 4) * 4], &mip0[((y + 8) * W + 8) * 4], 32 * 4) == 0;
  CHECK(T, region_ok);
}

static std::vector<uint8_t>
draw_and_read(
    Ctx &c, UINT W, UINT H, const Vertex *verts, UINT nverts, const void *vs, size_t vs_len, const void *ps,
    size_t ps_len, DXGI_FORMAT rt_format = DXGI_FORMAT_R8G8B8A8_UNORM,
    void (*extra)(Ctx &, ID3D11DeviceContext *) = nullptr, ID3D11DeviceContext *record = nullptr, UINT instances = 0,
    UINT vb_slot = 0
) {
  ID3D11DeviceContext *ctx = record ? record : c.ctx.p;

  D3D11_TEXTURE2D_DESC td = {};
  td.Width = W;
  td.Height = H;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = rt_format;
  td.SampleDesc = {1, 0};
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET;
  Com<ID3D11Texture2D> rt;
  if (FAILED(c.device->CreateTexture2D(&td, nullptr, &rt)))
    return {};
  Com<ID3D11RenderTargetView> rtv;
  if (FAILED(c.device->CreateRenderTargetView(rt, nullptr, &rtv)))
    return {};

  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = sizeof(Vertex) * nverts;
  bd.Usage = D3D11_USAGE_IMMUTABLE;
  bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA init = {verts, 0, 0};
  Com<ID3D11Buffer> vb;
  if (FAILED(c.device->CreateBuffer(&bd, &init, &vb)))
    return {};

  Com<ID3D11VertexShader> vshader;
  Com<ID3D11PixelShader> pshader;
  Com<ID3D11InputLayout> layout;
  if (FAILED(c.device->CreateVertexShader(vs, vs_len, nullptr, &vshader)))
    return {};
  if (FAILED(c.device->CreatePixelShader(ps, ps_len, nullptr, &pshader)))
    return {};
  D3D11_INPUT_ELEMENT_DESC elems[3];
  memcpy(elems, kLayout, sizeof(elems));
  for (auto &e : elems)
    e.InputSlot = vb_slot;
  if (FAILED(c.device->CreateInputLayout(elems, 3, vs, vs_len, &layout)))
    return {};

  float clear[4] = {0, 0, 0, 1};
  ctx->ClearRenderTargetView(rtv, clear);
  ctx->OMSetRenderTargets(1, &rtv, nullptr);
  D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
  ctx->RSSetViewports(1, &vp);
  UINT stride = sizeof(Vertex), offset = 0;
  ctx->IASetVertexBuffers(vb_slot, 1, &vb, &stride, &offset);
  ctx->IASetInputLayout(layout);
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx->VSSetShader(vshader, nullptr, 0);
  ctx->PSSetShader(pshader, nullptr, 0);
  if (extra)
    extra(c, ctx);
  if (instances)
    ctx->DrawInstanced(nverts, instances, 0, 0);
  else
    ctx->Draw(nverts, 0);

  if (record) {
    Com<ID3D11CommandList> cl;
    if (FAILED(record->FinishCommandList(FALSE, &cl)))
      return {};
    c.ctx->ExecuteCommandList(cl, FALSE);
  }
  auto out = readback_tex2d(c, rt, 0, 4);
  c.ctx->ClearState();
  return out;
}

static const Vertex kQuadLeft[6] = {
    {{-1, -1}, {0, 1}, {1, 0.5f, 0.25f, 1}}, {{-1, 1}, {0, 0}, {1, 0.5f, 0.25f, 1}},
    {{0, 1}, {0.5f, 0}, {1, 0.5f, 0.25f, 1}}, {{-1, -1}, {0, 1}, {1, 0.5f, 0.25f, 1}},
    {{0, 1}, {0.5f, 0}, {1, 0.5f, 0.25f, 1}}, {{0, -1}, {0.5f, 1}, {1, 0.5f, 0.25f, 1}},
};

static const Vertex kQuadFull[6] = {
    {{-1, -1}, {0, 1}, {1, 1, 1, 1}}, {{-1, 1}, {0, 0}, {1, 1, 1, 1}}, {{1, 1}, {1, 0}, {1, 1, 1, 1}},
    {{-1, -1}, {0, 1}, {1, 1, 1, 1}}, {{1, 1}, {1, 0}, {1, 1, 1, 1}},  {{1, -1}, {1, 1}, {1, 1, 1, 1}},
};

static void
test_staging_update(Ctx &c) {
  const char *T = "staging_update";
  {
    const UINT N = 4096;
    std::vector<uint8_t> zero(N, 0), pat(N), pat2(200);
    for (UINT i = 0; i < N; i++) pat[i] = (uint8_t)(i * 7 + 1);
    for (UINT i = 0; i < 200; i++) pat2[i] = (uint8_t)(0xa0 ^ i);
    D3D11_BUFFER_DESC bd = {N, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {zero.data(), 0, 0};
    Com<ID3D11Buffer> sb;
    CHECK_HR(T, c.device->CreateBuffer(&bd, &init, &sb));
    c.ctx->UpdateSubresource(sb, 0, nullptr, pat.data(), 0, 0);
    D3D11_BOX box = {100, 0, 0, 300, 1, 1};
    c.ctx->UpdateSubresource(sb, 0, &box, pat2.data(), 0, 0);
    std::vector<uint8_t> want = pat;
    memcpy(want.data() + 100, pat2.data(), 200);
    D3D11_MAPPED_SUBRESOURCE m = {};
    CHECK_HR(T, c.ctx->Map(sb, 0, D3D11_MAP_READ, 0, &m));
    CHECK(T, memcmp(m.pData, want.data(), N) == 0);
    c.ctx->Unmap(sb, 0);
  }
  {
    const UINT W = 64, H = 32, SP = W * 4 + 16;
    D3D11_TEXTURE2D_DESC td = {W, H, 2, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0,
                               D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, 0};
    Com<ID3D11Texture2D> st;
    CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &st));
    std::vector<uint8_t> src(SP * H, 0xee);
    for (UINT y = 0; y < H; y++)
      for (UINT x = 0; x < W * 4; x++) src[y * SP + x] = (uint8_t)(x + y * 3);
    c.ctx->UpdateSubresource(st, 0, nullptr, src.data(), SP, 0);
    std::vector<uint8_t> z1(32 * 16 * 4, 0), b1(16 * 8 * 4);
    for (UINT i = 0; i < b1.size(); i++) b1[i] = (uint8_t)(0x55 + i);
    c.ctx->UpdateSubresource(st, 1, nullptr, z1.data(), 32 * 4, 0);
    D3D11_BOX box = {8, 4, 0, 24, 12, 1};
    c.ctx->UpdateSubresource(st, 1, &box, b1.data(), 16 * 4, 0);
    D3D11_MAPPED_SUBRESOURCE m = {};
    CHECK_HR(T, c.ctx->Map(st, 0, D3D11_MAP_READ, 0, &m));
    bool ok = true;
    for (UINT y = 0; y < H && ok; y++)
      ok = memcmp((const uint8_t *)m.pData + y * m.RowPitch, src.data() + y * SP, W * 4) == 0;
    CHECK(T, ok);
    c.ctx->Unmap(st, 0);
    CHECK_HR(T, c.ctx->Map(st, 1, D3D11_MAP_READ, 0, &m));
    ok = true;
    for (UINT y = 0; y < 16 && ok; y++)
      for (UINT x = 0; x < 32 && ok; x++) {
        const uint8_t *p = (const uint8_t *)m.pData + y * m.RowPitch + x * 4;
        bool in = x >= 8 && x < 24 && y >= 4 && y < 12;
        const uint8_t *e = in ? &b1[((y - 4) * 16 + (x - 8)) * 4] : &z1[0];
        ok = memcmp(p, e, 4) == 0;
      }
    CHECK(T, ok);
    c.ctx->Unmap(st, 1);
  }
  {
    D3D11_TEXTURE2D_DESC td = {16, 16, 1, 1, DXGI_FORMAT_BC1_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0,
                               D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, 0};
    Com<ID3D11Texture2D> st;
    CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &st));
    std::vector<uint8_t> z(4 * 8 * 4, 0), blk(2 * 8 * 2);
    for (UINT i = 0; i < blk.size(); i++) blk[i] = (uint8_t)(0x31 + i);
    c.ctx->UpdateSubresource(st, 0, nullptr, z.data(), 4 * 8, 0);
    D3D11_BOX box = {4, 4, 0, 12, 12, 1};
    c.ctx->UpdateSubresource(st, 0, &box, blk.data(), 2 * 8, 0);
    D3D11_MAPPED_SUBRESOURCE m = {};
    CHECK_HR(T, c.ctx->Map(st, 0, D3D11_MAP_READ, 0, &m));
    bool ok = true;
    for (UINT by = 0; by < 4 && ok; by++)
      for (UINT bx = 0; bx < 4 && ok; bx++) {
        const uint8_t *p = (const uint8_t *)m.pData + by * m.RowPitch + bx * 8;
        bool in = bx >= 1 && bx < 3 && by >= 1 && by < 3;
        ok = in ? memcmp(p, &blk[((by - 1) * 2 + (bx - 1)) * 8], 8) == 0 : memcmp(p, z.data(), 8) == 0;
      }
    CHECK(T, ok);
    c.ctx->Unmap(st, 0);
  }
  {
    D3D11_TEXTURE3D_DESC td = {4, 4, 3, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_STAGING, 0,
                               D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, 0};
    Com<ID3D11Texture3D> st;
    CHECK_HR(T, c.device->CreateTexture3D(&td, nullptr, &st));
    const UINT RP = 4 * 4, DP = RP * 4 + 32;
    std::vector<uint8_t> src(DP * 3, 0xcc);
    for (UINT z = 0; z < 3; z++)
      for (UINT i = 0; i < RP * 4; i++) src[z * DP + i] = (uint8_t)(z * 64 + i);
    c.ctx->UpdateSubresource(st, 0, nullptr, src.data(), RP, DP);
    D3D11_MAPPED_SUBRESOURCE m = {};
    CHECK_HR(T, c.ctx->Map(st, 0, D3D11_MAP_READ, 0, &m));
    bool ok = true;
    for (UINT z = 0; z < 3 && ok; z++)
      for (UINT y = 0; y < 4 && ok; y++)
        ok = memcmp((const uint8_t *)m.pData + z * m.DepthPitch + y * m.RowPitch, src.data() + z * DP + y * RP, RP) == 0;
    CHECK(T, ok);
    c.ctx->Unmap(st, 0);
  }
}

static void
test_draw_basic(Ctx &c) {
  const char *T = "draw_basic";
  const UINT W = 128, H = 128;
  auto img =
      draw_and_read(c, W, H, kQuadLeft, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_color, sizeof(dxbc_ps_color));
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 16, 64, 255, 128, 64, 255, 1), log_px(img, W, 16, 64, "left"));
  CHECK(T, px_eq(img, W, 100, 64, 0, 0, 0, 255, 0), log_px(img, W, 100, 64, "right"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static Com<ID3D11Buffer> g_hi_vb;
static UINT g_hi_stride, g_hi_offset;

static void
grab_last_vertex_slot(Ctx &, ID3D11DeviceContext *ctx) {
  ctx->IAGetVertexBuffers(31, 1, &g_hi_vb, &g_hi_stride, &g_hi_offset);
}

static void
test_draw_last_vertex_slot(Ctx &c) {
  const char *T = "draw_last_vertex_slot";
  const UINT W = 128, H = 128;
  auto ref =
      draw_and_read(c, W, H, kQuadLeft, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_color, sizeof(dxbc_ps_color));
  auto img = draw_and_read(
      c, W, H, kQuadLeft, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_color, sizeof(dxbc_ps_color),
      DXGI_FORMAT_R8G8B8A8_UNORM, grab_last_vertex_slot, nullptr, 0, 31
  );
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, img == ref);
  CHECK(T, g_hi_vb && g_hi_stride == sizeof(Vertex) && g_hi_offset == 0);
  g_hi_vb.reset();
  ID3D11Buffer *after = nullptr;
  UINT stride = 1, offset = 1;
  c.ctx->IAGetVertexBuffers(31, 1, &after, &stride, &offset);
  CHECK(T, after == nullptr && stride == 0 && offset == 0);
  if (after)
    after->Release();
}

static void
test_compat_shapes(Ctx &c) {
  const char *T = "compat_shapes";
  const UINT W = 64, H = 64;
  auto img = draw_and_read(
      c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_compat, sizeof(dxbc_ps_compat));
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 32, 32, 128, 64, 100, 255, 1), log_px(img, W, 32, 32, "center"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static void
test_draw_deferred(Ctx &c) {
  const char *T = "draw_deferred";
  const UINT W = 128, H = 128;
  auto ref =
      draw_and_read(c, W, H, kQuadLeft, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_color, sizeof(dxbc_ps_color));
  Com<ID3D11DeviceContext> def;
  CHECK_HR(T, c.device->CreateDeferredContext(0, &def));
  auto img = draw_and_read(
      c, W, H, kQuadLeft, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_color, sizeof(dxbc_ps_color),
      DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, def.p
  );
  CHECK(T, !img.empty() && img == ref);
}

static Com<ID3D11Buffer> g_cbuf;

static void
extra_bind_cbuf(Ctx &, ID3D11DeviceContext *ctx) {
  ctx->PSSetConstantBuffers(0, 1, &g_cbuf);
}

static void
test_draw_cbuffer(Ctx &c) {
  const char *T = "draw_cbuffer";
  const UINT W = 64, H = 64;
  float color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = sizeof(color);
  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  D3D11_SUBRESOURCE_DATA init = {color, 0, 0};
  CHECK_HR(T, c.device->CreateBuffer(&bd, &init, &g_cbuf));
  auto img = draw_and_read(
      c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_cbuf, sizeof(dxbc_ps_cbuf),
      DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_cbuf
  );
  g_cbuf.reset();
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 32, 32, 64, 128, 191, 255, 1), log_px(img, W, 32, 32, "center"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static Com<ID3D11ShaderResourceView> g_srv;
static Com<ID3D11SamplerState> g_sampler;

static void
extra_bind_tex(Ctx &, ID3D11DeviceContext *ctx) {
  ctx->PSSetShaderResources(0, 1, &g_srv);
  if (g_sampler)
    ctx->PSSetSamplers(0, 1, &g_sampler);
}

static void
test_draw_textured(Ctx &c) {
  const char *T = "draw_textured";
  const UINT W = 64, H = 64;
  const uint8_t texels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255};
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = 2;
  td.Height = 2;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc = {1, 0};
  td.Usage = D3D11_USAGE_IMMUTABLE;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA init = {texels, 8, 0};
  Com<ID3D11Texture2D> tex;
  CHECK_HR(T, c.device->CreateTexture2D(&td, &init, &tex));
  CHECK_HR(T, c.device->CreateShaderResourceView(tex, nullptr, &g_srv));
  D3D11_SAMPLER_DESC sd = {};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  CHECK_HR(T, c.device->CreateSamplerState(&sd, &g_sampler));

  auto img = draw_and_read(
      c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex, sizeof(dxbc_ps_tex),
      DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
  );
  g_srv.reset();
  g_sampler.reset();
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 16, 16, 255, 0, 0, 255, 0), log_px(img, W, 16, 16, "tl"));
  CHECK(T, px_eq(img, W, 48, 16, 0, 255, 0, 255, 0), log_px(img, W, 48, 16, "tr"));
  CHECK(T, px_eq(img, W, 16, 48, 0, 0, 255, 255, 0), log_px(img, W, 16, 48, "bl"));
  CHECK(T, px_eq(img, W, 48, 48, 255, 255, 0, 255, 0), log_px(img, W, 48, 48, "br"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static void
test_draw_instanced(Ctx &c) {
  const char *T = "draw_instanced";
  const UINT W = 128, H = 64;
  Vertex verts[6];
  memcpy(verts, kQuadLeft, sizeof(verts));
  for (auto &v : verts) {
    v.pos[0] = v.pos[0] < 0 ? -1.f : -0.5f;
    v.color[0] = 1;
    v.color[1] = 1;
    v.color[2] = 1;
  }
  auto img = draw_and_read(
      c, W, H, verts, 6, dxbc_vs_inst, sizeof(dxbc_vs_inst), dxbc_ps_color, sizeof(dxbc_ps_color),
      DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, nullptr, 2
  );
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 8, 32, 255, 255, 255, 255, 0), log_px(img, W, 8, 32, "inst0"));
  CHECK(T, px_eq(img, W, 40, 32, 128, 128, 128, 128, 1), log_px(img, W, 40, 32, "inst1"));
  CHECK(T, px_eq(img, W, 80, 32, 0, 0, 0, 255, 0), log_px(img, W, 80, 32, "bg"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static void
test_depth(Ctx &c) {
  const char *T = "depth";
  const UINT W = 64, H = 64;

  D3D11_TEXTURE2D_DESC td = {};
  td.Width = W;
  td.Height = H;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc = {1, 0};
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET;
  Com<ID3D11Texture2D> rt;
  CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &rt));
  Com<ID3D11RenderTargetView> rtv;
  CHECK_HR(T, c.device->CreateRenderTargetView(rt, nullptr, &rtv));

  td.Format = DXGI_FORMAT_D32_FLOAT;
  td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  Com<ID3D11Texture2D> ds;
  CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &ds));
  Com<ID3D11DepthStencilView> dsv;
  CHECK_HR(T, c.device->CreateDepthStencilView(ds, nullptr, &dsv));

  Vertex green[6], red[6];
  memcpy(green, kQuadFull, sizeof(green));
  memcpy(red, kQuadFull, sizeof(red));
  for (auto &v : green) {
    v.uv[0] = 0.25f;
    v.color[0] = 0; v.color[1] = 1; v.color[2] = 0;
  }
  for (auto &v : red) {
    v.uv[0] = 0.75f;
    v.color[0] = 1; v.color[1] = 0; v.color[2] = 0;
  }
  Vertex all[12];
  memcpy(all, green, sizeof(green));
  memcpy(all + 6, red, sizeof(red));

  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = sizeof(all);
  bd.Usage = D3D11_USAGE_IMMUTABLE;
  bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA init = {all, 0, 0};
  Com<ID3D11Buffer> vb;
  CHECK_HR(T, c.device->CreateBuffer(&bd, &init, &vb));

  Com<ID3D11VertexShader> vshader;
  Com<ID3D11PixelShader> pshader;
  Com<ID3D11InputLayout> layout;
  CHECK_HR(T, c.device->CreateVertexShader(dxbc_vs_depth, sizeof(dxbc_vs_depth), nullptr, &vshader));
  CHECK_HR(T, c.device->CreatePixelShader(dxbc_ps_color, sizeof(dxbc_ps_color), nullptr, &pshader));
  CHECK_HR(T, c.device->CreateInputLayout(kLayout, 3, dxbc_vs_depth, sizeof(dxbc_vs_depth), &layout));

  D3D11_DEPTH_STENCIL_DESC dsd = {};
  dsd.DepthEnable = TRUE;
  dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  dsd.DepthFunc = D3D11_COMPARISON_LESS;
  Com<ID3D11DepthStencilState> dss;
  CHECK_HR(T, c.device->CreateDepthStencilState(&dsd, &dss));

  float clear[4] = {0, 0, 0, 1};
  c.ctx->ClearRenderTargetView(rtv, clear);
  c.ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
  c.ctx->OMSetRenderTargets(1, &rtv, dsv);
  c.ctx->OMSetDepthStencilState(dss, 0);
  D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
  c.ctx->RSSetViewports(1, &vp);
  UINT stride = sizeof(Vertex), offset = 0;
  c.ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
  c.ctx->IASetInputLayout(layout);
  c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  c.ctx->VSSetShader(vshader, nullptr, 0);
  c.ctx->PSSetShader(pshader, nullptr, 0);
  c.ctx->Draw(12, 0);
  auto img = readback_tex2d(c, rt, 0, 4);
  c.ctx->ClearState();
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 32, 32, 0, 255, 0, 255, 0), log_px(img, W, 32, 32, "center"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static Com<ID3D11BlendState> g_blend;

static void
extra_bind_blend(Ctx &, ID3D11DeviceContext *ctx) {
  float bf[4] = {0, 0, 0, 0};
  ctx->OMSetBlendState(g_blend, bf, 0xFFFFFFFF);
}

static void
test_blend_additive(Ctx &c) {
  const char *T = "blend_additive";
  const UINT W = 64, H = 64;
  D3D11_BLEND_DESC bd = {};
  bd.RenderTarget[0].BlendEnable = TRUE;
  bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
  bd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
  bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
  bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
  bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
  bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  CHECK_HR(T, c.device->CreateBlendState(&bd, &g_blend));

  Vertex quad[12];
  memcpy(quad, kQuadFull, sizeof(kQuadFull));
  memcpy(quad + 6, kQuadFull, sizeof(kQuadFull));
  for (auto &v : quad) {
    v.color[0] = 0.25f; v.color[1] = 0.25f; v.color[2] = 0.25f; v.color[3] = 0.25f;
  }
  auto img = draw_and_read(
      c, W, H, quad, 12, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_color, sizeof(dxbc_ps_color),
      DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_blend
  );
  g_blend.reset();
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 32, 32, 128, 128, 128, 255, 1), log_px(img, W, 32, 32, "center"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static void
test_msaa_resolve(Ctx &c) {
  const char *T = "msaa_resolve";
  const UINT W = 64, H = 64;
  UINT quality = 0;
  HRESULT hr = c.device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4, &quality);
  emit("[INFO] msaa4 quality levels = %u (hr=0x%08x)", quality, (unsigned)hr);
  if (FAILED(hr) || quality == 0) {
    record_check(T, "SKIP", "4x MSAA unsupported");
    return;
  }
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = W;
  td.Height = H;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc = {4, 0};
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET;
  Com<ID3D11Texture2D> ms;
  CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &ms));
  Com<ID3D11RenderTargetView> rtv;
  CHECK_HR(T, c.device->CreateRenderTargetView(ms, nullptr, &rtv));
  td.SampleDesc = {1, 0};
  td.BindFlags = 0;
  Com<ID3D11Texture2D> resolved;
  CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &resolved));

  D3D11_BUFFER_DESC bdv = {};
  bdv.ByteWidth = sizeof(kQuadLeft);
  bdv.Usage = D3D11_USAGE_IMMUTABLE;
  bdv.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA init = {kQuadLeft, 0, 0};
  Com<ID3D11Buffer> vb;
  CHECK_HR(T, c.device->CreateBuffer(&bdv, &init, &vb));
  Com<ID3D11VertexShader> vshader;
  Com<ID3D11PixelShader> pshader;
  Com<ID3D11InputLayout> layout;
  CHECK_HR(T, c.device->CreateVertexShader(dxbc_vs_pass, sizeof(dxbc_vs_pass), nullptr, &vshader));
  CHECK_HR(T, c.device->CreatePixelShader(dxbc_ps_color, sizeof(dxbc_ps_color), nullptr, &pshader));
  CHECK_HR(T, c.device->CreateInputLayout(kLayout, 3, dxbc_vs_pass, sizeof(dxbc_vs_pass), &layout));

  float clear[4] = {0, 0, 0, 1};
  c.ctx->ClearRenderTargetView(rtv, clear);
  c.ctx->OMSetRenderTargets(1, &rtv, nullptr);
  D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
  c.ctx->RSSetViewports(1, &vp);
  UINT stride = sizeof(Vertex), offset = 0;
  c.ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
  c.ctx->IASetInputLayout(layout);
  c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  c.ctx->VSSetShader(vshader, nullptr, 0);
  c.ctx->PSSetShader(pshader, nullptr, 0);
  c.ctx->Draw(6, 0);
  c.ctx->ResolveSubresource(resolved, 0, ms, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto img = readback_tex2d(c, resolved, 0, 4);
  c.ctx->ClearState();
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 8, 32, 255, 128, 64, 255, 1), log_px(img, W, 8, 32, "interior"));
  CHECK(T, px_eq(img, W, 56, 32, 0, 0, 0, 255, 0), log_px(img, W, 56, 32, "outside"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static void
test_compute(Ctx &c) {
  const char *T = "compute";
  const UINT N = 256;
  std::vector<uint32_t> input(N);
  for (UINT i = 0; i < N; i++)
    input[i] = i * 7 + 3;

  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = N * 4;
  bd.Usage = D3D11_USAGE_IMMUTABLE;
  bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
  bd.StructureByteStride = 4;
  D3D11_SUBRESOURCE_DATA init = {input.data(), 0, 0};
  Com<ID3D11Buffer> inbuf;
  CHECK_HR(T, c.device->CreateBuffer(&bd, &init, &inbuf));
  Com<ID3D11ShaderResourceView> srv;
  CHECK_HR(T, c.device->CreateShaderResourceView(inbuf, nullptr, &srv));

  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
  Com<ID3D11Buffer> outbuf;
  CHECK_HR(T, c.device->CreateBuffer(&bd, nullptr, &outbuf));
  Com<ID3D11UnorderedAccessView> uav;
  CHECK_HR(T, c.device->CreateUnorderedAccessView(outbuf, nullptr, &uav));

  bd.ByteWidth = 4;
  bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
  bd.StructureByteStride = 0;
  uint32_t zero = 0;
  D3D11_SUBRESOURCE_DATA zinit = {&zero, 0, 0};
  Com<ID3D11Buffer> counter;
  CHECK_HR(T, c.device->CreateBuffer(&bd, &zinit, &counter));
  D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
  ud.Format = DXGI_FORMAT_R32_TYPELESS;
  ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
  ud.Buffer.NumElements = 1;
  ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
  Com<ID3D11UnorderedAccessView> counter_uav;
  CHECK_HR(T, c.device->CreateUnorderedAccessView(counter, &ud, &counter_uav));

  Com<ID3D11ComputeShader> cs;
  CHECK_HR(T, c.device->CreateComputeShader(dxbc_cs_main, sizeof(dxbc_cs_main), nullptr, &cs));

  c.ctx->CSSetShader(cs, nullptr, 0);
  c.ctx->CSSetShaderResources(0, 1, &srv);
  ID3D11UnorderedAccessView *uavs[2] = {uav, counter_uav};
  c.ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
  c.ctx->Dispatch(N / 64, 1, 1);
  c.ctx->ClearState();

  auto rb = readback_buffer(c, outbuf);
  CHECK(T, rb.size() == N * 4, return);
  bool values_ok = true;
  const uint32_t *words = (const uint32_t *)rb.data();
  for (UINT i = 0; i < N && values_ok; i++)
    values_ok = words[i] == input[i] * 3 + i;
  CHECK(T, values_ok);

  auto rc = readback_buffer(c, counter);
  CHECK(T, rc.size() == 4, return);
  uint32_t sum = *(const uint32_t *)rc.data();
  CHECK(T, sum == N * (N - 1) / 2, emit("[INFO]   counter = %u expected %u", sum, N * (N - 1) / 2));
}

static void
test_query_event(Ctx &c) {
  const char *T = "query_event";
  D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
  Com<ID3D11Query> q;
  CHECK_HR(T, c.device->CreateQuery(&qd, &q));
  c.ctx->End(q);
  c.ctx->Flush();
  BOOL done = FALSE;
  HRESULT hr = S_FALSE;
  /* Cross-backend fix: yield 1 ms between polls (bounded 2000 ms timeout) so
   * async Metal completion succeeds reliably on both DXMT and D3DMetal. */
  for (int i = 0; i < 2000 && hr == S_FALSE; i++) {
    hr = c.ctx->GetData(q, &done, sizeof(done), 0);
    if (hr == S_FALSE)
      usleep(1000);
  }
  CHECK(T, hr == S_OK && done == TRUE);

  qd.Query = D3D11_QUERY_OCCLUSION;
  Com<ID3D11Query> oq;
  CHECK_HR(T, c.device->CreateQuery(&qd, &oq));

  const UINT W = 32, H = 32;
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = W;
  td.Height = H;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc = {1, 0};
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET;
  Com<ID3D11Texture2D> rt;
  CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &rt));
  Com<ID3D11RenderTargetView> rtv;
  CHECK_HR(T, c.device->CreateRenderTargetView(rt, nullptr, &rtv));
  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = sizeof(kQuadLeft);
  bd.Usage = D3D11_USAGE_IMMUTABLE;
  bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA init = {kQuadLeft, 0, 0};
  Com<ID3D11Buffer> vb;
  CHECK_HR(T, c.device->CreateBuffer(&bd, &init, &vb));
  Com<ID3D11VertexShader> vshader;
  Com<ID3D11PixelShader> pshader;
  Com<ID3D11InputLayout> layout;
  CHECK_HR(T, c.device->CreateVertexShader(dxbc_vs_pass, sizeof(dxbc_vs_pass), nullptr, &vshader));
  CHECK_HR(T, c.device->CreatePixelShader(dxbc_ps_color, sizeof(dxbc_ps_color), nullptr, &pshader));
  CHECK_HR(T, c.device->CreateInputLayout(kLayout, 3, dxbc_vs_pass, sizeof(dxbc_vs_pass), &layout));

  float clear[4] = {0, 0, 0, 1};
  c.ctx->ClearRenderTargetView(rtv, clear);
  c.ctx->OMSetRenderTargets(1, &rtv, nullptr);
  D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
  c.ctx->RSSetViewports(1, &vp);
  UINT stride = sizeof(Vertex), offset = 0;
  c.ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
  c.ctx->IASetInputLayout(layout);
  c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  c.ctx->VSSetShader(vshader, nullptr, 0);
  c.ctx->PSSetShader(pshader, nullptr, 0);
  c.ctx->Begin(oq);
  c.ctx->Draw(6, 0);
  c.ctx->End(oq);
  c.ctx->Flush();
  UINT64 samples = 0;
  hr = S_FALSE;
  for (int i = 0; i < 5000 && hr == S_FALSE; i++) {
    hr = c.ctx->GetData(oq, &samples, sizeof(samples), 0);
    if (hr == S_FALSE)
      usleep(1000);
  }
  c.ctx->ClearState();
  emit("[INFO] occlusion samples = %llu (hr=0x%08x)", (unsigned long long)samples, (unsigned)hr);
  CHECK(T, hr == S_OK && samples == (W / 2) * H);
}

static void
test_fence_event(Ctx &c) {
  const char *T = "fence_event";
  Com<ID3D11Device5> dev5;
  if (FAILED(c.device->QueryInterface(__uuidof(ID3D11Device5), (void **)&dev5))) {
    record_check(T, "SKIP", "ID3D11Device5 unsupported");
    return;
  }
  Com<ID3D11DeviceContext4> ctx4;
  CHECK_HR(T, c.ctx->QueryInterface(__uuidof(ID3D11DeviceContext4), (void **)&ctx4));
  Com<ID3D11Fence> fence;
  CHECK_HR(T, dev5->CreateFence(0, D3D11_FENCE_FLAG_NONE, __uuidof(ID3D11Fence), (void **)&fence));

  void *event = g_api.event_create(0, 0);
  CHECK(T, event != nullptr, return);
  int dup_fd = g_api.event_dup_fd(event);
  CHECK_HR(T, fence->SetEventOnCompletion(1, (HANDLE)event));
  CHECK_HR(T, ctx4->Signal(fence, 1));
  c.ctx->Flush();
  int wait = -1;
  if (g_api.event_wait) {
    wait = (int)g_api.event_wait(event, 5ull * 1000 * 1000 * 1000);
  } else if (dup_fd >= 0) {
    struct pollfd pfd = {dup_fd, POLLIN, 0};
    wait = (poll(&pfd, 1, 5000) > 0 && (pfd.revents & POLLIN)) ? 0 : 1;
  }
  CHECK(T, wait == 0 /* DXN_WAIT_SIGNALED */, emit("[INFO]   wait = %d", wait));
  CHECK(T, fence->GetCompletedValue() >= 1);
  if (dup_fd >= 0)
    close(dup_fd);
  g_api.event_close(event);
}

static void
test_srgb(Ctx &c) {
  const char *T = "srgb_write";
  const UINT W = 32, H = 32;
  Vertex quad[6];
  memcpy(quad, kQuadFull, sizeof(quad));
  for (auto &v : quad) {
    v.color[0] = 0.5f; v.color[1] = 0.5f; v.color[2] = 0.5f;
  }
  auto img = draw_and_read(
      c, W, H, quad, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_color, sizeof(dxbc_ps_color),
      DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
  );
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 16, 16, 188, 188, 188, 255, 1), log_px(img, W, 16, 16, "center"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static void
test_bc1_texture(Ctx &c) {
  const char *T = "bc1_texture";
  UINT support = 0;
  HRESULT hr = c.device->CheckFormatSupport(DXGI_FORMAT_BC1_UNORM, &support);
  bool supported = SUCCEEDED(hr) && (support & D3D11_FORMAT_SUPPORT_TEXTURE2D);
  emit("[INFO] bc1: support=0x%08x -> %s", support, supported ? "supported" : "unsupported");

  auto solid_block = [](uint8_t *out, uint16_t c565) {
    out[0] = (uint8_t)(c565 & 0xff);
    out[1] = (uint8_t)(c565 >> 8);
    out[2] = out[0];
    out[3] = out[1];
    out[4] = out[5] = out[6] = out[7] = 0;
  };
  uint8_t blocks[4][8];
  solid_block(blocks[0], 0xF800);
  solid_block(blocks[1], 0x07E0);
  solid_block(blocks[2], 0x001F);
  solid_block(blocks[3], 0xFFE0);

  D3D11_TEXTURE2D_DESC td = {};
  td.Width = 8;
  td.Height = 8;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_BC1_UNORM;
  td.SampleDesc = {1, 0};
  td.Usage = D3D11_USAGE_IMMUTABLE;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA init = {blocks, 16, 0};
  Com<ID3D11Texture2D> tex;
  hr = c.device->CreateTexture2D(&td, &init, &tex);
  if (!supported) {
    CHECK(T, FAILED(hr) && !tex);
    return;
  }
  CHECK(T, SUCCEEDED(hr), return);
  CHECK_HR(T, c.device->CreateShaderResourceView(tex, nullptr, &g_srv));
  D3D11_SAMPLER_DESC sd = {};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  CHECK_HR(T, c.device->CreateSamplerState(&sd, &g_sampler));

  const UINT W = 64, H = 64;
  auto img = draw_and_read(
      c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex, sizeof(dxbc_ps_tex),
      DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
  );
  CHECK(T, img.size() == W * H * 4, { g_srv.reset(); g_sampler.reset(); return; });
  CHECK(T, px_eq(img, W, 16, 16, 255, 0, 0, 255, 1), log_px(img, W, 16, 16, "tl"));
  CHECK(T, px_eq(img, W, 48, 16, 0, 255, 0, 255, 1), log_px(img, W, 48, 16, "tr"));
  CHECK(T, px_eq(img, W, 16, 48, 0, 0, 255, 255, 1), log_px(img, W, 16, 48, "bl"));
  CHECK(T, px_eq(img, W, 48, 48, 255, 255, 0, 255, 1), log_px(img, W, 48, 48, "br"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));

  auto ref = img;
  auto draw_tex = [&](ID3D11Texture2D *t) -> std::vector<uint8_t> {
    g_srv.reset();
    if (FAILED(c.device->CreateShaderResourceView(t, nullptr, &g_srv)))
      return {};
    return draw_and_read(
        c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex, sizeof(dxbc_ps_tex),
        DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
    );
  };

  {
    const char *T2 = "bc1_update";
    td.Usage = D3D11_USAGE_DEFAULT;
    Com<ID3D11Texture2D> tex2;
    CHECK_HR(T2, c.device->CreateTexture2D(&td, nullptr, &tex2));
    c.ctx->UpdateSubresource(tex2, 0, nullptr, blocks, 16, 0);
    g_srv.reset();
    CHECK_HR(T2, c.device->CreateShaderResourceView(tex2, nullptr, &g_srv));
    auto img2 = draw_and_read(
        c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex, sizeof(dxbc_ps_tex),
        DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
    );
    CHECK(T2, img2 == ref);
  }
  {
    const char *T2 = "bc1_staging_copy";
    D3D11_TEXTURE2D_DESC sd2 = td;
    sd2.Usage = D3D11_USAGE_STAGING;
    sd2.BindFlags = 0;
    sd2.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Com<ID3D11Texture2D> stage;
    CHECK_HR(T2, c.device->CreateTexture2D(&sd2, nullptr, &stage));
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK_HR(T2, c.ctx->Map(stage, 0, D3D11_MAP_WRITE, 0, &map));
    for (unsigned row = 0; row < 2; row++)
      memcpy((char *)map.pData + row * map.RowPitch, blocks[row * 2], 16);
    c.ctx->Unmap(stage, 0);
    td.Usage = D3D11_USAGE_DEFAULT;
    Com<ID3D11Texture2D> tex3;
    CHECK_HR(T2, c.device->CreateTexture2D(&td, nullptr, &tex3));
    c.ctx->CopyResource(tex3, stage);
    CHECK(T2, draw_tex(tex3) == ref);
  }
  {
    const char *T2 = "bc1_dynamic_init";
    D3D11_TEXTURE2D_DESC dd = td;
    dd.Usage = D3D11_USAGE_DYNAMIC;
    dd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    dd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Com<ID3D11Texture2D> dtex;
    CHECK_HR(T2, c.device->CreateTexture2D(&dd, &init, &dtex));
    CHECK(T2, draw_tex(dtex) == ref);
  }
  {
    const char *T2 = "bc1_dynamic_map";
    D3D11_TEXTURE2D_DESC dd = td;
    dd.Usage = D3D11_USAGE_DYNAMIC;
    dd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    dd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Com<ID3D11Texture2D> dtex;
    CHECK_HR(T2, c.device->CreateTexture2D(&dd, nullptr, &dtex));
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK_HR(T2, c.ctx->Map(dtex, 0, D3D11_MAP_WRITE_DISCARD, 0, &map));
    for (unsigned row = 0; row < 2; row++)
      memcpy((char *)map.pData + row * map.RowPitch, blocks[row * 2], 16);
    c.ctx->Unmap(dtex, 0);
    CHECK(T2, draw_tex(dtex) == ref);
  }
  {
    const char *T2 = "bc1_dynamic_deferred";
    D3D11_TEXTURE2D_DESC dd = td;
    dd.Usage = D3D11_USAGE_DYNAMIC;
    dd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    dd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Com<ID3D11Texture2D> dtex;
    CHECK_HR(T2, c.device->CreateTexture2D(&dd, nullptr, &dtex));
    Com<ID3D11DeviceContext> def;
    CHECK_HR(T2, c.device->CreateDeferredContext(0, &def));
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK_HR(T2, def->Map(dtex, 0, D3D11_MAP_WRITE_DISCARD, 0, &map));
    for (unsigned row = 0; row < 2; row++)
      memcpy((char *)map.pData + row * map.RowPitch, blocks[row * 2], 16);
    def->Unmap(dtex, 0);
    Com<ID3D11CommandList> cl;
    CHECK_HR(T2, def->FinishCommandList(FALSE, &cl));
    c.ctx->ExecuteCommandList(cl, FALSE);
    CHECK(T2, draw_tex(dtex) == ref);
  }
  {
    const char *T2 = "bc1_staging_late_write";
    D3D11_TEXTURE2D_DESC sd2 = td;
    sd2.Usage = D3D11_USAGE_STAGING;
    sd2.BindFlags = 0;
    sd2.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Com<ID3D11Texture2D> stage;
    CHECK_HR(T2, c.device->CreateTexture2D(&sd2, nullptr, &stage));
    td.Usage = D3D11_USAGE_DEFAULT;
    Com<ID3D11Texture2D> dst;
    CHECK_HR(T2, c.device->CreateTexture2D(&td, nullptr, &dst));
    Com<ID3D11DeviceContext> def;
    CHECK_HR(T2, c.device->CreateDeferredContext(0, &def));
    def->CopyResource(dst, stage);
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK_HR(T2, c.ctx->Map(stage, 0, D3D11_MAP_WRITE, 0, &map));
    for (unsigned row = 0; row < 2; row++)
      memcpy((char *)map.pData + row * map.RowPitch, blocks[row * 2], 16);
    c.ctx->Unmap(stage, 0);
    Com<ID3D11CommandList> cl;
    CHECK_HR(T2, def->FinishCommandList(FALSE, &cl));
    c.ctx->ExecuteCommandList(cl, FALSE);
    CHECK(T2, draw_tex(dst) == ref);
  }
  {
    const char *T2 = "bc1_uint_alias_upload";
    D3D11_TEXTURE2D_DESC ud = {};
    ud.Width = 2;
    ud.Height = 2;
    ud.MipLevels = 1;
    ud.ArraySize = 1;
    ud.Format = DXGI_FORMAT_R32G32_UINT;
    ud.SampleDesc = {1, 0};
    ud.Usage = D3D11_USAGE_STAGING;
    ud.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Com<ID3D11Texture2D> alias;
    CHECK_HR(T2, c.device->CreateTexture2D(&ud, nullptr, &alias));
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK_HR(T2, c.ctx->Map(alias, 0, D3D11_MAP_WRITE, 0, &map));
    for (unsigned row = 0; row < 2; row++)
      memcpy((char *)map.pData + row * map.RowPitch, blocks[row * 2], 16);
    c.ctx->Unmap(alias, 0);
    td.Usage = D3D11_USAGE_DEFAULT;
    Com<ID3D11Texture2D> dst;
    CHECK_HR(T2, c.device->CreateTexture2D(&td, nullptr, &dst));
    c.ctx->CopySubresourceRegion(dst, 0, 0, 0, 0, alias, 0, nullptr);
    CHECK(T2, draw_tex(dst) == ref);
  }
  {
    const char *T2 = "bc1_staging_to_staging";
    D3D11_TEXTURE2D_DESC sd2 = td;
    sd2.Usage = D3D11_USAGE_STAGING;
    sd2.BindFlags = 0;
    sd2.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Com<ID3D11Texture2D> src;
    CHECK_HR(T2, c.device->CreateTexture2D(&sd2, nullptr, &src));
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK_HR(T2, c.ctx->Map(src, 0, D3D11_MAP_WRITE, 0, &map));
    for (unsigned row = 0; row < 2; row++)
      memcpy((char *)map.pData + row * map.RowPitch, blocks[row * 2], 16);
    c.ctx->Unmap(src, 0);
    sd2.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    Com<ID3D11Texture2D> dst;
    CHECK_HR(T2, c.device->CreateTexture2D(&sd2, nullptr, &dst));
    c.ctx->CopyResource(dst, src);
    CHECK_HR(T2, c.ctx->Map(dst, 0, D3D11_MAP_READ, 0, &map));
    bool same = true;
    for (unsigned row = 0; row < 2 && same; row++)
      same = memcmp((char *)map.pData + row * map.RowPitch, blocks[row * 2], 16) == 0;
    c.ctx->Unmap(dst, 0);
    CHECK(T2, same);
  }
  {
    const char *T2 = "bc_format_support2";
    D3D11_FEATURE_DATA_FORMAT_SUPPORT2 fs2 = {DXGI_FORMAT_BC7_UNORM, 0};
    HRESULT hr2 = c.device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &fs2, sizeof(fs2));
    emit("[INFO] bc7 format_support2 = 0x%08x (hr=0x%08x)", fs2.OutFormatSupport2, (unsigned)hr2);
    const UINT uav_bits = D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE |
                          D3D11_FORMAT_SUPPORT2_UAV_ATOMIC_ADD | D3D11_FORMAT_SUPPORT2_UAV_ATOMIC_BITWISE_OPS |
                          D3D11_FORMAT_SUPPORT2_UAV_ATOMIC_EXCHANGE;
    CHECK(T2, SUCCEEDED(hr2) && (fs2.OutFormatSupport2 & uav_bits) == 0);
  }

  g_srv.reset();
  g_sampler.reset();
}

static void
test_dynamic_external(Ctx &c) {
  const char *T = "dynamic_external";
  if (!g_api.buffer_bind_external_fd || !g_api.buffer_external_cookie) {
    record_check(T, "SKIP", "backend does not export d3d11_buffer_bind_external_fd");
    return;
  }
  const UINT N = 1u << 20;
  auto make_shm = [&](void **mapping) -> int {
    char name[64];
    snprintf(name, sizeof(name), "/npt-test-%d-%x", getpid(), (unsigned)arc4random());
    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0)
      return -1;
    shm_unlink(name);
    if (ftruncate(fd, N) != 0) {
      close(fd);
      return -1;
    }
    *mapping = mmap(nullptr, N, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (*mapping == MAP_FAILED) {
      close(fd);
      return -1;
    }
    return fd;
  };
  std::vector<uint8_t> pattern(N), pattern2(N);
  for (UINT i = 0; i < N; i++) {
    pattern[i] = (uint8_t)(i * 2654435761u >> 13);
    pattern2[i] = (uint8_t)(i * 40503u >> 7);
  }

  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = N;
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  Com<ID3D11Buffer> dbuf;
  CHECK_HR(T, c.device->CreateBuffer(&bd, nullptr, &dbuf));

  void *shm0 = nullptr, *shm1 = nullptr;
  int fd0 = make_shm(&shm0), fd1 = make_shm(&shm1);
  CHECK(T, fd0 >= 0 && fd1 >= 0);
  if (fd0 < 0 || fd1 < 0)
    return;

  auto map = [&](D3D11_MAP type, D3D11_MAPPED_SUBRESOURCE &m) -> uint32_t {
    uint32_t cookie = ~0u;
    if (FAILED(c.ctx->Map(dbuf, 0, type, 0, &m)))
      return 0xbad;
    if (g_api.buffer_external_cookie(dbuf, m.pData, &cookie) != 0)
      cookie = ~0u;
    return cookie;
  };
  D3D11_MAPPED_SUBRESOURCE m = {};

  CHECK(T, map(D3D11_MAP_WRITE_DISCARD, m) == ~0u);
  memcpy(m.pData, pattern.data(), N);
  c.ctx->Unmap(dbuf, 0);

  CHECK_HR(T, (HRESULT)g_api.buffer_bind_external_fd(dbuf, fd0, N, 7));
  CHECK_HR(T, (HRESULT)g_api.buffer_bind_external_fd(dbuf, fd1, N, 9));
  auto rb = readback_buffer(c, dbuf);
  CHECK(T, rb == pattern);

  CHECK(T, map(D3D11_MAP_WRITE_DISCARD, m) == 7);
  memcpy(m.pData, pattern2.data(), N);
  c.ctx->Unmap(dbuf, 0);
  CHECK(T, memcmp(shm0, pattern2.data(), N) == 0);
  rb = readback_buffer(c, dbuf);
  CHECK(T, rb == pattern2);

  CHECK(T, map(D3D11_MAP_WRITE_NO_OVERWRITE, m) == 7);
  c.ctx->Unmap(dbuf, 0);
  memcpy(shm0, pattern.data(), N / 2);
  rb = readback_buffer(c, dbuf);
  CHECK(T, memcmp(rb.data(), pattern.data(), N / 2) == 0 && memcmp(rb.data() + N / 2, pattern2.data() + N / 2, N / 2) == 0);

  CHECK(T, map(D3D11_MAP_WRITE_DISCARD, m) == 9);
  c.ctx->Unmap(dbuf, 0);

  CHECK(T, map(D3D11_MAP_WRITE_DISCARD, m) == ~0u);
  memcpy(m.pData, pattern.data(), N);
  c.ctx->Unmap(dbuf, 0);
  rb = readback_buffer(c, dbuf);
  CHECK(T, rb == pattern);

  CHECK(T, map(D3D11_MAP_WRITE_DISCARD, m) == 7);
  c.ctx->Unmap(dbuf, 0);
  CHECK(T, map(D3D11_MAP_WRITE_DISCARD, m) == 9);
  c.ctx->Unmap(dbuf, 0);

  CHECK(T, g_api.buffer_bind_external_fd(dbuf, fd0, N / 2, 11) != 0);
  CHECK(T, g_api.buffer_bind_external_fd(dbuf, fd0, N - 1, 11) != 0);

  munmap(shm0, N);
  munmap(shm1, N);
  close(fd0);
  close(fd1);
}

/* ============================ Section C: Win7 / Neptune Guards ============================ */

static void
test_rgb32_formats(Ctx &c) {
  const char *T = "rgb32_formats";
  const UINT W = 64, H = 64;

  struct {
    DXGI_FORMAT fmt;
    const char *name;
  } fmts[] = {
      {DXGI_FORMAT_R32G32B32_FLOAT, "RGB32_FLOAT"},
      {DXGI_FORMAT_R32G32B32_UINT, "RGB32_UINT"},
      {DXGI_FORMAT_R32G32B32_SINT, "RGB32_SINT"},
      {DXGI_FORMAT_R32G32B32_TYPELESS, "RGB32_TYPELESS"},
  };
  for (auto &f : fmts) {
    UINT sup = 0;
    HRESULT hr = c.device->CheckFormatSupport(f.fmt, &sup);
    emit("[INFO] %s: hr=0x%08x support=0x%08x", f.name, (unsigned)hr, sup);
    char tn[64];
    snprintf(tn, sizeof(tn), "%s.support_%s", T, f.name);
    CHECK(tn, SUCCEEDED(hr) && (sup & D3D11_FORMAT_SUPPORT_TEXTURE2D) != 0);
  }

  D3D11_SAMPLER_DESC sd = {};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  CHECK_HR(T, c.device->CreateSamplerState(&sd, &g_sampler));

  /* 1. R32G32B32_FLOAT Texture2D (2x2, 12-byte texels -> 24 B/row) IMMUTABLE + sample */
  const float rgb32f_2x2[4 * 3] = {
      1.f, 0.f, 0.f,   0.f, 1.f, 0.f,
      0.f, 0.f, 1.f,   1.f, 1.f, 0.f,
  };
  {
    const char *T2 = "rgb32_tex2d_float";
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 2; td.Height = 2; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32_FLOAT;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {rgb32f_2x2, 2 * 12 /* 24 B/row */, 0};
    Com<ID3D11Texture2D> tex;
    CHECK_HR(T2, c.device->CreateTexture2D(&td, &init, &tex));
    g_srv.reset();
    CHECK_HR(T2, c.device->CreateShaderResourceView(tex, nullptr, &g_srv));
    auto img = draw_and_read(
        c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex, sizeof(dxbc_ps_tex),
        DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
    );
    CHECK(T2, img.size() == W * H * 4, { g_srv.reset(); g_sampler.reset(); return; });
    CHECK(T2, px_eq(img, W, 16, 16, 255, 0, 0, 255, 1), log_px(img, W, 16, 16, "tl"));
    CHECK(T2, px_eq(img, W, 48, 16, 0, 255, 0, 255, 1), log_px(img, W, 48, 16, "tr"));
    CHECK(T2, px_eq(img, W, 16, 48, 0, 0, 255, 255, 1), log_px(img, W, 16, 48, "bl"));
    CHECK(T2, px_eq(img, W, 48, 48, 255, 255, 0, 255, 1), log_px(img, W, 48, 48, "br"));
    record_crc(T2, "rt", crc32_of(img.data(), img.size()));
  }

  /* 2. R32G32B32_FLOAT Texture2D DEFAULT + UpdateSubresource with padded row pitch (40 B/row) */
  {
    const char *T2 = "rgb32_tex2d_update_padded";
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 2; td.Height = 2; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32_FLOAT;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    Com<ID3D11Texture2D> tex;
    CHECK_HR(T2, c.device->CreateTexture2D(&td, nullptr, &tex));
    uint8_t padded[2 * 40] = {};
    memcpy(padded + 0, rgb32f_2x2 + 0, 24);
    memcpy(padded + 40, rgb32f_2x2 + 6, 24);
    c.ctx->UpdateSubresource(tex, 0, nullptr, padded, 40, 0);
    g_srv.reset();
    CHECK_HR(T2, c.device->CreateShaderResourceView(tex, nullptr, &g_srv));
    auto img = draw_and_read(
        c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex, sizeof(dxbc_ps_tex),
        DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
    );
    CHECK(T2, img.size() == W * H * 4 &&
              px_eq(img, W, 16, 16, 255, 0, 0, 255, 1) &&
              px_eq(img, W, 48, 48, 255, 255, 0, 255, 1),
          { log_px(img, W, 16, 16, "tl"); log_px(img, W, 48, 48, "br"); });
  }

  /* 3. R32G32B32_FLOAT Texture1D (4 texels * 12 bytes = 48 B) + sample */
  {
    const char *T2 = "rgb32_tex1d_float";
    const float rgb32f_1d[4 * 3] = {
        1.f, 0.f, 0.f,
        0.f, 1.f, 0.f,
        0.f, 0.f, 1.f,
        1.f, 1.f, 0.f,
    };
    D3D11_TEXTURE1D_DESC td = {};
    td.Width = 4; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32_FLOAT;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {rgb32f_1d, 48, 0};
    Com<ID3D11Texture1D> tex;
    CHECK_HR(T2, c.device->CreateTexture1D(&td, &init, &tex));
    g_srv.reset();
    CHECK_HR(T2, c.device->CreateShaderResourceView(tex, nullptr, &g_srv));
    auto img = draw_and_read(
        c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex1d_f4, sizeof(dxbc_ps_tex1d_f4),
        DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
    );
    CHECK(T2, img.size() == W * H * 4, { g_srv.reset(); g_sampler.reset(); return; });
    CHECK(T2, px_eq(img, W, 8, 32, 255, 0, 0, 255, 1), log_px(img, W, 8, 32, "t0"));
    CHECK(T2, px_eq(img, W, 24, 32, 0, 255, 0, 255, 1), log_px(img, W, 24, 32, "t1"));
    CHECK(T2, px_eq(img, W, 40, 32, 0, 0, 255, 255, 1), log_px(img, W, 40, 32, "t2"));
    CHECK(T2, px_eq(img, W, 56, 32, 255, 255, 0, 255, 1), log_px(img, W, 56, 32, "t3"));
    record_crc(T2, "rt", crc32_of(img.data(), img.size()));
  }

  /* 4. R32G32B32_TYPELESS Texture2D viewed as R32G32B32_FLOAT SRV */
  {
    const char *T2 = "rgb32_tex2d_typeless";
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 2; td.Height = 2; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32_TYPELESS;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {rgb32f_2x2, 24, 0};
    Com<ID3D11Texture2D> tex;
    CHECK_HR(T2, c.device->CreateTexture2D(&td, &init, &tex));
    D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
    srvd.Format = DXGI_FORMAT_R32G32B32_FLOAT;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MipLevels = 1;
    g_srv.reset();
    CHECK_HR(T2, c.device->CreateShaderResourceView(tex, &srvd, &g_srv));
    auto img = draw_and_read(
        c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex, sizeof(dxbc_ps_tex),
        DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
    );
    /* Verify full RGBA including D3D11 spec synthetic alpha=1.0f (255) on R32G32B32_TYPELESS -> R32G32B32_FLOAT SRV */
    CHECK(T2, img.size() == W * H * 4 &&
              px_eq(img, W, 16, 16, 255, 0, 0, 255, 1) &&
              px_eq(img, W, 48, 16, 0, 255, 0, 255, 1),
          { log_px(img, W, 16, 16, "tl"); log_px(img, W, 48, 16, "tr"); });
    if (img.size() == W * H * 4)
      emit("[INFO] %s: synthetic alpha at (16,16) = %u (expected 255 per D3D11 spec)",
           T2, (unsigned)img[(16 * W + 16) * 4 + 3]);
  }

  /* 5. R32G32B32_UINT Texture2D + ld */
  {
    const char *T2 = "rgb32_tex2d_uint";
    const uint32_t data_u[4 * 3] = {
        255, 0, 0,     0, 255, 0,
        0, 0, 255,     255, 255, 0,
    };
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 2; td.Height = 2; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32_UINT;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {data_u, 24, 0};
    Com<ID3D11Texture2D> tex;
    CHECK_HR(T2, c.device->CreateTexture2D(&td, &init, &tex));
    g_srv.reset();
    CHECK_HR(T2, c.device->CreateShaderResourceView(tex, nullptr, &g_srv));
    auto img = draw_and_read(
        c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex2d_u4, sizeof(dxbc_ps_tex2d_u4),
        DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
    );
    CHECK(T2, img.size() == W * H * 4 &&
              px_eq(img, W, 16, 16, 255, 0, 0, 255, 1) &&
              px_eq(img, W, 48, 16, 0, 255, 0, 255, 1) &&
              px_eq(img, W, 16, 48, 0, 0, 255, 255, 1) &&
              px_eq(img, W, 48, 48, 255, 255, 0, 255, 1));
  }

  /* 6. R32G32B32_SINT Texture2D + ld */
  {
    const char *T2 = "rgb32_tex2d_sint";
    const int32_t data_i[4 * 3] = {
        127, 0, 0,     0, 127, 0,
        0, 0, 127,     127, 127, 0,
    };
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 2; td.Height = 2; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32_SINT;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {data_i, 24, 0};
    Com<ID3D11Texture2D> tex;
    CHECK_HR(T2, c.device->CreateTexture2D(&td, &init, &tex));
    g_srv.reset();
    CHECK_HR(T2, c.device->CreateShaderResourceView(tex, nullptr, &g_srv));
    auto img = draw_and_read(
        c, W, H, kQuadFull, 6, dxbc_vs_pass, sizeof(dxbc_vs_pass), dxbc_ps_tex2d_i4, sizeof(dxbc_ps_tex2d_i4),
        DXGI_FORMAT_R8G8B8A8_UNORM, extra_bind_tex
    );
    CHECK(T2, img.size() == W * H * 4 &&
              px_eq(img, W, 16, 16, 255, 0, 0, 255, 1) &&
              px_eq(img, W, 48, 16, 0, 255, 0, 255, 1) &&
              px_eq(img, W, 16, 48, 0, 0, 255, 255, 1) &&
              px_eq(img, W, 48, 48, 255, 255, 0, 255, 1));
  }

  /* 7. R32G32B32_FLOAT Typed Buffer SRV capability & creation probe */
  {
    const char *T2 = "rgb32_typed_buffer_srv";
    UINT sup = 0;
    c.device->CheckFormatSupport(DXGI_FORMAT_R32G32B32_FLOAT, &sup);
    bool buf_sup = (sup & D3D11_FORMAT_SUPPORT_BUFFER) != 0;
    emit("[INFO] %s: FORMAT_SUPPORT_BUFFER=%d (mask=0x%08x)", T2, buf_sup ? 1 : 0, sup);
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = sizeof(rgb32f_2x2);
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {rgb32f_2x2, 0, 0};
    Com<ID3D11Buffer> buf;
    CHECK_HR(T2, c.device->CreateBuffer(&bd, &init, &buf));
    D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
    srvd.Format = DXGI_FORMAT_R32G32B32_FLOAT;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srvd.Buffer.FirstElement = 0;
    srvd.Buffer.NumElements = 4;
    Com<ID3D11ShaderResourceView> bsrv;
    HRESULT hr = c.device->CreateShaderResourceView(buf, &srvd, &bsrv);
    CHECK(T2, SUCCEEDED(hr) && bsrv != nullptr);
  }

  g_srv.reset();
  g_sampler.reset();
}

static void
test_stream_output(Ctx &c) {
  auto approx = [](float a, float b) { return fabsf(a - b) <= 1e-4f; };

  Com<ID3D11VertexShader> vs_so;
  CHECK_HR("so_setup", c.device->CreateVertexShader(dxbc_vs_so_multi, sizeof(dxbc_vs_so_multi), nullptr, &vs_so));

  /* 1. VS-only single-slot SO (D3D11_SO_NO_RASTERIZED_STREAM) */
  {
    const char *T = "so_vs_single";
    D3D11_SO_DECLARATION_ENTRY decl[] = {
        {0, "SV_Position", 0, 0, 4, 0},
        {0, "TEXCOORD", 0, 0, 4, 0},
    };
    UINT stride = 32;
    Com<ID3D11GeometryShader> gsSO;
    CHECK_HR(T, c.device->CreateGeometryShaderWithStreamOutput(
        dxbc_vs_so_multi, sizeof(dxbc_vs_so_multi), decl, 2, &stride, 1,
        D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gsSO));

    std::vector<float> sentinel(3 * 8, -999.f);
    D3D11_BUFFER_DESC sbd = {3 * 32, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {sentinel.data(), 0, 0};
    Com<ID3D11Buffer> soBuf;
    CHECK_HR(T, c.device->CreateBuffer(&sbd, &init, &soBuf));

    /* Deliberately omit RSSetViewports after ClearState() on no-rast SO draw to guard setViewports:count:0 under MTL_DEBUG_LAYER=1 */
    UINT off = 0;
    c.ctx->ClearState();
    c.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    c.ctx->IASetInputLayout(nullptr);
    c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    c.ctx->VSSetShader(vs_so, nullptr, 0);
    c.ctx->GSSetShader(gsSO, nullptr, 0);
    c.ctx->PSSetShader(nullptr, nullptr, 0);
    c.ctx->SOSetTargets(1, &soBuf, &off);
    c.ctx->Draw(3, 0);
    ID3D11Buffer *nullBuf = nullptr;
    c.ctx->SOSetTargets(1, &nullBuf, &off);
    c.ctx->ClearState();

    auto rb = readback_buffer(c, soBuf);
    CHECK(T, rb.size() == 3 * 32, return);
    const float *f = (const float *)rb.data();
    bool ok = true;
    for (int v = 0; v < 3; ++v) {
      float exp[8] = {(float)v + 1.f, (float)v + 2.f, 0.5f, 1.f, 10.f + v, 20.f + v, 30.f + v, 40.f + v};
      for (int k = 0; k < 8; ++k)
        if (!approx(f[v * 8 + k], exp[k])) ok = false;
    }
    CHECK(T, ok);
  }

  /* 2a. VS-only multi-slot SO (slots 0 & 1, no NULL hole) */
  {
    const char *T = "so_vs_multislot";
    D3D11_SO_DECLARATION_ENTRY decl[] = {
        {0, "SV_Position", 0, 0, 4, 0},
        {0, "TEXCOORD",    0, 0, 4, 0},
        {0, "TEXCOORD",    1, 0, 4, 1},
    };
    UINT strides[2] = {32, 16};
    Com<ID3D11GeometryShader> gsSO;
    CHECK_HR(T, c.device->CreateGeometryShaderWithStreamOutput(
        dxbc_vs_so_multi, sizeof(dxbc_vs_so_multi), decl, 3, strides, 2,
        D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gsSO));

    std::vector<float> init0(3 * 8, -111.f), init1(3 * 4, -222.f);
    D3D11_BUFFER_DESC bd0 = {3 * 32, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
    D3D11_BUFFER_DESC bd1 = {3 * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA sd0 = {init0.data(), 0, 0}, sd1 = {init1.data(), 0, 0};
    Com<ID3D11Buffer> so0, so1;
    CHECK_HR(T, c.device->CreateBuffer(&bd0, &sd0, &so0));
    CHECK_HR(T, c.device->CreateBuffer(&bd1, &sd1, &so1));

    ID3D11Buffer *targets[2] = {so0, so1};
    UINT offs[2] = {0, 0};
    D3D11_VIEWPORT vp1 = {0.f, 0.f, 1.f, 1.f, 0.f, 1.f};
    c.ctx->RSSetViewports(1, &vp1);
    c.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    c.ctx->IASetInputLayout(nullptr);
    c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    c.ctx->VSSetShader(vs_so, nullptr, 0);
    c.ctx->GSSetShader(gsSO, nullptr, 0);
    c.ctx->PSSetShader(nullptr, nullptr, 0);
    c.ctx->SOSetTargets(2, targets, offs);
    c.ctx->Draw(3, 0);
    ID3D11Buffer *nulls[2] = {nullptr, nullptr};
    c.ctx->SOSetTargets(2, nulls, offs);
    c.ctx->ClearState();

    auto rb0 = readback_buffer(c, so0);
    auto rb1 = readback_buffer(c, so1);
    CHECK(T, rb0.size() == 3 * 32 && rb1.size() == 3 * 16, return);
    const float *f0 = (const float *)rb0.data();
    const float *f1 = (const float *)rb1.data();
    bool ok0 = true, ok1 = true;
    for (int v = 0; v < 3; ++v) {
      if (!approx(f0[v * 8 + 0], (float)v + 1.f) || !approx(f0[v * 8 + 1], (float)v + 2.f) ||
          !approx(f0[v * 8 + 2], 0.5f) || !approx(f0[v * 8 + 3], 1.f) ||
          !approx(f0[v * 8 + 4], 10.f + v) || !approx(f0[v * 8 + 5], 20.f + v) ||
          !approx(f0[v * 8 + 6], 30.f + v) || !approx(f0[v * 8 + 7], 40.f + v))
        ok0 = false;
      if (!approx(f1[v * 4 + 0], 100.f + v) || !approx(f1[v * 4 + 1], 200.f + v) ||
          !approx(f1[v * 4 + 2], 300.f + v) || !approx(f1[v * 4 + 3], 400.f + v))
        ok1 = false;
    }
    CHECK(T, ok0);
    CHECK(T, ok1, emit("[INFO]   so1 v0=(%.1f,%.1f,%.1f,%.1f) v1=(%.1f,%.1f,%.1f,%.1f)",
                       f1[0], f1[1], f1[2], f1[3], f1[4], f1[5], f1[6], f1[7]));
  }

  /* 2b. VS-only SO with SemanticName == NULL skip hole */
  {
    const char *T = "so_vs_null_hole";
    if (g_api.prefix == "dmn_" && !g_allow_crash_probes) {
      record_check(T, "SKIP", "D3DMetal 4.0b4 SIGSEGVs on SemanticName==NULL SO entry (pass --allow-crash-probes to force)");
    } else {
      D3D11_SO_DECLARATION_ENTRY decl[] = {
          {0, "SV_Position", 0, 0, 2, 0},
          {0, nullptr,       0, 0, 2, 0}, /* 8-byte skip hole */
          {0, "TEXCOORD",    0, 0, 4, 0}, /* offset 16..31 */
      };
      UINT stride = 32;
      Com<ID3D11GeometryShader> gsSO;
      CHECK_HR(T, c.device->CreateGeometryShaderWithStreamOutput(
          dxbc_vs_so_multi, sizeof(dxbc_vs_so_multi), decl, 3, &stride, 1,
          D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gsSO));

      std::vector<float> init0(3 * 8, -111.f);
      D3D11_BUFFER_DESC bd0 = {3 * 32, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
      D3D11_SUBRESOURCE_DATA sd0 = {init0.data(), 0, 0};
      Com<ID3D11Buffer> so0;
      CHECK_HR(T, c.device->CreateBuffer(&bd0, &sd0, &so0));

      UINT off = 0;
      D3D11_VIEWPORT vp1 = {0.f, 0.f, 1.f, 1.f, 0.f, 1.f};
      c.ctx->RSSetViewports(1, &vp1);
      c.ctx->OMSetRenderTargets(0, nullptr, nullptr);
      c.ctx->IASetInputLayout(nullptr);
      c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
      c.ctx->VSSetShader(vs_so, nullptr, 0);
      c.ctx->GSSetShader(gsSO, nullptr, 0);
      c.ctx->PSSetShader(nullptr, nullptr, 0);
      c.ctx->SOSetTargets(1, &so0, &off);
      c.ctx->Draw(3, 0);
      ID3D11Buffer *nullBuf = nullptr;
      c.ctx->SOSetTargets(1, &nullBuf, &off);
      c.ctx->ClearState();

      auto rb0 = readback_buffer(c, so0);
      CHECK(T, rb0.size() == 3 * 32, return);
      const float *f0 = (const float *)rb0.data();
      bool ok0 = true;
      for (int v = 0; v < 3; ++v) {
        if (!approx(f0[v * 8 + 0], (float)v + 1.f) || !approx(f0[v * 8 + 1], (float)v + 2.f) ||
            !approx(f0[v * 8 + 2], -111.f) || !approx(f0[v * 8 + 3], -111.f) ||
            !approx(f0[v * 8 + 4], 10.f + v) || !approx(f0[v * 8 + 5], 20.f + v) ||
            !approx(f0[v * 8 + 6], 30.f + v) || !approx(f0[v * 8 + 7], 40.f + v))
          ok0 = false;
      }
      CHECK(T, ok0);
    }
  }

  /* 3. VS-only Indexed SO (DrawIndexed with R16_UINT [2, 0, 1]) */
  {
    const char *T = "so_vs_indexed";
    D3D11_SO_DECLARATION_ENTRY decl[] = {
        {0, "SV_Position", 0, 0, 4, 0},
        {0, "TEXCOORD", 0, 0, 4, 0},
    };
    UINT stride = 32;
    Com<ID3D11GeometryShader> gsSO;
    CHECK_HR(T, c.device->CreateGeometryShaderWithStreamOutput(
        dxbc_vs_so_multi, sizeof(dxbc_vs_so_multi), decl, 2, &stride, 1,
        D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gsSO));

    const uint16_t indices[3] = {2, 0, 1};
    D3D11_BUFFER_DESC ibd = {sizeof(indices), D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA ibInit = {indices, 0, 0};
    Com<ID3D11Buffer> ib;
    CHECK_HR(T, c.device->CreateBuffer(&ibd, &ibInit, &ib));

    std::vector<float> sentinel(3 * 8, -888.f);
    D3D11_BUFFER_DESC sbd = {3 * 32, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {sentinel.data(), 0, 0};
    Com<ID3D11Buffer> soBuf;
    CHECK_HR(T, c.device->CreateBuffer(&sbd, &init, &soBuf));

    /* Deliberately omit RSSetViewports after ClearState() on no-rast SO draw to guard setViewports:count:0 under MTL_DEBUG_LAYER=1 */
    UINT off = 0;
    c.ctx->ClearState();
    c.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    c.ctx->IASetInputLayout(nullptr);
    c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    c.ctx->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, 0);
    c.ctx->VSSetShader(vs_so, nullptr, 0);
    c.ctx->GSSetShader(gsSO, nullptr, 0);
    c.ctx->PSSetShader(nullptr, nullptr, 0);
    c.ctx->SOSetTargets(1, &soBuf, &off);
    c.ctx->DrawIndexed(3, 0, 0);
    ID3D11Buffer *nullBuf = nullptr;
    c.ctx->SOSetTargets(1, &nullBuf, &off);
    c.ctx->ClearState();

    auto rb = readback_buffer(c, soBuf);
    CHECK(T, rb.size() == 3 * 32, return);
    const float *f = (const float *)rb.data();
    bool ok = true;
    for (int slot = 0; slot < 3; ++slot) {
      int v = indices[slot];
      float exp[8] = {(float)v + 1.f, (float)v + 2.f, 0.5f, 1.f, 10.f + v, 20.f + v, 30.f + v, 40.f + v};
      for (int k = 0; k < 8; ++k)
        if (!approx(f[slot * 8 + k], exp[k])) ok = false;
    }
    CHECK(T, ok);
  }

  /* 4. Real GS PointStream + SO (NO_RASTERIZED_STREAM) */
  Com<ID3D11VertexShader> vs_gs;
  CHECK_HR("so_gs_setup", c.device->CreateVertexShader(dxbc_vs_gs_f4, sizeof(dxbc_vs_gs_f4), nullptr, &vs_gs));
  D3D11_SO_DECLARATION_ENTRY gsDecl[] = {
      {0, "SV_Position", 0, 0, 4, 0},
      {0, "TEXCOORD", 0, 0, 4, 0},
  };
  UINT gsStride = 32;

  {
    const char *T = "so_gs_pointstream";
    Com<ID3D11GeometryShader> gs;
    CHECK_HR(T, c.device->CreateGeometryShaderWithStreamOutput(
        dxbc_gs_pt_so, sizeof(dxbc_gs_pt_so), gsDecl, 2, &gsStride, 1,
        D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gs));

    std::vector<float> sentinel(2 * 8, -555.f);
    D3D11_BUFFER_DESC sbd = {2 * 32, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {sentinel.data(), 0, 0};
    Com<ID3D11Buffer> soBuf;
    CHECK_HR(T, c.device->CreateBuffer(&sbd, &init, &soBuf));

    /* Deliberately omit RSSetViewports after ClearState() on no-rast SO draw to guard setViewports:count:0 under MTL_DEBUG_LAYER=1 */
    UINT off = 0;
    c.ctx->ClearState();
    c.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    c.ctx->IASetInputLayout(nullptr);
    c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    c.ctx->VSSetShader(vs_gs, nullptr, 0);
    c.ctx->GSSetShader(gs, nullptr, 0);
    c.ctx->PSSetShader(nullptr, nullptr, 0);
    c.ctx->SOSetTargets(1, &soBuf, &off);
    c.ctx->Draw(1, 0);
    ID3D11Buffer *nullBuf = nullptr;
    c.ctx->SOSetTargets(1, &nullBuf, &off);
    c.ctx->ClearState();

    auto rb = readback_buffer(c, soBuf);
    CHECK(T, rb.size() == 2 * 32, return);
    const float *f = (const float *)rb.data();
    const float exp[16] = {
        1.f, 2.f, 3.f, 4.f, 10.f, 20.f, 30.f, 40.f,
        5.f, 6.f, 7.f, 8.f, 10.f, 20.f, 30.f, 40.f,
    };
    bool ok = true;
    for (int i = 0; i < 16; ++i)
      if (!approx(f[i], exp[i])) ok = false;
    CHECK(T, ok);
  }

  /* 5. Real GS TriangleStream + SO (NO_RASTERIZED_STREAM) */
  {
    const char *T = "so_gs_tristream_norast";
    Com<ID3D11GeometryShader> gs;
    CHECK_HR(T, c.device->CreateGeometryShaderWithStreamOutput(
        dxbc_gs_tri_so, sizeof(dxbc_gs_tri_so), gsDecl, 2, &gsStride, 1,
        D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gs));

    std::vector<float> sentinel(3 * 8, -666.f);
    D3D11_BUFFER_DESC sbd = {3 * 32, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {sentinel.data(), 0, 0};
    Com<ID3D11Buffer> soBuf;
    CHECK_HR(T, c.device->CreateBuffer(&sbd, &init, &soBuf));

    /* Deliberately omit RSSetViewports after ClearState() on no-rast SO draw to guard setViewports:count:0 under MTL_DEBUG_LAYER=1 */
    UINT off = 0;
    c.ctx->ClearState();
    c.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    c.ctx->IASetInputLayout(nullptr);
    c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    c.ctx->VSSetShader(vs_gs, nullptr, 0);
    c.ctx->GSSetShader(gs, nullptr, 0);
    c.ctx->PSSetShader(nullptr, nullptr, 0);
    c.ctx->SOSetTargets(1, &soBuf, &off);
    c.ctx->Draw(1, 0);
    ID3D11Buffer *nullBuf = nullptr;
    c.ctx->SOSetTargets(1, &nullBuf, &off);
    c.ctx->ClearState();

    auto rb = readback_buffer(c, soBuf);
    CHECK(T, rb.size() == 3 * 32, return);
    const float *f = (const float *)rb.data();
    const float exp[24] = {
        -1.f, -1.f, 0.f, 1.f, 10.f, 20.f, 30.f, 40.f,
        -1.f,  3.f, 0.f, 1.f, 10.f, 20.f, 30.f, 40.f,
         3.f, -1.f, 0.f, 1.f, 10.f, 20.f, 30.f, 40.f,
    };
    bool ok = true;
    for (int i = 0; i < 24; ++i)
      if (!approx(f[i], exp[i])) ok = false;
    CHECK(T, ok);
  }

  /* 6. Real GS TriangleStream + SO WITH RasterizedStream=0 + RTV + PS */
  {
    const char *T = "so_gs_tristream_rast0";
    const UINT W = 16, H = 16;
    D3D11_TEXTURE2D_DESC td = {W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                               D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    Com<ID3D11Texture2D> rt;
    Com<ID3D11RenderTargetView> rtv;
    CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &rt));
    CHECK_HR(T, c.device->CreateRenderTargetView(rt, nullptr, &rtv));

    Com<ID3D11GeometryShader> gs;
    Com<ID3D11PixelShader> ps;
    CHECK_HR(T, c.device->CreateGeometryShaderWithStreamOutput(
        dxbc_gs_tri_so, sizeof(dxbc_gs_tri_so), gsDecl, 2, &gsStride, 1, 0, nullptr, &gs));
    CHECK_HR(T, c.device->CreatePixelShader(dxbc_ps_so_rast, sizeof(dxbc_ps_so_rast), nullptr, &ps));

    std::vector<float> sentinel(3 * 8, -777.f);
    D3D11_BUFFER_DESC sbd = {3 * 32, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {sentinel.data(), 0, 0};
    Com<ID3D11Buffer> soBuf;
    CHECK_HR(T, c.device->CreateBuffer(&sbd, &init, &soBuf));

    float clear[4] = {1.f, 0.f, 0.f, 1.f};
    c.ctx->ClearRenderTargetView(rtv, clear);
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
    c.ctx->RSSetViewports(1, &vp);
    c.ctx->OMSetRenderTargets(1, &rtv, nullptr);
    c.ctx->IASetInputLayout(nullptr);
    c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    c.ctx->VSSetShader(vs_gs, nullptr, 0);
    c.ctx->GSSetShader(gs, nullptr, 0);
    c.ctx->PSSetShader(ps, nullptr, 0);
    UINT off = 0;
    c.ctx->SOSetTargets(1, &soBuf, &off);
    c.ctx->Draw(1, 0);
    ID3D11Buffer *nullBuf = nullptr;
    c.ctx->SOSetTargets(1, &nullBuf, &off);
    c.ctx->ClearState();

    auto rb = readback_buffer(c, soBuf);
    auto img = readback_tex2d(c, rt, 0, 4);
    CHECK(T, rb.size() == 3 * 32 && img.size() == W * H * 4, return);
    const float *f = (const float *)rb.data();
    bool so_ok = approx(f[0], -1.f) && approx(f[1], -1.f) && approx(f[4], 10.f) && approx(f[5], 20.f) &&
                 approx(f[16], 3.f) && approx(f[17], -1.f);
    CHECK(T, so_ok);
    CHECK(T, px_eq(img, W, 8, 8, 0, 255, 0, 255, 1), log_px(img, W, 8, 8, "rast0"));
  }
}

static void
test_queries_timestamp_so(Ctx &c) {
  /* 1. D3D11_QUERY_TIMESTAMP_DISJOINT + D3D11_QUERY_TIMESTAMP */
  {
    const char *T = "query_timestamp";
    D3D11_QUERY_DESC qdd = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    D3D11_QUERY_DESC qdt = {D3D11_QUERY_TIMESTAMP, 0};
    Com<ID3D11Query> qDisjoint, qT0, qT1;
    HRESULT hrD = c.device->CreateQuery(&qdd, &qDisjoint);
    HRESULT hr0 = c.device->CreateQuery(&qdt, &qT0);
    HRESULT hr1 = c.device->CreateQuery(&qdt, &qT1);
    if (hrD == E_NOTIMPL || hr0 == E_NOTIMPL || hr1 == E_NOTIMPL) {
      record_check(T, "SKIP", "TIMESTAMP query returned E_NOTIMPL");
    } else {
      CHECK(T, SUCCEEDED(hrD) && SUCCEEDED(hr0) && SUCCEEDED(hr1), return);
      c.ctx->Begin(qDisjoint);
      c.ctx->End(qT0);
      /* Submit a tiny render so GPU timestamps span real work */
      D3D11_TEXTURE2D_DESC td = {16, 16, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                 D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
      Com<ID3D11Texture2D> rt;
      Com<ID3D11RenderTargetView> rtv;
      if (SUCCEEDED(c.device->CreateTexture2D(&td, nullptr, &rt)) &&
          SUCCEEDED(c.device->CreateRenderTargetView(rt, nullptr, &rtv))) {
        float clr[4] = {0.2f, 0.4f, 0.6f, 1.0f};
        c.ctx->ClearRenderTargetView(rtv, clr);
      }
      c.ctx->End(qT1);
      c.ctx->End(qDisjoint);
      c.ctx->Flush();

      D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {};
      UINT64 t0 = 0, t1 = 0;
      HRESULT hrGD = S_FALSE, hrG0 = S_FALSE, hrG1 = S_FALSE;
      for (int i = 0; i < 2000 && (hrGD == S_FALSE || hrG0 == S_FALSE || hrG1 == S_FALSE); ++i) {
        if (hrGD == S_FALSE) hrGD = c.ctx->GetData(qDisjoint, &dj, sizeof(dj), 0);
        if (hrG0 == S_FALSE) hrG0 = c.ctx->GetData(qT0, &t0, sizeof(t0), 0);
        if (hrG1 == S_FALSE) hrG1 = c.ctx->GetData(qT1, &t1, sizeof(t1), 0);
        if (hrGD == S_FALSE || hrG0 == S_FALSE || hrG1 == S_FALSE) usleep(1000);
      }
      emit("[INFO] timestamp: freq=%llu disjoint=%d t0=%llu t1=%llu",
           (unsigned long long)dj.Frequency, (int)dj.Disjoint,
           (unsigned long long)t0, (unsigned long long)t1);
      CHECK(T, hrGD == S_OK && dj.Frequency > 0);
      CHECK(T, hrG0 == S_OK && hrG1 == S_OK && t1 >= t0);
    }
  }

  /* 2. D3D11_QUERY_SO_STATISTICS (accept E_NOTIMPL as documented capability skip) */
  {
    const char *T = "query_so_statistics";
    D3D11_QUERY_DESC qd = {D3D11_QUERY_SO_STATISTICS, 0};
    Com<ID3D11Query> qSO;
    HRESULT hrQ = c.device->CreateQuery(&qd, &qSO);
    if (hrQ == E_NOTIMPL) {
      record_check(T, "SKIP", "D3D11_QUERY_SO_STATISTICS returned E_NOTIMPL (documented backend limitation)");
    } else {
      CHECK(T, SUCCEEDED(hrQ) && qSO != nullptr, return);
      c.ctx->Begin(qSO);
      c.ctx->End(qSO);
      c.ctx->Flush();
      D3D11_QUERY_DATA_SO_STATISTICS st = {};
      HRESULT hrG = S_FALSE;
      for (int i = 0; i < 2000 && hrG == S_FALSE; ++i) {
        hrG = c.ctx->GetData(qSO, &st, sizeof(st), 0);
        if (hrG == S_FALSE) usleep(1000);
      }
      emit("[INFO] so_statistics: hr=0x%08x written=%llu needed=%llu",
           (unsigned)hrG, (unsigned long long)st.NumPrimitivesWritten,
           (unsigned long long)st.PrimitivesStorageNeeded);
      CHECK(T, hrG == S_OK);
    }
  }
}

static void
test_shared_linear_export(Ctx &c) {
  const char *T = "shared_linear_export";
  const UINT W = 32, H = 32;

  /* 1. DXN_MISC_LINEAR_EXPORT alone (without MISC_SHARED) */
  {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = DXN_MISC_LINEAR_EXPORT;
    Com<ID3D11Texture2D> tex;
    CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &tex));
  }

  /* 2. D3D11_RESOURCE_MISC_SHARED | DXN_MISC_LINEAR_EXPORT -> cross-device OpenSharedResource readback */
  {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | DXN_MISC_LINEAR_EXPORT;
    Com<ID3D11Texture2D> tex;
    CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &tex));

    Com<ID3D11RenderTargetView> rtv;
    CHECK_HR(T, c.device->CreateRenderTargetView(tex, nullptr, &rtv));
    /* Clear RGBA (1.0, 0.5, 0.0, 1.0) -> BGRA bytes (0, 128, 255, 255) */
    float clr[4] = {1.0f, 0.5f, 0.0f, 1.0f};
    c.ctx->ClearRenderTargetView(rtv, clr);
    c.ctx->Flush();

    /* Wait for producer clear to complete via readback */
    auto prod = readback_tex2d(c, tex, 0, 4);
    CHECK(T, prod.size() == W * H * 4 && px_eq(prod, W, 4, 4, 0, 128, 255, 255, 1),
          log_px(prod, W, 4, 4, "prod"));

    Com<IDXGIResource> dxgiRes;
    CHECK_HR(T, tex->QueryInterface(__uuidof(IDXGIResource), (void **)&dxgiRes));
    HANDLE hShared = nullptr;
    CHECK_HR(T, dxgiRes->GetSharedHandle(&hShared));
    CHECK(T, dxn_shared_check(hShared, DXN_SHARED_TEXTURE_MAGIC, sizeof(dxn_shared_texture)) != 0, return);

    const dxn_shared_texture *pod = (const dxn_shared_texture *)hShared;
    emit("[INFO] shared_linear_export: fd=%d pitch=%llu size=%llu meta.misc=0x%08x",
         pod->fd, (unsigned long long)pod->planes[0].pitch,
         (unsigned long long)pod->size, pod->meta.misc_flags);
    CHECK(T, pod->fd >= 0 && pod->plane_count == 1 && pod->planes[0].pitch >= W * 4);

    /* Open on a second independent device */
    Ctx c2;
    CHECK(T, create_device(c2), return);
    Com<ID3D11Texture2D> imported;
    CHECK_HR(T, c2.device->OpenSharedResource(hShared, __uuidof(ID3D11Texture2D), (void **)&imported));
    auto cons = readback_tex2d(c2, imported, 0, 4);
    CHECK(T, cons.size() == W * H * 4 && px_eq(cons, W, 4, 4, 0, 128, 255, 255, 1),
          log_px(cons, W, 4, 4, "cons"));
  }
}

static void
test_triton9_sm4_shader(Ctx &c) {
  const char *T = "triton9_sm4_shader";
  const UINT W = 64, H = 64;

  struct Tr9Vert {
    float pos[4];
    float diff[4];
    float tc0[4];
  };
  const Tr9Vert verts[6] = {
      {{-1.f, -1.f, 0.f, 1.f}, {1.f, 0.5f, 1.f, 1.f}, {0.f, 1.f, 0.f, 0.f}},
      {{-1.f,  1.f, 0.f, 1.f}, {1.f, 0.5f, 1.f, 1.f}, {0.f, 0.f, 0.f, 0.f}},
      {{ 1.f,  1.f, 0.f, 1.f}, {1.f, 0.5f, 1.f, 1.f}, {1.f, 0.f, 0.f, 0.f}},
      {{-1.f, -1.f, 0.f, 1.f}, {1.f, 0.5f, 1.f, 1.f}, {0.f, 1.f, 0.f, 0.f}},
      {{ 1.f,  1.f, 0.f, 1.f}, {1.f, 0.5f, 1.f, 1.f}, {1.f, 0.f, 0.f, 0.f}},
      {{ 1.f, -1.f, 0.f, 1.f}, {1.f, 0.5f, 1.f, 1.f}, {1.f, 1.f, 0.f, 0.f}},
  };
  const D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
  };

  Com<ID3D11VertexShader> vs;
  Com<ID3D11PixelShader> ps;
  Com<ID3D11InputLayout> il;
  CHECK_HR(T, c.device->CreateVertexShader(dxbc_triton9_ff_vs, sizeof(dxbc_triton9_ff_vs), nullptr, &vs));
  CHECK_HR(T, c.device->CreatePixelShader(dxbc_triton9_ff_ps, sizeof(dxbc_triton9_ff_ps), nullptr, &ps));
  CHECK_HR(T, c.device->CreateInputLayout(layoutDesc, 3, dxbc_triton9_ff_vs, sizeof(dxbc_triton9_ff_vs), &il));

  /* cb0[105]: identity WVP in [0..3], zero half-pixel offset in [12] */
  std::vector<float> cb0Data(105 * 4, 0.f);
  cb0Data[0] = 1.f; cb0Data[5] = 1.f; cb0Data[10] = 1.f; cb0Data[15] = 1.f;
  D3D11_BUFFER_DESC cb0d = {105 * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
  D3D11_SUBRESOURCE_DATA cb0Init = {cb0Data.data(), 0, 0};
  Com<ID3D11Buffer> cb0;
  CHECK_HR(T, c.device->CreateBuffer(&cb0d, &cb0Init, &cb0));

  /* cb2[11]: p[0] = (0.5, 1.0, 0.5, 1.0) */
  std::vector<float> cb2Data(11 * 4, 0.f);
  cb2Data[0] = 0.5f; cb2Data[1] = 1.0f; cb2Data[2] = 0.5f; cb2Data[3] = 1.0f;
  D3D11_BUFFER_DESC cb2d = {11 * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
  D3D11_SUBRESOURCE_DATA cb2Init = {cb2Data.data(), 0, 0};
  Com<ID3D11Buffer> cb2;
  CHECK_HR(T, c.device->CreateBuffer(&cb2d, &cb2Init, &cb2));

  /* 2x2 RGBA8 texture: TL=red, TR=green, BL=blue, BR=white */
  const uint8_t texels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
  D3D11_TEXTURE2D_DESC ttd = {2, 2, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                              D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
  D3D11_SUBRESOURCE_DATA tInit = {texels, 8, 0};
  Com<ID3D11Texture2D> tex;
  Com<ID3D11ShaderResourceView> srv;
  CHECK_HR(T, c.device->CreateTexture2D(&ttd, &tInit, &tex));
  CHECK_HR(T, c.device->CreateShaderResourceView(tex, nullptr, &srv));

  D3D11_SAMPLER_DESC sd = {};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  Com<ID3D11SamplerState> samp;
  CHECK_HR(T, c.device->CreateSamplerState(&sd, &samp));

  D3D11_BUFFER_DESC vbd = {sizeof(verts), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
  D3D11_SUBRESOURCE_DATA vbInit = {verts, 0, 0};
  Com<ID3D11Buffer> vb;
  CHECK_HR(T, c.device->CreateBuffer(&vbd, &vbInit, &vb));

  D3D11_TEXTURE2D_DESC rtd = {W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                              D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
  Com<ID3D11Texture2D> rt;
  Com<ID3D11RenderTargetView> rtv;
  CHECK_HR(T, c.device->CreateTexture2D(&rtd, nullptr, &rt));
  CHECK_HR(T, c.device->CreateRenderTargetView(rt, nullptr, &rtv));

  float clear[4] = {0, 0, 0, 1};
  c.ctx->ClearRenderTargetView(rtv, clear);
  c.ctx->OMSetRenderTargets(1, &rtv, nullptr);
  D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
  c.ctx->RSSetViewports(1, &vp);
  UINT stride = sizeof(Tr9Vert), off = 0;
  c.ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
  c.ctx->IASetInputLayout(il);
  c.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  c.ctx->VSSetShader(vs, nullptr, 0);
  c.ctx->VSSetConstantBuffers(0, 1, &cb0);
  c.ctx->PSSetShader(ps, nullptr, 0);
  c.ctx->PSSetConstantBuffers(2, 1, &cb2);
  c.ctx->PSSetShaderResources(0, 1, &srv);
  c.ctx->PSSetSamplers(0, 1, &samp);
  c.ctx->Draw(6, 0);
  auto img = readback_tex2d(c, rt, 0, 4);
  c.ctx->ClearState();

  /* Expected: tex * diffuse(1, 0.5, 1, 1) * cb2[0](0.5, 1, 0.5, 1)
   *   TL: (1,0,0) -> (0.5, 0, 0) = (128, 0, 0, 255)
   *   TR: (0,1,0) -> (0, 0.5, 0) = (0, 128, 0, 255)
   *   BL: (0,0,1) -> (0, 0, 0.5) = (0, 0, 128, 255)
   *   BR: (1,1,1) -> (0.5, 0.5, 0.5) = (128, 128, 128, 255) */
  CHECK(T, img.size() == W * H * 4, return);
  CHECK(T, px_eq(img, W, 16, 16, 128, 0, 0, 255, 1), log_px(img, W, 16, 16, "tl"));
  CHECK(T, px_eq(img, W, 48, 16, 0, 128, 0, 255, 1), log_px(img, W, 48, 16, "tr"));
  CHECK(T, px_eq(img, W, 16, 48, 0, 0, 128, 255, 1), log_px(img, W, 16, 48, "bl"));
  CHECK(T, px_eq(img, W, 48, 48, 128, 128, 128, 255, 1), log_px(img, W, 48, 48, "br"));
  record_crc(T, "rt", crc32_of(img.data(), img.size()));
}

static int g_stress_iters = 50;

static void
test_teardown_stress(Ctx &) {
  const char *T = "teardown_stress";
  int ok_iters = 0;
  for (int iter = 0; iter < g_stress_iters; ++iter) {
    Ctx local;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = g_api.D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
        &local.device, &local.fl, &local.ctx);
    if (FAILED(hr) || !local.device || !local.ctx)
      break;

    D3D11_TEXTURE2D_DESC td = {32, 32, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                               D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    Com<ID3D11Texture2D> rt;
    Com<ID3D11RenderTargetView> rtv;
    if (FAILED(local.device->CreateTexture2D(&td, nullptr, &rt)) ||
        FAILED(local.device->CreateRenderTargetView(rt, nullptr, &rtv)))
      break;

    D3D11_BUFFER_DESC bd = {sizeof(kQuadLeft), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {kQuadLeft, 0, 0};
    Com<ID3D11Buffer> vb;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps;
    Com<ID3D11InputLayout> il;
    if (FAILED(local.device->CreateBuffer(&bd, &init, &vb)) ||
        FAILED(local.device->CreateVertexShader(dxbc_vs_pass, sizeof(dxbc_vs_pass), nullptr, &vs)) ||
        FAILED(local.device->CreatePixelShader(dxbc_ps_color, sizeof(dxbc_ps_color), nullptr, &ps)) ||
        FAILED(local.device->CreateInputLayout(kLayout, 3, dxbc_vs_pass, sizeof(dxbc_vs_pass), &il)))
      break;

    float clr[4] = {(float)(iter & 7) / 7.f, 0.2f, 0.4f, 1.f};
    local.ctx->ClearRenderTargetView(rtv, clr);
    local.ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = {0, 0, 32.f, 32.f, 0.f, 1.f};
    local.ctx->RSSetViewports(1, &vp);
    UINT stride = sizeof(Vertex), off = 0;
    local.ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
    local.ctx->IASetInputLayout(il);
    local.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    local.ctx->VSSetShader(vs, nullptr, 0);
    local.ctx->PSSetShader(ps, nullptr, 0);
    local.ctx->Draw(6, 0);
    local.ctx->Flush();
    /* Deliberately skip readback on odd iterations to stress async teardown WaitUntilGPUIdle */
    if ((iter % 10) == 0) {
      auto rb = readback_tex2d(local, rt, 0, 4);
      if (rb.size() != 32 * 32 * 4)
        break;
    }
    ok_iters++;
  }
  emit("[INFO] teardown_stress: completed %d / %d iterations", ok_iters, g_stress_iters);
  CHECK(T, ok_iters == g_stress_iters);
}

static void
test_null_ib_draw_guards(Ctx &c) {
  const char *T = "null_ib_draw_guards";
  const UINT W = 32, H = 32;

  D3D11_TEXTURE2D_DESC td = {};
  td.Width = W;
  td.Height = H;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc = {1, 0};
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET;
  Com<ID3D11Texture2D> rt;
  CHECK_HR(T, c.device->CreateTexture2D(&td, nullptr, &rt));
  Com<ID3D11RenderTargetView> rtv;
  CHECK_HR(T, c.device->CreateRenderTargetView(rt, nullptr, &rtv));

  Com<ID3D11VertexShader> vs;
  Com<ID3D11PixelShader> ps;
  Com<ID3D11InputLayout> il;
  CHECK_HR(T, c.device->CreateVertexShader(dxbc_vs_pass, sizeof(dxbc_vs_pass), nullptr, &vs));
  CHECK_HR(T, c.device->CreatePixelShader(dxbc_ps_color, sizeof(dxbc_ps_color), nullptr, &ps));
  CHECK_HR(T, c.device->CreateInputLayout(kLayout, 3, dxbc_vs_pass, sizeof(dxbc_vs_pass), &il));

  D3D11_BUFFER_DESC vbd = {};
  vbd.ByteWidth = sizeof(kQuadLeft);
  vbd.Usage = D3D11_USAGE_DEFAULT;
  vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA vinit = {kQuadLeft, 0, 0};
  Com<ID3D11Buffer> vb;
  CHECK_HR(T, c.device->CreateBuffer(&vbd, &vinit, &vb));

  const uint16_t indices[6] = {0, 1, 2, 3, 4, 5};
  D3D11_BUFFER_DESC ibd = {};
  ibd.ByteWidth = sizeof(indices);
  ibd.Usage = D3D11_USAGE_DEFAULT;
  ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
  D3D11_SUBRESOURCE_DATA iinit = {indices, 0, 0};
  Com<ID3D11Buffer> ib;
  CHECK_HR(T, c.device->CreateBuffer(&ibd, &iinit, &ib));

  const UINT indirect_args[5] = {6, 1, 0, 0, 0};
  D3D11_BUFFER_DESC abd = {};
  abd.ByteWidth = sizeof(indirect_args);
  abd.Usage = D3D11_USAGE_DEFAULT;
  abd.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
  D3D11_SUBRESOURCE_DATA ainit = {indirect_args, 0, 0};
  Com<ID3D11Buffer> ab;
  CHECK_HR(T, c.device->CreateBuffer(&abd, &ainit, &ab));

  auto bind_state = [&](ID3D11DeviceContext *ctx) {
    UINT stride = sizeof(Vertex), off = 0;
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0.f, 1.f};
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(il);
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs, nullptr, 0);
    ctx->PSSetShader(ps, nullptr, 0);
  };

  /* 1. Immediate context: explicit NULL IB -> DrawIndexed / Instanced / Indirect must be safe no-ops */
  const float black[4] = {0.f, 0.f, 0.f, 1.f};
  c.ctx->ClearState();
  c.ctx->ClearRenderTargetView(rtv, black);
  bind_state(c.ctx);
  c.ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
  c.ctx->DrawIndexed(6, 0, 0);
  c.ctx->DrawIndexedInstanced(6, 1, 0, 0, 0);
  c.ctx->DrawIndexedInstancedIndirect(ab, 0);
  auto img_null = readback_tex2d(c, rt, 0, 4);
  CHECK(T, img_null.size() == W * H * 4 && px_eq(img_null, W, 4, 16, 0, 0, 0, 255, 0));

  /* 2. Valid IB still draws normally through the IASetIndexBuffer/DrawIndexed hooks */
  c.ctx->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, 0);
  c.ctx->DrawIndexed(6, 0, 0);
  auto img_valid = readback_tex2d(c, rt, 0, 4);
  CHECK(T, img_valid.size() == W * H * 4 && px_eq(img_valid, W, 4, 16, 255, 128, 64, 255, 1));

  /* 3. ClearState clears IB; subsequent DrawIndexed must no-op cleanly */
  c.ctx->ClearState();
  c.ctx->ClearRenderTargetView(rtv, black);
  bind_state(c.ctx);
  c.ctx->DrawIndexed(6, 0, 0);
  auto img_after_clear = readback_tex2d(c, rt, 0, 4);
  CHECK(T, img_after_clear.size() == W * H * 4 && px_eq(img_after_clear, W, 4, 16, 0, 0, 0, 255, 0));

  /* 4. Deferred context with NULL IB must record/execute without SIGSEGV */
  Com<ID3D11DeviceContext> def;
  CHECK_HR(T, c.device->CreateDeferredContext(0, &def));
  if (def) {
    c.ctx->ClearRenderTargetView(rtv, black);
    bind_state(def);
    def->DrawIndexed(6, 0, 0);
    Com<ID3D11CommandList> cl;
    CHECK_HR(T, def->FinishCommandList(FALSE, &cl));
    if (cl)
      c.ctx->ExecuteCommandList(cl, FALSE);
    auto img_def = readback_tex2d(c, rt, 0, 4);
    CHECK(T, img_def.size() == W * H * 4 && px_eq(img_def, W, 4, 16, 0, 0, 0, 255, 0));
  }
  c.ctx->ClearState();
}

static void
test_buffer_rtv_and_null_view_guards(Ctx &c) {
  const char *T = "buffer_rtv_and_null_view_guards";
  const bool is_d3dmetal = (g_api.backend_name == "d3dmetal");

  /* 1. CreateRenderTargetView on ID3D11Buffer (Wine d3d10core test_create_rendertarget_view) */
  D3D11_BUFFER_DESC rbd = {};
  rbd.ByteWidth = 256;
  rbd.Usage = D3D11_USAGE_DEFAULT;
  rbd.BindFlags = D3D11_BIND_RENDER_TARGET;
  Com<ID3D11Buffer> rtBuf;
  CHECK_HR(T, c.device->CreateBuffer(&rbd, nullptr, &rtBuf));

  D3D11_RENDER_TARGET_VIEW_DESC rd = {};
  rd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
  rd.ViewDimension = D3D11_RTV_DIMENSION_BUFFER;
  rd.Buffer.FirstElement = 0;
  rd.Buffer.NumElements = 16;
  Com<ID3D11RenderTargetView> rtv;
  HRESULT hr = c.device->CreateRenderTargetView(rtBuf, &rd, &rtv);
  if (is_d3dmetal)
    CHECK(T, hr == E_INVALIDARG);
  else
    CHECK(T, SUCCEEDED(hr) || hr == E_INVALIDARG || hr == E_NOTIMPL);

  /* Also verify ID3D11Device3::CreateRenderTargetView1 on buffer never crashes */
  Com<ID3D11Device3> dev3;
  if (SUCCEEDED(c.device->QueryInterface(__uuidof(ID3D11Device3), (void **)&dev3)) && dev3) {
    D3D11_RENDER_TARGET_VIEW_DESC1 rd1 = {};
    rd1.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    rd1.ViewDimension = D3D11_RTV_DIMENSION_BUFFER;
    rd1.Buffer.FirstElement = 0;
    rd1.Buffer.NumElements = 16;
    Com<ID3D11RenderTargetView1> rtv1;
    HRESULT hr1 = dev3->CreateRenderTargetView1(rtBuf, &rd1, &rtv1);
    if (is_d3dmetal)
      CHECK(T, hr1 == E_INVALIDARG);
    else
      CHECK(T, SUCCEEDED(hr1) || hr1 == E_INVALIDARG || hr1 == E_NOTIMPL);
  }

  /* 2. CreateDepthStencilView on ID3D11Buffer must fail cleanly with E_INVALIDARG */
  D3D11_BUFFER_DESC sbd = {};
  sbd.ByteWidth = 256;
  sbd.Usage = D3D11_USAGE_DEFAULT;
  sbd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  Com<ID3D11Buffer> srBuf;
  CHECK_HR(T, c.device->CreateBuffer(&sbd, nullptr, &srBuf));

  D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
  dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
  Com<ID3D11DepthStencilView> dsv;
  CHECK(T, FAILED(c.device->CreateDepthStencilView(srBuf, &dd, &dsv)));

  /* 3. NULL resource view creates must return E_INVALIDARG without SIGSEGV */
  Com<ID3D11RenderTargetView> nullRtv;
  Com<ID3D11DepthStencilView> nullDsv;
  Com<ID3D11ShaderResourceView> nullSrv;
  Com<ID3D11UnorderedAccessView> nullUav;
  CHECK(T, FAILED(c.device->CreateRenderTargetView(nullptr, nullptr, &nullRtv)));
  CHECK(T, FAILED(c.device->CreateDepthStencilView(nullptr, nullptr, &nullDsv)));
  CHECK(T, FAILED(c.device->CreateShaderResourceView(nullptr, nullptr, &nullSrv)));
  CHECK(T, FAILED(c.device->CreateUnorderedAccessView(nullptr, nullptr, &nullUav)));
}

static void
test_cross_dim_copy_subresource(Ctx &c) {
  const char *T = "cross_dim_copy_subresource";

  /* 1. Texture2D (8x8) -> Texture3D (8x8x4, slice z=1) cross-dimension CopySubresourceRegion (DXMT v0.81 e40c9d7) */
  {
    const UINT W = 8, H = 8, D = 4;
    std::vector<uint8_t> srcData(W * H * 4);
    for (UINT y = 0; y < H; ++y)
      for (UINT x = 0; x < W; ++x) {
        size_t o = (y * W + x) * 4;
        srcData[o + 0] = (uint8_t)(x * 31 + 5);
        srcData[o + 1] = (uint8_t)(y * 29 + 11);
        srcData[o + 2] = (uint8_t)((x ^ y) * 17 + 3);
        srcData[o + 3] = 255;
      }

    D3D11_TEXTURE2D_DESC t2d = {};
    t2d.Width = W; t2d.Height = H; t2d.MipLevels = 1; t2d.ArraySize = 1;
    t2d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; t2d.SampleDesc = {1, 0};
    t2d.Usage = D3D11_USAGE_DEFAULT; t2d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init2 = {srcData.data(), W * 4, 0};
    Com<ID3D11Texture2D> src2d;
    CHECK_HR(T, c.device->CreateTexture2D(&t2d, &init2, &src2d));

    std::vector<uint8_t> zeros3d(W * H * D * 4, 0);
    D3D11_TEXTURE3D_DESC t3d = {};
    t3d.Width = W; t3d.Height = H; t3d.Depth = D; t3d.MipLevels = 1;
    t3d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t3d.Usage = D3D11_USAGE_DEFAULT; t3d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init3 = {zeros3d.data(), W * 4, W * H * 4};
    Com<ID3D11Texture3D> dst3d;
    CHECK_HR(T, c.device->CreateTexture3D(&t3d, &init3, &dst3d));

    c.ctx->CopySubresourceRegion(dst3d, 0, 0, 0, 1, src2d, 0, nullptr);

    t3d.Usage = D3D11_USAGE_STAGING;
    t3d.BindFlags = 0;
    t3d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Com<ID3D11Texture3D> st3d;
    CHECK_HR(T, c.device->CreateTexture3D(&t3d, nullptr, &st3d));
    c.ctx->CopyResource(st3d, dst3d);

    D3D11_MAPPED_SUBRESOURCE m = {};
    CHECK_HR(T, c.ctx->Map(st3d, 0, D3D11_MAP_READ, 0, &m));
    bool ok = true;
    const uint8_t *base = (const uint8_t *)m.pData;
    for (UINT y = 0; y < H && ok; ++y) {
      /* Slice z=0 must remain zero, slice z=1 must match srcData, slice z=2 must remain zero */
      if (memcmp(base + 0 * m.DepthPitch + y * m.RowPitch, zeros3d.data(), W * 4) != 0) ok = false;
      if (memcmp(base + 1 * m.DepthPitch + y * m.RowPitch, srcData.data() + y * W * 4, W * 4) != 0) ok = false;
      if (memcmp(base + 2 * m.DepthPitch + y * m.RowPitch, zeros3d.data(), W * 4) != 0) ok = false;
    }
    c.ctx->Unmap(st3d, 0);
    CHECK(T, ok);
  }

  /* 2. Texture1D (16) -> Texture2D (16x4, row y=2) cross-dimension CopySubresourceRegion */
  {
    const UINT W = 16, H = 4;
    std::vector<uint8_t> rowData(W * 4);
    for (UINT x = 0; x < W; ++x) {
      rowData[x * 4 + 0] = (uint8_t)(x * 13 + 7);
      rowData[x * 4 + 1] = (uint8_t)(250 - x * 11);
      rowData[x * 4 + 2] = (uint8_t)(x * 7 + 64);
      rowData[x * 4 + 3] = 255;
    }

    D3D11_TEXTURE1D_DESC t1d = {};
    t1d.Width = W; t1d.MipLevels = 1; t1d.ArraySize = 1;
    t1d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t1d.Usage = D3D11_USAGE_DEFAULT; t1d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init1 = {rowData.data(), W * 4, 0};
    Com<ID3D11Texture1D> src1d;
    CHECK_HR(T, c.device->CreateTexture1D(&t1d, &init1, &src1d));

    std::vector<uint8_t> zeros2d(W * H * 4, 0);
    D3D11_TEXTURE2D_DESC t2d = {};
    t2d.Width = W; t2d.Height = H; t2d.MipLevels = 1; t2d.ArraySize = 1;
    t2d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; t2d.SampleDesc = {1, 0};
    t2d.Usage = D3D11_USAGE_DEFAULT; t2d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init2 = {zeros2d.data(), W * 4, 0};
    Com<ID3D11Texture2D> dst2d;
    CHECK_HR(T, c.device->CreateTexture2D(&t2d, &init2, &dst2d));

    c.ctx->CopySubresourceRegion(dst2d, 0, 0, 2, 0, src1d, 0, nullptr);
    auto rb = readback_tex2d(c, dst2d, 0, 4);
    CHECK(T, rb.size() == W * H * 4 &&
             memcmp(rb.data() + 0 * W * 4, zeros2d.data(), W * 4) == 0 &&
             memcmp(rb.data() + 2 * W * 4, rowData.data(), W * 4) == 0 &&
             memcmp(rb.data() + 3 * W * 4, zeros2d.data(), W * 4) == 0);
  }
}

/* ============================ Loader, JSON, CLI ============================ */

static bool
file_exists(const std::string &path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0;
}

static std::string
resolve_default_lib(const std::string &backend) {
  const char *fname = (backend == "d3dmetal") ? "libd3dmetal-native.dylib" : "libdxmt-native.dylib";

  /* 1. Relative to executable: Source/Build/Win7-Tests/host/npt_backend_test -> ../../../GPU-arm64/lib/ */
  char exe[4096];
  uint32_t sz = sizeof(exe);
  if (_NSGetExecutablePath(exe, &sz) == 0) {
    char real_exe[PATH_MAX];
    if (realpath(exe, real_exe)) {
      std::string dir(real_exe);
      size_t slash = dir.find_last_of('/');
      if (slash != std::string::npos) {
        dir = dir.substr(0, slash);
        std::string cand = dir + "/../../GPU-arm64/lib/" + fname;
        char real_cand[PATH_MAX];
        if (realpath(cand.c_str(), real_cand) && file_exists(real_cand))
          return real_cand;
      }
    }
  }
  /* 2. Relative to CWD */
  std::string cwd_cand = std::string("Source/Build/GPU-arm64/lib/") + fname;
  if (file_exists(cwd_cand)) {
    char real_cand[PATH_MAX];
    if (realpath(cwd_cand.c_str(), real_cand))
      return real_cand;
    return cwd_cand;
  }
  /* 3. Env override */
  if (const char *env = getenv("NPT_D3D11_LIBRARY_PATH"); env && *env)
    return env;
  return fname;
}

static bool
load_backend(const std::string &backend, const std::string &lib_override, const std::string &fw_path) {
  /* Prevent DXMT from dropping _dxmt.log in caller's CWD unless explicitly requested. */
  setenv("DXMT_LOG_PATH", "none", 0);
  if (!fw_path.empty())
    setenv("D3DMETAL_FRAMEWORK_PATH", fw_path.c_str(), 1);

  g_api.backend_name = backend;
  g_api.lib_path = lib_override.empty() ? resolve_default_lib(backend) : lib_override;
  g_api.dl = dlopen(g_api.lib_path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!g_api.dl) {
    fprintf(stderr, "ERROR: dlopen('%s') failed: %s\n", g_api.lib_path.c_str(), dlerror());
    return false;
  }

  /* Auto-detect embedder prefix */
  const char *prefixes[] = {"dxmt_", "dmn_"};
  for (const char *p : prefixes) {
    std::string sym = std::string(p) + DXN_SYM_NATIVE_ABI_VERSION;
    auto fn = (PFN_dxn_native_abi_version)dlsym(g_api.dl, sym.c_str());
    if (fn) {
      g_api.prefix = p;
      g_api.native_abi_version = fn;
      g_api.abi_version = fn();
      break;
    }
  }
  if (g_api.prefix.empty()) {
    fprintf(stderr, "ERROR: '%s' exports neither dxmt_native_abi_version nor dmn_native_abi_version\n",
            g_api.lib_path.c_str());
    return false;
  }
  if (g_api.backend_name.empty())
    g_api.backend_name = (g_api.prefix == "dmn_") ? "d3dmetal" : "dxmt";

  g_api.D3D11CreateDevice = (PFN_D3D11CreateDevice)dlsym(g_api.dl, "D3D11CreateDevice");
  g_api.CreateDXGIFactory1 = (PFN_CreateDXGIFactory1)dlsym(g_api.dl, "CreateDXGIFactory1");
  g_api.has_d3d12 = dlsym(g_api.dl, "D3D12CreateDevice") != nullptr;

  auto sym = [&](const char *suffix) -> void * {
    return dlsym(g_api.dl, (g_api.prefix + suffix).c_str());
  };
  g_api.event_create = (PFN_dxn_event_create)sym(DXN_SYM_EVENT_CREATE);
  g_api.event_close = (PFN_dxn_event_close)sym(DXN_SYM_EVENT_CLOSE);
  g_api.event_dup_fd = (PFN_dxn_event_dup_fd)sym(DXN_SYM_EVENT_DUP_FD);
  g_api.event_wait = (PFN_dxn_event_wait)sym("event_wait");
  g_api.shared_handle_close = (PFN_dxn_shared_handle_close)sym(DXN_SYM_SHARED_HANDLE_CLOSE);
  g_api.buffer_bind_external_fd = (PFN_dxn_d3d11_buffer_bind_external_fd)sym(DXN_SYM_D3D11_BUFFER_BIND_EXTERNAL_FD);
  g_api.buffer_external_cookie = (PFN_dxn_d3d11_buffer_external_cookie)sym(DXN_SYM_D3D11_BUFFER_EXTERNAL_COOKIE);

  if (!g_api.D3D11CreateDevice || !g_api.CreateDXGIFactory1) {
    fprintf(stderr, "ERROR: '%s' missing D3D11CreateDevice or CreateDXGIFactory1\n", g_api.lib_path.c_str());
    return false;
  }
  return true;
}

static std::string
json_escape(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char ch : s) {
    switch (ch) {
    case '"':  out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n";  break;
    case '\r': out += "\\r";  break;
    case '\t': out += "\\t";  break;
    default:
      if (ch < 0x20) {
        char buf[8];
        snprintf(buf, sizeof(buf), "\\u%04x", ch);
        out += buf;
      } else {
        out.push_back((char)ch);
      }
      break;
    }
  }
  return out;
}

static void
write_json(const std::string &path, D3D_FEATURE_LEVEL fl, double elapsed_ms) {
  FILE *f = fopen(path.c_str(), "w");
  if (!f) {
    fprintf(stderr, "ERROR: failed to open json output '%s'\n", path.c_str());
    return;
  }
  const char *mtl_dbg = getenv("MTL_DEBUG_LAYER");
  bool mtl_debug_on = mtl_dbg && strcmp(mtl_dbg, "0") != 0 && *mtl_dbg != '\0';
  const char *bc_emu = getenv("DXMT_FORCE_BC_EMULATION");
  bool bc_emu_on = bc_emu && strcmp(bc_emu, "0") != 0 && *bc_emu != '\0';

  fprintf(f, "{\n");
  fprintf(f, "  \"backend\": \"%s\",\n", json_escape(g_api.backend_name).c_str());
  fprintf(f, "  \"library\": \"%s\",\n", json_escape(g_api.lib_path).c_str());
  fprintf(f, "  \"embedder_prefix\": \"%s\",\n", json_escape(g_api.prefix).c_str());
  fprintf(f, "  \"abi_version\": %u,\n", g_api.abi_version);
  fprintf(f, "  \"feature_level\": \"0x%x\",\n", (unsigned)fl);
  fprintf(f, "  \"mtl_debug_layer\": %s,\n", mtl_debug_on ? "true" : "false");
  fprintf(f, "  \"force_bc_emulation\": %s,\n", bc_emu_on ? "true" : "false");
  fprintf(f, "  \"stress_iters\": %d,\n", g_stress_iters);
  fprintf(f, "  \"elapsed_ms\": %.2f,\n", elapsed_ms);
  fprintf(f, "  \"summary\": {\n");
  fprintf(f, "    \"passed\": %d,\n", g_passes);
  fprintf(f, "    \"failed\": %d,\n", g_fails);
  fprintf(f, "    \"skipped\": %d\n", g_skips);
  fprintf(f, "  },\n");
  fprintf(f, "  \"crcs\": {\n");
  size_t ci = 0;
  for (const auto &kv : g_crcs) {
    fprintf(f, "    \"%s\": \"%s\"%s\n",
            json_escape(kv.first).c_str(), json_escape(kv.second).c_str(),
            (++ci < g_crcs.size()) ? "," : "");
  }
  fprintf(f, "  },\n");
  fprintf(f, "  \"results\": [\n");
  for (size_t i = 0; i < g_records.size(); ++i) {
    const auto &r = g_records[i];
    fprintf(f, "    {\"test\": \"%s\", \"status\": \"%s\", \"detail\": \"%s\"}%s\n",
            json_escape(r.test).c_str(), json_escape(r.status).c_str(),
            json_escape(r.detail).c_str(), (i + 1 < g_records.size()) ? "," : "");
  }
  fprintf(f, "  ]\n");
  fprintf(f, "}\n");
  fclose(f);
}

struct TestEntry {
  const char *name;
  void (*fn)(Ctx &);
};

static const TestEntry kTests[] = {
    {"embedder_abi", test_embedder_abi},
    {"device_info", test_device_info},
    {"format_support", test_format_support},
    {"buffer_roundtrip", test_buffer_roundtrip},
    {"dynamic_external", test_dynamic_external},
    {"texture_roundtrip", test_texture_roundtrip},
    {"staging_update", test_staging_update},
    {"draw_basic", test_draw_basic},
    {"compat_shapes", test_compat_shapes},
    {"draw_deferred", test_draw_deferred},
    {"draw_last_vertex_slot", test_draw_last_vertex_slot},
    {"draw_cbuffer", test_draw_cbuffer},
    {"draw_textured", test_draw_textured},
    {"draw_instanced", test_draw_instanced},
    {"depth", test_depth},
    {"blend_additive", test_blend_additive},
    {"msaa_resolve", test_msaa_resolve},
    {"compute", test_compute},
    {"query_event", test_query_event},
    {"fence_event", test_fence_event},
    {"srgb_write", test_srgb},
    {"bc1_texture", test_bc1_texture},
    {"rgb32_formats", test_rgb32_formats},
    {"stream_output", test_stream_output},
    {"queries_timestamp_so", test_queries_timestamp_so},
    {"shared_linear_export", test_shared_linear_export},
    {"triton9_sm4_shader", test_triton9_sm4_shader},
    {"null_ib_draw_guards", test_null_ib_draw_guards},
    {"buffer_rtv_and_null_view_guards", test_buffer_rtv_and_null_view_guards},
    {"cross_dim_copy_subresource", test_cross_dim_copy_subresource},
    {"teardown_stress", test_teardown_stress},
};

static void
usage(const char *prog) {
  fprintf(stderr,
          "Usage: %s [options]\n"
          "  --backend dxmt|d3dmetal          Select default backend library (default: dxmt)\n"
          "  --lib <path/to/lib.dylib>        Explicit backend dylib path (overrides --backend)\n"
          "  --d3dmetal-framework <path>      Sets D3DMETAL_FRAMEWORK_PATH before dlopen()\n"
          "  --json <path/to/out.json>        Write structured JSON results\n"
          "  --out <path/to/out.txt>          Mirror text log to file\n"
          "  --filter <substr>                Run only test groups matching substring\n"
          "  --stress-iters <N>               Iterations for teardown_stress (default: 50)\n"
          "  --allow-crash-probes             Run probes known to SIGSEGV on D3DMetal 4.0b4\n"
          "  --list                           List all test groups and exit\n"
          "  --help                           Show this help\n",
          prog);
}

int
main(int argc, char **argv) {
  std::string backend = "dxmt";
  std::string lib_path;
  std::string fw_path;
  std::string json_path;
  std::string out_path;
  std::string filter;
  bool list_only = false;

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--backend" && i + 1 < argc) {
      backend = argv[++i];
    } else if (a == "--lib" && i + 1 < argc) {
      lib_path = argv[++i];
      if (backend == "dxmt" && lib_path.find("d3dmetal") != std::string::npos)
        backend = "d3dmetal";
    } else if (a == "--d3dmetal-framework" && i + 1 < argc) {
      fw_path = argv[++i];
    } else if (a == "--json" && i + 1 < argc) {
      json_path = argv[++i];
    } else if (a == "--out" && i + 1 < argc) {
      out_path = argv[++i];
    } else if (a == "--filter" && i + 1 < argc) {
      filter = argv[++i];
    } else if (a == "--stress-iters" && i + 1 < argc) {
      g_stress_iters = atoi(argv[++i]);
      if (g_stress_iters < 1) g_stress_iters = 1;
    } else if (a == "--allow-crash-probes") {
      g_allow_crash_probes = true;
    } else if (a == "--list") {
      list_only = true;
    } else if (a == "--help" || a == "-h") {
      usage(argv[0]);
      return 0;
    } else {
      fprintf(stderr, "Unknown argument: %s\n", a.c_str());
      usage(argv[0]);
      return 2;
    }
  }

  if (list_only) {
    for (const auto &t : kTests)
      printf("%s\n", t.name);
    return 0;
  }

  g_out = stdout;
  if (!out_path.empty()) {
    FILE *f = fopen(out_path.c_str(), "w");
    if (f) g_out = f;
    else fprintf(stderr, "WARN: cannot open %s, using stdout\n", out_path.c_str());
  }

  auto t_start = std::chrono::steady_clock::now();

  if (!load_backend(backend, lib_path, fw_path)) {
    record_check("load_backend", "FAIL", "failed to dlopen backend library");
    emit("[SUMMARY] passed=%d failed=%d skipped=%d elapsed_ms=0.00", g_passes, g_fails, g_skips);
    if (!json_path.empty()) write_json(json_path, (D3D_FEATURE_LEVEL)0, 0.0);
    if (g_out != stdout) fclose(g_out);
    return 1;
  }

  emit("[INFO] npt_backend_test: backend=%s lib=%s prefix=%s abi=%u",
       g_api.backend_name.c_str(), g_api.lib_path.c_str(), g_api.prefix.c_str(), g_api.abi_version);

  Ctx c;
  if (!create_device(c)) {
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_start).count();
    emit("[SUMMARY] passed=%d failed=%d skipped=%d elapsed_ms=%.2f", g_passes, g_fails, g_skips, ms);
    if (!json_path.empty()) write_json(json_path, (D3D_FEATURE_LEVEL)0, ms);
    if (g_out != stdout) fclose(g_out);
    return 1;
  }
  record_check("device_create", "PASS", "D3D11CreateDevice");

  for (const auto &t : kTests) {
    if (!filter.empty() && strstr(t.name, filter.c_str()) == nullptr)
      continue;
    t.fn(c);
  }

  double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_start).count();
  emit("[SUMMARY] passed=%d failed=%d skipped=%d elapsed_ms=%.2f", g_passes, g_fails, g_skips, elapsed_ms);
  if (!json_path.empty())
    write_json(json_path, c.fl, elapsed_ms);
  if (g_out != stdout)
    fclose(g_out);

  return g_fails == 0 ? 0 : (g_fails > 255 ? 255 : g_fails);
}
