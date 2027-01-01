/* SPDX-License-Identifier: MIT
 * Reusable Neptune v2 D3D11 wire client over xpnpt.sys (\\.\XpNeptune0).
 * Strict C89 compatible, callable from both C and C++.
 */
#ifndef XPNPT_D3D11_H
#define XPNPT_D3D11_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NPT11_DXGI_R32G32B32A32_FLOAT 2UL
#define NPT11_DXGI_R32G32B32_FLOAT    6UL
#define NPT11_DXGI_R16G16B16A16_FLOAT 10UL
#define NPT11_DXGI_R16G16B16A16_UNORM 11UL
#define NPT11_DXGI_R16G16B16A16_SNORM 13UL
#define NPT11_DXGI_R16G16B16A16_SINT  14UL
#define NPT11_DXGI_R32G32_FLOAT       16UL
#define NPT11_DXGI_R8G8B8A8_UNORM     28UL
#define NPT11_DXGI_R8G8B8A8_UINT      30UL
#define NPT11_DXGI_R8G8B8A8_SNORM     31UL
#define NPT11_DXGI_R16G16_FLOAT       34UL
#define NPT11_DXGI_R16G16_UNORM       35UL
#define NPT11_DXGI_R16G16_SNORM       37UL
#define NPT11_DXGI_R16G16_SINT        38UL
#define NPT11_DXGI_R32_FLOAT          41UL
#define NPT11_DXGI_R32_UINT           42UL
#define NPT11_DXGI_D24_UNORM_S8_UINT  45UL
#define NPT11_DXGI_R8G8_UNORM         49UL
#define NPT11_DXGI_R8G8_SNORM         51UL
#define NPT11_DXGI_R16_FLOAT          54UL
#define NPT11_DXGI_R16_UNORM          56UL
#define NPT11_DXGI_R16_UINT           57UL
#define NPT11_DXGI_R8_UNORM           61UL
#define NPT11_DXGI_A8_UNORM           65UL
#define NPT11_DXGI_BC1_UNORM          71UL
#define NPT11_DXGI_BC2_UNORM          74UL
#define NPT11_DXGI_BC3_UNORM          77UL
#define NPT11_DXGI_B5G6R5_UNORM       85UL
#define NPT11_DXGI_B5G5R5A1_UNORM     86UL
#define NPT11_DXGI_B8G8R8A8_UNORM     87UL

#define NPT11_USAGE_DEFAULT           0UL
#define NPT11_USAGE_STAGING           3UL

#define NPT11_BIND_VERTEX_BUFFER      0x01UL
#define NPT11_BIND_INDEX_BUFFER       0x02UL
#define NPT11_BIND_CONSTANT_BUFFER    0x04UL
#define NPT11_BIND_SHADER_RESOURCE    0x08UL
#define NPT11_BIND_RENDER_TARGET      0x20UL
#define NPT11_BIND_DEPTH_STENCIL      0x40UL

#define NPT11_CPU_ACCESS_READ         0x20000UL

#define NPT11_MISC_SHARED             0x2UL
#define NPT11_MISC_LINEAR_EXPORT      0x40000000UL

#define NPT11_VIRTIO_FMT_B8G8R8A8_UNORM 1UL
#define NPT11_VIRTIO_FMT_B8G8R8X8_UNORM 2UL

#define NPT11_FILL_WIREFRAME          2UL
#define NPT11_FILL_SOLID              3UL
#define NPT11_CULL_NONE               1UL
#define NPT11_CULL_FRONT              2UL
#define NPT11_CULL_BACK               3UL

#define NPT11_CLEAR_DEPTH             1UL
#define NPT11_CLEAR_STENCIL           2UL

typedef struct _NPT11_INPUT_ELEM {
    const char *semantic_name;
    ULONG semantic_index;
    ULONG dxgi_format;
    ULONG input_slot;
    ULONG byte_offset;
    ULONG slot_class;
    ULONG step_rate;
} NPT11_INPUT_ELEM;

typedef struct _NPT11_VIEWPORT {
    float top_left_x;
    float top_left_y;
    float width;
    float height;
    float min_depth;
    float max_depth;
} NPT11_VIEWPORT;

typedef struct _NPT11_BLEND_DESC {
    ULONG blend_enable;
    ULONG src_blend;
    ULONG dest_blend;
    ULONG blend_op;
    ULONG src_blend_alpha;
    ULONG dest_blend_alpha;
    ULONG blend_op_alpha;
    ULONG write_mask;
} NPT11_BLEND_DESC;

typedef struct _NPT11_DS_DESC {
    ULONG depth_enable;
    ULONG depth_write_mask;
    ULONG depth_func;
    ULONG stencil_enable;
    ULONG stencil_read_mask;
    ULONG stencil_write_mask;
    ULONG front_fail, front_depth_fail, front_pass, front_func;
    ULONG back_fail, back_depth_fail, back_pass, back_func;
} NPT11_DS_DESC;

typedef struct _NPT11_SAMPLER_DESC {
    ULONG filter;
    ULONG addr_u;
    ULONG addr_v;
    ULONG addr_w;
    float mip_lod_bias;
    ULONG max_aniso;
    ULONG cmp_func;
    float border[4];
    float min_lod;
    float max_lod;
} NPT11_SAMPLER_DESC;

typedef struct _NPT11_CLIENT {
    HANDLE dev;
    ULONG ctx_id;
    ULONG ring_res_id;
    ULONG read_res_id;
    ULONG read_size;
    unsigned char *ring_va;
    unsigned char *read_va;
    volatile ULONG *head;
    volatile ULONG *tail;
    volatile ULONG *status;
    unsigned char *ring_buf;
    unsigned char *reply_buf;
    ULONG cur_tail;
    BOOL ring_created;
    BOOL profile_ring_wait;
    ULONG ring_wait_count;
    LONGLONG ring_wait_ticks;
    LONGLONG ring_wait_max_ticks;
    ULONGLONG dev_id;
    ULONGLONG ctx_obj_id;
    ULONGLONG next_obj_id;
    ULONG feature_level;
    ULONG workaround_flags;
    ULONG caps_flags;
    ULONG hostmem_size;
    ULONG abi_version;
    ULONGLONG next_blob_id;
} NPT11_CLIENT;

BOOL npt11_open(NPT11_CLIENT *c, const char *ctx_name, ULONG width, ULONG height);
void npt11_close(NPT11_CLIENT *c);
BOOL npt11_create_device(NPT11_CLIENT *c, ULONG *out_fl);
BOOL npt11_flush_wait(NPT11_CLIENT *c, ULONG timeout_ms);
void npt11_release(NPT11_CLIENT *c, ULONGLONG obj_id);

/* Device creation methods (sync) */
BOOL npt11_create_buffer(NPT11_CLIENT *c, ULONG byte_width, ULONG usage,
                         ULONG bind_flags, ULONG cpu_access, ULONGLONG *out_id);
BOOL npt11_create_tex2d(NPT11_CLIENT *c, ULONG w, ULONG h, ULONG dxgi_fmt,
                        ULONG usage, ULONG bind_flags, ULONG cpu_access,
                        ULONGLONG *out_id);
BOOL npt11_create_tex2d_misc(NPT11_CLIENT *c, ULONG w, ULONG h, ULONG mips,
                             ULONG dxgi_fmt, ULONG usage, ULONG bind_flags,
                             ULONG cpu_access, ULONG misc_flags,
                             ULONGLONG *out_id);
BOOL npt11_create_tex2d_mips(NPT11_CLIENT *c, ULONG w, ULONG h, ULONG mips,
                             ULONG dxgi_fmt, ULONG usage, ULONG bind_flags,
                             ULONG cpu_access, ULONGLONG *out_id);
BOOL npt11_create_cube(NPT11_CLIENT *c, ULONG edge, ULONG mips, ULONG format,
                       ULONG bind_flags, ULONGLONG *out_id);
BOOL npt11_create_tex3d(NPT11_CLIENT *c, ULONG w, ULONG h, ULONG d, ULONG mips,
                        ULONG dxgi_fmt, ULONG usage, ULONG bind_flags,
                        ULONG cpu_access, ULONG misc_flags, ULONGLONG *out_id);
BOOL npt11_create_srv(NPT11_CLIENT *c, ULONGLONG tex_id, ULONGLONG *out_id);
BOOL npt11_create_rtv(NPT11_CLIENT *c, ULONGLONG tex_id, ULONGLONG *out_id);
BOOL npt11_create_rtv_mip(NPT11_CLIENT *c, ULONGLONG tex_id, ULONG dxgi_fmt,
                          ULONG mip_slice, ULONGLONG *out_id);
BOOL npt11_create_rtv_cube_face(NPT11_CLIENT *c, ULONGLONG tex_id, ULONG dxgi_fmt,
                                ULONG mip_slice, ULONG face, ULONGLONG *out_id);
BOOL npt11_create_dsv(NPT11_CLIENT *c, ULONGLONG tex_id, ULONGLONG *out_id);
BOOL npt11_create_sampler(NPT11_CLIENT *c, const NPT11_SAMPLER_DESC *desc,
                          ULONGLONG *out_id);
BOOL npt11_create_vs(NPT11_CLIENT *c, const void *dxbc, ULONG len, ULONGLONG *out_id);
BOOL npt11_create_ps(NPT11_CLIENT *c, const void *dxbc, ULONG len, ULONGLONG *out_id);
BOOL npt11_create_input_layout(NPT11_CLIENT *c, const NPT11_INPUT_ELEM *elems,
                               ULONG count, const void *sig_dxbc, ULONG sig_len,
                               ULONGLONG *out_id);
BOOL npt11_create_rs_state(NPT11_CLIENT *c, ULONG fill_mode, ULONG cull_mode,
                           ULONG front_ccw, ULONG depth_clip, ULONG scissor,
                           ULONGLONG *out_id);
BOOL npt11_create_ds_state(NPT11_CLIENT *c, const NPT11_DS_DESC *desc,
                           ULONGLONG *out_id);
BOOL npt11_create_blend_state(NPT11_CLIENT *c, const NPT11_BLEND_DESC *desc,
                              ULONGLONG *out_id);

/* Context commands (async) */
BOOL npt11_update_buffer_range(NPT11_CLIENT *c, ULONGLONG res_id,
                               ULONG dst_off, const void *data,
                               ULONG byte_size);
BOOL npt11_update_subresource(NPT11_CLIENT *c, ULONGLONG res_id,
                              const void *data, ULONG byte_size);
BOOL npt11_update_cb(NPT11_CLIENT *c, ULONGLONG res_id,
                     const void *data, ULONG byte_size);
BOOL npt11_update_tex2d_subresource(NPT11_CLIENT *c, ULONGLONG tex_id,
                                    ULONG subres, ULONG w, ULONG h,
                                    ULONG row_pitch, const void *data,
                                    BOOL is_bc);
BOOL npt11_update_tex3d_slice(NPT11_CLIENT *c, ULONGLONG tex_id, ULONG subres,
                              ULONG w_px, ULONG h_px, ULONG z_slice,
                              ULONG row_pitch, const void *slice_data, BOOL is_bc);
BOOL npt11_om_set_rt(NPT11_CLIENT *c, ULONGLONG rtv_id, ULONGLONG dsv_id);
BOOL npt11_om_set_blend(NPT11_CLIENT *c, ULONGLONG bs_id, const float factor[4],
                        ULONG sample_mask);
BOOL npt11_om_set_ds(NPT11_CLIENT *c, ULONGLONG ds_id, ULONG stencil_ref);
BOOL npt11_rs_set_state(NPT11_CLIENT *c, ULONGLONG rs_id);
BOOL npt11_rs_set_viewport(NPT11_CLIENT *c, const NPT11_VIEWPORT *vp);
BOOL npt11_rs_set_scissor(NPT11_CLIENT *c, LONG left, LONG top,
                          LONG right, LONG bottom);
BOOL npt11_clear_rtv(NPT11_CLIENT *c, ULONGLONG rtv_id, const float rgba[4]);
BOOL npt11_clear_dsv(NPT11_CLIENT *c, ULONGLONG dsv_id, ULONG flags,
                     float depth, ULONG stencil);
BOOL npt11_ia_set_il(NPT11_CLIENT *c, ULONGLONG il_id);
BOOL npt11_ia_set_vb(NPT11_CLIENT *c, ULONG slot, ULONGLONG vb_id,
                     ULONG stride, ULONG offset);
BOOL npt11_ia_set_ib(NPT11_CLIENT *c, ULONGLONG ib_id, ULONG dxgi_fmt, ULONG offset);
BOOL npt11_ia_set_topology(NPT11_CLIENT *c, ULONG topology);
BOOL npt11_vs_set_shader(NPT11_CLIENT *c, ULONGLONG vs_id);
BOOL npt11_vs_set_srvs(NPT11_CLIENT *c, ULONG count, const ULONGLONG *ids);
BOOL npt11_vs_set_samplers(NPT11_CLIENT *c, ULONG count, const ULONGLONG *ids);
BOOL npt11_ps_set_shader(NPT11_CLIENT *c, ULONGLONG ps_id);
BOOL npt11_vs_set_cb(NPT11_CLIENT *c, ULONG slot, ULONGLONG cb_id);
BOOL npt11_ps_set_cb(NPT11_CLIENT *c, ULONG slot, ULONGLONG cb_id);
BOOL npt11_ps_set_srvs(NPT11_CLIENT *c, ULONG start_slot, ULONG num_views,
                       const ULONGLONG *srv_ids);
BOOL npt11_ps_set_samplers(NPT11_CLIENT *c, ULONG start_slot, ULONG num_samps,
                           const ULONGLONG *samp_ids);
BOOL npt11_draw(NPT11_CLIENT *c, ULONG vertex_count, ULONG start_vertex);
BOOL npt11_draw_indexed(NPT11_CLIENT *c, ULONG index_count,
                        ULONG start_index, LONG base_vertex);
BOOL npt11_copy_resource(NPT11_CLIENT *c, ULONGLONG dst_id, ULONGLONG src_id);
BOOL npt11_copy_tex2d_region(NPT11_CLIENT *c, ULONGLONG dst_id, ULONG dst_subres, ULONG x, ULONG y,
                             ULONGLONG src_id, ULONG src_subres, const RECT *box);
BOOL npt11_flush(NPT11_CLIENT *c);

/* Staging texture readback (copies w*h BGRA8 rows into out_bgra) */
BOOL npt11_map_read_tex2d(NPT11_CLIENT *c, ULONGLONG stg_tex_id,
                          ULONG w, ULONG h, unsigned char *out_bgra,
                          ULONG *out_pitch, BOOL defer_unmap);

/* Zero-copy host-side Metal scanout blob export & presentation */
BOOL npt11_export_scanout_blob(NPT11_CLIENT *c, ULONGLONG tex_id,
                               ULONG *out_res_id, ULONG *out_stride,
                               ULONG *out_offset, ULONG *out_size);
void npt11_destroy_scanout_blob(NPT11_CLIENT *c, ULONG res_id);
BOOL npt11_set_scanout_blob(NPT11_CLIENT *c, ULONG res_id,
                            ULONG w, ULONG h, ULONG virtio_fmt,
                            ULONG stride, ULONG offset);
BOOL npt11_flush_scanout(NPT11_CLIENT *c, ULONG res_id, ULONG w, ULONG h);
BOOL npt11_has_hardware_cursor(NPT11_CLIENT *c);

#ifdef __cplusplus
}
#endif

#endif /* XPNPT_D3D11_H */
