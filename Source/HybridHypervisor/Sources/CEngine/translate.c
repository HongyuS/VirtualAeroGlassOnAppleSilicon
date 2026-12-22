// Block builder: decodes x86 into a superblock, runs flag liveness, emits AArch64 and side exits, and owns block bookkeeping.
#include <libkern/OSCacheControl.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include "tr_internal.h"

#define MAX_INSNS 384
#define MAX_PENDING (MAX_INSNS * 2)
#define MAX_FWD_FIX (MAX_INSNS * 2)
#define MAP_BITS 23
#define MAP_SIZE (1u << MAP_BITS)

u32 *tr_cc;
bool tr_precise_flags, tr_has_tzcnt, tr_has_avx, tr_has_i8mm, tr_has_cssc, tr_hybrid, tr_no_bulk_rep;
bool tr_opt_ymm_cache = true, tr_opt_pmovmskb_shrn = true;
u32 tr_x87_stubs_mask;
u32 tr_x87_mode = X87_MODE_ACCURATE;
bool tr_x87_turbo;
bool tr_x87_resident;
static bool tr_no_x87_res;
static bool tr_no_l1_lookup;
static bool tr_no_inline_hash;
static bool tr_no_fwd_dag;
static bool tr_no_flag_deopt;
bool tr_fpcr_merges_scalar;
static bool tr_no_afp;
bool tr_profile_shift_helpers;
bool tr_inline_shr8;
bool tr_page_rep;
bool tr_recip_tables;
int tr_cpl;
bool tr_compat;
bool tr_single_step;
u32 tr_const_gpr_mask;
u64 tr_const_gpr[16];
u32 tr_zext8_mask;
u32 tr_zext16_mask;
u16 tr_zext32_cur;
bool tr_edx_is_cdq, tr_rdx_is_cqo;
u64 tr_stub_lookup, tr_stub_ret_miss, tr_stub_pushf, tr_stub_sahf;

static TrConfig cfg;
static u32 *cc_base;
static u64 cc_limit[2];
static BlockEntry *block_table;
static PcMap *pc_map;
static FlagDeopt *flag_deopt;
// The code cache has two parts, each with its share of the block table and pc maps. Shared domains go in the first: the kernel and system libraries, which every
// process needs and which live long. Blocks of one view go in the second, and most die with their process, unusable until a reset. Links join blocks of one key, so
// none crosses between the parts, and the second can reset alone without taking the first with it.
// Part 0 spans 500 MB (two 250 MB banks, each with its own midpoint stubs+islands at +124 MB and +374 MB); Part 1 spans 250 MB (stubs at +124 MB).
#define PCMAP_ENTRIES (PCMAP_BYTES / sizeof(PcMap))
#define PCMAP_ENTRIES_1 (PCMAP_BYTES_1 / sizeof(PcMap))
#define FLAG_DEOPT_ENTRIES (FLAG_DEOPT_BYTES / sizeof(FlagDeopt))
#define FLAG_DEOPT_ENTRIES_1 (FLAG_DEOPT_BYTES_1 / sizeof(FlagDeopt))
static u32 pc_map_used[2] = {0, (OFF_PCMAP2 - OFF_PCMAP) / sizeof(PcMap)};
static u32 flag_deopt_used[2] = {0, (OFF_FLAG_DEOPT2 - OFF_FLAG_DEOPT) / sizeof(FlagDeopt)};
static u32 *cc_cursor[2];
static u32 *island_cursor[3]; // 0 = Part 0 bank A (OFF_STUBS), 1 = Part 0 bank B (OFF_STUBS_0B), 2 = Part 1 (OFF_STUBS2)
static u32 shared_hash_used;
int cur_part;
static EngineCtx *ctx_ptr;
static void code_published(void);

static inline int cc_bank(const u32 *p) {
    u32 w = (u32)(p - cc_base);
    if (w >= CC_PART2_WORD)
        return 2;
    return w >= CC0_HALF_WORD ? 1 : 0;
}

static inline u64 bank_stubs_off(int bank) {
    return bank == 0 ? OFF_STUBS : (bank == 1 ? OFF_STUBS_0B : OFF_STUBS2);
}

u64 tr_stub_delta(void) {
    return bank_stubs_off(cc_bank(tr_cc)) - OFF_STUBS;
}

static inline void cc_skip_stubs(int part) {
    if (part == 0) {
        u32 *s0_lo = cc_base + (OFF_STUBS - OFF_CC) / 4;
        u32 *s0_hi = s0_lo + STUBS_BYTES / 4;
        if (cc_cursor[0] < s0_lo && (u8 *)s0_lo - (u8 *)cc_cursor[0] < 0x40000)
            cc_cursor[0] = s0_hi;
        u32 *s1_lo = cc_base + (OFF_STUBS_0B - OFF_CC) / 4;
        u32 *s1_hi = s1_lo + STUBS_BYTES / 4;
        if (cc_cursor[0] < s1_lo && (u8 *)s1_lo - (u8 *)cc_cursor[0] < 0x40000)
            cc_cursor[0] = s1_hi;
    } else {
        u32 *s_lo = cc_base + (OFF_STUBS2 - OFF_CC) / 4;
        u32 *s_hi = s_lo + STUBS_BYTES / 4;
        if (cc_cursor[1] < s_lo && (u8 *)s_lo - (u8 *)cc_cursor[1] < 0x40000)
            cc_cursor[1] = s_hi;
    }
}

typedef struct {
    u64 rip;
    u32 view;
    u32 entry_word; // arm_off
    u64 frame[2]; // ~0 when unused
    u64 page1;    // virtual page for frame[1] (rip_page + 4096 or inlined callee page)
    u32 next_on_frame[2]; // block index + 1
    u32 next_on_page[2]; // block index + 1: the x86 pages it was read from, for a change to their mappings
    u32 next_in_view; // block index + 1: blocks of one view, not of a shared kernel domain
    bool dead, registered, in_shared_hash;
    // For reuse. Only a block on one frame is ever reused, so the chains here are its first ones.
    bool on_frame, on_page, on_view, compat, avx;
    u8 cpl;
    u16 read_off, read_bytes; // what translating it read of its frame, a copy of which is at read_copy. 0 bytes: never reused
    u32 read_copy;
    u32 first_word; // its entry word, which a kill overwrites
    u32 island_word[2]; // cached 3-word far-branch island offset from cc_base per bank (0 = bank A/Part 1, 1 = bank B), or 0
} HostBlock;
static HostBlock *hblocks;
static u32 *hblock_entry_words; // compact mirror of hblocks[i].entry_word for cache-friendly binary search
static HostBlock *last_tr_block; // last block returned by tr_translate under translatorLock
static u32 hblock_count[2];
// Only domain blocks (part 0) need this sidecar: 32 bytes * BLOCKS_MAX = 16 MiB, allocated only for the prototype.
// Bits are a superset: replacement, forgetting and view reuse may leave stale bits, never omit a published target.
static u64 (*shared_hash_views)[MAX_VIEWS / 64];
#define BLOCK_BASE(part) ((part) ? BLOCKS_MAX : 0)
#define BLOCK_TABLE_PART2 ((OFF_BLOCKS2 - OFF_BLOCKS) / sizeof(BlockEntry))
#define KEY_PART(key) (((key) & KEY_DOMAIN) ? 0 : 1)
static u32 *frame_head[2]; // per GPA frame, split by part (0 = shared, 1 = private): block index + 1
// Per guest 4 KiB frame: first CR3 PFN seen executing CPL=3 code from this frame, or FRAME_SHARED_BIT
// once >= 2 distinct address spaces have executed it (promotes shared Windows DLL pages to KEY_PFN_USER).
#define FRAME_SHARED_BIT 0x80000000u
static u32 *frame_first_cr3;
static u64 frame_first_cr3_count;
#define PAGE_HEADS (1u << 18)
static u32 *page_head[2]; // by x86 page number, modulo PAGE_HEADS, split by part: block index + 1
static u32 view_head[MAX_VIEWS]; // block index + 1

static inline u32 page_slot(u64 va) { return (u32)(va >> 12) & (PAGE_HEADS - 1); }

// Lookup: (view, rip) to block index + 1. Open addressing, deleted entries keep probing.
typedef struct {
    u64 rip;
    u32 view;
    u32 block; // 0 empty, ~0 deleted, otherwise index + 1
} MapEntry;
static MapEntry *block_map;

static TrStats stats;
static mach_timebase_info_data_t invalidation_timebase;

static u64 invalidation_ns(u64 ticks) {
    return (u64)((__uint128_t)ticks * invalidation_timebase.numer / invalidation_timebase.denom);
}

static const char *stop_reasons[4096];
static u32 stop_reason_count;

u64 tr_cc_va(const u32 *p) { return PRIV_VA + OFF_CC + (u64)((const u8 *)p - (const u8 *)cc_base); }
static u32 *cc_host(u64 va) { return (u32 *)((u8 *)cc_base + (va - PRIV_VA - OFF_CC)); }

static u32 map_hash(int view, u64 rip) { return (u32)((rip ^ ((u64)view << 40)) * 0x9E3779B97F4A7C15ULL >> (64 - MAP_BITS)); }

static u32 map_find(int view, u64 rip) {
    for (u32 h = map_hash(view, rip);; h = (h + 1) & (MAP_SIZE - 1)) {
        MapEntry *e = &block_map[h];
        if (!e->block)
            return 0;
        if (e->block != ~0u && e->rip == rip && e->view == (u32)view)
            return e->block;
    }
}
// Live and deleted entry counts. Deleted entries only go away on a flush, and
// a long-running guest that kills millions of blocks (Sequoia's first boot)
// fills the table with them until every miss probes thousands of slots, so
// rebuild once live plus deleted passes half the table.
static u32 map_live, map_dead;
static void map_rebuild(void);
static void map_insert(int view, u64 rip, u32 block) {
    if (map_live + map_dead >= MAP_SIZE / 2 && map_dead >= MAP_SIZE / 8)
        map_rebuild();
    for (u32 h = map_hash(view, rip);; h = (h + 1) & (MAP_SIZE - 1)) {
        MapEntry *e = &block_map[h];
        if (!e->block || e->block == ~0u) {
            if (e->block)
                map_dead--;
            map_live++;
            e->rip = rip;
            e->view = (u32)view;
            e->block = block;
            return;
        }
    }
}
static void map_remove(int view, u64 rip) {
    for (u32 h = map_hash(view, rip);; h = (h + 1) & (MAP_SIZE - 1)) {
        MapEntry *e = &block_map[h];
        if (!e->block)
            return;
        if (e->block != ~0u && e->rip == rip && e->view == (u32)view) {
            e->block = ~0u;
            map_live--;
            map_dead++;
            return;
        }
    }
}
static void map_rebuild(void) {
    u32 n = 0;
    for (u32 i = 0; i < MAP_SIZE; i++)
        n += block_map[i].block && block_map[i].block != ~0u;
    MapEntry *keep = malloc((size_t)(n ? n : 1) * sizeof(MapEntry));
    n = 0;
    for (u32 i = 0; i < MAP_SIZE; i++)
        if (block_map[i].block && block_map[i].block != ~0u)
            keep[n++] = block_map[i];
    memset(block_map, 0, MAP_SIZE * sizeof(MapEntry));
    map_live = map_dead = 0;
    stats.map_rebuilds++;
    for (u32 i = 0; i < n; i++)
        for (u32 h = map_hash((int)keep[i].view, keep[i].rip);; h = (h + 1) & (MAP_SIZE - 1))
            if (!block_map[h].block) {
                block_map[h] = keep[i];
                map_live++;
                break;
            }
    free(keep);
}

static u8 *ram_at(u64 gpa) { return cfg.ram + (cfg.ram_below_4g && gpa >= 1ULL << 32 ? gpa - (1ULL << 32) + cfg.ram_below_4g : gpa); }
static bool is_ram(u64 gpa) { return gpa < cfg.ram_size && (cfg.priv[OFF_PAGEINFO + (gpa >> 12)] & PI_RAM); }

// Ring-0 code in the high half is shared by every address space that reaches it through the same PML4 entry target: an x86 kernel keeps
// those entries identical, and a change to them invalidates through the page-table write path. Everything else belongs to one view.
#define KEY_DOMAIN 0x40000000
static int view_high;
static u32 walk_paging_flags;

void tr_set_walk_mode(uint32_t flags) {
    walk_paging_flags = flags;
}

// A rip under a page directory that several address spaces share maps the same bytes in all of them, so one translation serves them all. The last page stays out,
// as a block starting there could run into the next directory.
static int shared_user_key(u64 cr3, int cpl, u64 rip) {
    if (walk_paging_flags & TR_WALK_LEGACY32)
        return 0;
    bool compat = tr_compat && engine_shared_compat_address(rip);
    if ((cpl != 3 && !(compat && cpl == 0)) || !ctx_ptr->shared_dir_count ||
        (!compat && (tr_compat || !engine_shared_user_address(rip))))
        return 0;
    u64 table = cr3 & 0x000FFFFFFFFFF000ULL;
    if (!is_ram(table))
        return 0;
    u64 e = *(u64 *)(ram_at(table) + ((rip >> 39) & 0x1ff) * 8);
    table = e & 0x000FFFFFFFFFF000ULL;
    if (!(e & 1) || !is_ram(table))
        return 0;
    e = *(u64 *)(ram_at(table) + ((rip >> 30) & 0x1ff) * 8);
    if (!(e & 1) || (e & 0x80))
        return 0;
    u64 directory = e & 0x000FFFFFFFFFF000ULL;
    if (compat) {
        if (!is_ram(directory))
            return 0;
        e = *(u64 *)(ram_at(directory) + ((rip >> 21) & 0x1ff) * 8);
        if (!(e & 1) || (e & 0x80))
            return 0;
        u64 page_table = e & 0x000FFFFFFFFFF000ULL;
        if (!is_ram(page_table))
            return 0;
        directory = engine_shared_compat_domain(rip, page_table);
        if (cpl == 0)
            directory |= SHARED_COMPAT_KERNEL;
    }
    for (u32 i = 0; i < ctx_ptr->shared_dir_count; i++)
        if (ctx_ptr->shared_dirs[i] == directory)
            return compat ? (int)(0xC0000000u | i) : KEY_DOMAIN | (int)((directory >> 12) & 0x3FFFFFFF);
    if (!compat && engine_shared_user_pt_address(rip) && is_ram(directory)) {
        e = *(u64 *)(ram_at(directory) + ((rip >> 21) & 0x1ff) * 8);
        if ((e & 1) && !(e & 0x80)) {
            u64 page_table = e & 0x000FFFFFFFFFF000ULL;
            if (is_ram(page_table)) {
                u64 pt_dir = engine_shared_user_pt_domain(rip, page_table);
                for (u32 i = 0; i < ctx_ptr->shared_dir_count; i++)
                    if (ctx_ptr->shared_dirs[i] == pt_dir)
                        return (int)(0xC0000000u | i);
            }
        }
    }
    return 0;
}

static u64 walk_cr3;
static int walk_cpl;
static bool fetch_walk(u64 va, u64 *gpa);

static bool frame_has_live_other_private_block(u64 pfn, int view, int cpl) {
    u64 frame = pfn << 12;
    u32 *link = &frame_head[1][pfn];
    while (*link) {
        HostBlock *hb = &hblocks[*link - 1];
        u32 *next = hb->frame[0] == frame ? &hb->next_on_frame[0] : &hb->next_on_frame[1];
        if (hb->dead) {
            if (hb->frame[1] == ~0ULL)
                hb->on_frame = false;
            *link = *next;
            *next = 0;
            continue;
        }
        if (hb->view != (u32)view && hb->cpl == (u8)cpl && hb->compat == tr_compat)
            return true;
        link = next;
    }
    return false;
}

static int pfn_user_key(int view, u64 cr3, int cpl, u64 rip) {
    bool is_leg32_kern = (walk_paging_flags & TR_WALK_LEGACY32) && cpl == 0 && (u32)rip >= 0x80000000u;
    if (!cfg.share_user_pfn || (cpl != 3 && !is_leg32_kern) || !frame_first_cr3)
        return 0;
    if (cpl == 3) {
        bool in_shared_dll_va = tr_compat
            ? ((u32)rip >= 0x50000000u)
            : (rip >= 0x50000000ULL);
        if (!in_shared_dll_va)
            return 0;
    }
    walk_cr3 = cr3;
    walk_cpl = cpl;
    u64 gpa = 0;
    if (!fetch_walk(rip, &gpa) || !is_ram(gpa))
        return 0;
    u64 pfn = gpa >> 12;
    if (pfn >= frame_first_cr3_count || pfn > 0x00FFFFFFULL)
        return 0;
    // Two-strike promotion via frame_first_cr3: keep single-process DLLs (including
    // sequential relaunches backed by the OS standby page cache) in private Part 1
    // with full cross-page direct linking until a second concurrently live view still
    // holds a live private block on the physical frame.
    u32 tag = (walk_paging_flags & TR_WALK_PAE)
                  ? (u32)((cr3 >> 5) & 0x7FFFFFFFu)
                  : (u32)((cr3 >> 12) & 0x7FFFFFFFu);
    if (!tag)
        tag = 1;
    u32 seen = frame_first_cr3[pfn];
    if (!seen) {
        frame_first_cr3[pfn] = tag;
        return 0;
    }
    if (seen == tag)
        return 0;
    if (!(seen & FRAME_SHARED_BIT)) {
        if (!frame_has_live_other_private_block(pfn, view, cpl)) {
            frame_first_cr3[pfn] = tag;
            return 0;
        }
        frame_first_cr3[pfn] = FRAME_SHARED_BIT;
    }
    return (int)(KEY_PFN_USER | (tr_compat ? KEY_PFN_COMPAT : 0u) | (is_leg32_kern ? KEY_PFN_KERN : 0u) | (u32)pfn);
}

static int block_key(int view, u64 cr3, int cpl, u64 rip, bool single) {
    // Keep AVX-disabled blocks on an AVX-capable VM private to their view so they never alias AVX-enabled shared blocks.
    if (tr_has_tzcnt && !tr_has_avx)
        return view;
    if (walk_paging_flags & TR_WALK_LEGACY32) {
        if (!single) {
            int pfn_shared = pfn_user_key(view, cr3, cpl, rip);
            if (pfn_shared)
                return pfn_shared;
        }
        return view;
    }
    if (cpl == 0 && (rip >> 47)) {
        u64 table = cr3 & 0x000FFFFFFFFFF000ULL;
        if (is_ram(table)) {
            u64 e = *(u64 *)(ram_at(table) + ((rip >> 39) & 0x1ff) * 8);
            return KEY_DOMAIN | (int)((e >> 12) & 0x3FFFFFFF);
        }
    }
    int shared = shared_user_key(cr3, cpl, rip);
    if (shared)
        return shared;
    if (!single) {
        int pfn_shared = pfn_user_key(view, cr3, cpl, rip);
        if (pfn_shared)
            return pfn_shared;
    }
    return view;
}

// ---- Guest memory, host's read-only view ----
static u64 walk_cr3;
static int walk_cpl;
#define X_P 1ULL
#define X_US 4ULL
#define X_PS 0x80ULL
#define X_NX (1ULL << 63)
#define X_ADDR 0x000FFFFFFFFFF000ULL

// Per-translation 8-entry page cache for fetch_walk (keyed by CR3/CPL/paging_flags).
#define FETCH_CACHE_SLOTS 8u
static u64 fetch_cache_va[FETCH_CACHE_SLOTS];
static u64 fetch_cache_gpa[FETCH_CACHE_SLOTS];
static u8 fetch_cache_valid;
static u8 fetch_cache_next;
static u32 fetch_cache_paging_flags;
static u64 fetch_cache_cr3;
static int fetch_cache_cpl;

static inline void fetch_cache_reset(void) {
    fetch_cache_valid = 0;
    fetch_cache_next = 0;
}

// Instruction-fetch walk. Returns false for anything that would be a fetch fault. Permission intersection as the monitor does it.
static bool fetch_walk(u64 va, u64 *gpa) {
    if (walk_paging_flags & TR_WALK_LEGACY32)
        va = (u32)va;
    u64 va_page = va & ~0xfffULL;
    if (fetch_cache_paging_flags != walk_paging_flags ||
        fetch_cache_cr3 != walk_cr3 ||
        fetch_cache_cpl != walk_cpl)
        fetch_cache_reset();
    for (u32 i = 0; i < FETCH_CACHE_SLOTS; i++) {
        if ((fetch_cache_valid & (1u << i)) && fetch_cache_va[i] == va_page) {
            *gpa = fetch_cache_gpa[i] | (va & 0xfffULL);
            return true;
        }
    }
    if (!(walk_paging_flags & TR_WALK_LEGACY32)) {
        u64 table = walk_cr3 & X_ADDR;
        bool user = true, nx = false;
        for (int level = 3; level >= 0; level--) {
            if (!is_ram(table))
                return false;
            u64 e = *(u64 *)(ram_at(table) + ((va >> (12 + 9 * level)) & 0x1ff) * 8);
            if (!(e & X_P))
                return false;
            user = user && (e & X_US);
            nx = nx || (e & X_NX);
            if (level && level < 3 && (e & X_PS)) {
                u64 size = 1ULL << (12 + 9 * level);
                u64 base = e & X_ADDR & ~(size - 1);
                *gpa = base | (va & (size - 1));
                goto ok;
            }
            if (!level) {
                *gpa = (e & X_ADDR) | (va & 0xfff);
                goto ok;
            }
            table = e & X_ADDR;
        }
        return false;
    ok:
        if (nx || (walk_cpl == 3 && !user))
            return false;
    } else if (walk_paging_flags & TR_WALK_PAE) {
        // 3-level PAE paging: 4 x 8B PDPTE at (CR3 & 0xffffffe0) with X_P check only, then 512 x 8B PD and PT.
        u64 pdpt_gpa = (walk_cr3 & 0xffffffe0ULL) + ((va >> 30) & 3ULL) * 8ULL;
        if (!is_ram(pdpt_gpa))
            return false;
        u64 pdpte = *(u64 *)ram_at(pdpt_gpa);
        if (!(pdpte & X_P))
            return false;
        u64 table = pdpte & X_ADDR;
        bool user = true, nx = false;
        bool nxe = (walk_paging_flags & TR_WALK_NXE) != 0;
        for (int level = 1; level >= 0; level--) {
            if (!is_ram(table))
                return false;
            u64 e = *(u64 *)(ram_at(table) + ((va >> (12 + 9 * level)) & 0x1ffULL) * 8ULL);
            if (!(e & X_P))
                return false;
            user = user && (e & X_US);
            if (nxe && (e & X_NX))
                nx = true;
            if (level == 1 && (e & X_PS)) {
                u64 size = 1ULL << 21;
                u64 base = e & X_ADDR & ~(size - 1);
                *gpa = base | (va & (size - 1));
                goto ok_pae;
            }
            if (level == 0) {
                *gpa = (e & X_ADDR) | (va & 0xfffULL);
                goto ok_pae;
            }
            table = e & X_ADDR;
        }
        return false;
    ok_pae:
        if (nx || (walk_cpl == 3 && !user))
            return false;
    } else {
        // 2-level Non-PAE paging: 1024 x 4B PDE at (CR3 & 0xfffff000), optional 4 MiB PSE/PSE-36, 1024 x 4B PTE; no NX.
        u64 pd_gpa = walk_cr3 & 0xfffff000ULL;
        if (!is_ram(pd_gpa))
            return false;
        u32 pde = *(u32 *)(ram_at(pd_gpa) + ((va >> 22) & 0x3ffULL) * 4ULL);
        if (!(pde & (u32)X_P))
            return false;
        bool user = (pde & (u32)X_US) != 0;
        if ((walk_paging_flags & TR_WALK_PSE) && (pde & (u32)X_PS)) {
            u64 base = (u64)(pde & 0xffc00000u) | (((u64)(pde >> 13) & 0xffu) << 32);
            *gpa = base | (va & 0x3fffffULL);
            if (walk_cpl == 3 && !user)
                return false;
        } else {
            u64 pt_gpa = (u64)(pde & 0xfffff000u);
            if (!is_ram(pt_gpa))
                return false;
            u32 pte = *(u32 *)(ram_at(pt_gpa) + ((va >> 12) & 0x3ffULL) * 4ULL);
            if (!(pte & (u32)X_P))
                return false;
            user = user && ((pte & (u32)X_US) != 0);
            *gpa = (u64)(pte & 0xfffff000u) | (va & 0xfffULL);
            if (walk_cpl == 3 && !user)
                return false;
        }
    }
    if (!is_ram(*gpa))
        return false;
    u32 slot = fetch_cache_next++ & (FETCH_CACHE_SLOTS - 1u);
    fetch_cache_va[slot] = va_page;
    fetch_cache_gpa[slot] = *gpa & ~0xfffULL;
    fetch_cache_paging_flags = walk_paging_flags;
    fetch_cache_cr3 = walk_cr3;
    fetch_cache_cpl = walk_cpl;
    fetch_cache_valid |= (u8)(1u << slot);
    return true;
}

static u64 fetch_lo, fetch_hi; // all a translation has read

// ---- Inert analyzed-input recurrence census ----
// One entry per direct-mapped identity, full population: this is not a sampled cache with an inflated retention budget.
// Canonical zero holes plus an exact occupancy mask describe only bytes actually returned by tr_fetch, including liveness.
// No executable pointers, cached instructions, extra guest reads, or changes to compilation decisions live here.
#define COMPILE_INPUT_SLOTS 8192u
#define COMPILE_INPUT_PAGE 4096u
typedef struct {
    u64 rip, config, frame;
    u32 key;
    u8 cpl;
    bool compat, valid;
    u64 mask[COMPILE_INPUT_PAGE / 64];
    u8 bytes[COMPILE_INPUT_PAGE];
} CompileInputEntry;
typedef struct {
    CompileInputEntry input;
    u32 reject;
    bool active;
} CompileInputCapture;
_Static_assert(sizeof(CompileInputEntry) * COMPILE_INPUT_SLOTS + sizeof(CompileInputCapture) <= 40u * 1024 * 1024,
               "compile-input census must remain bounded by 40 MiB");
static CompileInputEntry *compile_inputs_table;
static CompileInputCapture *compile_inputs_capture;

static void compile_inputs_init(void) {
    free(compile_inputs_table);
    free(compile_inputs_capture);
    compile_inputs_table = NULL;
    compile_inputs_capture = NULL;
    stats.compile_inputs_enabled = cfg.profile_compile_inputs;
    stats.compile_inputs_available = stats.compile_inputs_bytes = stats.compile_inputs_allocation_failures = 0;
    stats.compile_inputs_sampling_shift = stats.compile_inputs_config_base = 0;
    stats.compile_inputs_attempts = stats.compile_inputs_admitted = 0;
    memset(stats.compile_inputs_reject, 0, sizeof stats.compile_inputs_reject);
    stats.compile_inputs_empty = stats.compile_inputs_evictions = stats.compile_inputs_prior = stats.compile_inputs_exact = 0;
    stats.compile_inputs_coverage_mismatch = stats.compile_inputs_bytes_mismatch = 0;
    stats.compile_inputs_exact_same_key = stats.compile_inputs_exact_different_key = 0;
    stats.compile_inputs_exact_same_pfn = stats.compile_inputs_exact_different_pfn = 0;
    memset(stats.compile_inputs_exact_joint, 0, sizeof stats.compile_inputs_exact_joint);
    if (!cfg.profile_compile_inputs)
        return;
    // Schema 1. The table is cleared only here, so this tr_init is its fixed configuration epoch.
    stats.compile_inputs_config_base = 1ULL << 32 | (u64)cfg.precise_flags | (u64)cfg.has_tzcnt_lzcnt << 1 |
        (u64)cfg.hybrid << 2 | (u64)cfg.keep_kernel_tables << 3 | (u64)cfg.no_bulk_rep << 4 |
        (u64)cfg.no_return_prediction << 5 | (u64)cfg.all_flags_live << 6 |
        (u64)cfg.profile_shift_helpers << 7 | (u64)cfg.inline_shr8 << 8 | (u64)cfg.page_rep << 9;
    compile_inputs_table = calloc(COMPILE_INPUT_SLOTS, sizeof *compile_inputs_table);
    compile_inputs_capture = calloc(1, sizeof *compile_inputs_capture);
    if (!compile_inputs_table || !compile_inputs_capture) {
        free(compile_inputs_table);
        free(compile_inputs_capture);
        compile_inputs_table = NULL;
        compile_inputs_capture = NULL;
        stats.compile_inputs_allocation_failures = 1;
        return;
    }
    stats.compile_inputs_available = 1;
    stats.compile_inputs_bytes = sizeof(CompileInputEntry) * COMPILE_INPUT_SLOTS + sizeof(CompileInputCapture);
}

static void compile_inputs_begin(u64 rip, int cpl, bool compat, u32 key, u64 frame, bool single) {
    if (!cfg.profile_compile_inputs)
        return;
    stats.compile_inputs_attempts++;
    if (compile_inputs_capture)
        compile_inputs_capture->active = false;
    if (single || !compile_inputs_capture) {
        stats.compile_inputs_reject[single ? TR_CI_SINGLE : TR_CI_UNAVAILABLE]++;
        return;
    }
    memset(compile_inputs_capture, 0, sizeof *compile_inputs_capture);
    CompileInputCapture *c = compile_inputs_capture;
    c->active = true;
    c->reject = TR_CI_REJECT_KINDS;
    c->input.rip = rip;
    // vcpu_count is installed after tr_init and can grow on SMP attachment: capture the emitter-relevant bit now.
    c->input.config = stats.compile_inputs_config_base | (u64)(ctx_ptr->vcpu_count > 1) << 16;
    c->input.frame = frame;
    c->input.key = key;
    c->input.cpl = (u8)cpl;
    c->input.compat = compat;
}

static void compile_inputs_reject(u32 reason) {
    CompileInputCapture *c = compile_inputs_capture;
    if (cfg.profile_compile_inputs && c && c->active && c->reject == TR_CI_REJECT_KINDS)
        c->reject = reason;
}

static void compile_inputs_request(u64 va, int n) {
    CompileInputCapture *c = compile_inputs_capture;
    if (!c || !c->active)
        return;
    u64 page = c->input.rip & ~0xfffULL;
    if (n <= 0)
        compile_inputs_reject(TR_CI_EMPTY);
    else if (va < page || va - page >= COMPILE_INPUT_PAGE || (u64)n > COMPILE_INPUT_PAGE - (va - page))
        compile_inputs_reject(TR_CI_CROSS_PAGE);
}

static void compile_inputs_read(u64 va, const u8 *bytes, int n, u64 gpa) {
    CompileInputCapture *c = compile_inputs_capture;
    if (!c || !c->active || c->reject != TR_CI_REJECT_KINDS)
        return;
    compile_inputs_request(va, n);
    if (c->reject != TR_CI_REJECT_KINDS)
        return;
    if ((gpa & ~0xfffULL) != c->input.frame) {
        compile_inputs_reject(TR_CI_MIXED_FRAME);
        return;
    }
    u32 off = (u32)(va & 0xfff);
    for (int i = 0; i < n; i++) {
        u32 at = off + (u32)i;
        u64 bit = 1ULL << (at & 63);
        if ((c->input.mask[at >> 6] & bit) && c->input.bytes[at] != bytes[i]) {
            compile_inputs_reject(TR_CI_INCONSISTENT);
            return;
        }
        c->input.mask[at >> 6] |= bit;
        c->input.bytes[at] = bytes[i];
    }
}

static void compile_inputs_finish(void) {
    CompileInputCapture *c = compile_inputs_capture;
    if (!cfg.profile_compile_inputs || !c || !c->active)
        return;
    c->active = false;
    bool any = false;
    for (u32 i = 0; i < COMPILE_INPUT_PAGE / 64; i++)
        any |= c->input.mask[i] != 0;
    if (!any && c->reject == TR_CI_REJECT_KINDS)
        c->reject = TR_CI_EMPTY;
    if (c->reject != TR_CI_REJECT_KINDS) {
        stats.compile_inputs_reject[c->reject]++;
        return;
    }
    stats.compile_inputs_admitted++;
    CompileInputEntry *in = &c->input;
    u64 hash = (in->rip ^ in->config ^ (u64)in->cpl << 61 ^ (u64)in->compat << 60) * 0x9E3779B97F4A7C15ULL;
    CompileInputEntry *old = &compile_inputs_table[hash >> (64 - 13)];
    if (!old->valid) {
        stats.compile_inputs_empty++;
    } else if (old->rip != in->rip || old->config != in->config || old->cpl != in->cpl || old->compat != in->compat) {
        stats.compile_inputs_evictions++;
    } else {
        stats.compile_inputs_prior++;
        if (memcmp(old->mask, in->mask, sizeof in->mask)) {
            stats.compile_inputs_coverage_mismatch++;
        } else if (memcmp(old->bytes, in->bytes, sizeof in->bytes)) {
            stats.compile_inputs_bytes_mismatch++;
        } else {
            stats.compile_inputs_exact++;
            bool dk = old->key != in->key, df = old->frame != in->frame;
            if (dk) stats.compile_inputs_exact_different_key++; else stats.compile_inputs_exact_same_key++;
            if (df) stats.compile_inputs_exact_different_pfn++; else stats.compile_inputs_exact_same_pfn++;
            stats.compile_inputs_exact_joint[dk * 2 + df]++;
        }
    }
    // Keep only the most recent observation of this identity, including mismatches; no multi-version history.
    *old = *in;
    old->valid = true;
}
// ---- End inert analyzed-input recurrence census ----

int tr_fetch(u64 va, u8 *out, int n) {
    if (walk_paging_flags & TR_WALK_LEGACY32)
        va = (u32)va;
    int got = 0;
    if (cfg.profile_compile_inputs)
        compile_inputs_request(va, n);
    if (va < fetch_lo)
        fetch_lo = va;
    if (va + (u64)n > fetch_hi)
        fetch_hi = va + (u64)n;
    while (got < n) {
        u64 cur = va + (u64)got;
        if (walk_paging_flags & TR_WALK_LEGACY32)
            cur = (u32)cur;
        u64 gpa;
        if (!fetch_walk(cur, &gpa)) {
            compile_inputs_reject(TR_CI_PARTIAL);
            return got;
        }
        int chunk = 4096 - (int)(cur & 0xfff);
        if (chunk > n - got)
            chunk = n - got;
        memcpy(out + got, ram_at(gpa), chunk);
        if (cfg.profile_compile_inputs)
            compile_inputs_read(cur, out + got, chunk, gpa);
        got += chunk;
    }
    return got;
}

// With several vCPUs a block is found the moment it exists, by vCPUs that may already have seen a later store. So its bytes must be read
// protected. A writer clears the mark before it takes the translator lock to kill, so a mark seen here means any later store kills what this reads.
static bool frame_unprotected(u64 va, u64 *frame) {
    u64 gpa;
    if (ctx_ptr->vcpu_count < 2 || !fetch_walk(va, &gpa))
        return false;
    *frame = gpa & ~0xfffULL;
    return !(__atomic_load_n(&cfg.priv[OFF_PAGEINFO + (gpa >> 12)], __ATOMIC_ACQUIRE) & PI_CODE);
}

// ---- Liveness ----
static int insn_reads(const Insn *in) {
    int r = in->reads;
    if (tr_precise_flags && in->memop)
        r = F_ARITH; // a fault here shows every flag in the x86 exception frame
    return r;
}

// Which flags can be read from `rip` on before being overwritten. Only looks inside the page `page`: anything else can change
// without invalidating the block asking, so it counts as all live.
// Use the instructions this block will actually emit when a local branch or
// loop returns into it. Apart from avoiding repeated decoding/page walks, this
// keeps its flag analysis consistent with that decoded input. Nothing survives
// this translation: other targets still go through the normal tracked fetch.
static void flags_decode(u64 rip, Insn *out, const Insn *block, int count) {
    int lo = 0, hi = count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (block[mid].rip < rip)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < count && block[lo].rip == rip)
        *out = block[lo];
    else
        x86_decode(rip, out);
}

static int flags_needed_at(u64 rip, u64 page, int depth, const Insn *block, int count) {
    int need = 0, written = 0;
    for (int i = 0; i < 16; i++) {
        if ((rip & ~0xfffULL) != page || ((rip + 15) & ~0xfffULL) != page)
            return need | (F_ARITH & ~written);
        Insn in;
        flags_decode(rip, &in, block, count);
        need |= insn_reads(&in) & ~written;
        written |= in.writes;
        if ((written & F_ARITH) == F_ARITH)
            return need;
        if (in.op == OP_JCC) {
            if (!depth)
                return need | (F_ARITH & ~written);
            return need | ((flags_needed_at(in.target, page, depth - 1, block, count) | flags_needed_at(in.next, page, depth - 1, block, count)) & ~written);
        }
        if (in.op == OP_JMP) {
            rip = in.target;
            continue;
        }
        if (insn_is_terminator(&in) || in.op == OP_CALL || in.op == OP_CALLI || in.op == OP_JRCXZ)
            return need | (F_ARITH & ~written);
        rip = in.next;
    }
    return need | (F_ARITH & ~written);
}

// ---- Stubs ----
typedef struct {
    u32 *site; // the branch to fix up, or NULL for a plain fall-through stub
    u64 target;
    int kind; // SVC_DIRECT, SVC_JCC, SVC_CALL
    int form; // 0 b.cond/cbz (19-bit), 1 b/bl (26-bit), 2 tbz (unused)
} Pending;
static Pending pend[MAX_PENDING];
static int pend_count;

typedef struct {
    u32 *site;
    int target_idx;
    int form; // 0: 19-bit b.cond/cbz, 1: 26-bit b, 2: 14-bit tbz
} FwdFix;
static FwdFix fwd_fix[MAX_FWD_FIX];
static int fwd_count;

static void add_fwd(u32 *site, int target_idx, int form) {
    if (fwd_count < MAX_FWD_FIX) {
        fwd_fix[fwd_count].site = site;
        fwd_fix[fwd_count].target_idx = target_idx;
        fwd_fix[fwd_count].form = form;
        fwd_count++;
    }
}

static inline bool use_native_l1(int cpl) {
    return cpl == 3 && !tr_no_l1_lookup;
}

typedef struct {
    PcMap *dst;
    u32 *n;
    u32 cap;
    u32 *start;
    u64 base_rip;
    bool overflow;
} TrX87PcMapCtx;

static void tr_x87_pcm_cb(void *vctx, u64 insn_rip) {
    TrX87PcMapCtx *c = (TrX87PcMapCtx *)vctx;
    if (*c->n >= c->cap) {
        c->overflow = true;
        return;
    }
    u16 aw = (u16)(tr_cc - c->start);
    if (*c->n > 0 && c->dst[*c->n - 1].arm_word == aw) {
        c->dst[*c->n - 1].rip_off = (u16)(insn_rip - c->base_rip);
        return;
    }
    c->dst[*c->n].arm_word = aw;
    c->dst[*c->n].rip_off = (u16)(insn_rip - c->base_rip);
    (*c->n)++;
}

static void emit_control(const Insn *in, int idx, int live_after);
static void tr_x87_call_cb(void *vctx, const Insn *in, int idx) {
    (void)vctx;
    emit_control(in, idx, 0);
}

void emit_stop(u64 rip, const char *why) {
    compile_inputs_reject(TR_CI_UNSUPPORTED);
    (void)rip;
    u32 idx = stop_reason_count;
    for (u32 i = 0; i < stop_reason_count; i++)
        if (stop_reasons[i] == why || !strcmp(stop_reasons[i], why)) {
            idx = i;
            break;
        }
    if (idx == stop_reason_count && stop_reason_count < 4096)
        stop_reasons[stop_reason_count++] = why;
    svc(SVC_STOP);
    E(idx);
}

const char *tr_stop_reason(uint32_t index) { return index < stop_reason_count ? stop_reasons[index] : "?"; }

static void add_pending(u32 *site, u64 target, int kind, int form) {
    pend[pend_count].site = site;
    pend[pend_count].target = target;
    pend[pend_count].kind = kind;
    pend[pend_count].form = form;
    pend_count++;
}
bool tr_can_add_pending(void) { return pend_count < MAX_PENDING - 4; }
void tr_add_pending(u32 *site, u64 target, int kind, int form) { add_pending(site, target, kind, form); }

// Reserves a b.cond/cbz/b word to be resolved to a stub at the block end.
static void stub_lit(u64 target) {
    E((u32)target);
    E((u32)(target >> 32));
}

#define MAX_L1_MISS 64
typedef struct {
    u32 *cbz_rip;
    u32 *cbz0;
    u32 *cbz_base;
    u32 *cbnz_tag;
    u32 *cbnz_recheck;
    u32 *br_site;
    bool is_call;
    bool is_hash_inline;
} L1MissSite;
static L1MissSite l1_miss[MAX_L1_MISS];
static int l1_miss_count;

// Inline 128K view-hash fast probe matching _stub_lookup (keeps per-site br/blr for Apple indirect BTB
// and enforces tear-free key->arm->key address-dependent ordering + M3/M4 code_gen ISB check).
static L1MissSite *emit_inline_hash_probe(bool is_call) {
    _Static_assert(HASH_ENTRIES == (1ULL << 17), "inline hash probe assumes 128K hash table");
    tr_ad_cache_forget();
    L1MissSite *m = &l1_miss[l1_miss_count++];
    m->is_call = is_call;
    m->is_hash_inline = true;
    m->br_site = NULL;
    m->cbnz_recheck = NULL;
    m->cbz_rip = tr_cc;
    cbz(0, 1, S0, 0);                                                   // cbz x16, L_miss (rip==0 must never match empty slot with stale arm)
    bool need_sync = ctx_ptr->vcpu_count > 1;
    if (need_sync)
        ldst(1, 8, S4, (Addr){.base = CTX, .imm = CTX_CODE_SYNCED_OFFSET});
    logic_sh(1, 2, 0, S1, S0, S0, 1, 16);                               // eor x17, x16, x16, lsr #16
    bitfield(1, 2, S1, S1, 60, 16);                                     // ubfiz x17, x17, #4, #17 ((h & 0x1FFFF) << 4)
    add_reg(1, 0, 0, S3, R_HASH, S1, 0);                                // add x23, x19, x17
    if (need_sync) {
        ldst(1, 8, AD, (Addr){.base = S3, .imm = 0});                   // ldr x20, [x23]
        logic_reg(1, 2, 0, AD, AD, S0);                                 // eor x20, x20, x16
        m->cbnz_tag = tr_cc;
        cbz(1, 1, AD, 0);                                               // cbnz x20, L_miss
        add_reg(1, 0, 0, S3, S3, AD, 0);                                // add x23, x23, x20 (addr dep key -> arm)
        ldst(1, 8, S2, (Addr){.base = S3, .imm = 8});                   // ldr x22, [x23, #8]
        m->cbz0 = tr_cc;
        cbz(0, 1, S2, 0);                                               // cbz x22, L_miss
        logic_reg(1, 2, 0, AD, S2, S2);                                 // eor x20, x22, x22 (addr dep arm -> key2)
        add_reg(1, 0, 0, AD, S3, AD, 0);                                // add x20, x23, x20
        ldst(1, 8, AD, (Addr){.base = AD, .imm = 0});                   // ldr x20, [x20]
        logic_reg(1, 2, 0, AD, AD, S0);                                 // eor x20, x20, x16
        m->cbnz_recheck = tr_cc;
        cbz(1, 1, AD, 0);                                               // cbnz x20, L_miss
        logic_reg(1, 2, 0, S3, S2, S2);                                 // address dependency on x22
        add_reg(1, 0, 0, S3, CTX, S3, 0);
        ldst(1, 8, S1, (Addr){.base = S3, .imm = CTX_CODE_GEN_OFFSET});
        logic_reg(1, 2, 0, S3, S4, S1);
        m->cbz_base = tr_cc;
        cbz(1, 1, S3, 0);                                               // cbnz x23, L_miss
    } else {
        E(0xA9400000u | (u32)S2 << 10 | (u32)S3 << 5 | (u32)AD);        // ldp x20, x22, [x23]
        logic_reg(1, 2, 0, S3, AD, S0);                                 // eor x23, x20, x16
        m->cbnz_tag = tr_cc;
        cbz(1, 1, S3, 0);                                               // cbnz x23, L_miss
        m->cbz0 = tr_cc;
        cbz(0, 1, S2, 0);                                               // cbz x22, L_miss
        m->cbz_base = NULL;
    }
    return m;
}

static void emit_indirect_tail(void) {
    // x16 holds the x86 target. Lookup returns the translation in x22, and the branch stays here so that each site has
    // its own predictor entry. Using shared STUB_OFF_LOOKUP_L1_FAST keeps I-cache compact at indirect calls/jumps.
    if (0 && use_native_l1(tr_cpl) && !tr_single_step && l1_miss_count < MAX_L1_MISS) {
        L1MissSite *m = &l1_miss[l1_miss_count++];
        m->is_call = false;
        m->is_hash_inline = false;
        m->br_site = NULL;
        m->cbz_rip = NULL;
        m->cbnz_recheck = NULL;
        m->cbz0 = tr_cc;
        cbz(0, 1, S0, 0);
        Addr al1 = {.base = CTX, .imm = (i64)__builtin_offsetof(EngineCtx, l1_cache_va)};
        ldst(1, 8, AD, al1);
        m->cbz_base = tr_cc;
        cbz(0, 1, AD, 0);
        logic_sh(1, 2, 0, S1, S0, S0, 1, 4);   // eor x17, x16, x16, lsr #4
        bitfield(1, 2, S1, S1, 60, 11);        // ubfiz x17, x17, #4, #12
        add_reg(1, 0, 0, AD, AD, S1, 0);       // add x20, x20, x17
        E(0xA9400000u | (u32)S3 << 10 | (u32)AD << 5 | S2); // ldp x22, x23, [x20]
        logic_reg(1, 2, 0, S3, S3, S0);        // eor x23, x23, x16
        m->cbnz_tag = tr_cc;
        cbz(1, 1, S3, 0);                      // cbnz x23, L_miss
        br(S2);
        return;
    }
    if (!use_native_l1(tr_cpl) && !tr_single_step && !tr_no_inline_hash && l1_miss_count < MAX_L1_MISS) {
        emit_inline_hash_probe(false);
        br(S2);
        return;
    }
    u64 stub_va = use_native_l1(tr_cpl)
                      ? STUB(PRIV_VA + OFF_STUBS + STUB_OFF_LOOKUP_L1_FAST)
                      : STUB(tr_stub_lookup);
    bl_rel((int)((i64)(stub_va - tr_cc_va(tr_cc)) / 4));
    br(S2);
}

static const Insn *block_insns;
static u32 *insn_arm[MAX_INSNS];
static int insn_total;

typedef struct {
    u32 *site;
    int form;
} PeelFix;
static bool tr_peel_pass0;
static u64 tr_peel_loop_rip;
static int tr_peel_phase_lo;
static PeelFix peel_fix[16];
static int peel_fix_count;

static inline bool try_add_peel_fix(u32 *site, u64 target, int form) {
    if (tr_peel_pass0 && target == tr_peel_loop_rip && peel_fix_count < 16) {
        peel_fix[peel_fix_count++] = (PeelFix){site, form};
        return true;
    }
    return false;
}

// If target is an instruction already emitted in this block phase, returns where.
static u32 *internal_target(u64 target, int upto) {
    if (tr_peel_pass0 && target == tr_peel_loop_rip)
        return NULL;
    for (int i = tr_peel_phase_lo; i <= upto && i < insn_total; i++)
        if (block_insns[i].rip == target)
            return insn_arm[i];
    return NULL;
}

static int forward_target_idx(u64 target, int from_idx) {
    for (int i = from_idx + 1; i < insn_total; i++)
        if (block_insns[i].rip == target)
            return i;
    return -1;
}

u32 *tr_internal_target(u64 target, int upto) { return internal_target(target, upto); }

static void emit_branch_cond_target(u64 target, int idx, int acc) {
    u32 *back = internal_target(target, idx);
    int fwd = back ? -1 : forward_target_idx(target, idx);
    if (try_add_peel_fix(tr_cc, target, 0)) {
        b_cond(acc, 0);
    } else if (back) {
        b_cond(acc, (int)(back - tr_cc));
    } else if (fwd >= 0 && fwd_count < MAX_FWD_FIX) {
        add_fwd(tr_cc, fwd, 0);
        b_cond(acc, 0);
    } else {
        add_pending(tr_cc, target, SVC_JCC, 0);
        b_cond(acc, 0);
    }
}

static void emit_branch_cbz_target(u64 target, int idx, int nz, int sf, int rt) {
    u32 *back = internal_target(target, idx);
    int fwd = back ? -1 : forward_target_idx(target, idx);
    if (try_add_peel_fix(tr_cc, target, 0)) {
        cbz(nz, sf, rt, 0);
    } else if (back) {
        cbz(nz, sf, rt, (int)(back - tr_cc));
    } else if (fwd >= 0 && fwd_count < MAX_FWD_FIX) {
        add_fwd(tr_cc, fwd, 0);
        cbz(nz, sf, rt, 0);
    } else {
        add_pending(tr_cc, target, SVC_JCC, 0);
        cbz(nz, sf, rt, 0);
    }
}

static bool can_emit_branch_tbz_target(u64 target, int idx, const Insn *list) {
    if (tr_peel_pass0 && target == tr_peel_loop_rip && peel_fix_count < 16)
        return true;
    u32 *back = internal_target(target, idx);
    if (back)
        return (back - tr_cc) >= -8190 && (back - tr_cc) < 8190;
    int fwd = forward_target_idx(target, idx);
    if (fwd >= 0 && (fwd - idx) <= 48 && fwd_count < MAX_FWD_FIX) {
        for (int fk = idx + 1; fk < fwd; fk++) {
            u8 fop = list[fk].op;
            if (fop == OP_VEX || fop == OP_BMI || fop == OP_SSE || fop == OP_X87 || fop == OP_STRING)
                return false;
        }
        return true;
    }
    return false;
}

static bool try_emit_branch_tbz_target(u64 target, int idx, int nz, int rt, int bit, const Insn *list) {
    u32 *back = internal_target(target, idx);
    int fwd = back ? -1 : forward_target_idx(target, idx);
    if (try_add_peel_fix(tr_cc, target, 2)) {
        tbz(nz, rt, bit, 0);
        return true;
    }
    if (back && (back - tr_cc) >= -8192 && (back - tr_cc) < 8192) {
        tbz(nz, rt, bit, (int)(back - tr_cc));
        return true;
    }
    if (fwd >= 0 && (fwd - idx) <= 48 && fwd_count < MAX_FWD_FIX) {
        for (int fk = idx + 1; fk < fwd; fk++) {
            u8 fop = list[fk].op;
            if (fop == OP_VEX || fop == OP_BMI || fop == OP_SSE || fop == OP_X87 || fop == OP_STRING)
                return false;
        }
        add_fwd(tr_cc, fwd, 2);
        tbz(nz, rt, bit, 0);
        return true;
    }
    return false;
}

static inline int fcmp_x86_to_arm_cc(int cc) {
    switch (cc) {
        case 2: return 11;  // B/C -> LT (ordered < or unordered)
        case 3: return 10;  // AE/NC -> GE (ordered >=)
        case 6: return 13;  // BE -> LE (ordered <= or unordered)
        case 7: return 12;  // A -> GT (ordered >)
        case 10: return 6;  // P -> VS (unordered)
        case 11: return 7;  // NP -> VC (ordered)
        default: return -1;
    }
}

static void emit_monitor_op(const Insn *in);

static void emit_branch_cbz_target(u64 target, int idx, int nz, int sf, int rt);
static bool can_emit_branch_tbz_target(u64 target, int idx, const Insn *list);
static bool try_emit_branch_tbz_target(u64 target, int idx, int nz, int rt, int bit, const Insn *list);

static void emit_parity_branch_from(int src_r, int cc, u64 target, int idx, const Insn *list) {
    if (tr_has_cssc) {
        ubfx(0, S4, src_r, 0, 8);
        cnt(0, S4, S4);
        int nz = (cc == 10) ? 0 : 1;
        if (can_emit_branch_tbz_target(target, idx, list) &&
            try_emit_branch_tbz_target(target, idx, nz, S4, 0, list))
            return;
        ubfx(0, S4, S4, 0, 1);
        emit_branch_cbz_target(target, idx, nz, 0, S4);
        return;
    }
    tr_emit_parity_raw_bit0(S4, src_r);
    int nz = (cc == 10) ? 1 : 0;
    if (can_emit_branch_tbz_target(target, idx, list) &&
        try_emit_branch_tbz_target(target, idx, nz, S4, 0, list))
        return;
    ubfx(0, S4, S4, 0, 1);
    emit_branch_cbz_target(target, idx, nz, 0, S4);
}

static void emit_control(const Insn *in, int idx, int live_after) {
    switch (in->op) {
        case OP_JCC: {
            u32 *back = internal_target(in->target, idx);
            int fwd = back ? -1 : forward_target_idx(in->target, idx);
            int acc = x86_to_arm_cc[in->cc];
            if (acc < 0) {
                if (can_emit_branch_tbz_target(in->target, idx, block_insns)) {
                    emit_parity_branch_from(R_PF, in->cc, in->target, idx, block_insns);
                    break;
                }
                if (tr_has_cssc) {
                    emit_parity_branch_from(R_PF, in->cc, in->target, idx, block_insns);
                    break;
                }
                emit_parity(S4);
                emit_branch_cbz_target(in->target, idx, in->cc == 10 ? 1 : 0, 0, S4);
            } else if (try_add_peel_fix(tr_cc, in->target, 0)) {
                b_cond(acc, 0);
            } else if (back) {
                b_cond(acc, (int)(back - tr_cc));
            } else if (fwd >= 0 && fwd_count < MAX_FWD_FIX) {
                add_fwd(tr_cc, fwd, 0);
                b_cond(acc, 0);
            } else {
                add_pending(tr_cc, in->target, SVC_JCC, 0);
                b_cond(acc, 0);
            }
            break;
        }
        case OP_JRCXZ: {
            u32 *back = internal_target(in->target, idx);
            int fwd = back ? -1 : forward_target_idx(in->target, idx);
            int sub = in->sub;
            int sf = in->addr32 ? 0 : 1; // with 67h the count is ecx
            if (in->addr16) { // 32-bit code with 67h: the count is cx, and ecx's top half stays
                if (sub >= 2) {
                    add_imm(0, 1, 0, S0, 1, 1);
                    bfi(1, 1, S0, 0, 16);
                }
                ubfx(0, S0, 1, 0, 16);
                u32 *over = 0;
                if (sub >= 3) {
                    over = tr_cc;
                    b_cond(sub == 3 ? 1 : 0, 0);
                }
                if (try_add_peel_fix(tr_cc, in->target, 0)) {
                } else if (!back) {
                    if (fwd >= 0 && fwd_count < MAX_FWD_FIX)
                        add_fwd(tr_cc, fwd, 0);
                    else
                        add_pending(tr_cc, in->target, SVC_JCC, 0);
                }
                cbz(sub >= 2, 0, S0, back ? (int)(back - tr_cc) : 0);
                if (over)
                    *over |= ((u32)(tr_cc - over) & 0x7ffff) << 5;
                break;
            }
            if (sub >= 2)
                add_imm(sf, 1, 0, 1, 1, 1);
            if (sub == 0 || sub == 1) {
                if (try_add_peel_fix(tr_cc, in->target, 0)) {
                } else if (!back) {
                    if (fwd >= 0 && fwd_count < MAX_FWD_FIX)
                        add_fwd(tr_cc, fwd, 0);
                    else
                        add_pending(tr_cc, in->target, SVC_JCC, 0);
                }
                cbz(0, sub == 1 ? 0 : 1, 1, back ? (int)(back - tr_cc) : 0);
            } else if (sub == 2) {
                if (try_add_peel_fix(tr_cc, in->target, 0)) {
                } else if (!back) {
                    if (fwd >= 0 && fwd_count < MAX_FWD_FIX)
                        add_fwd(tr_cc, fwd, 0);
                    else
                        add_pending(tr_cc, in->target, SVC_JCC, 0);
                }
                cbz(1, sf, 1, back ? (int)(back - tr_cc) : 0);
            } else {
                u32 *over = tr_cc;
                b_cond(sub == 3 ? 1 : 0, 0); // loope leaves when ZF is clear, loopne when it is set
                if (try_add_peel_fix(tr_cc, in->target, 0)) {
                } else if (!back) {
                    if (fwd >= 0 && fwd_count < MAX_FWD_FIX)
                        add_fwd(tr_cc, fwd, 0);
                    else
                        add_pending(tr_cc, in->target, SVC_JCC, 0);
                }
                cbz(1, sf, 1, back ? (int)(back - tr_cc) : 0);
                *over |= ((u32)(tr_cc - over) & 0x7ffff) << 5;
            }
            break;
        }
        case OP_JMP: {
            if (idx + 1 < insn_total && block_insns[idx + 1].rip == in->target)
                break; // followed same-page forward jump: falls straight into the next emitted instruction
            u32 *back = internal_target(in->target, idx);
            int fwd = back ? -1 : forward_target_idx(in->target, idx);
            if (try_add_peel_fix(tr_cc, in->target, 1)) {
                b_rel(0);
            } else if (back) {
                b_rel((int)(back - tr_cc));
            } else if (fwd >= 0 && fwd_count < MAX_FWD_FIX) {
                add_fwd(tr_cc, fwd, 1);
                b_rel(0);
            } else {
                add_pending(tr_cc, in->target, SVC_DIRECT, 1);
                b_rel(0);
            }
            break;
        }
        case OP_CALL: {
            // Guest push first (it can fault), shadow pair next, then a real bl so that the matching ret is predicted.
            movimm(S0, in->next);
            if (tr_compat)
                E(0xB8000C00u | ((u32)-4 & 0x1ff) << 12 | 4 << 5 | S0);
            else
                E(0xF8000C00u | ((u32)-8 & 0x1ff) << 12 | 4 << 5 | S0);
            adr_words(S1, 3);
            E(0xA9800000u | ((u32)-2 & 0x7f) << 15 | S1 << 10 | RS << 5 | S0); // stp x16, x17, [x26, #-16]!
            add_pending(tr_cc, in->target, SVC_CALL, 1);
            bl_rel(0);
            break;
        }
        case OP_CALLI: {
            if (in->rm_reg)
                mov_reg(1, S0, in->rm);
            else
                ldst(1, in->sz, S0, addr_prepare(in, in->sz));
            movimm(S1, in->next);
            if (tr_compat)
                E(0xB8000C00u | ((u32)-4 & 0x1ff) << 12 | 4 << 5 | S1);
            else
                E(0xF8000C00u | ((u32)-8 & 0x1ff) << 12 | 4 << 5 | S1);
            if (0 && use_native_l1(tr_cpl) && !tr_single_step && l1_miss_count < MAX_L1_MISS) {
                u32 *adr_site = tr_cc;
                adr_words(AD, 0);
                E(0xA9800000u | ((u32)-2 & 0x7f) << 15 | AD << 10 | RS << 5 | S1);
                L1MissSite *m = &l1_miss[l1_miss_count++];
                m->is_call = true;
                m->is_hash_inline = false;
                m->cbz_rip = NULL;
                m->cbnz_recheck = NULL;
                m->cbz0 = tr_cc;
                cbz(0, 1, S0, 0);
                Addr al1 = {.base = CTX, .imm = (i64)__builtin_offsetof(EngineCtx, l1_cache_va)};
                ldst(1, 8, AD, al1);
                m->cbz_base = tr_cc;
                cbz(0, 1, AD, 0);
                logic_sh(1, 2, 0, S1, S0, S0, 1, 4);   // eor x17, x16, x16, lsr #4
                bitfield(1, 2, S1, S1, 60, 11);        // ubfiz x17, x17, #4, #12
                add_reg(1, 0, 0, AD, AD, S1, 0);       // add x20, x20, x17
                E(0xA9400000u | (u32)S3 << 10 | (u32)AD << 5 | S2); // ldp x22, x23, [x20]
                logic_reg(1, 2, 0, S3, S3, S0);        // eor x23, x23, x16
                m->cbnz_tag = tr_cc;
                cbz(1, 1, S3, 0);                      // cbnz x23, L_miss
                m->br_site = tr_cc;
                E(0xD63F0000u | S2 << 5);              // blr x22
                int pad_words = (int)(tr_cc - adr_site);
                *adr_site |= ((u32)pad_words & 0x7ffffu) << 5;
            } else if (!use_native_l1(tr_cpl) && !tr_single_step && !tr_no_inline_hash && l1_miss_count < MAX_L1_MISS) {
                u32 *adr_site = tr_cc;
                adr_words(AD, 0);
                E(0xA9800000u | ((u32)-2 & 0x7f) << 15 | AD << 10 | RS << 5 | S1);
                L1MissSite *m = emit_inline_hash_probe(true);
                m->br_site = tr_cc;
                E(0xD63F0000u | S2 << 5); // blr x22
                int pad_words = (int)(tr_cc - adr_site);
                *adr_site |= ((u32)pad_words & 0x7ffffu) << 5;
            } else {
                tr_ad_cache_forget();
                adr_words(AD, 4);
                E(0xA9800000u | ((u32)-2 & 0x7f) << 15 | AD << 10 | RS << 5 | S1);
                u64 stub_va = use_native_l1(tr_cpl)
                                  ? STUB(PRIV_VA + OFF_STUBS + STUB_OFF_LOOKUP_L1_FAST)
                                  : STUB(tr_stub_lookup);
                bl_rel((int)((i64)(stub_va - tr_cc_va(tr_cc)) / 4));
                E(0xD63F0000u | S2 << 5); // blr x22
            }
            // landing pad: the next instruction
            break;
        }
        case OP_JMPI:
            if (in->rm_reg)
                mov_reg(1, S0, in->rm);
            else
                ldst(1, in->sz, S0, addr_prepare(in, in->sz));
            emit_indirect_tail();
            tr_ad_cache_forget();
            break;
        case OP_RET: {
            // shortcut: post-index leaves esp past 4 GB for a stack at the very top of memory. No XNU process has one, as the commpage sits there
            if (tr_compat)
                E(0xB8400400u | 4 << 12 | 4 << 5 | S0); // ldr w16, [x4], #4
            else
                E(0xF8400400u | 8 << 12 | 4 << 5 | S0); // ldr x16, [x4], #8
            if (in->imm) {
                if (in->imm < 4096)
                    add_imm(!tr_compat, 0, 0, 4, 4, (u32)in->imm);
                else {
                    movimm(S1, (u64)in->imm);
                    add_reg(!tr_compat, 0, 0, 4, 4, S1, 0);
                }
            }
            u64 ret_va = use_native_l1(tr_cpl)
                             ? STUB(PRIV_VA + OFF_STUBS + STUB_OFF_RET_MISS_L1)
                             : STUB(tr_stub_ret_miss);
            if (cfg.no_return_prediction) { // the guest's value decides, by lookup
                b_rel((int)((i64)(ret_va - tr_cc_va(tr_cc)) / 4));
                break;
            }
            E(0xA8C00000u | 2 << 15 | LR << 10 | RS << 5 | S1); // ldp x17, x30, [x26], #16
            logic_reg(1, 2, 0, S1, S1, S0);
            cbz(1, 1, S1, 2);
            ret_reg(LR);
            b_rel((int)((i64)(ret_va - tr_cc_va(tr_cc)) / 4));
            break;
        }
        default:
            break;
    }
    (void)live_after;
}

// Patch helper: resolves a forward reference.
static void fix(u32 *site, int form, u32 *to) {
    i64 d = to - site;
    if (form == 0)
        *site = (*site & ~(0x7ffffu << 5)) | ((u32)d & 0x7ffff) << 5;
    else if (form == 2)
        *site = (*site & ~(0x3fffu << 5)) | ((u32)d & 0x3fff) << 5;
    else
        *site = (*site & 0xFC000000u) | ((u32)d & 0x3ffffff);
}

static u32 *get_or_alloc_island(int bank, HostBlock *to, u64 arm) {
    int slot = bank == 1 ? 1 : 0;
    if (to && to->island_word[slot])
        return cc_base + to->island_word[slot];
    u32 *isl_end = cc_base + (bank_stubs_off(bank) + STUBS_BYTES - OFF_CC) / 4;
    if (island_cursor[bank] + 3 > isl_end)
        return NULL;
    u32 *isl = island_cursor[bank];
    u64 isl_va = tr_cc_va(isl);
    i64 page_delta = (i64)((arm & ~0xfffULL) - (isl_va & ~0xfffULL)) >> 12;
    if (page_delta < -(1 << 20) || page_delta >= (1 << 20))
        return NULL;
    u32 imm = (u32)page_delta;
    isl[0] = 0x90000000u | ((imm & 3u) << 29) | (((imm >> 2) & 0x7ffffu) << 5) | S0; // adrp x16, arm_page
    isl[1] = (1u << 31) | (0x11u << 24) | ((u32)(arm & 0xfffu) << 10) | (S0 << 5) | S0; // add x16, x16, #off
    isl[2] = 0xD61F0000u | (S0 << 5); // br x16
    island_cursor[bank] = isl + 3;
    sys_icache_invalidate(isl, 12);
    code_published();
    if (to)
        to->island_word[slot] = (u32)(isl - cc_base);
    return isl;
}

// ---- Cold-Path Deferred Flag Reconstruction (FlagDeopt) ----
static inline void commit_deopt_slot(bool *active, FlagDeopt *cur, u32 *cnt, u32 *used,
                                     u32 first_part, u32 max_part, const u32 *start) {
    if (!*active)
        return;
    u32 hi_word = (u32)(tr_cc - start);
    if (hi_word > cur->arm_lo && hi_word <= 65535u &&
        *cnt < 255u && *used < first_part + max_part) {
        cur->arm_hi = (u16)hi_word;
        flag_deopt[(*used)++] = *cur;
        (*cnt)++;
    }
    *active = false;
}

static bool can_defer_flag_insn(const Insn *in, FlagDeopt *out) {
    if (in->lock || (in->sz != 4 && in->sz != 8) || in->high_reg || in->high_rm)
        return false;
    memset(out, 0, sizeof *out);
    out->sz = in->sz;
    if (!in->rm_reg) {
        if (in->op == OP_INCDEC && !in->to_reg) {
            out->op = (in->sub == 0) ? FDEOPT_INC : FDEOPT_DEC;
            out->flags = FDEOPT_F_IMM | FDEOPT_F_MEMVAL;
            out->imm = 1;
            return true;
        }
        if (in->op == OP_ALU && in->to_reg && in->reg < 16) {
            if (in->sub == ALU_AND || in->sub == ALU_OR || in->sub == ALU_XOR) {
                out->op = FDEOPT_LOGIC;
                out->dst = in->reg;
                return true;
            }
            if (in->sub == ALU_ADD || in->sub == ALU_SUB) {
                out->op = (in->sub == ALU_ADD) ? FDEOPT_ADD : FDEOPT_SUB;
                out->dst = in->reg;
                out->src = FDEOPT_REG_AF;
                return true;
            }
            return false;
        }
        if (in->op == OP_ALU && !in->to_reg &&
            (in->sub == ALU_AND || in->sub == ALU_OR || in->sub == ALU_XOR ||
             in->sub == ALU_ADD || in->sub == ALU_SUB)) {
            out->op = (in->sub == ALU_ADD) ? FDEOPT_ADD :
                      (in->sub == ALU_SUB) ? FDEOPT_SUB : FDEOPT_LOGIC;
            out->flags = FDEOPT_F_MEMVAL | (in->has_imm ? FDEOPT_F_IMM : 0);
            out->src = in->reg;
            out->imm = (i32)in->imm;
            return in->has_imm || out->src < 16;
        }
        return false;
    }
    if (in->memop)
        return false;
    if (in->op == OP_INCDEC) {
        out->op = (in->sub == 0) ? FDEOPT_INC : FDEOPT_DEC;
        out->dst = in->rm;
        out->flags = FDEOPT_F_IMM;
        out->imm = 1;
        return out->dst < 16;
    }
    if (in->op == OP_SHIFT) {
        if (in->rm >= 16)
            return false;
        if (in->sub == SH_ROL || in->sub == SH_ROR) {
            if (in->memop || !in->has_imm || in->by_cl)
                return false;
            int n = (int)(in->imm & (in->sz == 8 ? 63 : 31));
            if (n == 0)
                return false;
            out->op = (in->sub == SH_ROL) ? FDEOPT_ROL : FDEOPT_ROR;
            out->dst = in->rm;
            out->flags = FDEOPT_F_IMM;
            out->imm = n;
            return true;
        }
        if (in->sub < SH_SHL)
            return false;
        int kind = (in->sub == SH_SAL) ? SH_SHL : in->sub;
        if (in->by_cl) {
            if (in->rm == 1)
                return false;
            out->op = (kind == SH_SHL) ? FDEOPT_SHL_CL : (kind == SH_SHR) ? FDEOPT_SHR_CL : FDEOPT_SAR_CL;
            out->dst = in->rm;
            out->src = 1;
            out->flags = FDEOPT_F_OLD_PF;
            return true;
        }
        if (!in->has_imm)
            return false;
        int n = (int)(in->imm & (in->sz == 8 ? 63 : 31));
        if (n == 0)
            return false;
        out->op = (kind == SH_SHL) ? FDEOPT_SHL : (kind == SH_SHR) ? FDEOPT_SHR : FDEOPT_SAR;
        out->dst = in->rm;
        out->flags = FDEOPT_F_OLD_PF;
        out->imm = n;
        return true;
    }
    if (in->op == OP_IMUL) {
        if (!in->has_imm)
            return false;
        if (imul32_imm_no_ovf(in)) {
            out->op = FDEOPT_IMUL_NO_OVF;
            out->flags = FDEOPT_F_IMM;
            return true;
        }
        if (in->reg != in->rm && in->reg < 16 && in->rm < 16) {
            out->op = FDEOPT_IMUL;
            out->dst = in->reg;
            out->src = in->rm;
            out->flags = FDEOPT_F_IMM;
            out->imm = (i32)in->imm;
            return true;
        }
        return false;
    }
    if (in->op != OP_ALU)
        return false;
    u8 op = 0;
    if (in->sub == ALU_AND || in->sub == ALU_OR || in->sub == ALU_XOR)
        op = FDEOPT_LOGIC;
    else if (in->sub == ALU_ADD)
        op = FDEOPT_ADD;
    else if (in->sub == ALU_SUB)
        op = FDEOPT_SUB;
    else
        return false;
    out->op = op;
    if (in->to_reg) {
        out->dst = in->reg;
        out->src = in->rm;
    } else if (in->has_imm) {
        out->dst = in->rm;
        out->flags = FDEOPT_F_IMM;
        out->imm = (i32)in->imm;
    } else {
        out->dst = in->rm;
        out->src = in->reg;
    }
    // FDEOPT_ADD/SUB reconstruct old_dst from new_dst and src; if src aliases dst, old src is lost.
    if ((op == FDEOPT_ADD || op == FDEOPT_SUB) && !(out->flags & FDEOPT_F_IMM) && out->dst == out->src)
        return false;
    return out->dst < 16 && ((out->flags & FDEOPT_F_IMM) || out->src < 16);
}

static bool build_cmp_test_deopt(const Insn *in, FlagDeopt *out, u8 *mem_save) {
    *mem_save = 0;
    if (in->lock || (in->sz != 4 && in->sz != 8) || in->high_reg || in->high_rm || in->op != OP_ALU)
        return false;
    memset(out, 0, sizeof *out);
    out->sz = in->sz;
    if (in->sub == ALU_TEST) {
        if (in->memop || !in->rm_reg)
            return false;
        if (!in->has_imm && in->reg == in->rm) {
            out->op = FDEOPT_LOGIC;
            out->dst = in->rm;
            return out->dst < 16;
        }
        out->op = FDEOPT_LOGIC;
        out->flags = FDEOPT_F_CMP | (in->has_imm ? FDEOPT_F_IMM : 0);
        if (in->to_reg) {
            out->dst = in->reg;
            out->src = in->rm;
        } else if (in->has_imm) {
            out->dst = in->rm;
            out->imm = (i32)in->imm;
        } else {
            out->dst = in->rm;
            out->src = in->reg;
        }
        return out->dst < 16 && ((out->flags & FDEOPT_F_IMM) || out->src < 16);
    }
    if (in->sub == ALU_CMP) {
        out->op = FDEOPT_SUB;
        out->flags = FDEOPT_F_CMP;
        if (!in->rm_reg && !in->to_reg) {
            *mem_save = 1;
            out->dst = FDEOPT_REG_PF;
            if (in->has_imm) {
                out->flags |= FDEOPT_F_IMM;
                out->imm = (i32)in->imm;
                return true;
            }
            out->src = in->reg;
            return out->src < 16;
        }
        if (!in->rm_reg && in->to_reg && !in->has_imm) {
            *mem_save = 2;
            out->dst = in->reg;
            out->src = FDEOPT_REG_AF;
            return out->dst < 16;
        }
        if (in->memop || !in->rm_reg)
            return false;
        if (in->to_reg) {
            out->dst = in->reg;
            out->src = in->rm;
        } else if (in->has_imm) {
            out->dst = in->rm;
            out->flags |= FDEOPT_F_IMM;
            out->imm = (i32)in->imm;
        } else {
            out->dst = in->rm;
            out->src = in->reg;
        }
        return out->dst < 16 && ((out->flags & FDEOPT_F_IMM) || out->src < 16);
    }
    return false;
}

static bool insn_may_write_gpr(const Insn *in, int r) {
    switch (in->op) {
        case OP_NOP:
        case OP_PREFETCH:
        case OP_CLFLUSH:
        case OP_FENCE:
        case OP_SERIALIZE:
            return false;
        case OP_RDPID:
            return in->rm == r;
        case OP_MOV:
        case OP_MOVZX:
        case OP_MOVSX:
        case OP_LEA:
        case OP_MOVBE: {
            if (in->op != OP_MOVBE && !in->to_reg) {
                if (!in->rm_reg)
                    return false;
                int dst = in->high_rm ? (in->rm - 4) : in->rm;
                return dst == r;
            }
            if (in->op == OP_MOVBE && !in->to_reg)
                return false;
            int dst = in->high_reg ? (in->reg - 4) : in->reg;
            return dst == r;
        }
        case OP_SSE:
            // Only memory stores or GPR-targeting SSE ops write GPRs; whitelist pure XMM forms.
            if (in->sub == 0 && (in->opc == 0x2C || in->opc == 0x2D || in->opc == 0x50 || in->opc == 0xD7 ||
                                 in->opc == 0xC5 || in->opc == 0x7E))
                return true;
            if (in->sub == 2 && (in->opc == 0x14 || in->opc == 0x15 || in->opc == 0x16 || in->opc == 0x17 ||
                                 in->opc == 0x20 || in->opc == 0x22))
                return true;
            return false;
        case OP_VEX:
            // Conservatively check VEX ops that can write a GPR (VPMOVMSKB, PEXTRB/W/D/Q, VMOVD r32, xmm).
            if (in->sub == 0 && (in->opc == 0xD7 || in->opc == 0x7E || in->opc == 0x50 || in->opc == 0x2C || in->opc == 0x2D))
                return true;
            if (in->sub == 2 && (in->opc == 0x14 || in->opc == 0x15 || in->opc == 0x16 || in->opc == 0x17))
                return true;
            return false;
        default:
            return true;
    }
}

static bool deopt_safe_middle_insn(const Insn *in, u8 deopt_op) {
    if (in->lock || in->writes != 0)
        return false;
    switch (in->op) {
        case OP_MOV:
        case OP_MOVZX:
        case OP_MOVSX:
        case OP_LEA:
        case OP_NOP:
        case OP_PREFETCH:
        case OP_CLFLUSH:
        case OP_FENCE:
        case OP_MOVBE:
        case OP_BSWAP:
            return true;
        case OP_SSE: {
            // INC/DEC and IMUL preserve existing flags (e.g. CF/NZCV); allow only pure FP/cvt ops proven never to touch NZCV.
            bool keep_spsr = (deopt_op == FDEOPT_INC || deopt_op == FDEOPT_DEC ||
                              deopt_op == FDEOPT_IMUL_NO_OVF || deopt_op == FDEOPT_IMUL ||
                              deopt_op == FDEOPT_ROL || deopt_op == FDEOPT_ROR);
            if (keep_spsr) {
                return in->sub == 0 && (in->opc == 0x10 || in->opc == 0x11 ||
                       in->opc == 0x58 || in->opc == 0x59 || in->opc == 0x5C ||
                       in->opc == 0x5E || in->opc == 0x2C || in->opc == 0x2D);
            }
            return in->sub != 5; // exclude non-SSE traps/sub=5 forms
        }
        case OP_VEX:
            if (deopt_op == FDEOPT_INC || deopt_op == FDEOPT_DEC ||
                deopt_op == FDEOPT_IMUL_NO_OVF || deopt_op == FDEOPT_IMUL ||
                deopt_op == FDEOPT_ROL || deopt_op == FDEOPT_ROR)
                return false;
            return true;
        default:
            return false;
    }
}

static bool is_uncond_flag_killer(const Insn *in, u8 need_writes) {
    if (in->lock || (in->writes & need_writes) != need_writes)
        return false;
    if (in->op == OP_ALU)
        return (in->sub != ALU_ADC && in->sub != ALU_SBB) || !(need_writes & F_C);
    if (in->op == OP_NEG)
        return true;
    if (in->op == OP_INCDEC)
        return !(need_writes & F_C);
    if (in->op == OP_SHIFT && !in->by_cl && in->has_imm &&
        (in->sub >= SH_SHL || in->sub == SH_ROL || in->sub == SH_ROR)) {
        int n = (int)(in->imm & (in->sz == 8 ? 63 : 31));
        if (n != 0 && !((in->sub == SH_ROL || in->sub == SH_ROR) && (need_writes & F_V) && n != 1))
            return true;
    }
    return false;
}

static inline bool is_uncond_term_op(u8 op);

static int find_flag_deopt_kill_ex(const Insn *list, int scan_start, int span_end, int ph_hi,
                                   const u8 *live_before, u64 page, const Insn *block_list, int count,
                                   u8 need_writes, bool has_prior_pf, bool has_prior_af,
                                   FlagDeopt *cand, bool *save_dst_pf, bool *save_src_af) {
    *save_dst_pf = false;
    *save_src_af = false;
    bool seen_memop = false;
    int kill_idx = -1;
    bool join_kill = false;
    for (int k = scan_start; k < span_end; k++) {
        const Insn *nk = &list[k];
        if (nk->reads & need_writes)
            return -1;
        if ((seen_memop || nk->memop) && k + 1 < span_end && tr_can_fuse_bt_adc0(nk, &list[k + 1])) {
            kill_idx = k;
            break;
        }
        if (nk->op == OP_CALL && nk->sub == 0) {
            seen_memop = true;
            if ((nk->target & ~0xfffULL) == page && ((nk->target + 15) & ~0xfffULL) == page &&
                flags_needed_at(nk->target, page, 2, block_list, count) == 0) {
                kill_idx = k;
                break;
            }
            return -1;
        }
        seen_memop |= nk->memop;
        if (nk->writes != 0) {
            if (seen_memop && is_uncond_flag_killer(nk, need_writes)) {
                kill_idx = k;
                break;
            }
            return -1;
        }
        if (!deopt_safe_middle_insn(nk, cand->op))
            return -1;
    }
    if (kill_idx < 0) {
        if (seen_memop && span_end <= ph_hi && span_end - 1 >= scan_start &&
            list[span_end - 1].next == list[span_end].rip &&
            !is_uncond_term_op(list[span_end - 1].op) && list[span_end - 1].op != OP_JCC &&
            list[span_end - 1].op != OP_JRCXZ && list[span_end - 1].op != OP_CALL &&
            list[span_end - 1].op != OP_CALLI && (live_before[span_end] & need_writes) == 0) {
            join_kill = true;
            kill_idx = span_end - 1;
        } else {
            return -1;
        }
    }
    int last_mem = -1;
    for (int m = scan_start; m <= kill_idx; m++) {
        if (list[m].memop || list[m].op == OP_CALL)
            last_mem = m;
    }
    bool is_cl_shift = (cand->op >= FDEOPT_SHL_CL && cand->op <= FDEOPT_SAR_CL);
    bool preserve_pf_af = (cand->op == FDEOPT_ROL || cand->op == FDEOPT_ROR ||
                           cand->op == FDEOPT_IMUL || cand->op == FDEOPT_IMUL_NO_OVF);
    bool need_dst = !(cand->flags & (FDEOPT_F_MEMVAL | FDEOPT_F_OLD_PF)) &&
                    cand->op != FDEOPT_CONST_EQ && cand->op != FDEOPT_IMUL_NO_OVF &&
                    cand->op != FDEOPT_IMUL && cand->op < FDEOPT_SHL && cand->dst < 16;
    if (cand->op >= FDEOPT_SHL && cand->op <= FDEOPT_SAR_CL)
        need_dst = false;
    if (cand->op == FDEOPT_ROL || cand->op == FDEOPT_ROR)
        need_dst = (cand->dst < 16);
    bool need_src = !(cand->flags & (FDEOPT_F_IMM | FDEOPT_F_OLD_PF)) &&
                    cand->op != FDEOPT_CONST_EQ && cand->op != FDEOPT_IMUL_NO_OVF &&
                    (cand->op != FDEOPT_LOGIC || (cand->flags & FDEOPT_F_CMP)) && cand->src < 16;
    if (cand->op == FDEOPT_IMUL || is_cl_shift)
        need_src = (cand->src < 16);
    bool pf_used = has_prior_pf || preserve_pf_af || ((cand->flags & (FDEOPT_F_MEMVAL | FDEOPT_F_OLD_PF)) != 0) ||
                   (cand->dst == FDEOPT_REG_PF);
    bool af_used = has_prior_af || preserve_pf_af || (cand->src == FDEOPT_REG_AF);
    int scan_last = join_kill ? kill_idx : (kill_idx - 1);
    for (int k = scan_start; k <= scan_last; k++) {
        const Insn *nk = &list[k];
        if (need_dst && insn_may_write_gpr(nk, cand->dst)) {
            if (k < last_mem) {
                if (pf_used)
                    return -1;
                *save_dst_pf = true;
                pf_used = true;
            }
        }
        if (need_src && insn_may_write_gpr(nk, cand->src)) {
            if (k < last_mem) {
                if (af_used || is_cl_shift)
                    return -1;
                *save_src_af = true;
                af_used = true;
            }
        }
    }
    if (*save_dst_pf)
        cand->dst = FDEOPT_REG_PF;
    if (*save_src_af)
        cand->src = FDEOPT_REG_AF;
    return kill_idx;
}

static int find_flag_deopt_kill(const Insn *list, int i, int span_end, int ph_hi,
                                const u8 *live_before, u64 page, const Insn *block_list, int count,
                                FlagDeopt *cand, bool *save_dst_pf, bool *save_src_af) {
    u8 need = (cand->op >= FDEOPT_SHL_CL && cand->op <= FDEOPT_SAR_CL) ? F_ARITH : list[i].writes;
    return find_flag_deopt_kill_ex(list, i + 1, span_end, ph_hi, live_before, page, block_list, count,
                                   need, false, false, cand, save_dst_pf, save_src_af);
}

static int find_const_eq_kill(const Insn *list, int start_k, int span_end, int ph_hi,
                              const u8 *live_before, u64 page, const Insn *block_list, int count) {
    FlagDeopt dummy;
    memset(&dummy, 0, sizeof dummy);
    dummy.op = FDEOPT_CONST_EQ;
    bool spf = false, saf = false;
    return find_flag_deopt_kill_ex(list, start_k, span_end, ph_hi, live_before, page, block_list, count,
                                   F_ARITH, false, false, &dummy, &spf, &saf);
}

static bool part_full(int part) {
    u32 *start = cc_base + part * CC_PART2_WORD;
    u32 first_map = part ? (OFF_PCMAP2 - OFF_PCMAP) / sizeof(PcMap) : 0;
    u32 max_blocks = (u32)(part ? BLOCKS_MAX_1 : BLOCKS_MAX);
    u32 max_pcmap = (u32)(part ? PCMAP_ENTRIES_1 : PCMAP_ENTRIES);
    return (u8 *)cc_cursor[part] - (u8 *)start > (long)(cc_limit[part] - 0x80000) || hblock_count[part] >= max_blocks - 2 ||
           pc_map_used[part] + MAX_INSNS * 4 >= first_map + max_pcmap;
}

bool tr_needs_flush(void) { return part_full(0) || part_full(1); }

static void flush_everything(void) {
    tr_flush_all();
}

// ---- Reusing dead blocks ----
// Blocks often die with nothing wrong with them: a view reused, a mapping rewritten. A block is a function of its x86 address, the bytes translating it read,
// its CPL and code size, and settings fixed for the run. So if those match it can come back, under the protection a new translation would read them under.
#define DEAD_SLOTS (1u << 21)
#define READ_COPY_BYTES (512u << 20) // virtual: touched as used. Past it, blocks just aren't reusable until the next reset
#define WORD_NOP 0xD503201Fu
#define WORD_DEAD (0xD4000001u | SVC_DEAD << 5)
static u32 *dead_slots; // by key and rip: a block index + 1, the last to die there. A lost entry only means translating again
static u8 *read_copies;
static u32 read_copied[2] = {1, READ_COPY_BYTES / 2};

static inline u32 dead_slot(u32 key, u64 rip) { return (u32)((rip * 0x9E3779B97F4A7C15ULL + key) >> 40) & (DEAD_SLOTS - 1); }

static void flush_dead_slots(bool everything) {
    if (!cfg.retain_shared_dead) {
        memset(dead_slots, 0, DEAD_SLOTS * sizeof(u32));
        return;
    }
    // Values are encoded block index + 1. A private reset preserves P0's code,
    // HostBlocks and saved bytes; P1 indices will be recycled. Keep only existing
    // allocated P0 hints, without repopulating candidates lost to a collision.
    // Reuse still applies every original key/frame/byte/permission/entry guard.
    u32 shared_count = hblock_count[0];
    for (u32 slot = 0; slot < DEAD_SLOTS; slot++) {
        u32 hint = dead_slots[slot];
        if (!hint)
            continue;
        if (!everything && hint <= shared_count && hint <= BLOCKS_MAX) {
            stats.shared_dead_retained_hints++;
        } else {
            dead_slots[slot] = 0;
            stats.shared_dead_cleared_hints++;
        }
    }
}

static void remember_reads(HostBlock *hb, u64 rip) {
    u64 page_end = (rip & ~0xfffULL) + 4096, lo = fetch_lo, hi = fetch_hi < page_end ? fetch_hi : page_end;
    u32 end = cur_part ? READ_COPY_BYTES : READ_COPY_BYTES / 2;
    if (cfg.no_reuse || hb->frame[1] != ~0ULL || hb->frame[0] >= cfg.ram_size || read_copied[cur_part] + (hi - lo) > end)
        return;
    memcpy(read_copies + read_copied[cur_part], ram_at(hb->frame[0] + (lo & 0xfff)), hi - lo);
    hb->read_copy = read_copied[cur_part];
    hb->read_off = (u16)(lo & 0xfff);
    hb->read_bytes = (u16)(hi - lo);
    read_copied[cur_part] += (u32)(hi - lo);
}

static inline bool reuse_rejected(u32 reason) {
    if (cfg.profile_invalidations)
        stats.reuse_reject[reason]++;
    return false;
}

static bool reuse_dead_block(u32 key, int cpl, u64 rip, TrResult *res) {
    if (cfg.profile_invalidations)
        stats.reuse_attempts++;
    u32 it = cfg.no_reuse ? 0 : dead_slots[dead_slot(key, rip)];
    if (!it)
        return reuse_rejected(cfg.no_reuse ? TR_REUSE_DISABLED : TR_REUSE_NO_SLOT);
    HostBlock *hb = &hblocks[it - 1];
    u64 gpa;
    // Keep the original short-circuit order, especially the permission walk, byte comparison and entry CAS.
    if (!hb->dead) return reuse_rejected(TR_REUSE_NOT_DEAD);
    if (hb->rip != rip) return reuse_rejected(TR_REUSE_RIP);
    if (hb->view != key) return reuse_rejected(TR_REUSE_KEY);
    if (!hb->read_bytes) return reuse_rejected(TR_REUSE_NO_READ_COPY);
    if (hb->cpl != cpl) return reuse_rejected(TR_REUSE_CPL);
    if (hb->compat != tr_compat || hb->avx != tr_has_avx) return reuse_rejected(TR_REUSE_COMPAT);
    if (!fetch_walk(rip, &gpa)) return reuse_rejected(TR_REUSE_FETCH);
    u64 new_frame = gpa & ~0xfffULL;
    if (IS_KEY_PFN_USER(key) && (new_frame != (((u64)(key & 0x00FFFFFFu)) << 12) || new_frame != hb->frame[0]))
        return reuse_rejected(TR_REUSE_FRAME);
    if (new_frame != hb->frame[0] && (hb->frame[1] != ~0ULL || new_frame >= cfg.ram_size))
        return reuse_rejected(TR_REUSE_FRAME);
    if (ctx_ptr->vcpu_count > 1 && hb->first_word != WORD_NOP) // only a nop can come back under a peer running it
        return reuse_rejected(TR_REUSE_SMP_ENTRY);
    if (memcmp(ram_at(new_frame + hb->read_off), read_copies + hb->read_copy, hb->read_bytes))
        return reuse_rejected(TR_REUSE_BYTES);
    u32 *entry = cc_base + hb->entry_word, dead = WORD_DEAD;
    if (!__atomic_compare_exchange_n(entry, &dead, hb->first_word, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return reuse_rejected(TR_REUSE_ENTRY_CAS); // something that ran into it has since been sent on to a newer block, for good
    sys_icache_invalidate(entry, 4);
    code_published();
    hb->dead = false;
    u32 idx = it - 1;
    int part = idx >= BLOCKS_MAX;
    if (new_frame != hb->frame[0]) {
        if (hb->on_frame && hb->frame[0] < cfg.ram_size) {
            u32 *flink = &frame_head[part][hb->frame[0] >> 12];
            while (*flink) {
                if (*flink == idx + 1) {
                    *flink = hb->next_on_frame[0];
                    hb->on_frame = false;
                    break;
                }
                HostBlock *cur = &hblocks[*flink - 1];
                flink = cur->frame[0] == hb->frame[0] ? &cur->next_on_frame[0] : &cur->next_on_frame[1];
            }
        }
        hb->frame[0] = new_frame;
    }
    if (!hb->on_frame) {
        u32 *head = &frame_head[part][hb->frame[0] >> 12];
        hb->next_on_frame[0] = *head;
        *head = idx + 1;
        hb->on_frame = true;
    }
    if (!hb->on_page) {
        u32 *head = &page_head[part][page_slot(rip)];
        hb->next_on_page[0] = *head;
        *head = idx + 1;
        hb->on_page = true;
    }
    if (!(key & KEY_DOMAIN) && !hb->on_view) {
        hb->next_in_view = view_head[key];
        view_head[key] = idx + 1;
        hb->on_view = true;
    }
    map_insert((int)key, rip, idx + 1);
    last_tr_block = hb;
    res->arm = tr_cc_va(entry);
    res->frames[0] = hb->frame[0];
    res->key = (int)key;
    stats.reused++;
    return true;
}

// A block joins the chains that find it to kill it.
static void link_block(u32 idx) {
    HostBlock *hb = &hblocks[idx];
    int part = idx >= BLOCKS_MAX;
    for (int f = 0; f < 2; f++) {
        if (hb->frame[f] != ~0ULL && hb->frame[f] < cfg.ram_size) {
            u32 *head = &frame_head[part][hb->frame[f] >> 12];
            hb->next_on_frame[f] = *head;
            *head = idx + 1;
        }
    }
    u32 *head = &page_head[part][page_slot(hb->rip)];
    hb->next_on_page[0] = *head;
    *head = idx + 1;
    if (hb->frame[1] != ~0ULL) { // it runs on into the second page (sequential or cross-page callee)
        head = &page_head[part][page_slot(hb->page1)];
        hb->next_on_page[1] = *head;
        *head = idx + 1;
    }
    if (!(hb->view & KEY_DOMAIN)) {
        hb->next_in_view = view_head[hb->view];
        view_head[hb->view] = idx + 1;
    }
    hb->on_frame = hb->on_page = hb->on_view = true;
}

static bool tr_timing;
void tr_set_timing(bool on) { tr_timing = on; }

static inline void tr_track_clear_cdq_if(int r) {
    if (r == 0 || r == 2) {
        tr_edx_is_cdq = false;
        tr_rdx_is_cqo = false;
    }
}

static inline void tr_track_forget(void) {
    tr_const_gpr_mask = 0;
    tr_zext8_mask = 0;
    tr_zext16_mask = 0;
    tr_edx_is_cdq = false;
    tr_rdx_is_cqo = false;
    tr_ad_cache_forget();
}

static inline void tr_track_clobber(int r) {
    u32 bit = ~(1u << r);
    tr_const_gpr_mask &= bit;
    tr_zext8_mask &= bit;
    tr_zext16_mask &= bit;
    tr_track_clear_cdq_if(r);
}

static inline void tr_track_set_const(int r, u64 v) {
    tr_const_gpr[r] = v;
    tr_const_gpr_mask |= 1u << r;
    if (v <= 0xFFu)
        tr_zext8_mask |= 1u << r;
    else
        tr_zext8_mask &= ~(1u << r);
    if (v <= 0xFFFFu)
        tr_zext16_mask |= 1u << r;
    else
        tr_zext16_mask &= ~(1u << r);
    tr_track_clear_cdq_if(r);
}

static void tr_ad_cache_update(const Insn *in) {
    switch (in->op) {
        case OP_NOP:
        case OP_JCC:
        case OP_JMP:
        case OP_FENCE:
        case OP_PREFETCH:
        case OP_CLFLUSH:
        case OP_CLC:
        case OP_STC:
        case OP_CMC:
        case OP_CLD:
        case OP_STD:
        case OP_STMXCSR:
        case OP_LDMXCSR:
            return;
        case OP_JRCXZ:
            if (in->sub >= 2)
                tr_ad_cache_kill_gpr(1);
            return;
        case OP_SSE:
        case OP_VEX:
            if (tr_alignment_keeps(in))
                return;
            if (in->op == OP_SSE && in->sub == 0 &&
                (((in->opc == 0x2C || in->opc == 0x2D) && (in->pfx == 0xF2 || in->pfx == 0xF3)) ||
                 in->opc == 0x50 || in->opc == 0xD7 || in->opc == 0xC5)) {
                tr_ad_cache_kill_gpr(in->reg);
                return;
            }
            tr_ad_cache_forget();
            return;
        case OP_MOV:
            if (!in->to_reg && !in->rm_reg)
                return;
            tr_ad_cache_kill_gpr(in->to_reg ? (in->high_reg ? in->reg - 4 : in->reg)
                                            : (in->high_rm ? in->rm - 4 : in->rm));
            return;
        case OP_ALU:
            if (in->sub == ALU_CMP || in->sub == ALU_TEST || (!in->to_reg && !in->rm_reg))
                return;
            tr_ad_cache_kill_gpr(in->to_reg ? (in->high_reg ? in->reg - 4 : in->reg)
                                            : (in->high_rm ? in->rm - 4 : in->rm));
            return;
        case OP_INCDEC:
        case OP_SHIFT:
        case OP_NEG:
        case OP_NOT:
        case OP_SETCC:
            if (in->rm_reg)
                tr_ad_cache_kill_gpr(in->high_rm ? (in->rm - 4) : in->rm);
            return;
        case OP_MOVZX:
        case OP_MOVSX:
        case OP_LEA:
        case OP_CMOV:
        case OP_IMUL:
        case OP_BSF:
        case OP_BSR:
        case OP_TZCNT:
        case OP_LZCNT:
        case OP_POPCNT:
            tr_ad_cache_kill_gpr(in->reg);
            return;
        case OP_BSWAP:
        case OP_RDPID:
            tr_ad_cache_kill_gpr(in->rm);
            return;
        case OP_BMI:
            if (in->sub == BMI_BLSR || in->sub == BMI_BLSMSK || in->sub == BMI_BLSI)
                tr_ad_cache_kill_gpr(in->vvvv);
            else if (in->sub == BMI_MULX) {
                tr_ad_cache_kill_gpr(in->reg);
                tr_ad_cache_kill_gpr(in->vvvv);
            } else {
                tr_ad_cache_kill_gpr(in->reg);
            }
            return;
        case OP_PUSH:
            tr_ad_cache_kill_gpr(4);
            return;
        case OP_PUSHF:
            tr_ad_cache_forget();
            return;
        case OP_POP:
            tr_ad_cache_kill_gpr(4);
            if (in->rm_reg)
                tr_ad_cache_kill_gpr(in->rm);
            return;
        default:
            tr_ad_cache_forget();
            return;
    }
}

static void tr_track_update(const Insn *in) {
    tr_ad_cache_update(in);
    switch (in->op) {
        case OP_NOP:
        case OP_JCC:
        case OP_JMP:
        case OP_RET:
        case OP_UD:
        case OP_BAD:
        case OP_FENCE:
        case OP_PREFETCH:
        case OP_CLFLUSH:
            return;
        case OP_JRCXZ:
            if (in->sub >= 2)
                tr_track_clobber(1);
            return;
        case OP_SSE:
        case OP_VEX:
            if (tr_alignment_keeps(in))
                return;
            if (in->op == OP_SSE && in->sub == 0 &&
                (((in->opc == 0x2C || in->opc == 0x2D) && (in->pfx == 0xF2 || in->pfx == 0xF3)) ||
                 in->opc == 0x50 || in->opc == 0xD7 || in->opc == 0xC5)) {
                tr_track_clobber(in->reg);
                return;
            }
            tr_track_forget();
            return;
        case OP_MOV: {
            if (!in->to_reg && !in->rm_reg)
                return;
            int rd = in->to_reg ? in->reg : in->rm;
            bool hi = in->to_reg ? in->high_reg : in->high_rm;
            if (!hi && (in->sz == 4 || in->sz == 8)) {
                if (in->has_imm) {
                    tr_track_set_const(rd, in->sz == 8 ? (u64)in->imm : (u32)in->imm);
                    return;
                }
                if (in->rm_reg) {
                    int rs = in->to_reg ? in->rm : in->reg;
                    bool rs_hi = in->to_reg ? in->high_rm : in->high_reg;
                    if (!rs_hi) {
                        if ((tr_const_gpr_mask >> rs) & 1u) {
                            tr_track_set_const(rd, in->sz == 8 ? tr_const_gpr[rs] : (u32)tr_const_gpr[rs]);
                            return;
                        }
                        tr_const_gpr_mask &= ~(1u << rd);
                        tr_track_clear_cdq_if(rd);
                        if ((tr_zext8_mask >> rs) & 1u) tr_zext8_mask |= 1u << rd; else tr_zext8_mask &= ~(1u << rd);
                        if ((tr_zext16_mask >> rs) & 1u) tr_zext16_mask |= 1u << rd; else tr_zext16_mask &= ~(1u << rd);
                        return;
                    }
                }
            }
            tr_track_clobber(hi ? (rd - 4) : rd);
            return;
        }
        case OP_MOVZX: {
            int rd = in->reg;
            if (in->sz >= 4) {
                if (in->srcsz == 1) {
                    if (in->rm_reg && !in->high_rm && ((tr_const_gpr_mask >> in->rm) & 1u)) {
                        tr_track_set_const(rd, (u8)tr_const_gpr[in->rm]);
                    } else {
                        tr_const_gpr_mask &= ~(1u << rd);
                        tr_track_clear_cdq_if(rd);
                        tr_zext8_mask |= 1u << rd;
                        tr_zext16_mask |= 1u << rd;
                    }
                    return;
                }
                if (in->srcsz == 2) {
                    if (in->rm_reg && ((tr_const_gpr_mask >> in->rm) & 1u)) {
                        tr_track_set_const(rd, (u16)tr_const_gpr[in->rm]);
                    } else {
                        tr_const_gpr_mask &= ~(1u << rd);
                        tr_track_clear_cdq_if(rd);
                        tr_zext8_mask &= ~(1u << rd);
                        tr_zext16_mask |= 1u << rd;
                    }
                    return;
                }
                if (in->srcsz == 4 && in->rm_reg) {
                    if ((tr_const_gpr_mask >> in->rm) & 1u) {
                        tr_track_set_const(rd, (u32)tr_const_gpr[in->rm]);
                    } else {
                        tr_const_gpr_mask &= ~(1u << rd);
                        tr_track_clear_cdq_if(rd);
                        if ((tr_zext8_mask >> in->rm) & 1u) tr_zext8_mask |= 1u << rd; else tr_zext8_mask &= ~(1u << rd);
                        if ((tr_zext16_mask >> in->rm) & 1u) tr_zext16_mask |= 1u << rd; else tr_zext16_mask &= ~(1u << rd);
                    }
                    return;
                }
            }
            tr_track_clobber(rd);
            return;
        }
        case OP_ALU: {
            if (in->sub == ALU_CMP || in->sub == ALU_TEST || (!in->to_reg && !in->rm_reg))
                return;
            int rd = in->to_reg ? in->reg : in->rm;
            bool hi = in->to_reg ? in->high_reg : in->high_rm;
            if (!hi && (in->sz == 4 || in->sz == 8)) {
                if ((in->sub == ALU_XOR || in->sub == ALU_SUB) && !in->has_imm &&
                    in->rm_reg && in->reg == in->rm && !in->high_reg && !in->high_rm) {
                    tr_track_set_const(rd, 0);
                    return;
                }
                if (in->has_imm) {
                    u64 m = in->sz == 8 ? (u64)in->imm : (u32)in->imm;
                    if ((tr_const_gpr_mask >> rd) & 1u) {
                        u64 prev = in->sz == 8 ? tr_const_gpr[rd] : (u32)tr_const_gpr[rd];
                        if (in->sub == ALU_ADD) {
                            u64 v = prev + m;
                            tr_track_set_const(rd, in->sz == 8 ? v : (u32)v);
                            return;
                        }
                        if (in->sub == ALU_SUB) {
                            u64 v = prev - m;
                            tr_track_set_const(rd, in->sz == 8 ? v : (u32)v);
                            return;
                        }
                        if (in->sub == ALU_AND) { tr_track_set_const(rd, prev & m); return; }
                        if (in->sub == ALU_OR)  { tr_track_set_const(rd, prev | m); return; }
                        if (in->sub == ALU_XOR) { tr_track_set_const(rd, prev ^ m); return; }
                    }
                    if (in->sub == ALU_AND) {
                        tr_const_gpr_mask &= ~(1u << rd);
                        tr_track_clear_cdq_if(rd);
                        if ((m & ~0xFFULL) == 0) {
                            tr_zext8_mask |= 1u << rd;
                            tr_zext16_mask |= 1u << rd;
                            return;
                        }
                        if ((m & ~0xFFFFULL) == 0) {
                            tr_zext8_mask &= ~(1u << rd);
                            tr_zext16_mask |= 1u << rd;
                            return;
                        }
                    }
                }
            }
            tr_track_clobber(hi ? (rd - 4) : rd);
            return;
        }
        case OP_INCDEC:
        case OP_NEG:
        case OP_NOT:
        case OP_SHIFT:
            if (in->rm_reg)
                tr_track_clobber(in->high_rm ? (in->rm - 4) : in->rm);
            return;
        case OP_RDPID:
            tr_track_clobber(in->rm);
            return;
        case OP_LEA:
        case OP_MOVSX:
        case OP_BSF:
        case OP_BSR:
        case OP_POPCNT:
        case OP_TZCNT:
        case OP_LZCNT:
            tr_track_clobber(in->reg);
            return;
        case OP_BMI:
            if (in->sub == BMI_BLSR || in->sub == BMI_BLSMSK || in->sub == BMI_BLSI)
                tr_track_clobber(in->vvvv);
            else if (in->sub == BMI_MULX) {
                tr_track_clobber(in->reg);
                tr_track_clobber(in->vvvv);
            } else
                tr_track_clobber(in->reg);
            return;
        case OP_PUSH:
        case OP_PUSHF:
            tr_track_clobber(4);
            return;
        case OP_POP:
            tr_track_clobber(4);
            if (in->rm_reg)
                tr_track_clobber(in->rm);
            return;
        case OP_CWD:
            tr_track_clobber(2);
            if (in->sz == 4)
                tr_edx_is_cdq = true;
            else if (in->sz == 8)
                tr_rdx_is_cqo = true;
            return;
        default:
            tr_track_forget();
            return;
    }
}

// ---- Runs of pushes or of pops ----
// Each push and pop moves rsp with write-back, so a prologue or epilogue is one long chain through x4. A run instead goes through offsets
// from rsp as it was, then moves rsp once, as Rosetta does. It stays exact by taking that path only when the run lies in one page, checked
// when it runs, and by touching first the slot the first instruction touches: if that faults nothing has changed, which is the first
// instruction's own state, and if it doesn't the rest of the page can't fault. Its words come before the run's ordinary code, which is
// the path otherwise, so the PC map puts them all on the first instruction, and the ordinary code keeps every instruction's boundary.
enum { RUN_MAX = 16 };

static bool run_push(const Insn *in) { return in->op == OP_PUSH && in->rm_reg && !in->sub && !in->has_imm && in->sz == (tr_compat ? 4 : 8) && in->rm != 4; }
static bool run_pop(const Insn *in) { return in->op == OP_POP && in->rm_reg && in->sz == (tr_compat ? 4 : 8) && in->rm != 4; }
static bool run_rsp_copy(const Insn *in) { // mov %esp/%rsp, r32/r64
    return in->op == OP_MOV && in->rm_reg && !in->has_imm && in->sz == (tr_compat ? 4 : 8) && (in->to_reg ? in->rm : in->reg) == 4 && (in->to_reg ? in->reg : in->rm) != 4;
}

// How many instructions from here make a run: two or more pushes, with copies of rsp among them, or two or more pops.
static int stack_run_len(const Insn *list, int n) {
    if (n < 4)
        return 0;
    if (run_pop(&list[0])) {
        int k = 1;
        while (k < n && k < RUN_MAX && list[k].rip == list[k - 1].next && run_pop(&list[k]))
            k++;
        return k >= 4 ? k : 0;
    }
    if (!run_push(&list[0]))
        return 0;
    u32 written = 0; // registers a copy of rsp has set: a later push of one reads the new value, so the run stops before it
    int k = 0, pushes = 0, last_push = 0;
    for (; k < n && k < RUN_MAX; k++) {
        if (k > 0 && list[k].rip != list[k - 1].next)
            break;
        if (run_push(&list[k])) {
            if (written >> list[k].rm & 1)
                break;
            pushes++;
            last_push = k + 1;
        } else if (run_rsp_copy(&list[k]))
            written |= 1u << (list[k].to_reg ? list[k].reg : list[k].rm);
        else
            break;
    }
    return pushes >= 4 ? last_push : 0; // avoid 5x expansion on short 2-3 reg sequences
}

// The fast path for a run of len instructions, then a branch to the ordinary code (or straight fall-through when ool).
typedef struct {
    u32 *branch_site;
    u32 *resume_at;
    int start_idx;
    int len;
    bool is_tbz;
} StackRunSlow;
static StackRunSlow stack_runs[16];
static int stack_run_count;

static u32 *emit_stack_run(const Insn *list, int len, bool ool, bool use_tbz, u32 **branch_out) {
    bool pop = list[0].op == OP_POP;
    int step = tr_compat ? 4 : 8;
    int sf = tr_compat ? 0 : 1;
    u8 regs[RUN_MAX];
    int nregs = 0;
    for (int k = 0; k < len; k++)
        if (!run_rsp_copy(&list[k]))
            regs[nregs++] = list[k].rm;
    int total = nregs * step;
    // Same page: the lowest and highest bytes the run touches.
    u32 enc4k = 0;
    logimm(0xfffULL, 0, &enc4k);
    E(0x12000000u | enc4k | (4u << 5) | S0);
    u32 *other_page = NULL;
    if (ool && !use_tbz) {
        if (pop) {
            add_imm(0, 1, 1, XZR, S0, (u32)(4096 - total));
            other_page = tr_cc;
            b_cond(8, 0); // b.hi slow
        } else {
            add_imm(0, 1, 1, XZR, S0, (u32)total);
            other_page = tr_cc;
            b_cond(3, 0); // b.lo slow
        }
        *branch_out = other_page;
    } else if (pop) {
        add_imm(0, 0, 0, S0, S0, (u32)total - 1);
        other_page = tr_cc;
        tbz(1, S0, 12, 0); // tbnz w16, #12, slow (preserves NZCV)
        if (ool)
            *branch_out = other_page;
    } else {
        add_imm(0, 1, 0, S0, S0, (u32)total);
        other_page = tr_cc;
        tbz(1, S0, 31, 0); // tbnz w16, #31, slow (preserves NZCV)
        if (ool)
            *branch_out = other_page;
    }
    int off = 0;
    int m = 0;
    // For odd push runs, emit regs[0] first so the fault-restarting [rsp - step] slot
    // is stored first and subsequent pairs align with the epilogue's ldp pairs for STL forwarding.
    if (!pop && (nregs & 1)) {
        off = step;
        ldst(0, step, regs[0], (Addr){.base = 4, .imm = -off});
        m = 1;
    }
    for (; m < nregs; m++) { // in order, pairing across reg-reg rsp copies so prologues pair push rbp + first push
        bool can_pair = (m + 1 < nregs) && (!pop || regs[m] != regs[m + 1]);
        if (can_pair) {
            int rt1, rt2, base_off;
            if (pop) {
                rt1 = regs[m];
                rt2 = regs[m + 1];
                base_off = off;
                off += 2 * step;
            } else {
                off += 2 * step;
                base_off = -off;
                rt1 = regs[m + 1];
                rt2 = regs[m];
            }
            i32 imm7 = base_off >> (2 + sf);
            u32 opc = (sf ? 0xA9000000u : 0x29000000u) | (pop ? (1u << 22) : 0u);
            E(opc | ((u32)imm7 & 0x7fu) << 15 | (u32)rt2 << 10 | 4u << 5 | (u32)rt1);
            m++;
            continue;
        }
        if (pop) {
            ldst(1, step, regs[m], (Addr){.base = 4, .imm = off});
            off += step;
        } else {
            off += step;
            ldst(0, step, regs[m], (Addr){.base = 4, .imm = -off});
        }
    }
    off = 0;
    for (int k = 0; k < len; k++) { // registers last, so a store the monitor restarts from the first instruction reads them as they were
        if (run_rsp_copy(&list[k]))
            add_imm(sf, 1, 0, list[k].to_reg ? list[k].reg : list[k].rm, 4, (u32)off);
        else
            off += step;
    }
    add_imm(sf, pop ? 0 : 1, 0, 4, 4, (u32)total);
    if (ool)
        return NULL;
    u32 *done = tr_cc;
    b_rel(0);
    *other_page |= ((u32)(tr_cc - other_page) & 0x3fffu) << 5;
    return done;
}

static bool is_monitor_or_stop_op(u8 op) {
    switch (op) {
        case OP_BAD: case OP_UD:
        case OP_SYSCALL: case OP_SYSRET: case OP_IRET: case OP_INT: case OP_INT3:
        case OP_HLT: case OP_CPUID: case OP_RDTSC: case OP_RDTSCP:
        case OP_RDMSR: case OP_WRMSR: case OP_CLI: case OP_STI:
        case OP_MOV_CR: case OP_MOV_DR: case OP_INVLPG: case OP_INVPCID:
        case OP_WBINVD: case OP_CLTS: case OP_LGDT: case OP_LTR:
        case OP_MOV_SEG: case OP_IN: case OP_OUT: case OP_SWAPGS:
        case OP_SYSENTER: case OP_SYSEXIT: case OP_FAR:
        case OP_FXSAVE: case OP_FXRSTOR: case OP_XSAVE: case OP_XRSTOR:
        case OP_XSETBV:
            return true;
        default:
            return false;
    }
}

static inline bool is_uncond_term_op(u8 op) {
    return op == OP_JMP || op == OP_JMPI || op == OP_RET || op == OP_BAD || op == OP_UD || op == OP_IRET;
}

static int idx_of_rip(const Insn *list, int count, u64 target) {
    int lo = 0, hi = count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (list[mid].rip < target)
            lo = mid + 1;
        else
            hi = mid;
    }
    return (lo < count && list[lo].rip == target) ? lo : -1;
}

static int linear_find_rip(const Insn *list, int count, u64 target) {
    for (int i = 0; i < count; i++)
        if (list[i].rip == target)
            return i;
    return -1;
}

static bool overlaps_any(const Insn *list, int count, u64 start_rip, u64 end_rip) {
    for (int i = 0; i < count; i++)
        if (!(end_rip <= list[i].rip || start_rip >= list[i].next))
            return true;
    return false;
}

static int est_insn_words(const Insn *in) {
    if (in->op == OP_VEX || in->op == OP_BMI) return 24;
    if (in->op == OP_SSE || in->op == OP_X87 || in->op == OP_STRING) return 16;
    return 4;
}

// Forward-DAG expansion: pulls short forward JCC/JMP arms on the same page into
// this superblock so diamond branches stay internal AArch64 branches with zero SVC_JCC exits.
#define MAX_DAG_BLOCKS 12
static void expand_forward_dag(Insn *list, int *count_p, int key, u64 entry_rip, u64 page) {
    if (tr_no_fwd_dag || (!tr_compat && tr_cpl != 3))
        return;
    int count = *count_p;
    bool has_outer_backedge = false;
    for (int i = 0; i < count; i++) {
        u8 op = list[i].op;
        if ((op == OP_JCC || op == OP_JRCXZ || op == OP_JMP) && list[i].target == entry_rip) {
            has_outer_backedge = true;
            break;
        }
    }
    int max_dag_blocks = tr_cpl == 0 ? 4 : (tr_compat ? MAX_DAG_BLOCKS : 6);
    int max_dag_insns = tr_cpl == 0 ? 96 : (tr_compat ? 256 : 128);
    u64 max_dag_span = tr_cpl == 0 ? 384 : (tr_compat ? 1024 : 512);
    int max_est_words = tr_cpl == 0 ? 1200 : (tr_compat ? 2600 : 1600);
    if (count <= 0 || count >= max_dag_insns)
        return;
    int est_words = 0;
    u64 max_end = entry_rip;
    for (int i = 0; i < count; i++) {
        if (is_monitor_or_stop_op(list[i].op) || list[i].op == OP_POPF)
            return;
        est_words += est_insn_words(&list[i]);
        if (list[i].next > max_end)
            max_end = list[i].next;
    }
    if (est_words >= max_est_words)
        return;

    u64 loop_end = has_outer_backedge ? list[count - 1].next : ~0ULL;
    u64 q[MAX_DAG_BLOCKS * 2];
    int qh = 0, qt = 0;
    for (int i = 0; i < count; i++) {
        u8 op = list[i].op;
        if (op != OP_JCC && op != OP_JRCXZ && op != OP_JMP)
            continue;
        u64 t = list[i].target;
        if (t <= list[i].rip || t < entry_rip || t >= entry_rip + max_dag_span || t >= loop_end)
            continue;
        if ((t & ~0xfffULL) != page || (t & 0xfffULL) > 4096 - 16)
            continue;
        if (t < max_end && linear_find_rip(list, count, t) >= 0)
            continue;
        bool dup = false;
        for (int k = 0; k < qt; k++)
            if (q[k] == t) { dup = true; break; }
        if (!dup && qt < MAX_DAG_BLOCKS * 2)
            q[qt++] = t;
    }

    int blocks_added = 0;
    Insn tmp[MAX_INSNS];
    while (qh < qt && blocks_added < max_dag_blocks && count < max_dag_insns && est_words < max_est_words) {
        u64 t = q[qh++];
        if (t < max_end && linear_find_rip(list, count, t) >= 0)
            continue;
        u32 hit = map_find(key, t);
        if (hit && !hblocks[hit - 1].dead)
            continue;
        int tc = 0, test_w = 0;
        u64 spc = t;
        bool ok = true;
        while (count + tc < max_dag_insns && est_words + test_w < max_est_words) {
            if (spc < max_end && linear_find_rip(list, count, spc) >= 0)
                break;
            if ((spc & ~0xfffULL) != page || (spc & 0xfffULL) > 4096 - 15) {
                ok = false;
                break;
            }
            x86_decode(spc, &tmp[tc]);
            Insn *in = &tmp[tc];
            if (in->next > page + 4096 || in->next <= in->rip ||
                is_monitor_or_stop_op(in->op) || in->op == OP_POPF) {
                ok = false;
                break;
            }
            if (in->rip < max_end && overlaps_any(list, count, in->rip, in->next)) {
                ok = false;
                break;
            }
            test_w += est_insn_words(in);
            spc = in->next;
            tc++;
            if (insn_is_terminator(in))
                break;
        }
        if (!ok || tc == 0)
            continue;
        memcpy(&list[count], tmp, (size_t)tc * sizeof(Insn));
        int base = count;
        count += tc;
        est_words += test_w;
        blocks_added++;
        if (tmp[tc - 1].next > max_end)
            max_end = tmp[tc - 1].next;
        for (int i = base; i < count; i++) {
            u8 op = list[i].op;
            if (op != OP_JCC && op != OP_JRCXZ && op != OP_JMP)
                continue;
            u64 cand = list[i].target;
            if (cand <= list[i].rip || cand < entry_rip || cand >= entry_rip + max_dag_span || cand >= loop_end)
                continue;
            if ((cand & ~0xfffULL) != page || (cand & 0xfffULL) > 4096 - 16)
                continue;
            if (cand < max_end && linear_find_rip(list, count, cand) >= 0)
                continue;
            bool dup = false;
            for (int k = 0; k < qt; k++)
                if (q[k] == cand) { dup = true; break; }
            if (!dup && qt < MAX_DAG_BLOCKS * 2)
                q[qt++] = cand;
        }
    }

    if (blocks_added > 0) {
        for (int i = 1; i < count; i++) {
            Insn cur = list[i];
            int j = i - 1;
            while (j >= 0 && list[j].rip > cur.rip) {
                list[j + 1] = list[j];
                j--;
            }
            list[j + 1] = cur;
        }
        *count_p = count;
    }
}

// CrossArchitecture-style MulDivAnalysis (high_reg_is_liveout): returns true if RDX (sz>=2) or AH (sz==1)
// produced by OP_DIV / OP_MUL at idx may be observed before being overwritten in the straight-line block.
static inline bool md_touches_reg_or_ah(int r, int sz, bool high, int target_reg, bool check_ah) {
    if (check_ah) {
        if (high)
            return r == 4; // AH
        return r == 0 && sz >= 2; // AX/EAX/RAX
    }
    int phys = high ? r - 4 : r;
    return phys == target_reg;
}

static bool md_insn_reads_target(const Insn *n, int target_reg, bool check_ah) {
    if (n->memop || n->op == OP_LEA || n->op == OP_PREFETCH || n->op == OP_CLFLUSH) {
        if (n->addr16)
            return true;
        if (!n->riprel && !n->no_base && n->base == target_reg)
            return true;
        if (!n->riprel && !n->no_index && n->index == target_reg)
            return true;
    }
    switch (n->op) {
        case OP_NOP:
        case OP_PREFETCH:
        case OP_FENCE:
        case OP_CLC:
        case OP_STC:
        case OP_CMC:
        case OP_CLD:
        case OP_STD:
        case OP_CLFLUSH:
            return false;
        case OP_MOV:
            if (n->has_imm)
                return false;
            if (n->to_reg)
                return n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
            return md_touches_reg_or_ah(n->reg, n->sz, n->high_reg, target_reg, check_ah);
        case OP_LEA:
        case OP_SETCC:
            return false;
        case OP_MOVZX:
        case OP_MOVSX:
            return n->rm_reg && md_touches_reg_or_ah(n->rm, n->srcsz, n->high_rm, target_reg, check_ah);
        case OP_ALU:
            if (!n->has_imm && n->rm_reg && (n->sub == ALU_XOR || n->sub == ALU_SUB) &&
                n->reg == n->rm && n->high_reg == n->high_rm)
                return false; // xor r, r / sub r, r zeroes without reading
            if (n->to_reg) {
                if (md_touches_reg_or_ah(n->reg, n->sz, n->high_reg, target_reg, check_ah))
                    return true;
                return n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
            }
            if (n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah))
                return true;
            return !n->has_imm && md_touches_reg_or_ah(n->reg, n->sz, n->high_reg, target_reg, check_ah);
        case OP_INCDEC:
        case OP_NEG:
        case OP_NOT:
        case OP_BSWAP:
            return n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
        case OP_SHIFT:
            if (n->by_cl && md_touches_reg_or_ah(1, 1, false, target_reg, check_ah))
                return true;
            return n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
        case OP_CMOV:
            // CMOV conditionally preserves dst (reads dst too).
            if (md_touches_reg_or_ah(n->reg, n->sz, n->high_reg, target_reg, check_ah))
                return true;
            return n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
        case OP_BSF:
        case OP_BSR:
            // BSF/BSR leave dst unchanged on zero input (reads dst).
            if (md_touches_reg_or_ah(n->reg, n->sz, n->high_reg, target_reg, check_ah))
                return true;
            return n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
        case OP_TZCNT:
        case OP_LZCNT:
        case OP_POPCNT:
        case OP_MOVBE:
            if (n->op == OP_MOVBE && !n->to_reg)
                return md_touches_reg_or_ah(n->reg, n->sz, n->high_reg, target_reg, check_ah);
            return n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
        case OP_IMUL:
            if (!n->has_imm && md_touches_reg_or_ah(n->reg, n->sz, n->high_reg, target_reg, check_ah))
                return true;
            return n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
        case OP_MUL:
            // One-operand mul/imul reads RAX (only AL for 8-bit) and rm, never RDX unless rm is RDX.
            if (target_reg == 0 && (!check_ah || n->sz >= 2))
                return true;
            return n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
        case OP_CWD:
            return !check_ah && target_reg == 0;
        case OP_PUSH:
            if (target_reg == 4)
                return true;
            return !n->has_imm && n->rm_reg && md_touches_reg_or_ah(n->rm, n->sz, n->high_rm, target_reg, check_ah);
        case OP_POP:
            return target_reg == 4;
        case OP_CBW:
            // cbw (sz==2) reads AL only and writes AH; cwde/cdqe read AX/EAX.
            if (!check_ah)
                return target_reg == 0;
            return n->sz != 2;
        default:
            return true;
    }
}

static bool md_insn_kills_target(const Insn *n, int muldiv_sz, int target_reg, bool check_ah) {
    int need_sz = check_ah ? 2 : (muldiv_sz == 2 ? 2 : 4);
    switch (n->op) {
        case OP_MOV:
        case OP_LEA:
        case OP_MOVZX:
        case OP_MOVSX:
        case OP_TZCNT:
        case OP_LZCNT:
        case OP_POPCNT:
        case OP_IMUL:
            if (n->op == OP_MOV && !n->to_reg) {
                if (!n->rm_reg)
                    return false;
                if (check_ah && n->high_rm && n->rm == 4 && n->sz == 1)
                    return true;
                return !n->high_rm && n->rm == target_reg && n->sz >= need_sz;
            }
            if (n->op == OP_MOV && n->to_reg && check_ah && n->high_reg && n->reg == 4 && n->sz == 1)
                return true;
            return !n->high_reg && n->reg == target_reg && n->sz >= need_sz;
        case OP_ALU:
            if (!n->has_imm && n->rm_reg && (n->sub == ALU_XOR || n->sub == ALU_SUB) &&
                n->reg == n->rm && n->high_reg == n->high_rm) {
                if (check_ah && n->high_reg && n->reg == 4 && n->sz == 1)
                    return true;
                return !n->high_reg && n->reg == target_reg && n->sz >= need_sz;
            }
            return false;
        case OP_POP:
            return n->rm_reg && n->rm == target_reg && n->sz >= need_sz;
        case OP_CBW:
            return check_ah && n->sz == 2;
        case OP_MUL:
            if (check_ah)
                return true;
            return target_reg == 2 && n->sz >= need_sz;
        case OP_CWD:
            return !check_ah && target_reg == 2 && n->sz >= need_sz;
        default:
            return false;
    }
}

static void compute_muldiv_hi_live(const Insn *list, int count, const bool *is_target, u8 *hi_live) {
    bool has_md = false;
    for (int i = 0; i < count; i++) {
        hi_live[i] = 1;
        if (list[i].op == OP_DIV || list[i].op == OP_MUL)
            has_md = true;
    }
    if (!has_md)
        return;
    for (int i = 0; i < count; i++) {
        if (list[i].op != OP_DIV && list[i].op != OP_MUL)
            continue;
        bool check_ah = list[i].sz == 1;
        int target_reg = check_ah ? 0 : 2;
        u8 live = 1;
        for (int k = i + 1; k < count; k++) {
            if (is_target[k] || list[k].rip != list[k - 1].next)
                break;
            const Insn *n = &list[k];
            if (md_insn_reads_target(n, target_reg, check_ah))
                break;
            if (md_insn_kills_target(n, list[i].sz, target_reg, check_ah)) {
                live = 0;
                break;
            }
        }
        hi_live[i] = live;
    }
}

// Low 16 bits: xmm[r] (low 128b) bytes are all 0x00 or 0xFF.
// High 16 bits (16+r): ymm[r] (full 256b) bytes are all 0x00 or 0xFF.
static u32 update_byte_mask_xmm(u32 mask, const Insn *in) {
    switch (in->op) {
        case OP_SSE: {
            u32 rbit = 1u << (in->reg & 15);
            u32 ybit = 1u << (16 + (in->reg & 15));
            if (in->sub == 0) {
                if (in->pfx == 0x66 && (in->opc == 0x74 || in->opc == 0x75 || in->opc == 0x76 ||
                                        in->opc == 0x64 || in->opc == 0x65 || in->opc == 0x66))
                    return (mask & ~ybit) | rbit;
                if (in->rm_reg && (in->opc == 0x28 || in->opc == 0x10 || in->opc == 0x6F) &&
                    (in->pfx == 0 || in->pfx == 0x66 || (in->opc == 0x6F && in->pfx == 0xF3))) {
                    u32 bit = (mask >> (in->rm & 15)) & 1u;
                    return (mask & ~(rbit | ybit)) | (bit << (in->reg & 15));
                }
                if (in->rm_reg && (in->opc == 0x29 || in->opc == 0x11 || in->opc == 0x7F) &&
                    (in->pfx == 0 || in->pfx == 0x66 || (in->opc == 0x7F && in->pfx == 0xF3))) {
                    u32 bit = (mask >> (in->reg & 15)) & 1u;
                    u32 dm = 1u << (in->rm & 15);
                    u32 dy = 1u << (16 + (in->rm & 15));
                    return (mask & ~(dm | dy)) | (bit << (in->rm & 15));
                }
                if ((!in->rm_reg && (in->opc == 0x11 || in->opc == 0x13 || in->opc == 0x17 ||
                                      in->opc == 0x29 || in->opc == 0x2B || in->opc == 0x7F ||
                                      in->opc == 0xD6 || in->opc == 0xE7)) ||
                    in->opc == 0x2E || in->opc == 0x2F || in->opc == 0x50 ||
                    in->opc == 0xC5 || in->opc == 0xD7 || in->opc == 0xF7)
                    return mask;
                if (in->opc == 0x77)
                    return 0; // emms
            } else if (in->sub == 3 && in->pfx == 0x66 && (in->opc == 0x29 || in->opc == 0x37)) {
                return (mask & ~ybit) | rbit; // pcmpeqq / pcmpgtq
            }
            u32 kill = rbit | ybit;
            if (in->sub == 0 && in->rm_reg &&
                (in->opc == 0x71 || in->opc == 0x72 || in->opc == 0x73 ||
                 in->opc == 0x11 || in->opc == 0x29 || in->opc == 0x7F || in->opc == 0xD6)) {
                int rm = in->rm & 15;
                kill |= (1u << rm) | (1u << (16 + rm));
            }
            if (in->sub == 5 && (in->opc == 0x60 || in->opc == 0x62))
                kill |= (1u << 0) | (1u << 16); // pcmpestrm / pcmpistrm write XMM0
            return mask & ~kill;
        }
        case OP_VEX: {
            int d = in->reg & 15;
            u32 rbit = 1u << d, ybit = 1u << (16 + d);
            if (in->vex_map == 1 && in->opc == 0x77)
                return 0; // vzeroall / vzeroupper
            if (in->vex_map == 1 &&
                ((!in->rm_reg && (in->opc == 0x11 || in->opc == 0x13 || in->opc == 0x17 ||
                                  in->opc == 0x29 || in->opc == 0x2B || in->opc == 0x7F ||
                                  in->opc == 0xD6 || in->opc == 0xE7)) ||
                 in->opc == 0x2E || in->opc == 0x2F || in->opc == 0x50 ||
                 in->opc == 0xC5 || in->opc == 0xD7 || in->opc == 0xF7))
                return mask;
            if (in->vex_map == 2 && (in->opc == 0x0E || in->opc == 0x0F || in->opc == 0x17 ||
                                     in->opc == 0x2E || in->opc == 0x2F))
                return mask; // vtestps/pd, vptest, vmaskmov store
            if ((in->vex_map == 1 && in->pfx == 0x66 &&
                 (in->opc == 0x74 || in->opc == 0x75 || in->opc == 0x76 ||
                  in->opc == 0x64 || in->opc == 0x65 || in->opc == 0x66)) ||
                (in->vex_map == 2 && in->pfx == 0x66 && (in->opc == 0x29 || in->opc == 0x37)))
                return mask | rbit | ybit; // both L=0 (upper zeroed) and L=1 have all 32 bytes in {0x00, 0xFF}
            if (in->vex_map == 1 && in->rm_reg && in->pfx == 0x66 &&
                (in->opc == 0xDB || in->opc == 0xDF || in->opc == 0xEB || in->opc == 0xEF)) {
                int sh = in->vex_l ? 16 : 0;
                bool both = (((mask >> (sh + (in->vvvv & 15))) & 1u) != 0) &&
                            (((mask >> (sh + (in->rm & 15))) & 1u) != 0);
                return both ? (mask | rbit | ybit) : (mask & ~(rbit | ybit));
            }
            if (in->vex_map == 1 && in->rm_reg &&
                (in->opc == 0x28 || in->opc == 0x10 || in->opc == 0x6F ||
                 in->opc == 0x29 || in->opc == 0x11 || in->opc == 0x7F) &&
                (in->pfx == 0 || in->pfx == 0x66 || ((in->opc == 0x6F || in->opc == 0x7F) && in->pfx == 0xF3))) {
                bool ld = (in->opc == 0x10 || in->opc == 0x28 || in->opc == 0x6F);
                int dst = (ld ? in->reg : in->rm) & 15;
                int src = (ld ? in->rm : in->reg) & 15;
                u32 db = (1u << dst) | (1u << (16 + dst));
                int sh = in->vex_l ? 16 : 0;
                bool sm = ((mask >> (sh + src)) & 1u) != 0;
                return sm ? (mask | db) : (mask & ~db);
            }
            u32 kill = rbit | ybit;
            if ((in->vex_map == 1 && (in->opc == 0x71 || in->opc == 0x72 || in->opc == 0x73)) ||
                (in->vex_map == 2 && in->opc >= 0x90 && in->opc <= 0x93)) {
                int v = in->vvvv & 15;
                kill |= (1u << v) | (1u << (16 + v)); // vpsrl*/vpsra*/vpsll* imm8 & vgather* mask
            }
            if (in->rm_reg &&
                ((in->vex_map == 1 && (in->opc == 0x11 || in->opc == 0x29 || in->opc == 0x7F || in->opc == 0xD6)) ||
                 (in->vex_map == 3 && (in->opc == 0x19 || in->opc == 0x39 || in->opc == 0x1D)))) {
                int rm = in->rm & 15;
                kill |= (1u << rm) | (1u << (16 + rm)); // store-direction reg moves, vextractf128/i128, vcvtps2ph
            }
            if (in->vex_map == 3 && (in->opc == 0x60 || in->opc == 0x62))
                kill |= (1u << 0) | (1u << 16); // vpcmpestrm / vpcmpistrm write YMM0
            return mask & ~kill;
        }
        case OP_X87:
        case OP_CALL:
        case OP_CALLI:
        case OP_SYSCALL:
        case OP_SYSRET:
        case OP_IRET:
        case OP_INT:
        case OP_INT3:
        case OP_FXRSTOR:
        case OP_XRSTOR:
            return 0;
        default:
            return mask;
    }
}

#define MAX_STK_SLOTS 8
#define LEG32_BORROW_SLOTS 6
#define LEG32_BORROW_BASE 10 // ARM64 x10..x15 (unused in 32-bit x86; w8/w9 used by emit_x87_res.c)

typedef struct {
    u8 base;       // 4 (ESP/RSP) or 5 (EBP/RBP)
    u8 sz;         // 4 or 8
    i32 disp;
    int8_t gpr_alias;  // guest GPR (0..15) holding exact value, or -1
    int8_t mirror_reg; // ARM64 x10..x15 in TR_WALK_LEGACY32, or -1
    bool valid;
    bool hoisted;
} StkSlot;

static StkSlot stk_cache[MAX_STK_SLOTS];
static int stk_hoist_cnt;
static int stk_borrow_limit = LEG32_BORROW_SLOTS;
static u32 stk_mirror_rr;

static inline bool stk_is_leg32_borrow(void) {
    return tr_cpl == 3 && tr_compat && (walk_paging_flags & TR_WALK_LEGACY32) && !tr_single_step;
}

static inline bool stk_is_frame_mem(const Insn *in) {
    return tr_cpl == 3 && !tr_single_step && in->memop && !in->rm_reg && !in->seg && !in->addr16 &&
           !in->riprel && !in->no_base && in->no_index && (in->base == 4 || in->base == 5) &&
           !in->lock && (in->sz == 4 || (!tr_compat && in->sz == 8)) &&
           in->disp >= -2048 && in->disp <= 2048;
}

static void stk_cache_forget(void) {
    for (int i = 0; i < MAX_STK_SLOTS; i++) {
        stk_cache[i].valid = false;
        stk_cache[i].hoisted = false;
        stk_cache[i].gpr_alias = -1;
        stk_cache[i].mirror_reg = -1;
    }
    stk_hoist_cnt = 0;
    stk_borrow_limit = LEG32_BORROW_SLOTS;
}

static void stk_cache_forget_non_hoisted(void) {
    for (int i = 0; i < MAX_STK_SLOTS; i++) {
        if (stk_cache[i].valid && stk_cache[i].hoisted && stk_cache[i].mirror_reg >= 0) {
            stk_cache[i].gpr_alias = -1;
        } else {
            stk_cache[i].valid = false;
            stk_cache[i].hoisted = false;
            stk_cache[i].gpr_alias = -1;
            stk_cache[i].mirror_reg = -1;
        }
    }
}

static void stk_cache_kill_base(int base) {
    for (int i = 0; i < MAX_STK_SLOTS; i++) {
        if (stk_cache[i].valid && stk_cache[i].base == base) {
            stk_cache[i].valid = false;
            stk_cache[i].hoisted = false;
            stk_cache[i].gpr_alias = -1;
            stk_cache[i].mirror_reg = -1;
        }
    }
}

static void stk_cache_kill_gpr(int r) {
    if (r == 4 || r == 5)
        stk_cache_kill_base(r);
    for (int i = 0; i < MAX_STK_SLOTS; i++) {
        if (!stk_cache[i].valid)
            continue;
        if (stk_cache[i].gpr_alias == r) {
            stk_cache[i].gpr_alias = -1;
            if (stk_cache[i].mirror_reg < 0)
                stk_cache[i].valid = false;
        }
    }
}

static void stk_cache_kill_store_ex(u8 base, i32 disp, u8 sz, bool keep_hoisted) {
    i64 w0 = disp, w1 = (i64)disp + sz;
    for (int i = 0; i < MAX_STK_SLOTS; i++) {
        if (!stk_cache[i].valid)
            continue;
        if (stk_cache[i].base != base) {
            if (keep_hoisted && stk_cache[i].hoisted && stk_cache[i].mirror_reg >= 0) {
                stk_cache[i].gpr_alias = -1;
                continue;
            }
            // Unknown ESP vs EBP delta: invalidate other stack base conservatively.
            stk_cache[i].valid = false;
            stk_cache[i].hoisted = false;
            stk_cache[i].gpr_alias = -1;
            stk_cache[i].mirror_reg = -1;
            continue;
        }
        i64 s0 = stk_cache[i].disp, s1 = (i64)stk_cache[i].disp + stk_cache[i].sz;
        if (w0 < s1 && s0 < w1) {
            stk_cache[i].valid = false;
            stk_cache[i].hoisted = false;
            stk_cache[i].gpr_alias = -1;
            stk_cache[i].mirror_reg = -1;
        }
    }
}

static void stk_cache_kill_store(u8 base, i32 disp, u8 sz) {
    stk_cache_kill_store_ex(base, disp, sz, false);
}

static int stk_cache_find(u8 base, i32 disp, u8 sz) {
    for (int i = 0; i < MAX_STK_SLOTS; i++) {
        if (stk_cache[i].valid && stk_cache[i].base == base && stk_cache[i].disp == disp &&
            stk_cache[i].sz == sz && (stk_cache[i].gpr_alias >= 0 || stk_cache[i].mirror_reg >= 0))
            return i;
    }
    return -1;
}

static int stk_alloc_slot_idx(void) {
    for (int i = 0; i < MAX_STK_SLOTS; i++)
        if (!stk_cache[i].valid)
            return i;
    for (int i = 0; i < MAX_STK_SLOTS; i++)
        if (!stk_cache[i].hoisted)
            return i;
    return 0;
}

static int8_t stk_alloc_mirror_reg(void) {
    if (!stk_is_leg32_borrow() || stk_hoist_cnt >= stk_borrow_limit)
        return -1;
    u32 used = 0;
    for (int i = 0; i < MAX_STK_SLOTS; i++) {
        if (stk_cache[i].valid && stk_cache[i].mirror_reg >= LEG32_BORROW_BASE)
            used |= 1u << (stk_cache[i].mirror_reg - LEG32_BORROW_BASE);
    }
    for (int k = stk_hoist_cnt; k < stk_borrow_limit; k++) {
        if (!(used & (1u << k)))
            return (int8_t)(LEG32_BORROW_BASE + k);
    }
    int avail = stk_borrow_limit - stk_hoist_cnt;
    int8_t reg = (int8_t)(LEG32_BORROW_BASE + stk_hoist_cnt + (int)(stk_mirror_rr++ % (u32)avail));
    for (int i = 0; i < MAX_STK_SLOTS; i++) {
        if (stk_cache[i].valid && stk_cache[i].mirror_reg == reg) {
            stk_cache[i].mirror_reg = -1;
            if (stk_cache[i].gpr_alias < 0)
                stk_cache[i].valid = false;
        }
    }
    return reg;
}

static void stk_cache_record(u8 base, i32 disp, u8 sz, int gpr, bool emit_mirror) {
    int idx = stk_cache_find(base, disp, sz);
    if (idx < 0) {
        idx = stk_alloc_slot_idx();
        stk_cache[idx] = (StkSlot){
            .base = base, .sz = sz, .disp = disp,
            .gpr_alias = (int8_t)gpr, .mirror_reg = -1, .valid = true, .hoisted = false
        };
    } else {
        stk_cache[idx].gpr_alias = (int8_t)gpr;
    }
    if (emit_mirror && stk_is_leg32_borrow() && stk_cache[idx].mirror_reg < 0)
        stk_cache[idx].mirror_reg = stk_alloc_mirror_reg();
    if (emit_mirror && stk_cache[idx].mirror_reg >= 0 && stk_cache[idx].mirror_reg != gpr)
        mov_reg(sz == 8, stk_cache[idx].mirror_reg, gpr);
}

static inline bool stk_sse_vex_may_store(const Insn *in) {
    if (in->op == OP_SSE) {
        if (in->opc == 0xF7) // MASKMOVDQU/MASKMOVQ writes implicitly through [RDI/EDI] with memop==false
            return true;
        return in->memop &&
               (in->opc == 0x11 || in->opc == 0x13 || in->opc == 0x17 ||
                in->opc == 0x29 || in->opc == 0x2B || in->opc == 0x7F ||
                in->opc == 0xD6 || in->opc == 0xE7);
    }
    if (in->op == OP_VEX) {
        if (in->vex_map == 1) {
            if (in->opc == 0xF7) // VMASKMOVDQU implicit [RDI/EDI] store
                return true;
            return in->memop &&
                   (in->opc == 0x11 || in->opc == 0x13 || in->opc == 0x17 ||
                    in->opc == 0x29 || in->opc == 0x2B || in->opc == 0x7F ||
                    in->opc == 0xD6 || in->opc == 0xE7);
        }
        if (in->vex_map == 2) {
            return in->memop &&
                   (in->opc == 0x2E || in->opc == 0x2F ||
                    in->opc == 0x8E || in->opc == 0x8F ||
                    in->opc == 0x90 || in->opc == 0x91 ||
                    in->opc == 0x92 || in->opc == 0x93);
        }
        if (in->vex_map == 3) {
            return in->memop &&
                   (in->opc == 0x19 || in->opc == 0x1D || in->opc == 0x39);
        }
        return true;
    }
    return false;
}

// Forward intra-span demand check: returns true only when a later instruction in [idx+1..span_end)
// will actually read (base, disp, sz) from mirror_reg (after orig_gpr is modified, or when orig_gpr < 0).
static bool stk_slot_needs_mirror(const Insn *list, int idx, int span_end, const bool *is_target,
                                  u8 base, i32 disp, u8 sz, int orig_gpr) {
    if (!stk_is_leg32_borrow())
        return false;
    bool gpr_alive = (orig_gpr >= 0);
    i64 s0 = disp, s1 = (i64)disp + sz;
    for (int k = idx + 1; k < span_end; k++) {
        if (is_target[k])
            return false;
        const Insn *prev = &list[k - 1];
        if (k > idx + 1 && (is_uncond_term_op(prev->op) || prev->next != list[k].rip))
            return false;
        const Insn *n = &list[k];
        if (n->op == OP_MOV && stk_is_frame_mem(n) && !n->high_reg) {
            if (n->to_reg) {
                if (n->base == base && (i32)n->disp == disp && n->sz == sz) {
                    if (!gpr_alive)
                        return true;
                }
                if (n->reg == base)
                    return false;
                if (n->reg == orig_gpr)
                    gpr_alive = false;
                continue;
            }
            if (n->base != base)
                return false;
            i64 w0 = (i32)n->disp, w1 = w0 + n->sz;
            if (w0 < s1 && s0 < w1)
                return false;
            continue;
        }
        if (n->op == OP_ALU && stk_is_frame_mem(n) && !n->high_reg) {
            if (n->to_reg || n->sub == ALU_CMP || n->sub == ALU_TEST) {
                if (n->base == base && (i32)n->disp == disp && n->sz == sz) {
                    if (!gpr_alive)
                        return true;
                }
                if (n->to_reg) {
                    if (n->reg == base)
                        return false;
                    if (n->reg == orig_gpr)
                        gpr_alive = false;
                }
                continue;
            }
            if (!n->lock && n->sz == 4 &&
                (n->sub == ALU_ADD || n->sub == ALU_SUB || n->sub == ALU_AND ||
                 n->sub == ALU_OR || n->sub == ALU_XOR)) {
                if (n->base != base)
                    return false;
                if ((i32)n->disp == disp && sz == 4 && !gpr_alive)
                    return true;
                i64 w0 = (i32)n->disp, w1 = w0 + 4;
                if (w0 < s1 && s0 < w1)
                    return false;
                continue;
            }
            return false;
        }
        if (n->op == OP_INCDEC && stk_is_frame_mem(n) && !n->lock && n->sz == 4) {
            if (n->base != base)
                return false;
            if ((i32)n->disp == disp && sz == 4 && !gpr_alive)
                return true;
            i64 w0 = (i32)n->disp, w1 = w0 + 4;
            if (w0 < s1 && s0 < w1)
                return false;
            continue;
        }
        switch (n->op) {
            case OP_NOP:
            case OP_PREFETCH:
            case OP_FENCE:
            case OP_CLC:
            case OP_STC:
            case OP_CMC:
            case OP_CLD:
            case OP_STD:
            case OP_JCC:
            case OP_JMP:
            case OP_LDMXCSR:
                break;
            case OP_SSE:
            case OP_VEX:
                if (!tr_alignment_keeps(n) || stk_sse_vex_may_store(n))
                    return false;
                break;
            case OP_MOV:
                if (n->memop && !n->to_reg && !n->rm_reg)
                    return false;
                if (n->to_reg || n->rm_reg) {
                    int dst = n->to_reg ? (n->high_reg ? n->reg - 4 : n->reg)
                                        : (n->high_rm ? n->rm - 4 : n->rm);
                    if (dst == base)
                        return false;
                    if (dst == orig_gpr)
                        gpr_alive = false;
                } else {
                    return false;
                }
                break;
            case OP_ALU:
                if (!n->to_reg && !n->rm_reg) {
                    if (n->sub == ALU_CMP || n->sub == ALU_TEST)
                        break;
                    return false;
                }
                if (n->sub == ALU_CMP || n->sub == ALU_TEST)
                    break;
                if (n->to_reg || n->rm_reg) {
                    int dst = n->to_reg ? (n->high_reg ? n->reg - 4 : n->reg)
                                        : (n->high_rm ? n->rm - 4 : n->rm);
                    if (dst == base)
                        return false;
                    if (dst == orig_gpr)
                        gpr_alive = false;
                } else {
                    return false;
                }
                break;
            case OP_INCDEC:
            case OP_SHIFT:
            case OP_NEG:
            case OP_NOT:
            case OP_SETCC:
                if (n->rm_reg) {
                    int dst = n->high_rm ? (n->rm - 4) : n->rm;
                    if (dst == base)
                        return false;
                    if (dst == orig_gpr)
                        gpr_alive = false;
                } else {
                    return false;
                }
                break;
            case OP_CMOV:
            case OP_IMUL:
            case OP_BSF:
            case OP_BSR:
            case OP_TZCNT:
            case OP_LZCNT:
            case OP_POPCNT:
                if (stk_is_frame_mem(n) && n->base == base && (i32)n->disp == disp && n->sz == sz && !gpr_alive)
                    return true;
                // fallthrough
            case OP_MOVSX:
                if (n->op == OP_MOVSX && n->sz == 8 && n->srcsz == 4 &&
                    stk_is_frame_mem(n) && n->base == base && (i32)n->disp == disp && sz == 4 && !gpr_alive)
                    return true;
                // fallthrough
            case OP_MOVZX:
            case OP_LEA:
                if (n->reg == base)
                    return false;
                if (n->reg == orig_gpr)
                    gpr_alive = false;
                break;
            case OP_BSWAP:
                if (n->rm == base)
                    return false;
                if (n->rm == orig_gpr)
                    gpr_alive = false;
                break;
            case OP_PUSH:
                if (stk_is_frame_mem(n) && !n->has_imm && !n->sub && n->base == base && (i32)n->disp == disp && n->sz == sz && !gpr_alive)
                    return true;
                return false;
            default:
                return false;
        }
    }
    return false;
}

static void stk_cache_record_scratch_mirror(u8 base, i32 disp, u8 sz, int scratch_reg) {
    if (!stk_is_leg32_borrow())
        return;
    int idx = stk_cache_find(base, disp, sz);
    int8_t m = (idx >= 0 && stk_cache[idx].mirror_reg >= 0) ? stk_cache[idx].mirror_reg : stk_alloc_mirror_reg();
    if (m < 0)
        return;
    if (idx < 0) {
        idx = stk_alloc_slot_idx();
        stk_cache[idx] = (StkSlot){
            .base = base, .sz = sz, .disp = disp,
            .gpr_alias = -1, .mirror_reg = m, .valid = true, .hoisted = false
        };
    } else {
        stk_cache[idx].gpr_alias = -1;
        stk_cache[idx].mirror_reg = m;
    }
    mov_reg(sz == 8, m, scratch_reg);
}

static void stk_cache_update_ex(const Insn *in, bool keep_hoisted) {
    switch (in->op) {
        case OP_NOP:
        case OP_PREFETCH:
        case OP_FENCE:
        case OP_CLC:
        case OP_STC:
        case OP_CMC:
        case OP_CLD:
        case OP_STD:
        case OP_JCC:
        case OP_JMP:
        case OP_LDMXCSR:
            return;
        case OP_SSE:
        case OP_VEX:
            if (!tr_alignment_keeps(in) || stk_sse_vex_may_store(in)) {
                if (keep_hoisted) stk_cache_forget_non_hoisted(); else stk_cache_forget();
            }
            return;
        case OP_MOV:
            if (in->memop && !in->to_reg && !in->rm_reg) {
                if (stk_is_frame_mem(in))
                    stk_cache_kill_store_ex(in->base, (i32)in->disp, in->sz, keep_hoisted);
                else if (keep_hoisted)
                    stk_cache_forget_non_hoisted();
                else
                    stk_cache_forget();
                return;
            }
            if (in->to_reg || in->rm_reg) {
                int dst = in->to_reg ? (in->high_reg ? in->reg - 4 : in->reg)
                                     : (in->high_rm ? in->rm - 4 : in->rm);
                stk_cache_kill_gpr(dst);
                return;
            }
            if (keep_hoisted) stk_cache_forget_non_hoisted(); else stk_cache_forget();
            return;
        case OP_ALU:
            if (!in->to_reg && !in->rm_reg) {
                if (in->sub == ALU_CMP || in->sub == ALU_TEST)
                    return;
                if (stk_is_frame_mem(in))
                    stk_cache_kill_store_ex(in->base, (i32)in->disp, in->sz, keep_hoisted);
                else if (keep_hoisted)
                    stk_cache_forget_non_hoisted();
                else
                    stk_cache_forget();
                return;
            }
            if (in->sub == ALU_CMP || in->sub == ALU_TEST)
                return;
            if (in->to_reg || in->rm_reg) {
                int dst = in->to_reg ? (in->high_reg ? in->reg - 4 : in->reg)
                                     : (in->high_rm ? in->rm - 4 : in->rm);
                stk_cache_kill_gpr(dst);
                return;
            }
            if (keep_hoisted) stk_cache_forget_non_hoisted(); else stk_cache_forget();
            return;
        case OP_INCDEC:
        case OP_SHIFT:
        case OP_NEG:
        case OP_NOT:
        case OP_SETCC:
            if (in->rm_reg) {
                stk_cache_kill_gpr(in->high_rm ? (in->rm - 4) : in->rm);
                return;
            }
            if (stk_is_frame_mem(in))
                stk_cache_kill_store_ex(in->base, (i32)in->disp, in->sz, keep_hoisted);
            else if (keep_hoisted)
                stk_cache_forget_non_hoisted();
            else
                stk_cache_forget();
            return;
        case OP_MOVZX:
        case OP_MOVSX:
        case OP_LEA:
        case OP_CMOV:
        case OP_BSF:
        case OP_BSR:
        case OP_TZCNT:
        case OP_LZCNT:
        case OP_POPCNT:
        case OP_IMUL:
            stk_cache_kill_gpr(in->reg);
            return;
        case OP_BSWAP:
        case OP_RDPID:
            stk_cache_kill_gpr(in->rm);
            return;
        case OP_CWD:
            stk_cache_kill_gpr(2);
            return;
        case OP_CBW:
            stk_cache_kill_gpr(0);
            return;
        case OP_MUL:
        case OP_DIV:
            stk_cache_kill_gpr(0);
            stk_cache_kill_gpr(2);
            return;
        case OP_SHD:
            if (in->rm_reg) {
                stk_cache_kill_gpr(in->rm);
                return;
            }
            if (stk_is_frame_mem(in))
                stk_cache_kill_store_ex(in->base, (i32)in->disp, in->sz, keep_hoisted);
            else if (keep_hoisted)
                stk_cache_forget_non_hoisted();
            else
                stk_cache_forget();
            return;
        case OP_BT:
            if (in->sub == 0)
                return;
            if (in->rm_reg) {
                stk_cache_kill_gpr(in->rm);
                return;
            }
            if (in->has_imm && stk_is_frame_mem(in))
                stk_cache_kill_store_ex(in->base, (i32)in->disp, in->sz, keep_hoisted);
            else if (keep_hoisted)
                stk_cache_forget_non_hoisted();
            else
                stk_cache_forget();
            return;
        case OP_MOVBE:
            if (in->to_reg) {
                stk_cache_kill_gpr(in->reg);
                return;
            }
            if (stk_is_frame_mem(in))
                stk_cache_kill_store_ex(in->base, (i32)in->disp, in->sz, keep_hoisted);
            else if (keep_hoisted)
                stk_cache_forget_non_hoisted();
            else
                stk_cache_forget();
            return;
        default:
            if (keep_hoisted) stk_cache_forget_non_hoisted(); else stk_cache_forget();
            return;
    }
}

static bool stk_cache_safe_in_loop(const Insn *in, u8 base, bool *is_store, i64 *slo, i64 *shi,
                                   bool *is_nf_store, u8 *nf_width) {
    *is_store = false;
    *slo = 0;
    *shi = 0;
    *is_nf_store = false;
    *nf_width = 0;
    if (in->lock)
        return false;
    switch (in->op) {
        case OP_NOP:
        case OP_PREFETCH:
        case OP_FENCE:
        case OP_CLC:
        case OP_STC:
        case OP_CMC:
        case OP_CLD:
        case OP_STD:
        case OP_JCC:
        case OP_JMP:
        case OP_LDMXCSR:
            return true;
        case OP_SSE:
        case OP_VEX:
            if (!tr_alignment_keeps(in) || stk_sse_vex_may_store(in))
                return false;
            return true;
        case OP_MOV:
            if (in->memop && !in->to_reg && !in->rm_reg) {
                if (stk_is_frame_mem(in) && in->base == base) {
                    *is_store = true;
                    *slo = in->disp;
                    *shi = (i64)in->disp + in->sz;
                    return true;
                }
                if (in->seg || in->addr16 || in->riprel || in->sz < 1 || in->sz > 8)
                    return false;
                *is_nf_store = true;
                *nf_width = in->sz;
            }
            return true;
        case OP_ALU:
            if (!in->to_reg && !in->rm_reg && in->sub != ALU_CMP && in->sub != ALU_TEST) {
                if (stk_is_frame_mem(in) && in->base == base) {
                    *is_store = true;
                    *slo = in->disp;
                    *shi = (i64)in->disp + in->sz;
                    return true;
                }
                if (in->seg || in->addr16 || in->riprel || in->sz < 1 || in->sz > 8)
                    return false;
                *is_nf_store = true;
                *nf_width = in->sz;
            }
            return true;
        case OP_INCDEC:
        case OP_SHIFT:
        case OP_NEG:
        case OP_NOT:
        case OP_SETCC:
        case OP_SHD:
            if (!in->rm_reg) {
                if (stk_is_frame_mem(in) && in->base == base) {
                    *is_store = true;
                    *slo = in->disp;
                    *shi = (i64)in->disp + in->sz;
                    return true;
                }
                if (in->seg || in->addr16 || in->riprel || in->sz < 1 || in->sz > 8)
                    return false;
                *is_nf_store = true;
                *nf_width = in->sz;
            }
            return true;
        case OP_BT:
            if (in->sub != 0 && !in->rm_reg) {
                if (!in->has_imm)
                    return false;
                if (stk_is_frame_mem(in) && in->base == base) {
                    *is_store = true;
                    *slo = in->disp;
                    *shi = (i64)in->disp + in->sz;
                    return true;
                }
                if (in->seg || in->addr16 || in->riprel || in->sz < 1 || in->sz > 8)
                    return false;
                *is_nf_store = true;
                *nf_width = in->sz;
            }
            return true;
        case OP_MOVBE:
            if (!in->to_reg) {
                if (stk_is_frame_mem(in) && in->base == base) {
                    *is_store = true;
                    *slo = in->disp;
                    *shi = (i64)in->disp + in->sz;
                    return true;
                }
                if (in->seg || in->addr16 || in->riprel || in->sz < 1 || in->sz > 8)
                    return false;
                *is_nf_store = true;
                *nf_width = in->sz;
            }
            return true;
        case OP_MOVZX:
        case OP_MOVSX:
        case OP_LEA:
        case OP_CMOV:
        case OP_BSF:
        case OP_BSR:
        case OP_TZCNT:
        case OP_LZCNT:
        case OP_POPCNT:
        case OP_IMUL:
        case OP_BSWAP:
        case OP_CWD:
        case OP_CBW:
        case OP_MUL:
        case OP_DIV:
            return true;
        default:
            return false;
    }
}

static inline bool stk_insn_can_hit_cache(const Insn *in) {
    if (in->op == OP_MOV)
        return !in->high_reg && in->to_reg;
    if (in->op == OP_ALU)
        return !in->high_reg && (in->to_reg || in->sub == ALU_CMP || in->sub == ALU_TEST);
    return in->op == OP_IMUL || in->op == OP_CMOV ||
           in->op == OP_BSF || in->op == OP_BSR ||
           in->op == OP_TZCNT || in->op == OP_LZCNT || in->op == OP_POPCNT;
}

static bool find_unique_inner_loop(const Insn *list, int count, const int *tgt_idx, const int *fall_idx,
                                   int *out_L, int *out_R) {
    int L = -1, R = -1;
    for (int k = 0; k < count; k++) {
        u8 op = list[k].op;
        if ((op == OP_JCC || op == OP_JRCXZ || op == OP_JMP) && tgt_idx[k] >= 0 && tgt_idx[k] <= k) {
            if (L < 0)
                L = tgt_idx[k];
            else if (tgt_idx[k] != L)
                return false;
            if (k > R)
                R = k;
        }
        if (k + 1 < count && !is_uncond_term_op(op) && list[k].next != list[k + 1].rip &&
            fall_idx[k] >= 0 && fall_idx[k] <= k) {
            if (L < 0)
                L = fall_idx[k];
            else if (fall_idx[k] != L)
                return false;
            if (k > R)
                R = k;
        }
    }
    if (L < 0 || R <= L)
        return false;
    // Enforce single entry at L and no epilogue backedges into [0 .. R].
    for (int j = 0; j < count; j++) {
        if (j >= L && j <= R)
            continue;
        int t = tgt_idx[j], f = fall_idx[j];
        if (t > L && t <= R)
            return false;
        if (f > L && f <= R)
            return false;
        if (j > R && ((t >= 0 && t <= R) || (f >= 0 && f <= R)))
            return false;
    }
    *out_L = L;
    *out_R = R;
    return true;
}

// Tail-duplicate short 1..3-insn diamond merge tails ending in an unconditional flag killer
// so both incoming arms obtain private straight-line FlagDeopt / shift-alu spans.
static void duplicate_flag_deopt_diamonds(Insn *list, int *count_io) {
    for (int dup_pass = 0; dup_pass < 2; dup_pass++) {
        int n = *count_io;
        if (n < 4 || n >= MAX_INSNS - 4)
            break;
        int tmp_tgt[MAX_INSNS];
        int ref_cnt[MAX_INSNS];
        memset(ref_cnt, 0, (size_t)n * sizeof(int));
        for (int p = 0; p < n; p++) {
            const Insn *ip = &list[p];
            tmp_tgt[p] = -1;
            if (ip->op == OP_JCC || ip->op == OP_JRCXZ || ip->op == OP_JMP) {
                int ti = idx_of_rip(list, n, ip->target);
                tmp_tgt[p] = ti;
                if (ti >= 0)
                    ref_cnt[ti]++;
            }
            if (!is_uncond_term_op(ip->op) && p + 1 < n && ip->next != list[p + 1].rip) {
                int fi = idx_of_rip(list, n, ip->next);
                if (fi >= 0)
                    ref_cnt[fi]++;
            }
        }
        bool did_one = false;
        for (int j = 1; j < n; j++) {
            const Insn *jmp = &list[j];
            if (jmp->op != OP_JMP || ref_cnt[j] != 0)
                continue;
            const Insn *prev_j = &list[j - 1];
            if (is_uncond_term_op(prev_j->op) || prev_j->op == OP_CALL || prev_j->op == OP_CALLI ||
                prev_j->op == OP_JCC || prev_j->op == OP_JRCXZ || prev_j->riprel ||
                is_monitor_or_stop_op(prev_j->op) || prev_j->next != jmp->rip)
                continue;
            int m = tmp_tgt[j];
            if (m <= j || m >= n || ref_cnt[m] != 1)
                continue;
            if (is_uncond_term_op(list[m - 1].op) || list[m - 1].next != list[m].rip)
                continue;
            bool seen_memop = false;
            int found_k = -1;
            int max_k = (m + 4 < n) ? (m + 4) : n;
            for (int k = m; k < max_k; k++) {
                const Insn *ik = &list[k];
                if (k > m && (ref_cnt[k] != 0 || ik->rip != list[k - 1].next))
                    break;
                if (ik->reads != 0)
                    break;
                if (k > m && seen_memop && is_uncond_flag_killer(ik, F_ARITH)) {
                    found_k = k;
                    break;
                }
                if (k - m >= 3 || !deopt_safe_middle_insn(ik, FDEOPT_INC))
                    break;
                seen_memop |= ik->memop;
            }
            if (found_k < 0)
                continue;
            int tail_end = found_k;
            if (found_k + 1 < n && ref_cnt[found_k + 1] == 0 &&
                list[found_k + 1].rip == list[found_k].next &&
                list[found_k + 1].op == OP_JCC &&
                list[found_k].op == OP_ALU &&
                (list[found_k].sub == ALU_CMP || list[found_k].sub == ALU_TEST)) {
                u64 jtgt = list[found_k + 1].target;
                bool self_ref = false;
                for (int t = m; t <= found_k + 1; t++) {
                    if (list[t].rip == jtgt) {
                        self_ref = true;
                        break;
                    }
                }
                if (!self_ref)
                    tail_end = found_k + 1;
            }
            int len = tail_end - m + 1;
            if (len < 2 || len > 5 || n + len - 1 > MAX_INSNS)
                continue;
            Insn tail_buf[5];
            memcpy(tail_buf, &list[m], (size_t)len * sizeof(Insn));
            list[j - 1].next = tail_buf[0].rip;
            memmove(&list[j + len], &list[j + 1], (size_t)(n - (j + 1)) * sizeof(Insn));
            memcpy(&list[j], tail_buf, (size_t)len * sizeof(Insn));
            *count_io = n + len - 1;
            did_one = true;
            break;
        }
        if (!did_one)
            break;
    }
}

static inline bool mmx_overwrites_blind(const Insn *in, int mm) {
    return in->op == OP_SSE && in->sub == 0 && in->pfx == 0 &&
           ((in->opc == 0x6F && (in->reg & 7) == mm && (!in->rm_reg || (in->rm & 7) != mm)) ||
            (in->opc == 0x6E && (in->reg & 7) == mm));
}

static inline bool mmx_spill_safe_tail_op(u8 op) {
    return op == OP_ALU || op == OP_INCDEC || op == OP_MOV || op == OP_LEA ||
           op == OP_NOP || op == OP_SHIFT;
}

static void detect_peel_mmx_loop_spill(const Insn *list, int loop_L, int loop_R, int count,
                                       const int *tgt_idx, const bool *is_target,
                                       int *out_mm, int *out_tail_idx) {
    *out_mm = -1;
    *out_tail_idx = -1;
    if (loop_R + 1 >= count || list[loop_R].op != OP_JCC || tgt_idx[loop_R] != loop_L ||
        list[loop_R].next != list[loop_R + 1].rip)
        return;
    for (int k = loop_L + 1; k < loop_R; k++) {
        u8 op = list[k].op;
        if (is_target[k] || op == OP_JCC || op == OP_JRCXZ || op == OP_JMP)
            return;
    }
    if (list[loop_L].op != OP_SSE || list[loop_L].sub != 0 || list[loop_L].pfx != 0 ||
        (list[loop_L].opc != 0x6F && list[loop_L].opc != 0x6E))
        return;
    int mm = list[loop_L].reg & 7;
    if (!mmx_overwrites_blind(&list[loop_L], mm))
        return;
    int tail_store = -1;
    for (int k = loop_R - 1; k > loop_L; k--) {
        if (list[k].op == OP_SSE) {
            if (list[k].sub == 0 && list[k].pfx == 0 && list[k].opc == 0x7F &&
                !list[k].rm_reg && (list[k].reg & 7) == mm)
                tail_store = k;
            break;
        }
        if (!mmx_spill_safe_tail_op(list[k].op))
            return;
    }
    if (tail_store <= loop_L)
        return;
    int prev_w = -1;
    if (tr_insn_is_mmx_op(&list[tail_store - 1], &prev_w) && prev_w == mm) {
        *out_mm = mm;
        *out_tail_idx = tail_store - 1;
    }
}

static bool ymm_op_drops_cache(const Insn *in) {
    u8 op = in->op;
    if (op == OP_VEX)
        return tr_vex_cache_preserved_slots(in) == 0;
    return op == OP_SSE || op == OP_X87 || op == OP_LDMXCSR || op == OP_STMXCSR ||
           op == OP_FXSAVE || op == OP_FXRSTOR || op == OP_XSAVE || op == OP_XRSTOR ||
           op == OP_STRING || op == OP_JCC || op == OP_JRCXZ || op == OP_JMP ||
           op == OP_JMPI || op == OP_CALL || op == OP_CALLI || op == OP_RET ||
           op == OP_FAR || is_monitor_or_stop_op(op);
}

// O(N) backward pass over [ph_lo..ph_hi] computing per-instruction Belady next-use distances
// and rewrite-before-flush masks for YMM8..15.
static void compute_ymm_hints(const Insn *list, int ph_lo, int ph_hi, const bool *is_target,
                              int loop_L, u8 ph_kind, YmmInsnHint *hints) {
    u16 next_rd[8], next_wr[8];
    u8 dead_dist[8];
    for (int r = 0; r < 8; r++) {
        next_rd[r] = 0xFFFFu;
        next_wr[r] = 0xFFFFu;
        dead_dist[r] = 0xFFu;
    }
    for (int i = ph_hi; i >= ph_lo; i--) {
        const Insn *in = &list[i];
        bool cache_safe = tr_vex_is_cache_safe_nonfaulting(in);
        u8 rd_i = 0, wr_i = 0;
        bool full_wr_i = false;
        if (in->op == OP_VEX)
            tr_vex_ymm8_15_access(in, &rd_i, &wr_i, &full_wr_i);
        u8 rw_mask = 0;
        u8 kill_mask = 0;
        for (int r = 0; r < 8; r++) {
            hints[i].next_use[r] = next_rd[r];
            if (next_wr[r] <= 11u)
                rw_mask |= (u8)(1u << r);
            if (cache_safe && !((rd_i >> r) & 1u) &&
                (dead_dist[r] <= 3u || (full_wr_i && ((wr_i >> r) & 1u))))
                kill_mask |= (u8)(1u << r);
        }
        hints[i].rewrite_mask = rw_mask;
        hints[i].dead_kill_mask = kill_mask;

        // Advance distances by 1 for instruction i - 1.
        for (int r = 0; r < 8; r++) {
            if (next_rd[r] < 0xFFFEu) next_rd[r]++;
            if (next_wr[r] < 0xFFFEu) next_wr[r]++;
            if (dead_dist[r] < 0xFEu) dead_dist[r]++;
        }

        if (ymm_op_drops_cache(in)) {
            for (int r = 0; r < 8; r++) {
                next_rd[r] = 0xFFFFu;
                next_wr[r] = 0xFFFFu;
                dead_dist[r] = 0xFFu;
            }
        } else if (in->op == OP_VEX) {
            for (int r = 0; r < 8; r++) {
                if (((wr_i >> r) & 1u) && full_wr_i) {
                    next_rd[r] = 0xFFFFu;
                    if (cache_safe)
                        dead_dist[r] = 1u;
                }
                if ((rd_i >> r) & 1u) {
                    next_rd[r] = 1u;
                    dead_dist[r] = 0xFFu;
                }
                if ((wr_i >> r) & 1u)
                    next_wr[r] = 1u;
            }
        }
        // Any non-cache-safe or faulting instruction flushes dirty slots BEFORE executing,
        // so writes from i - 1 or earlier cannot defer past instruction i.
        if (!cache_safe) {
            for (int r = 0; r < 8; r++) {
                next_wr[r] = 0xFFFFu;
                dead_dist[r] = 0xFFu;
            }
        }
        // A CFG join or non-contiguous trace edge before instruction i resets non-pinned cache state.
        bool cfg_join = is_target[i] && !(i == loop_L && ph_kind == 2);
        if (cfg_join || (i > ph_lo && list[i - 1].next != in->rip)) {
            for (int r = 0; r < 8; r++) {
                if (cfg_join) {
                    next_rd[r] = 0xFFFFu;
                    next_wr[r] = 0xFFFFu;
                }
                dead_dist[r] = 0xFFu;
            }
        }
    }
}

// Detect live-in (loop-carried / loop-invariant) YMM8..15 registers inside a unique inner loop
// [loop_L..loop_R] that can be pinned CLEAN (write-through) in {v26..v31} across Pass 1 iterations.
static int detect_peel_ymm_loop(const Insn *list, int loop_L, int loop_R, const bool *is_target,
                                u8 *out_regs) {
    int max_slots = 6;
    u8 uncond_killed = 0;
    u8 live_in = 0;
    u16 rd_cnt[8] = {0}, wr_cnt[8] = {0};
    bool prefix_open = true;

    for (int k = loop_L; k <= loop_R; k++) {
        const Insn *kin = &list[k];
        if (k > loop_L && is_target[k])
            prefix_open = false;
        u8 op = kin->op;
        if (op == OP_SSE || op == OP_X87 || op == OP_LDMXCSR || op == OP_STMXCSR ||
            op == OP_FXSAVE || op == OP_FXRSTOR || op == OP_XSAVE || op == OP_XRSTOR ||
            op == OP_STRING || op == OP_CALL || op == OP_CALLI || op == OP_RET ||
            op == OP_FAR || is_monitor_or_stop_op(op))
            return 0;
        if (op == OP_VEX) {
            int keep = tr_vex_cache_preserved_slots(kin);
            if (keep < max_slots)
                max_slots = keep;
            if (max_slots == 0)
                return 0;
            u8 rd = 0, wr = 0;
            bool full_wr = false;
            tr_vex_ymm8_15_access(kin, &rd, &wr, &full_wr);
            for (int r = 0; r < 8; r++) {
                if ((rd >> r) & 1u) {
                    rd_cnt[r]++;
                    if (!((uncond_killed >> r) & 1u))
                        live_in |= (u8)(1u << r);
                }
                if ((wr >> r) & 1u) {
                    wr_cnt[r]++;
                    if (prefix_open && full_wr)
                        uncond_killed |= (u8)(1u << r);
                }
            }
        }
        if (op == OP_JCC || op == OP_JRCXZ || op == OP_JMP)
            prefix_open = false;
    }

    if (!live_in || max_slots <= 0)
        return 0;

    // Rank live-in registers by read frequency (ties: read-only constants first).
    u8 order[8];
    int ncand = 0;
    for (int r = 0; r < 8; r++) {
        if ((live_in >> r) & 1u)
            order[ncand++] = (u8)r;
    }
    for (int a = 0; a < ncand; a++) {
        for (int b = a + 1; b < ncand; b++) {
            int ra = order[a], rb = order[b];
            bool b_better = (rd_cnt[rb] > rd_cnt[ra]) ||
                            (rd_cnt[rb] == rd_cnt[ra] && wr_cnt[rb] == 0 && wr_cnt[ra] > 0);
            if (b_better) {
                order[a] = (u8)rb;
                order[b] = (u8)ra;
            }
        }
    }

    int cnt = ncand < max_slots ? ncand : max_slots;
    // Guarantee every VEX instruction inside the loop has enough dynamic scratch slots
    // for any unpinned YMM8..15 operands so Pass 1 never falls back to flush_and_drop().
    while (cnt > 0) {
        u8 pin_bits = 0;
        for (int s = 0; s < cnt; s++)
            pin_bits |= (u8)(1u << order[s]);
        int dyn_avail = max_slots - cnt;
        bool slack_ok = true;
        for (int k = loop_L; k <= loop_R; k++) {
            const Insn *kin = &list[k];
            if (kin->op != OP_VEX || !kin->vex_l)
                continue;
            u8 rd = 0, wr = 0;
            bool full_wr = false;
            tr_vex_ymm8_15_access(kin, &rd, &wr, &full_wr);
            u8 unpinned_used = (u8)((rd | wr) & ~pin_bits);
            if (!unpinned_used)
                continue;
            int nunp = __builtin_popcount((unsigned)unpinned_used);
            int map = kin->vex_map, opc = kin->opc, pfx = kin->pfx;
            bool is_fma = (map == 2 && pfx == 0x66 &&
                           ((opc >= 0x98 && opc <= 0x9E) || (opc >= 0xA8 && opc <= 0xAE) || (opc >= 0xB8 && opc <= 0xBE)) &&
                           ((opc & 1) == 0));
            bool is_madd = (map == 1 && pfx == 0x66 && (opc == 0xF5 || opc == 0xE4 || opc == 0xE5));
            bool is_shuf = (map == 1 && pfx == 0x66 && opc == 0x70 && kin->rm_reg);
            bool is_vblend = (map == 3 && pfx == 0x66 && (opc == 0x4A || opc == 0x4B || opc == 0x4C));
            int need = 0;
            if (is_fma)
                need = nunp;
            else if (is_madd)
                need = nunp >= 2 ? 1 : 0;
            else if (is_shuf)
                need = ((rd & ~pin_bits) != 0) ? 1 : 0;
            else if (is_vblend)
                need = nunp >= 2 ? 1 : 0;
            if (need > dyn_avail) {
                slack_ok = false;
                break;
            }
        }
        if (slack_ok)
            break;
        cnt--;
    }

    for (int s = 0; s < cnt; s++)
        out_regs[s] = (u8)(8 + order[s]);
    return cnt;
}

static TrResult do_translate(int key, int view, u64 cr3, int cpl, u64 rip, bool single) {
    (void)view;
    u64 t0 = tr_timing ? mach_absolute_time() : 0;
    TrResult res = {0};
    res.frames[0] = res.frames[1] = ~0ULL;
    static Insn list[MAX_INSNS];
    walk_cr3 = cr3;
    walk_cpl = cpl;
    fetch_cache_reset();
    tr_cpl = cpl;
    tr_single_step = single;
    if (tr_needs_flush()) {
        flush_everything();
        res.flushed = true;
    }
    cur_part = KEY_PART(key);
    cc_skip_stubs(cur_part);
    tr_cc = cc_cursor[cur_part];
    int count = 0;
    u64 pc = rip, page = rip & ~0xfffULL, frame;
    if (!single) {
        if (frame_unprotected(rip, &frame)) {
            res.unprotected = frame + 1;
            return res;
        }
        if (reuse_dead_block((u32)key, cpl, rip, &res)) {
            if (tr_timing)
                stats.translate_ns += mach_absolute_time() - t0;
            return res;
        }
    }
    fetch_lo = ~0ULL;
    fetch_hi = 0;
    // Before the bytes, as the mapping can move at any time: a frame walked after them could be one the block was never read from, and looking again later would agree with it.
    u64 gpa0 = 0, gpa1 = ~0ULL;
    bool ok0 = fetch_walk(rip, &gpa0);
    res.frames[0] = gpa0 & ~0xfffULL;
    if (IS_KEY_PFN_USER(key) && (!ok0 || (res.frames[0] >> 12) != (u64)(key & 0x00FFFFFFu))) {
        key = view;
        cur_part = 1;
        cc_skip_stubs(1);
        tr_cc = cc_cursor[1];
    }
    compile_inputs_begin(rip, cpl, tr_compat, (u32)key, res.frames[0], single);
    int jmps_followed = 0;
    do {
        if ((pc & 0xfff) > 4096 - 15) {
            if (!fetch_walk((pc | 0xfff) + 1, &gpa1))
                gpa1 = ~0ULL;
            if (!single && frame_unprotected((pc | 0xfff) + 1, &frame)) {
                compile_inputs_reject(TR_CI_UNPROTECTED);
                compile_inputs_finish();
                res.unprotected = frame + 1;
                return res;
            }
        }
        x86_decode(pc, &list[count]);
        Insn *in = &list[count];
        if (in->op == OP_BAD && in->why && !strcmp(in->why, "FETCH_FAULT")) {
            if (count == 0) {
                compile_inputs_reject(TR_CI_FETCH_FAULT);
                compile_inputs_finish();
                res.fetch_fault_va = in->target ? in->target : pc;
                return res;
            }
            break; // cut the block before it, the fault belongs to the instruction when it runs
        }
        if (in->op == OP_BAD || in->op == OP_UD)
            compile_inputs_reject(TR_CI_UNSUPPORTED);
        // PFN-shared user blocks must stay within a single 4 KiB frame so another process mapping a
        // different neighbor page cannot execute stale bytes. Cut before a straddling trailing insn.
        if (IS_KEY_PFN_USER(key) && count > 0 && in->next > page + 4096)
            break;
        if (!single && in->op == OP_JMP && in->target > in->rip &&
            (in->target & ~0xfffULL) == page && jmps_followed < 2 && count + 2 < MAX_INSNS) {
            pc = in->target;
            count++;
            jmps_followed++;
            continue;
        }
        pc = in->next;
        count++;
        if (in->next > page + 4096 && count > 0) {
            // Crossed into the next page: record it, end here.
            if (gpa1 != ~0ULL)
                res.frames[1] = gpa1 & ~0xfffULL;
            break;
        }
    } while (!single && count < MAX_INSNS && !insn_is_terminator(&list[count - 1]) && (pc & ~0xfffULL) == page);

    // If the very first instruction of a PFN-shared user block straddles onto a second page, demote it
    // to a per-view part 1 block so neighbor-page differences between processes remain sound.
    if (IS_KEY_PFN_USER(key) && res.frames[1] != ~0ULL) {
        key = view;
        cur_part = 1;
        cc_skip_stubs(1);
        tr_cc = cc_cursor[1];
    }

    u64 page1_va = (walk_paging_flags & TR_WALK_LEGACY32) ? (u32)(page + 4096) : (page + 4096);
    bool no_reuse_block = false;
    if (!single && (tr_compat || tr_cpl == 3) && count > 0 && count < MAX_INSNS && res.frames[1] == ~0ULL)
        expand_forward_dag(list, &count, key, rip, page);
    if (!single && tr_precise_flags && !tr_no_flag_deopt && !cfg.all_flags_live && count >= 4 && count < MAX_INSNS - 4)
        duplicate_flag_deopt_diamonds(list, &count);

    // Recognize MSVC _ftol2_sse fast path callees (same-page or cross-page) for 32-bit resident folding.
    if (tr_compat && !single && tr_x87_resident && !(key & KEY_DOMAIN) && !cfg.all_flags_live) {
        for (int k = 0; k < count; k++) {
            Insn *in = &list[k];
            if (in->op != OP_CALL || in->sub != 0)
                continue;
            u64 t = in->target, cal_page = t & ~0xfffULL;
            if ((t & 0xfffULL) + 28 > 4096)
                continue;
            u64 cal_gpa = 0;
            if (!fetch_walk(t, &cal_gpa))
                continue;
            u64 cal_frame = cal_gpa & ~0xfffULL;
            if (!is_ram(cal_gpa))
                continue;
            if (cal_frame == res.frames[0] && cal_page != page)
                continue;
            if (cal_frame != res.frames[0]) {
                if (cal_page == page || page_slot(cal_page) == page_slot(page))
                    continue;
                if (res.frames[1] != ~0ULL && (res.frames[1] != cal_frame || page1_va != cal_page))
                    continue;
            }
            const u8 *b = ram_at(cal_gpa);
            if (b[0] == 0x83 && b[1] == 0x3d && b[6] == 0x00 && b[7] == 0x74 &&
                memcmp(b + 9, "\x55\x8b\xec\x83\xec\x08\x83\xe4\xf8\xdd\x1c\x24\xf2\x0f\x2c\x04\x24\xc9\xc3", 19) == 0) {
                if (cal_frame != res.frames[0]) {
                    if (frame_unprotected(t, &frame)) {
                        compile_inputs_reject(TR_CI_UNPROTECTED);
                        compile_inputs_finish();
                        res.unprotected = frame + 1;
                        return res;
                    }
                    res.frames[1] = cal_frame;
                    page1_va = cal_page;
                } else if (t < fetch_lo || t + 28 > fetch_hi) {
                    no_reuse_block = true;
                }
                in->sub = CALL_SUB_FTOL2_SSE;
                in->imm = (i64)(u64)((u32)b[2] | ((u32)b[3] << 8) | ((u32)b[4] << 16) | ((u32)b[5] << 24));
            }
        }
    }

    Insn *last = &list[count - 1];
    bool fallthrough_end = !is_uncond_term_op(last->op);

    int tgt_idx[MAX_INSNS], fall_idx[MAX_INSNS];
    u8 ext_tgt_live[MAX_INSNS], ext_fall_live[MAX_INSNS];
    bool is_target[MAX_INSNS];
    memset(is_target, 0, (size_t)count * sizeof(bool));
    for (int i = 0; i < count; i++) {
        const Insn *in = &list[i];
        tgt_idx[i] = -1;
        fall_idx[i] = -1;
        ext_tgt_live[i] = 0;
        ext_fall_live[i] = 0;
        if (in->op == OP_JCC || in->op == OP_JRCXZ || in->op == OP_JMP) {
            int ti = idx_of_rip(list, count, in->target);
            tgt_idx[i] = ti;
            if (ti >= 0)
                is_target[ti] = true;
            else
                ext_tgt_live[i] = (u8)flags_needed_at(in->target, page, in->op == OP_JMP ? 3 : 2, list, count);
        } else if (in->op == OP_CALL) {
            if (!tr_precise_flags && (in->target & ~0xfffULL) == page && ((in->target + 15) & ~0xfffULL) == page)
                ext_tgt_live[i] = (u8)flags_needed_at(in->target, page, 2, list, count);
            else
                ext_tgt_live[i] = F_ARITH;
        }
        if (!is_uncond_term_op(in->op)) {
            if (i + 1 < count && list[i + 1].rip == in->next) {
                fall_idx[i] = i + 1;
            } else {
                int fi = idx_of_rip(list, count, in->next);
                fall_idx[i] = fi;
                if (fi >= 0)
                    is_target[fi] = true;
                else
                    ext_fall_live[i] = (u8)flags_needed_at(in->next, page, 2, list, count);
            }
        }
        if (i > 0 && (is_uncond_term_op(list[i - 1].op) || list[i - 1].next != in->rip))
            is_target[i] = true;
    }

    static u8 live_after[MAX_INSNS], live_before[MAX_INSNS];
    if (cfg.all_flags_live) {
        memset(live_after, F_ARITH, (size_t)count);
        memset(live_before, F_ARITH, (size_t)count);
    } else {
        memset(live_after, 0, (size_t)count);
        memset(live_before, 0, (size_t)count);
        bool changed = true;
        for (int pass = 0; pass < 8 && changed; pass++) {
            changed = false;
            for (int i = count - 1; i >= 0; i--) {
                const Insn *in = &list[i];
                u8 out_f;
                if (in->op == OP_JMP) {
                    out_f = tgt_idx[i] >= 0 ? live_before[tgt_idx[i]] : ext_tgt_live[i];
                } else if (is_uncond_term_op(in->op) || in->op == OP_CALLI) {
                    out_f = F_ARITH;
                } else if (in->op == OP_CALL && in->sub == CALL_SUB_FTOL2_SSE) {
                    out_f = fall_idx[i] >= 0 ? live_before[fall_idx[i]] : ext_fall_live[i];
                } else if (in->op == OP_CALL) {
                    out_f = ext_tgt_live[i];
                } else if (in->op == OP_JCC || in->op == OP_JRCXZ) {
                    u8 f = fall_idx[i] >= 0 ? live_before[fall_idx[i]] : ext_fall_live[i];
                    u8 t = tgt_idx[i] >= 0 ? live_before[tgt_idx[i]] : ext_tgt_live[i];
                    out_f = f | t;
                } else {
                    out_f = fall_idx[i] >= 0 ? live_before[fall_idx[i]] : ext_fall_live[i];
                }
                u8 lb = (in->op == OP_CALL && in->sub == CALL_SUB_FTOL2_SSE)
                            ? 0
                            : (u8)((out_f & ~in->writes) | insn_reads(in));
                if (out_f != live_after[i] || lb != live_before[i]) {
                    live_after[i] = out_f;
                    live_before[i] = lb;
                    changed = true;
                }
            }
        }
        if (changed) {
            memset(live_after, F_ARITH, (size_t)count);
            memset(live_before, F_ARITH, (size_t)count);
        }
    }

    static u8 arch_live_after[MAX_INSNS], arch_live_before[MAX_INSNS];
    if (cfg.all_flags_live) {
        memset(arch_live_after, F_ARITH, (size_t)count);
        memset(arch_live_before, F_ARITH, (size_t)count);
    } else {
        memset(arch_live_after, 0, (size_t)count);
        memset(arch_live_before, 0, (size_t)count);
        bool changed = true;
        for (int pass = 0; pass < 8 && changed; pass++) {
            changed = false;
            for (int i = count - 1; i >= 0; i--) {
                const Insn *in = &list[i];
                u8 out_f;
                if (in->op == OP_JMP) {
                    out_f = tgt_idx[i] >= 0 ? arch_live_before[tgt_idx[i]] : ext_tgt_live[i];
                } else if (is_uncond_term_op(in->op) || in->op == OP_CALLI) {
                    out_f = F_ARITH;
                } else if (in->op == OP_CALL && in->sub == CALL_SUB_FTOL2_SSE) {
                    out_f = fall_idx[i] >= 0 ? arch_live_before[fall_idx[i]] : ext_fall_live[i];
                } else if (in->op == OP_CALL) {
                    out_f = ext_tgt_live[i];
                } else if (in->op == OP_JCC || in->op == OP_JRCXZ) {
                    u8 f = fall_idx[i] >= 0 ? arch_live_before[fall_idx[i]] : ext_fall_live[i];
                    u8 t = tgt_idx[i] >= 0 ? arch_live_before[tgt_idx[i]] : ext_tgt_live[i];
                    out_f = f | t;
                } else {
                    out_f = fall_idx[i] >= 0 ? arch_live_before[fall_idx[i]] : ext_fall_live[i];
                }
                u8 lb = (in->op == OP_CALL && in->sub == CALL_SUB_FTOL2_SSE)
                            ? 0
                            : (u8)((out_f & ~in->writes) | in->reads);
                if (out_f != arch_live_after[i] || lb != arch_live_before[i]) {
                    arch_live_after[i] = out_f;
                    arch_live_before[i] = lb;
                    changed = true;
                }
            }
        }
        if (changed) {
            memset(arch_live_after, F_ARITH, (size_t)count);
            memset(arch_live_before, F_ARITH, (size_t)count);
        }
    }

    static u8 muldiv_hi_live[MAX_INSNS];
    compute_muldiv_hi_live(list, count, is_target, muldiv_hi_live);

    static u16 zext32_before[MAX_INSNS];
    if (tr_compat || single) {
        memset(zext32_before, 0, (size_t)count * sizeof(u16));
    } else {
        static bool zseen[MAX_INSNS];
        for (int i = 0; i < count; i++) {
            zext32_before[i] = i == 0 ? 0 : 0xFFFFu;
            zseen[i] = (i == 0);
        }
        bool zchg = true;
        for (int pass = 0; pass < 8 && zchg; pass++) {
            zchg = false;
            for (int i = 0; i < count; i++) {
                if (!zseen[i])
                    continue;
                const Insn *in = &list[i];
                u16 m = zext32_before[i];
                u16 out = 0;
                switch (in->op) {
                    case OP_NOP:
                    case OP_JCC:
                    case OP_JMP:
                    case OP_RET:
                    case OP_FENCE:
                    case OP_SERIALIZE:
                    case OP_PREFETCH:
                    case OP_CLFLUSH:
                        out = m;
                        break;
                    case OP_RDPID:
                        out = (u16)(m | (1u << in->rm));
                        break;
                    case OP_JRCXZ:
                        out = (in->sub == 0) ? m : (u16)(m & ~(1u << 1));
                        break;
                    case OP_BT:
                        if (in->sub == 0)
                            out = m;
                        else if (in->rm_reg) {
                            int r = in->high_rm ? (in->rm - 4) : in->rm;
                            out = (!in->high_rm && in->sz == 4) ? (u16)(m | (1u << r)) : (u16)(m & ~(1u << r));
                        } else
                            out = m;
                        break;
                    case OP_PUSH:
                        out = (u16)(m & ~(1u << 4));
                        break;
                    case OP_POP:
                        out = (u16)(m & ~((1u << 4) | (in->rm_reg ? (1u << (in->high_rm ? (in->rm - 4) : in->rm)) : 0u)));
                        break;
                    case OP_MOV: {
                        if (!in->to_reg && !in->rm_reg) {
                            out = m;
                            break;
                        }
                        int rd = in->to_reg ? in->reg : in->rm;
                        bool hi = in->to_reg ? in->high_reg : in->high_rm;
                        if (!hi && in->sz == 4) {
                            out = (u16)(m | (1u << rd));
                        } else if (!hi && in->sz == 8) {
                            if (in->has_imm)
                                out = ((u64)in->imm <= 0xFFFFFFFFULL) ? (u16)(m | (1u << rd)) : (u16)(m & ~(1u << rd));
                            else if (in->rm_reg) {
                                int rs = in->to_reg ? in->rm : in->reg;
                                bool rhi = in->to_reg ? in->high_rm : in->high_reg;
                                out = (!rhi && ((m >> rs) & 1u)) ? (u16)(m | (1u << rd)) : (u16)(m & ~(1u << rd));
                            } else
                                out = (u16)(m & ~(1u << rd));
                        } else {
                            int r = hi ? (rd - 4) : rd;
                            out = (u16)(m & ~(1u << r));
                        }
                        break;
                    }
                    case OP_MOVZX:
                        out = (in->sz == 4 || (in->sz == 8 && in->srcsz <= 4))
                                  ? (u16)(m | (1u << in->reg))
                                  : (u16)(m & ~(1u << in->reg));
                        break;
                    case OP_MOVSX:
                    case OP_LEA:
                    case OP_IMUL:
                    case OP_POPCNT:
                    case OP_TZCNT:
                    case OP_LZCNT:
                        out = (in->sz == 4) ? (u16)(m | (1u << in->reg)) : (u16)(m & ~(1u << in->reg));
                        break;
                    case OP_BSWAP:
                        out = (in->sz == 4) ? (u16)(m | (1u << in->rm)) : (u16)(m & ~(1u << in->rm));
                        break;
                    case OP_CRC32:
                        out = (u16)(m | (1u << in->reg));
                        break;
                    case OP_ALU: {
                        if (in->sub == ALU_CMP || in->sub == ALU_TEST || (!in->to_reg && !in->rm_reg)) {
                            out = m;
                            break;
                        }
                        int rd = in->to_reg ? in->reg : in->rm;
                        bool hi = in->to_reg ? in->high_reg : in->high_rm;
                        if (!hi && in->sz == 4)
                            out = (u16)(m | (1u << rd));
                        else if (!hi && in->sz == 8 && in->sub == ALU_AND && in->has_imm && (u64)in->imm <= 0xFFFFFFFFULL)
                            out = (u16)(m | (1u << rd));
                        else {
                            int r = hi ? (rd - 4) : rd;
                            out = (u16)(m & ~(1u << r));
                        }
                        break;
                    }
                    case OP_INCDEC:
                    case OP_NEG:
                    case OP_NOT:
                    case OP_SHIFT:
                    case OP_SHD:
                        if (!in->rm_reg) {
                            out = m;
                        } else {
                            int r = in->high_rm ? (in->rm - 4) : in->rm;
                            if (!in->high_rm && in->sz == 4)
                                out = (u16)(m | (1u << r));
                            else if (!in->high_rm && in->op == OP_SHIFT && in->sz == 8 &&
                                     in->sub == SH_SHR && in->has_imm && (in->imm & 63) >= 32)
                                out = (u16)(m | (1u << r));
                            else
                                out = (u16)(m & ~(1u << r));
                        }
                        break;
                    case OP_SETCC:
                        if (!in->rm_reg)
                            out = m;
                        else {
                            int r = in->high_rm ? (in->rm - 4) : in->rm;
                            out = (u16)(m & ~(1u << r));
                        }
                        break;
                    case OP_CMOV:
                    case OP_BSF:
                    case OP_BSR:
                        out = (u16)(m & ~(1u << in->reg));
                        break;
                    case OP_SSE:
                    case OP_VEX:
                        out = tr_alignment_keeps(in) ? m : 0;
                        break;
                    default:
                        out = 0;
                        break;
                }
                int succ[2] = {tgt_idx[i], fall_idx[i]};
                for (int si = 0; si < 2; si++) {
                    int s = succ[si];
                    if (s < 0)
                        continue;
                    if (!zseen[s]) {
                        zext32_before[s] = out;
                        zseen[s] = true;
                        zchg = true;
                    } else {
                        u16 nw = (u16)(zext32_before[s] & out);
                        if (nw != zext32_before[s]) {
                            zext32_before[s] = nw;
                            zchg = true;
                        }
                    }
                }
            }
        }
        if (zchg) {
            memset(zext32_before, 0, (size_t)count * sizeof(u16));
        } else {
            for (int i = 0; i < count; i++)
                if (!zseen[i])
                    zext32_before[i] = 0;
        }
    }

    block_insns = list;
    insn_total = count;
    pend_count = 0;
    fwd_count = 0;
    l1_miss_count = 0;
    stack_run_count = 0;
    bool tr_osxsave_checked = false;
    u32 *start = tr_cc;
    if (ctx_ptr->vcpu_count > 1) // a kill patches the entry word under peers running it: nop to svc is a change the architecture allows, an arbitrary word isn't
        E(0xD503201Fu);
    u32 first_deopt_part = cur_part ? (OFF_FLAG_DEOPT2 - OFF_FLAG_DEOPT) / sizeof(FlagDeopt) : 0;
    u32 max_deopt_part = (u32)(cur_part ? FLAG_DEOPT_ENTRIES_1 : FLAG_DEOPT_ENTRIES);
    u32 deopt0 = flag_deopt_used[cur_part];
    u32 deopt_cnt = 0;
    bool deopt_active = false;
    int deopt_kill = -1;
    FlagDeopt deopt_cur;
    memset(&deopt_cur, 0, sizeof deopt_cur);
    bool mmx_deopt_active = false;
    int mmx_deopt_kill = -1;
    FlagDeopt mmx_deopt_cur;
    memset(&mmx_deopt_cur, 0, sizeof mmx_deopt_cur);

    typedef struct {
        u32 *cbz_site;
        u64 target;
        int target_idx;
        bool is_dec;
    } IncDecExit;
    IncDecExit incdec_exits[MAX_PENDING];
    int incdec_exit_count = 0;

    u32 map0 = pc_map_used[cur_part];
    u32 first_map_part = cur_part ? (OFF_PCMAP2 - OFF_PCMAP) / sizeof(PcMap) : 0;
    u32 max_pcmap_part = (u32)(cur_part ? PCMAP_ENTRIES_1 : PCMAP_ENTRIES);
    u32 *last_arm = NULL;
    int last_op = -1;
    tr_alignment_forget();
    tr_track_forget();
    tr_ad_cache_set_enabled(true);
    stk_cache_forget();
    tr_sse_state_forget();
    tr_ad_page = ~0ULL;
    u32 byte_mask_xmm = 0;

    int loop_L = -1, loop_R = -1;
    bool has_unique_loop = !single && find_unique_inner_loop(list, count, tgt_idx, fall_idx, &loop_L, &loop_R);

    // 1-iteration inner-loop peeling: if [loop_L..loop_R] has a unique loop header and preserves
    // prefix-verified alignment checks and/or MMX/NEON state across iterations, emit iteration 0
    // once and jump backedges to an optimized fast loop body [loop_L..loop_R].
    bool peel_self_loop = false;
    AlignSnapshot peel_align = {0};
    bool peel_neon_touched = false;
    bool peel_mmx_entered = false;
    u8 peel_mmx_exp_mask = 0;
    typedef struct {
        u8 base;
        u8 reg;
        i32 disp;
        int first_idx;
    } PeelStkSlot;
    PeelStkSlot peel_stk[5];
    int peel_stk_cnt = 0;
    bool peel_stk_guarded = false;
    u8 peel_stk_guard_base = 0;
    i32 peel_stk_min_off = 0;
    bool peel_stk_nf_mask[MAX_INSNS];
    memset(peel_stk_nf_mask, 0, (size_t)count * sizeof(bool));
    typedef struct {
        u32 *cbz_site;
        u32 *ret_site;
        u8 active_cnt;
    } PeelStkReload;
    PeelStkReload peel_stk_reloads[32];
    int peel_stk_reload_count = 0;
    bool peel_hdr_deopt_ok = false;
    FlagDeopt peel_hdr_fd = {0};
    int peel_hdr_kill = -1;
    u8 peel_hdr_flive = 0;
    if (has_unique_loop && (loop_R - loop_L + 1) >= 2 && (loop_R - loop_L + 1) <= 64 &&
        (pc_map_used[cur_part] + (u32)(count + (loop_R - loop_L + 1) + 8) <= first_map_part + max_pcmap_part)) {
        int backL_cnt = 0;
        bool ok = true;
        for (int k = loop_L; k <= loop_R; k++) {
            u8 op = list[k].op;
            if (op == OP_CALL || op == OP_CALLI || op == OP_JMPI || op == OP_RET ||
                op == OP_X87 || op == OP_STRING || op == OP_PUSH || op == OP_POP ||
                op == OP_PUSHA || op == OP_LEAVE || op == OP_ENTER ||
                op == OP_POPF || op == OP_BAD || op == OP_UD || is_monitor_or_stop_op(op)) {
                ok = false;
                break;
            }
            if (op == OP_JCC || op == OP_JRCXZ || op == OP_JMP) {
                if (tgt_idx[k] == loop_L)
                    backL_cnt++;
                else if (tgt_idx[k] >= 0 && (tgt_idx[k] < loop_L || (tgt_idx[k] > loop_L && tgt_idx[k] <= k))) {
                    ok = false;
                    break;
                }
            }
            if (k + 1 < count && !is_uncond_term_op(op) && list[k].next != list[k + 1].rip && fall_idx[k] == loop_L)
                backL_cnt++;
        }
        if (ok && backL_cnt > 0 && backL_cnt <= 16) {
            tr_alignment_forget();
            bool prefix_open = true;
            for (int k = loop_L; k <= loop_R; k++) {
                const Insn *kin = &list[k];
                if (k > loop_L && is_target[k])
                    prefix_open = false;
                int w_mm = -1;
                bool is_mmx = tr_insn_is_mmx_op(kin, &w_mm);
                if (prefix_open) {
                    int bits = 0;
                    if (tr_insn_checked_align(kin, &bits))
                        tr_alignment_record_entry(kin, bits);
                    if ((kin->op == OP_SSE && kin->sub != 5) || kin->op == OP_VEX)
                        peel_neon_touched = true;
                    if (is_mmx) {
                        peel_mmx_entered = true;
                        if (w_mm >= 0)
                            peel_mmx_exp_mask |= (u8)(1u << w_mm);
                    }
                }
                if (kin->op == OP_JCC || kin->op == OP_JRCXZ || kin->op == OP_JMP)
                    prefix_open = false;
                tr_alignment_update(kin);
                if ((kin->op == OP_SSE && kin->sub == 0 && kin->pfx == 0 && kin->opc == 0x77) ||
                    kin->op == OP_X87 || kin->op == OP_VEX) {
                    peel_mmx_entered = false;
                    peel_mmx_exp_mask = 0;
                }
            }
            tr_alignment_save(&peel_align);
            if (peel_align.count > 0 || peel_mmx_entered)
                peel_self_loop = true;
            tr_alignment_forget();

            // 32-bit x86 (TR_WALK_LEGACY32): hoist loop-invariant 32-bit [ESP/EBP+disp] reads into x10..x14 (or x10..x13 + x15 alias guard).
            if (stk_is_leg32_borrow() && (loop_R - loop_L + 1) <= 48) {
                static const u8 cand_bases[2] = {5, 4};
                int best_nf = 999;
                for (int bi = 0; bi < 2; bi++) {
                    u8 B = cand_bases[bi];
                    bool base_ok = true;
                    bool has_progress = false;
                    i64 store_lo[48], store_hi[48];
                    int nstores = 0;
                    int nf_store_count = 0;
                    u8 nf_max_width = 0;
                    bool nf_mask[48];
                    memset(nf_mask, 0, sizeof(nf_mask));
                    tr_alignment_forget();
                    for (int k = loop_L; k <= loop_R; k++) {
                        const Insn *kin = &list[k];
                        if (insn_may_write_gpr(kin, B)) {
                            base_ok = false;
                            break;
                        }
                        bool is_st = false, is_nf_st = false;
                        u8 nf_w = 0;
                        i64 slo = 0, shi = 0;
                        if (!stk_cache_safe_in_loop(kin, B, &is_st, &slo, &shi, &is_nf_st, &nf_w)) {
                            base_ok = false;
                            break;
                        }
                        if (is_st) {
                            store_lo[nstores] = slo;
                            store_hi[nstores] = shi;
                            nstores++;
                            has_progress = true;
                        }
                        if (is_nf_st) {
                            nf_mask[k - loop_L] = true;
                            nf_store_count++;
                            if (nf_w > nf_max_width)
                                nf_max_width = nf_w;
                            has_progress = true;
                        }
                        if (!has_progress &&
                            (kin->op == OP_INCDEC || kin->op == OP_SHIFT || kin->op == OP_LEA ||
                             kin->op == OP_IMUL || kin->op == OP_NEG || kin->op == OP_NOT ||
                             (kin->op == OP_ALU && kin->sub != ALU_CMP && kin->sub != ALU_TEST))) {
                            for (int r = 0; r < 8; r++) {
                                if (r != B && insn_may_write_gpr(kin, r)) {
                                    has_progress = true;
                                    break;
                                }
                            }
                        }
                        tr_alignment_update(kin);
                    }
                    tr_alignment_forget();
                    if (!base_ok || !has_progress || nf_store_count > 4)
                        continue;
                    int max_cand = (nf_store_count > 0) ? 4 : 5;
                    PeelStkSlot cand[5];
                    int ncand = 0;
                    for (int k = loop_L; k <= loop_R && ncand < max_cand; k++) {
                        const Insn *kin = &list[k];
                        if (k > loop_L && is_target[k])
                            break;
                        if (stk_is_frame_mem(kin) && kin->base == B && kin->sz == 4 && stk_insn_can_hit_cache(kin)) {
                            i32 d = (i32)kin->disp;
                            bool enc_ok = (d >= 0 && !(d & 3) && d < 16384) || (d >= -256 && d < 256);
                            if (enc_ok) {
                                bool alias = false;
                                for (int s = 0; s < nstores; s++) {
                                    if ((i64)d < store_hi[s] && store_lo[s] < (i64)d + 4) {
                                        alias = true;
                                        break;
                                    }
                                }
                                bool dup = false;
                                for (int c = 0; c < ncand; c++) {
                                    if (cand[c].disp == d) {
                                        dup = true;
                                        break;
                                    }
                                }
                                if (!alias && !dup) {
                                    cand[ncand] = (PeelStkSlot){
                                        .base = B,
                                        .reg = (u8)(LEG32_BORROW_BASE + ncand),
                                        .disp = d,
                                        .first_idx = k,
                                    };
                                    ncand++;
                                }
                            }
                        }
                        if (kin->op == OP_JMP ||
                            ((kin->op == OP_JCC || kin->op == OP_JRCXZ) && tgt_idx[k] >= loop_L && tgt_idx[k] <= loop_R) ||
                            (k + 1 < count && !is_uncond_term_op(kin->op) && kin->next != list[k + 1].rip && fall_idx[k] == loop_L))
                            break;
                    }
                    if (ncand == 0)
                        continue;
                    i32 cand_min_off = 0;
                    if (nf_store_count > 0) {
                        int total_reads = 0;
                        for (int k = loop_L; k <= loop_R; k++) {
                            const Insn *kin = &list[k];
                            if (stk_is_frame_mem(kin) && kin->base == B && kin->sz == 4 && stk_insn_can_hit_cache(kin)) {
                                for (int c = 0; c < ncand; c++) {
                                    if (cand[c].disp == (i32)kin->disp) {
                                        total_reads++;
                                        break;
                                    }
                                }
                            }
                        }
                        if (total_reads < nf_store_count * 2 && !(ncand >= 2 && nf_store_count <= 2))
                            continue;
                        i32 min_disp = cand[0].disp, max_end = cand[0].disp + 4;
                        for (int c = 1; c < ncand; c++) {
                            if (cand[c].disp < min_disp) min_disp = cand[c].disp;
                            if (cand[c].disp + 4 > max_end) max_end = cand[c].disp + 4;
                        }
                        cand_min_off = min_disp - ((i32)nf_max_width - 1);
                        if (max_end - cand_min_off > 4096 || cand_min_off < -4095 || cand_min_off > 4095)
                            continue;
                    }
                    if (ncand > peel_stk_cnt || (ncand == peel_stk_cnt && nf_store_count < best_nf)) {
                        memcpy(peel_stk, cand, (size_t)ncand * sizeof(cand[0]));
                        peel_stk_cnt = ncand;
                        peel_stk_guarded = (nf_store_count > 0);
                        peel_stk_guard_base = B;
                        peel_stk_min_off = cand_min_off;
                        best_nf = nf_store_count;
                        for (int k = loop_L; k <= loop_R; k++)
                            peel_stk_nf_mask[k] = nf_mask[k - loop_L];
                    }
                }
                if (peel_stk_cnt > 0)
                    peel_self_loop = true;
            }
            // 19A: peeled-loop backedge CMP/TEST + JCC FlagDeopt across [loop_R-1..loop_R] -> loop_L
            if (!single && tr_precise_flags && !tr_no_flag_deopt && !cfg.all_flags_live &&
                backL_cnt == 1 && !is_target[loop_R] && loop_R - loop_L >= 2 && loop_R - loop_L <= 48 &&
                deopt_cnt + (u32)(2 * (loop_R - loop_L + 2) + 8) <= 255u &&
                flag_deopt_used[cur_part] + (u32)(2 * (loop_R - loop_L + 2) + 8) <= first_deopt_part + max_deopt_part &&
                pc_map_used[cur_part] + 8u < first_map_part + max_pcmap_part &&
                (u32)(tr_cc - start) < 40000u) {
                const Insn *cmp_in = &list[loop_R - 1];
                const Insn *jcc_in = &list[loop_R];
                if (cmp_in->next == jcc_in->rip &&
                    cmp_in->op == OP_ALU && (cmp_in->sub == ALU_CMP || cmp_in->sub == ALU_TEST) &&
                    !cmp_in->lock && !cmp_in->memop && jcc_in->op == OP_JCC &&
                    tgt_idx[loop_R] == loop_L && jcc_in->cc != 10 && jcc_in->cc != 11 &&
                    x86_to_arm_cc[jcc_in->cc] >= 0 && live_after[loop_R] != 0) {
                    u8 tlive = live_before[loop_L];
                    u8 flive = (fall_idx[loop_R] >= 0) ? live_before[fall_idx[loop_R]] : ext_fall_live[loop_R];
                    if (tlive == 0 && flive != 0) {
                        peel_hdr_flive = flive;
                        peel_hdr_kill = -1;
                        peel_hdr_deopt_ok = true;
                        peel_self_loop = true;
                    } else if (tlive != 0 && arch_live_before[loop_L] == 0) {
                        u8 hdr_ms = 0;
                        bool hdr_spf = false, hdr_saf = false;
                        if (build_cmp_test_deopt(cmp_in, &peel_hdr_fd, &hdr_ms) && !hdr_ms) {
                            int hdr_span_end = loop_L + 1;
                            while (hdr_span_end < loop_R - 1 && !is_target[hdr_span_end] &&
                                   list[hdr_span_end].rip == list[hdr_span_end - 1].next)
                                hdr_span_end++;
                            int hk = find_flag_deopt_kill_ex(list, loop_L, hdr_span_end, hdr_span_end - 1, live_before,
                                                             page, list, count, cmp_in->writes, false, false,
                                                             &peel_hdr_fd, &hdr_spf, &hdr_saf);
                            if (hk >= loop_L && hk < hdr_span_end && !hdr_spf && !hdr_saf) {
                                peel_hdr_kill = hk;
                                peel_hdr_flive = flive;
                                peel_hdr_deopt_ok = true;
                                peel_self_loop = true;
                            }
                        }
                    }
                }
            }
        }
    }

    int peel_mmx_loop_spill_mm = -1;
    int peel_mmx_loop_tail_idx = -1;
    // Deferred MMX register stores hold live architectural mm0..mm7 state in d28;
    // they always require FDEOPT_MMX_SPILL records (even under FAST_FLAGS / !tr_precise_flags).
    if (peel_self_loop && peel_mmx_entered && !cfg.all_flags_live && !tr_no_flag_deopt) {
        detect_peel_mmx_loop_spill(list, loop_L, loop_R, count, tgt_idx, is_target,
                                   &peel_mmx_loop_spill_mm, &peel_mmx_loop_tail_idx);
    }

    u8 peel_ymm_regs[6] = {0};
    int peel_ymm_cnt = 0;
    if (tr_opt_ymm_cache && !single && !tr_compat && tr_has_avx &&
        has_unique_loop && peel_neon_touched && (loop_R - loop_L + 1) >= 2 && (loop_R - loop_L + 1) <= 64 &&
        (pc_map_used[cur_part] + (u32)(count + (loop_R - loop_L + 1) + 8) <= first_map_part + max_pcmap_part)) {
        // Verify unique single back-edge to loop_L and loop safety (matching peel_self_loop rules).
        int y_back = 0;
        bool y_ok = true;
        for (int k = loop_L; k <= loop_R; k++) {
            u8 op = list[k].op;
            if (op == OP_CALL || op == OP_CALLI || op == OP_JMPI || op == OP_RET ||
                op == OP_X87 || op == OP_STRING || op == OP_PUSH || op == OP_POP ||
                op == OP_PUSHA || op == OP_LEAVE || op == OP_ENTER ||
                op == OP_POPF || op == OP_BAD || op == OP_UD || is_monitor_or_stop_op(op)) {
                y_ok = false;
                break;
            }
            if (op == OP_JCC || op == OP_JRCXZ || op == OP_JMP) {
                if (tgt_idx[k] == loop_L)
                    y_back++;
                else if (tgt_idx[k] >= 0 && (tgt_idx[k] < loop_L || (tgt_idx[k] > loop_L && tgt_idx[k] <= k))) {
                    y_ok = false;
                    break;
                }
            }
            if (k + 1 < count && !is_uncond_term_op(op) && list[k].next != list[k + 1].rip && fall_idx[k] == loop_L)
                y_back++;
        }
        if (y_ok && y_back > 0 && y_back <= 16) {
            peel_ymm_cnt = detect_peel_ymm_loop(list, loop_L, loop_R, is_target, peel_ymm_regs);
            if (peel_ymm_cnt > 0)
                peel_self_loop = true;
        }
    }

    static YmmInsnHint ymm_hints[MAX_INSNS];

    typedef struct {
        int lo, hi;
        u8 kind; // 0 = normal/prologue, 1 = peel_pass0, 2 = peel_pass1, 3 = epilogue
    } TrPhase;
    TrPhase phases[4];
    int nphases = 0;
    if (peel_self_loop) {
        if (loop_L > 0)
            phases[nphases++] = (TrPhase){0, loop_L - 1, 0};
        phases[nphases++] = (TrPhase){loop_L, loop_R, 1};
        phases[nphases++] = (TrPhase){loop_L, loop_R, 2};
        if (loop_R + 1 < count)
            phases[nphases++] = (TrPhase){loop_R + 1, count - 1, 3};
    } else {
        phases[nphases++] = (TrPhase){0, count - 1, 0};
    }

    peel_fix_count = 0;
    u32 *mmx_epilogue_fix_site = NULL;
    u32 *run_done = NULL;
    int run_end = -1;
    u32 *ymm_last_pcmap_cc = NULL;
    for (int ph = 0; ph < nphases; ph++) {
        int ph_lo = phases[ph].lo, ph_hi = phases[ph].hi;
        u8 ph_kind = phases[ph].kind;
        tr_peel_pass0 = (ph_kind == 1);
        tr_peel_loop_rip = (ph_kind == 1) ? list[loop_L].rip : 0;
        tr_peel_phase_lo = ph_lo;

        if (tr_opt_ymm_cache && !single && !tr_compat && tr_has_avx)
            compute_ymm_hints(list, ph_lo, ph_hi, is_target, loop_L, ph_kind, ymm_hints);

        if (ph_kind == 2) {
            deopt_active = false;
            deopt_kill = -1;
            mmx_deopt_active = false;
            mmx_deopt_kill = -1;
            u32 *preload_entry = tr_cc;
            for (int pf = 0; pf < peel_fix_count; pf++)
                fix(peel_fix[pf].site, peel_fix[pf].form, preload_entry);
            peel_fix_count = 0;
            if (peel_ymm_cnt > 0) {
                pc_map[pc_map_used[cur_part]].arm_word = (u16)(preload_entry - start);
                pc_map[pc_map_used[cur_part]].rip_off = (u16)(list[loop_L].rip - rip);
                pc_map_used[cur_part]++;
                tr_ymm_cache_emit_preload(peel_ymm_regs, peel_ymm_cnt);
                while (((uintptr_t)tr_cc & 15) != 0)
                    E(0xD503201Fu); // nop: 16B-align Pass 1 hot loop header (fast_entry)
            }
            u32 *fast_entry = tr_cc;
            last_arm = NULL;
            tr_ad_page = ~0ULL;
            tr_osxsave_checked = false;
            tr_track_forget();
            byte_mask_xmm = 0;
            tr_sse_state_forget();
            tr_sse_set_neon_touched(peel_neon_touched);
            tr_sse_set_mmx_state(peel_mmx_entered, peel_mmx_exp_mask);
            tr_alignment_restore(&peel_align);
            if (peel_ymm_cnt > 0)
                tr_ymm_cache_pin_loop(peel_ymm_regs, peel_ymm_cnt);
            stk_cache_forget();
            for (int h = 0; h < peel_stk_cnt; h++) {
                stk_cache[h] = (StkSlot){
                    .base = peel_stk[h].base, .sz = 4, .disp = peel_stk[h].disp,
                    .gpr_alias = -1, .mirror_reg = (int8_t)peel_stk[h].reg,
                    .valid = true, .hoisted = true
                };
            }
            stk_hoist_cnt = peel_stk_cnt;
            stk_borrow_limit = peel_stk_guarded ? (LEG32_BORROW_SLOTS - 1) : LEG32_BORROW_SLOTS;
            if (peel_hdr_deopt_ok && peel_hdr_kill >= loop_L &&
                (u32)(fast_entry - start) < 65000u && deopt_cnt < 255u &&
                flag_deopt_used[cur_part] < first_deopt_part + max_deopt_part) {
                deopt_cur = peel_hdr_fd;
                deopt_cur.arm_lo = (u16)(preload_entry - start);
                deopt_kill = peel_hdr_kill;
                deopt_active = true;
            }
            run_done = NULL;
            run_end = -1;
            ymm_last_pcmap_cc = NULL;
        } else if (ph_kind == 3 && peel_self_loop) {
            // Entering epilogue after either Pass 0 or Pass 1: reset straight-line invariants.
            deopt_active = false;
            deopt_kill = -1;
            mmx_deopt_active = false;
            mmx_deopt_kill = -1;
            if (peel_mmx_loop_spill_mm >= 0) {
                if (mmx_epilogue_fix_site) {
                    fix(mmx_epilogue_fix_site, 1, tr_cc);
                    mmx_epilogue_fix_site = NULL;
                }
                u32 epi_lo = (u32)(tr_cc - start);
                tr_emit_mm_store_d28(peel_mmx_loop_spill_mm);
                if (!tr_no_flag_deopt && !cfg.all_flags_live &&
                    deopt_cnt < 255u && flag_deopt_used[cur_part] < first_deopt_part + max_deopt_part) {
                    u32 epi_hi = (u32)(tr_cc - start);
                    if (epi_hi > epi_lo && epi_hi <= 65535u) {
                        FlagDeopt fd = {
                            .arm_lo = (u16)epi_lo,
                            .arm_hi = (u16)epi_hi,
                            .op = FDEOPT_MMX_SPILL,
                            .dst = (u8)peel_mmx_loop_spill_mm,
                        };
                        flag_deopt[flag_deopt_used[cur_part]++] = fd;
                        deopt_cnt++;
                    }
                }
            }
            last_arm = NULL;
            tr_ad_page = ~0ULL;
            tr_osxsave_checked = false;
            tr_alignment_forget();
            tr_track_forget();
            tr_sse_state_forget();
            stk_cache_forget();
            byte_mask_xmm = 0;
            run_done = NULL;
            run_end = -1;
        } else if (ph_kind == 1) {
            if (loop_L > 0) {
                // Entering Pass 0 from prologue: backedge target resets CFG invariants cleanly.
                tr_osxsave_checked = false;
                tr_alignment_forget();
                tr_track_forget();
                tr_sse_state_forget();
                byte_mask_xmm = 0;
                stk_cache_forget();
            }
            stk_hoist_cnt = peel_stk_cnt;
            stk_borrow_limit = peel_stk_guarded ? (LEG32_BORROW_SLOTS - 1) : LEG32_BORROW_SLOTS;
        }

        for (int i = ph_lo; i <= ph_hi; i++) {
            int emit_i = i;
            bool emit_rmw_coalesced = false;
            bool keep_stk_hoist = peel_stk_guarded && (ph_kind == 1 || ph_kind == 2);
            const Insn *in = &list[i];
            u8 eff_live = live_after[i];
            // Alignments checked earlier hold on the way down the block only: a branch back to here comes with other register values.
            bool joined = is_target[i] || !tr_alignment_keeps(in);
            bool cfg_join = is_target[i] && !(i == loop_L && ph_kind == 2);
            if (is_target[i])
                tr_sha256_cache_invalidate();
            if (cfg_join) {
                bool prev_fell_through = (i > ph_lo && !is_uncond_term_op(list[i - 1].op) && list[i - 1].next == in->rip);
                if (prev_fell_through && tr_ymm_cache_has_dirty())
                    tr_ymm_cache_flush_dirty();
                tr_osxsave_checked = false;
                tr_alignment_forget();
                tr_track_forget();
                tr_sse_state_forget();
                if (ph_kind == 2 && peel_ymm_cnt > 0) {
                    tr_sse_set_neon_touched(peel_neon_touched);
                    tr_ymm_cache_pin_loop(peel_ymm_regs, peel_ymm_cnt);
                }
                byte_mask_xmm = 0;
                if ((ph_kind == 1 || ph_kind == 2) && peel_stk_cnt > 0)
                    stk_cache_forget_non_hoisted();
                else
                    stk_cache_forget();
            }
            bool hard_ymm_flush = !tr_vex_is_cache_safe_nonfaulting(in) || single || deopt_active || mmx_deopt_active;
            bool soft_ymm_flush = !tr_ymm_cache_has_killed_dirty() &&
                (tr_ymm_cache_dirty_run() >= 12 || (ymm_last_pcmap_cc && (tr_cc - ymm_last_pcmap_cc) >= 40));
            if (tr_ymm_cache_has_dirty() && (hard_ymm_flush || soft_ymm_flush)) {
                tr_ymm_cache_flush_dirty();
            }
            if (in->op == OP_SSE || in->op == OP_X87 || in->op == OP_LDMXCSR || in->op == OP_STMXCSR ||
                in->op == OP_FXSAVE || in->op == OP_FXRSTOR || in->op == OP_XSAVE || in->op == OP_XRSTOR ||
                in->op == OP_STRING || in->op == OP_SERIALIZE || in->op == OP_JMPI || in->op == OP_CALL || in->op == OP_CALLI ||
                in->op == OP_RET || in->op == OP_FAR || is_monitor_or_stop_op(in->op)) {
                tr_ymm_cache_flush_and_drop();
            } else if (in->op == OP_JCC || in->op == OP_JRCXZ || in->op == OP_JMP) {
                if (ph_kind == 2 && peel_ymm_cnt > 0)
                    tr_ymm_cache_drop_unpinned();
                else
                    tr_ymm_cache_flush_and_drop();
            }
            tr_ymm_cache_set_defer(!single && !deopt_active && !mmx_deopt_active);
            tr_ymm_cache_set_hint((tr_opt_ymm_cache && !single && !tr_compat && tr_has_avx) ? &ymm_hints[i] : NULL);
            tr_sha256_cache_before_insn(in);
            insn_arm[i] = tr_cc;
            if (joined)
                tr_ad_page = ~0ULL;
            if (last_arm)
                stats.op_words[last_op & 127] += (u64)(tr_cc - last_arm);
            last_arm = tr_cc;
            last_op = in->op;
            stats.op_insns[in->op & 127]++;
            if (!tr_ymm_cache_has_dirty()) {
                pc_map[pc_map_used[cur_part]].arm_word = (u16)(tr_cc - start);
                pc_map[pc_map_used[cur_part]].rip_off = (u16)(in->rip - rip);
                pc_map_used[cur_part]++;
                ymm_last_pcmap_cc = tr_cc;
            }
            stats.insns++;
            tr_zext32_cur = zext32_before[i];
            if (ph_kind == 1 && i == loop_L && peel_stk_guarded && peel_stk_cnt > 0) {
                if (peel_stk_min_off == 0)
                    mov_reg(0, LEG32_BORROW_BASE + 5, peel_stk_guard_base);
                else if (peel_stk_min_off > 0)
                    add_imm(0, 0, 0, LEG32_BORROW_BASE + 5, peel_stk_guard_base, (u32)peel_stk_min_off);
                else
                    add_imm(0, 1, 0, LEG32_BORROW_BASE + 5, peel_stk_guard_base, (u32)(-peel_stk_min_off));
            }
            if (ph_kind == 1 && peel_stk_cnt > 0) {
                for (int h = 0; h < peel_stk_cnt; h++) {
                    if (peel_stk[h].first_idx == i) {
                        Addr ha = {.base = peel_stk[h].base, .imm = peel_stk[h].disp};
                        ldst(1, 4, peel_stk[h].reg, ha);
                        int idx = stk_cache_find(peel_stk[h].base, peel_stk[h].disp, 4);
                        if (idx < 0)
                            idx = stk_alloc_slot_idx();
                        stk_cache[idx] = (StkSlot){
                            .base = peel_stk[h].base, .sz = 4, .disp = peel_stk[h].disp,
                            .gpr_alias = -1, .mirror_reg = (int8_t)peel_stk[h].reg,
                            .valid = true, .hoisted = true
                        };
                    }
                }
            }
        if (!run_done && !single) {
            int len = stack_run_len(in, ph_hi + 1 - i);
            for (int k = 1; k < len; k++) {
                if (is_target[i + k]) {
                    len = 0;
                    break;
                }
            }
            if (len) {
                bool use_tbz = (live_before[i] != 0);
                bool ool_range_ok = use_tbz
                                        ? (ph_kind == 0 && (count - i) <= 40 && (u64)(tr_cc - start) < 1500u)
                                        : ((u64)(tr_cc - start) < 32000u);
                bool can_ool = ool_range_ok && !tr_peel_pass0 &&
                               !deopt_active && !mmx_deopt_active &&
                               stack_run_count < 16 &&
                               pc_map_used[cur_part] + (u32)len + 64u < first_map_part + max_pcmap_part;
                if (can_ool) {
                    u32 *branch_site = NULL;
                    emit_stack_run(in, len, true, use_tbz, &branch_site);
                    stack_runs[stack_run_count++] = (StackRunSlow){branch_site, tr_cc, i, len, use_tbz};
                    tr_track_forget();
                    stk_cache_forget();
                    for (int k = i + 1; k < i + len; k++) {
                        insn_arm[k] = NULL;
                        stats.op_insns[list[k].op & 127]++;
                        stats.insns++;
                    }
                    i += len - 1;
                    goto check_non_adj;
                }
                run_done = emit_stack_run(in, len, false, false, NULL);
                run_end = i + len;
            }
        }
        int span_end = i + 1;
        while (span_end <= ph_hi && !is_target[span_end] && list[span_end].rip == list[span_end - 1].next)
            span_end++;
        if (tr_x87_resident && !single &&
            (in->op == OP_X87 || (in->op == OP_CALL && in->sub == CALL_SUB_FTOL2_SSE && live_after[i] == 0)) &&
            !cfg.all_flags_live && !deopt_active && !mmx_deopt_active) {
            TrX87PcMapCtx pcm_ctx = {
                .dst = pc_map,
                .n = &pc_map_used[cur_part],
                .cap = first_map_part + max_pcmap_part,
                .start = start,
                .base_rip = rip,
                .overflow = false,
            };
            tr_ad_cache_set_enabled(false);
            int n = emit_x87_try_fold(list, i, span_end, is_target, live_after,
                                      &tr_zext8_mask, &tr_zext16_mask, tr_x87_pcm_cb, &pcm_ctx,
                                      tr_x87_call_cb, NULL);
            tr_ad_cache_set_enabled(true);
            if (n > 0) {
                tr_track_forget();
                stk_cache_forget();
                tr_sse_state_forget();
                tr_ad_page = ~0ULL;
                byte_mask_xmm = 0;
                for (int k = i + 1; k < i + n; k++) {
                    insn_arm[k] = NULL;
                    stats.op_insns[list[k].op & 127]++;
                    stats.insns++;
                }
                i += n - 1;
                goto check_non_adj;
            }
        }
        if (tr_x87_resident && !single && in->op == OP_X87 && !in->rm_reg &&
            in->sub == 5 && ((in->opc >> 3) & 7) == 3 && i + 1 < span_end) {
            const Insn *next = &list[i + 1];
            if (next->op == OP_SSE && next->sub == 0 && next->pfx == 0xF2 && next->opc == 0x2C &&
                !next->rm_reg && next->sz == 4 &&
                next->seg == in->seg && next->addr16 == in->addr16 && next->addr32 == in->addr32 &&
                next->riprel == in->riprel && next->no_base == in->no_base && next->no_index == in->no_index &&
                (in->no_base || next->base == in->base) &&
                (in->no_index || (next->index == in->index && next->scale == in->scale)) &&
                next->disp == in->disp) {
                tr_ad_cache_set_enabled(false);
                emit_x87_fstp_cvttsd2si(in, next->reg);
                tr_ad_cache_set_enabled(true);
                insn_arm[i + 1] = NULL;
                stats.op_insns[next->op & 127]++;
                stats.insns++;
                tr_track_forget();
                stk_cache_forget();
                tr_sse_state_forget();
                tr_ad_page = ~0ULL;
                byte_mask_xmm = 0;
                i++;
                goto check_non_adj;
            }
        }
        if (!single && !run_done && in->op == OP_X87 && !in->rm_reg &&
            in->sub == 3 && ((in->opc >> 3) & 7) == 5 && i + 1 < span_end && !is_target[i + 1] &&
            list[i + 1].op == OP_X87 && !list[i + 1].rm_reg &&
            list[i + 1].sub == 3 && ((list[i + 1].opc >> 3) & 7) == 7 &&
            pc_map_used[cur_part] + 4u < first_map_part + max_pcmap_part) {
            TrX87PcMapCtx pcm_ctx = {
                .dst = pc_map,
                .n = &pc_map_used[cur_part],
                .cap = first_map_part + max_pcmap_part,
                .start = start,
                .base_rip = rip,
                .overflow = false,
            };
            tr_ad_cache_set_enabled(false);
            bool did_m80 = tr_try_emit_x87_fld_fstp_m80(in, &list[i + 1], tr_x87_pcm_cb, &pcm_ctx);
            tr_ad_cache_set_enabled(true);
            if (did_m80) {
                insn_arm[i + 1] = NULL;
                stats.op_insns[OP_X87]++;
                stats.insns++;
                tr_track_forget();
                stk_cache_forget();
                tr_sse_state_forget();
                tr_ad_page = ~0ULL;
                byte_mask_xmm = 0;
                i++;
                goto check_non_adj;
            }
        }
        if (!tr_x87_resident && tr_x87_turbo && !single && in->op == OP_X87) {
            tr_ad_cache_set_enabled(false);
            int n = (i + 2 < span_end)
                        ? emit_x87_fldcw_fist_bracket(list, i, span_end)
                        : 0;
            if (n == 0)
                n = emit_x87_turbo_region(list, live_after, i, span_end);
            tr_ad_cache_set_enabled(true);
            if (n > 0) {
                tr_track_forget();
                stk_cache_forget();
                tr_sse_state_forget();
                byte_mask_xmm = 0;
                for (int k = i + 1; k < i + n; k++) {
                    insn_arm[k] = NULL;
                    stats.op_insns[list[k].op & 127]++;
                    stats.insns++;
                }
                i += n - 1;
                goto check_non_adj;
            }
        }
        if (!run_done && !single && in->op == OP_SSE && span_end > i + 1) {
            u32 *aes_done = NULL;
            int n = emit_aes_chain(list, i, span_end, &aes_done);
            if (n > 0) {
                tr_sha256_cache_invalidate();
                if (aes_done) {
                    run_done = aes_done;
                    run_end = i + n;
                } else {
                    tr_alignment_forget();
                    for (int k = i + 1; k < i + n; k++) {
                        insn_arm[k] = NULL;
                        stats.op_insns[list[k].op & 127]++;
                        stats.insns++;
                    }
                    tr_track_forget();
                    if ((ph_kind == 1 || ph_kind == 2) && peel_stk_cnt > 0)
                        stk_cache_forget_non_hoisted();
                    else
                        stk_cache_forget();
                    tr_sse_mark_neon_used();
                    i += n - 1;
                    goto check_non_adj;
                }
            }
        }
        if (!single && !run_done && in->op == OP_SSE && i + 1 < span_end) {
            const Insn *next = &list[i + 1];
            if (tr_try_emit_mov_shufps_fusion(in, next) || tr_try_emit_mov_sse_alu_fusion(in, next)) {
                tr_sha256_cache_before_insn(next);
                insn_arm[i + 1] = NULL;
                stats.op_insns[next->op & 127]++;
                stats.insns++;
                byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, next);
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                tr_sse_mark_neon_used();
                i++;
                goto check_non_adj;
            }
        }
        if (tr_opt_pmovmskb_shrn && !single && !run_done && !deopt_active && in->rm_reg &&
            ((in->op == OP_SSE && in->sub == 0 && in->pfx == 0x66 && in->opc == 0xD7) ||
             (in->op == OP_VEX && in->vex_map == 1 && in->pfx == 0x66 && in->opc == 0xD7 && in->vvvv == 0))) {
            bool pm_256 = (in->op == OP_VEX) && in->vex_l;
            bool known_mask = ((byte_mask_xmm >> ((in->rm & 15) + (pm_256 ? 16 : 0))) & 1u) != 0;
            if (i + 1 < span_end) {
                const Insn *nx = &list[i + 1];
                if ((nx->op == OP_TZCNT || nx->op == OP_BSF) && !nx->memop && nx->rm_reg &&
                    !nx->high_rm && !nx->high_reg && nx->rm == in->reg && nx->reg == in->reg &&
                    (nx->sz == 4 || nx->sz == 8) && live_after[i + 1] == 0) {
                    tr_emit_shrn_pmovmskb_bitscan(in->rm, pm_256, known_mask, nx);
                    insn_arm[i + 1] = NULL;
                    stats.op_insns[nx->op & 127]++;
                    stats.insns++;
                    tr_track_update(in);
                    tr_track_update(nx);
                    tr_alignment_update(in);
                    tr_alignment_update(nx);
                    stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                    stk_cache_update_ex(nx, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                    tr_sse_mark_neon_used();
                    i++;
                    goto check_non_adj;
                }
            }
            if (i + 2 < span_end) {
                const Insn *in1 = &list[i + 1];
                const Insn *in2 = &list[i + 2];
                bool is_zero_test = (in1->op == OP_ALU && !in1->memop && in1->rm_reg &&
                                     !in1->high_rm && !in1->high_reg && (in1->sz == 4 || in1->sz == 8) &&
                                     ((in1->sub == ALU_TEST && !in1->has_imm && in1->reg == in->reg && in1->rm == in->reg) ||
                                      (in1->sub == ALU_CMP && in1->has_imm && in1->imm == 0 && in1->rm == in->reg)));
                if (is_zero_test && in2->op == OP_JCC && (in2->cc == 4 || in2->cc == 5) && live_after[i + 2] == 0) {
                    tr_emit_shrn_pmovmskb_head(in->rm, pm_256, known_mask);
                    mov_reg(0, in->reg, XZR);
                    u32 *back = internal_target(in2->target, i + 2);
                    int fwd = back ? -1 : forward_target_idx(in2->target, i + 2);
                    if (in2->cc == 4) {
                        if (try_add_peel_fix(tr_cc, in2->target, 0)) {
                            cbz(0, 1, S0, 0);
                        } else if (back) {
                            cbz(0, 1, S0, (int)(back - tr_cc));
                        } else if (fwd >= 0 && fwd_count < MAX_FWD_FIX) {
                            add_fwd(tr_cc, fwd, 0);
                            cbz(0, 1, S0, 0);
                        } else {
                            add_pending(tr_cc, in2->target, SVC_JCC, 0);
                            cbz(0, 1, S0, 0);
                        }
                        tr_emit_pmovmskb_exact(in->reg, in->rm, pm_256);
                    } else {
                        u32 *br_zero = tr_cc;
                        cbz(0, 1, S0, 0);
                        tr_emit_pmovmskb_exact(in->reg, in->rm, pm_256);
                        if (try_add_peel_fix(tr_cc, in2->target, 1)) {
                            b_rel(0);
                        } else if (back) {
                            b_rel((int)(back - tr_cc));
                        } else if (fwd >= 0 && fwd_count < MAX_FWD_FIX) {
                            add_fwd(tr_cc, fwd, 1);
                            b_rel(0);
                        } else {
                            add_pending(tr_cc, in2->target, SVC_DIRECT, 1);
                            b_rel(0);
                        }
                        *br_zero |= ((u32)(tr_cc - br_zero) & 0x7ffffu) << 5;
                    }
                    if (ph_kind == 2 && peel_ymm_cnt > 0)
                        tr_ymm_cache_drop_unpinned();
                    else
                        tr_ymm_cache_reset();
                    tr_sse_mark_neon_used();
                    insn_arm[i + 1] = NULL;
                    insn_arm[i + 2] = NULL;
                    stats.op_insns[in1->op & 127]++;
                    stats.op_insns[in2->op & 127]++;
                    stats.insns += 2;
                    tr_track_update(in);
                    tr_track_update(in1);
                    tr_track_update(in2);
                    tr_alignment_update(in);
                    tr_alignment_update(in1);
                    tr_alignment_update(in2);
                    stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                    stk_cache_update_ex(in1, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                    stk_cache_update_ex(in2, keep_stk_hoist && peel_stk_nf_mask[i + 2]);
                    i += 2;
                    goto check_non_adj;
                }
            }
        }
        if (!single && !run_done && in->op == OP_SHIFT && i + 1 < span_end) {
            const Insn *next = &list[i + 1];
            bool fused = false;
            bool opened_deopt = false;
            FlagDeopt cand;
            int kill2 = -1;
            u32 d_slots = (deopt_active ? 1u : 0u) + (mmx_deopt_active ? 1u : 0u) + 2u;
            if (tr_precise_flags && !tr_no_flag_deopt && !cfg.all_flags_live &&
                (!deopt_active || i == deopt_kill) && live_after[i] == 0 && live_after[i + 1] != 0 &&
                deopt_cnt + d_slots <= 255u &&
                flag_deopt_used[cur_part] + d_slots <= first_deopt_part + max_deopt_part &&
                (u32)(tr_cc - start) < 65000u &&
                can_defer_flag_insn(next, &cand)) {
                bool spf = false, saf = false;
                kill2 = find_flag_deopt_kill(list, i + 1, span_end, ph_hi, live_before, page, list, count, &cand, &spf, &saf);
                if (kill2 > i + 1 && !spf && !saf && tr_try_emit_shift_alu(in, 0, next, 0)) {
                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                      first_deopt_part, max_deopt_part, start);
                    deopt_cur = cand;
                    deopt_cur.arm_lo = (u16)(tr_cc - start);
                    deopt_kill = kill2;
                    deopt_active = true;
                    fused = true;
                    opened_deopt = true;
                }
            }
            if (!opened_deopt && tr_try_emit_shift_alu(in, live_after[i], next, live_after[i + 1]))
                fused = true;
            if (fused) {
                insn_arm[i + 1] = NULL;
                stats.op_insns[next->op & 127]++;
                stats.insns++;
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                i++;
                goto check_non_adj;
            }
        }
        if (!single && !run_done && in->op == OP_MOV && i + 1 < span_end) {
            const Insn *next = &list[i + 1];
            bool fused = false;
            bool opened_deopt = false;
            u32 d_slots = (deopt_active ? 1u : 0u) + (mmx_deopt_active ? 1u : 0u) + 2u;
            if (tr_precise_flags && !tr_no_flag_deopt && !cfg.all_flags_live &&
                (!deopt_active || i == deopt_kill || i + 1 == deopt_kill) &&
                live_after[i + 1] != 0 && !in->has_imm && !in->memop && in->rm_reg &&
                !in->high_reg && !in->high_rm && (in->sz == 4 || in->sz == 8) &&
                deopt_cnt + d_slots <= 255u &&
                flag_deopt_used[cur_part] + d_slots <= first_deopt_part + max_deopt_part &&
                (u32)(tr_cc - start) < 65000u) {
                int mov_dst = in->to_reg ? in->reg : in->rm;
                int mov_src = in->to_reg ? in->rm : in->reg;
                FlagDeopt cand;
                bool has_cand = false;
                if (next->op == OP_SHIFT && !next->memop && next->rm_reg && !next->high_rm &&
                    !next->by_cl && next->has_imm && next->sz == in->sz && next->rm == mov_dst &&
                    mov_dst != mov_src && next->sub >= SH_SHL && mov_dst < 16 && mov_src < 16) {
                    int kind = (next->sub == SH_SAL) ? SH_SHL : next->sub;
                    int sh_n = (int)(next->imm & (in->sz == 8 ? 63 : 31));
                    if (sh_n != 0) {
                        memset(&cand, 0, sizeof cand);
                        cand.op = (kind == SH_SHL) ? FDEOPT_SHL : (kind == SH_SHR) ? FDEOPT_SHR : FDEOPT_SAR;
                        cand.sz = in->sz;
                        cand.dst = (u8)mov_dst;
                        cand.src = (u8)mov_src;
                        cand.imm = sh_n;
                        has_cand = true;
                    }
                } else {
                    has_cand = can_defer_flag_insn(next, &cand);
                }
                if (has_cand) {
                    bool spf = false, saf = false;
                    int kill2 = find_flag_deopt_kill(list, i + 1, span_end, ph_hi, live_before, page, list, count, &cand, &spf, &saf);
                    if (kill2 > i + 1 && !spf && !saf && tr_try_emit_mov_alu_fusion(in, next, 0)) {
                        commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                          first_deopt_part, max_deopt_part, start);
                        deopt_cur = cand;
                        deopt_cur.arm_lo = (u16)(tr_cc - start);
                        deopt_kill = kill2;
                        deopt_active = true;
                        fused = true;
                        opened_deopt = true;
                    }
                }
            }
            if (!opened_deopt && !(deopt_active && i + 1 == deopt_kill && live_after[i + 1] != 0) &&
                tr_try_emit_mov_alu_fusion(in, next, live_after[i + 1]))
                fused = true;
            if (fused) {
                insn_arm[i + 1] = NULL;
                stats.op_insns[next->op & 127]++;
                stats.insns++;
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                i++;
                goto check_non_adj;
            }
        }
        if (!single && !run_done && !(deopt_active && i == deopt_kill && (tgt_idx[i + 1] < 0 || fall_idx[i + 1] < 0)) && in->op == OP_ALU && i + 1 < span_end) {
            const Insn *next = &list[i + 1];
            const Insn *alu_in = in;
            Insn stk_alu_tmp;
            if (stk_is_frame_mem(in) && !in->high_reg && (in->sub == ALU_CMP || in->sub == ALU_TEST)) {
                int hit = stk_cache_find(in->base, (i32)in->disp, in->sz);
                if (hit >= 0) {
                    int src_r = stk_cache[hit].gpr_alias >= 0 ? stk_cache[hit].gpr_alias : stk_cache[hit].mirror_reg;
                    stk_alu_tmp = *in;
                    stk_alu_tmp.memop = false;
                    stk_alu_tmp.rm_reg = true;
                    stk_alu_tmp.rm = (u8)src_r;
                    stk_alu_tmp.high_rm = false;
                    alu_in = &stk_alu_tmp;
                }
            }
            if (!alu_in->rm_reg && !alu_in->to_reg && alu_in->op == OP_ALU && alu_in->sub == ALU_CMP &&
                alu_in->has_imm && alu_in->imm == 0 && !alu_in->lock && (alu_in->sz == 4 || alu_in->sz == 8) &&
                next->op == OP_JCC && (next->cc == 4 || next->cc == 5)) {
                bool ok_dead = (live_after[i + 1] == 0);
                FlagDeopt mcmp_deopt;
                u8 mem_save = 0;
                bool mspf = false, msaf = false;
                int mkill = -1;
                u32 mslots = (deopt_active ? 1u : 0u) + (mmx_deopt_active ? 1u : 0u) + 2u;
                if (!ok_dead && tr_precise_flags && !tr_no_flag_deopt && !cfg.all_flags_live &&
                    (!deopt_active || i == deopt_kill) && arch_live_after[i + 1] == 0 &&
                    deopt_cnt + mslots <= 255u &&
                    flag_deopt_used[cur_part] + mslots <= first_deopt_part + max_deopt_part &&
                    pc_map_used[cur_part] + 1u < first_map_part + max_pcmap_part &&
                    (u32)(tr_cc - start) < 65000u &&
                    build_cmp_test_deopt(alu_in, &mcmp_deopt, &mem_save) && mem_save == 1) {
                    u8 tlive = tgt_idx[i + 1] >= 0 ? live_before[tgt_idx[i + 1]] : ext_tgt_live[i + 1];
                    if (tlive == 0)
                        mkill = find_flag_deopt_kill_ex(list, i + 2, span_end, ph_hi, live_before, page, list, count,
                                                        alu_in->writes, true, false, &mcmp_deopt, &mspf, &msaf);
                }
                if (ok_dead || (mkill >= i + 2 && !mspf && !msaf)) {
                    ldst(1, alu_in->sz, S0, addr_prepare(alu_in, alu_in->sz));
                    if (!ok_dead) {
                        if (deopt_active) {
                            commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                              first_deopt_part, max_deopt_part, start);
                            deopt_kill = -1;
                        }
                        mov_reg(alu_in->sz == 8, R_PF, S0);
                    }
                    insn_arm[i + 1] = NULL;
                    stats.op_insns[OP_JCC]++;
                    stats.insns++;
                    emit_branch_cbz_target(next->target, i + 1, next->cc == 5 ? 1 : 0, alu_in->sz == 8, S0);
                    if (!ok_dead) {
                        deopt_cur = mcmp_deopt;
                        deopt_cur.arm_lo = (u16)(tr_cc - start);
                        deopt_kill = mkill;
                        deopt_active = true;
                    }
                    tr_track_update(in);
                    tr_track_update(next);
                    tr_alignment_update(in);
                    tr_alignment_update(next);
                    stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                    stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                    i++;
                    goto check_non_adj;
                }
            }
            // Case B: short forward skip (`test r,r`/`cmp r,0; je/jne`) with taken_live != 0 inside block.
            if (tr_precise_flags && !tr_no_flag_deopt && !cfg.all_flags_live &&
                (!deopt_active || i == deopt_kill) && live_after[i + 1] != 0 &&
                !alu_in->memop && alu_in->rm_reg && !alu_in->high_rm && (alu_in->sz == 4 || alu_in->sz == 8) &&
                alu_in->rm < 16 && next->op == OP_JCC && (next->cc == 4 || next->cc == 5) &&
                ((alu_in->sub == ALU_TEST && !alu_in->has_imm && alu_in->reg == alu_in->rm && !alu_in->high_reg) ||
                 (alu_in->sub == ALU_CMP && alu_in->has_imm && alu_in->imm == 0))) {
                int ti = tgt_idx[i + 1];
                u32 cslots = (deopt_active ? 1u : 0u) + (mmx_deopt_active ? 1u : 0u) + 2u;
                if (ti > i + 1 && ti <= ph_hi && is_target[ti] &&
                    deopt_cnt + cslots <= 255u &&
                    flag_deopt_used[cur_part] + cslots <= first_deopt_part + max_deopt_part &&
                    (u32)(tr_cc - start) < 65000u) {
                    bool skip_ok = true;
                    for (int m = 0; m < count && skip_ok; m++) {
                        if ((m != i + 1 && tgt_idx[m] == ti) || (m != ti - 1 && fall_idx[m] == ti))
                            skip_ok = false;
                    }
                    bool skip_mem = false;
                    for (int m = i + 2; m < ti && skip_ok; m++) {
                        if (is_target[m] || list[m].next != list[m + 1].rip ||
                            is_uncond_term_op(list[m].op) || list[m].op == OP_JCC || list[m].op == OP_JRCXZ ||
                            list[m].op == OP_CALL || list[m].op == OP_CALLI ||
                            (list[m].reads & F_ARITH) || list[m].writes != 0 ||
                            !deopt_safe_middle_insn(&list[m], FDEOPT_SUB))
                            skip_ok = false;
                        skip_mem |= list[m].memop;
                    }
                    if (skip_ok && list[ti - 1].next != list[ti].rip)
                        skip_ok = false;
                    if (skip_ok) {
                        int span2_end = ti + 1;
                        while (span2_end <= ph_hi && !is_target[span2_end] && list[span2_end].rip == list[span2_end - 1].next)
                            span2_end++;
                        FlagDeopt cb_deopt;
                        memset(&cb_deopt, 0, sizeof cb_deopt);
                        cb_deopt.op = (alu_in->sub == ALU_TEST) ? FDEOPT_LOGIC : FDEOPT_SUB;
                        cb_deopt.sz = alu_in->sz;
                        cb_deopt.dst = FDEOPT_REG_PF;
                        cb_deopt.flags = (alu_in->sub == ALU_TEST) ? 0 : (FDEOPT_F_CMP | FDEOPT_F_IMM);
                        bool spf = false, saf = false;
                        int kill2 = find_flag_deopt_kill_ex(list, ti, span2_end, ph_hi, live_before, page, list, count,
                                                            F_ARITH, true, false, &cb_deopt, &spf, &saf);
                        (void)skip_mem;
                        if (kill2 >= ti && !spf && !saf) {
                            if (deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            mov_reg(alu_in->sz == 8, R_PF, alu_in->rm);
                            insn_arm[i + 1] = NULL;
                            stats.op_insns[OP_JCC]++;
                            stats.insns++;
                            emit_branch_cbz_target(next->target, i + 1, next->cc == 5 ? 1 : 0, alu_in->sz == 8, alu_in->rm);
                            deopt_cur = cb_deopt;
                            deopt_cur.arm_lo = (u16)(tr_cc - start);
                            deopt_kill = kill2;
                            deopt_active = true;
                            tr_track_update(in);
                            tr_track_update(next);
                            tr_alignment_update(in);
                            tr_alignment_update(next);
                            stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                            stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                            i++;
                            goto check_non_adj;
                        }
                    }
                }
            }
            bool peel_hdr_edge = peel_hdr_deopt_ok && (ph_kind == 1 || ph_kind == 2) &&
                                 i == loop_R - 1 && (!deopt_active || i == deopt_kill) &&
                                 alu_in != &stk_alu_tmp;
            bool cmp_jcc_deopt = false;
            FlagDeopt jcc_deopt;
            u8 jcc_mem_save = 0;
            bool jcc_spf = false, jcc_saf = false;
            int jcc_kill2 = -1;
            if (!peel_hdr_edge && live_after[i + 1] != 0 && tr_precise_flags && !tr_no_flag_deopt && !cfg.all_flags_live &&
                (!deopt_active || i == deopt_kill) && arch_live_after[i + 1] == 0 &&
                !(alu_in == &stk_alu_tmp && tr_compat &&
                  alu_in->rm >= LEG32_BORROW_BASE + (keep_stk_hoist ? 0 : stk_hoist_cnt)) &&
                next->op == OP_JCC && next->cc != 10 && next->cc != 11) {
                u32 cslots = (deopt_active ? 1u : 0u) + (mmx_deopt_active ? 1u : 0u) + 2u;
                u8 tlive = tgt_idx[i + 1] >= 0 ? live_before[tgt_idx[i + 1]] : ext_tgt_live[i + 1];
                if (tlive == 0 && deopt_cnt + cslots <= 255u &&
                    flag_deopt_used[cur_part] + cslots <= first_deopt_part + max_deopt_part &&
                    pc_map_used[cur_part] + 1u < first_map_part + max_pcmap_part &&
                    (u32)(tr_cc - start) < 65000u &&
                    build_cmp_test_deopt(alu_in, &jcc_deopt, &jcc_mem_save)) {
                    jcc_kill2 = find_flag_deopt_kill_ex(list, i + 2, span_end, ph_hi, live_before, page, list, count,
                                                        alu_in->writes, (jcc_mem_save & 1) != 0,
                                                        (jcc_mem_save & 2) != 0, &jcc_deopt, &jcc_spf, &jcc_saf);
                    if (jcc_kill2 >= i + 2)
                        cmp_jcc_deopt = true;
                }
            }
            bool fused = false;
            if (next->op == OP_JCC && (next->cc == 4 || next->cc == 5) &&
                (live_after[i + 1] == 0 || cmp_jcc_deopt || peel_hdr_edge) &&
                !alu_in->memop && alu_in->rm_reg) {
                int nz = (next->cc == 5) ? 1 : 0;
                if ((alu_in->sz == 4 || alu_in->sz == 8) && !alu_in->high_rm) {
                    int sf = (alu_in->sz == 8) ? 1 : 0;
                    if ((alu_in->sub == ALU_TEST && !alu_in->has_imm && alu_in->reg == alu_in->rm && !alu_in->high_reg) ||
                        (alu_in->sub == ALU_CMP && alu_in->has_imm && alu_in->imm == 0)) {
                        if (cmp_jcc_deopt) {
                            if (deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            if (jcc_spf)
                                mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->to_reg ? alu_in->reg : alu_in->rm);
                            if (jcc_saf)
                                mov_reg(jcc_deopt.sz == 8, R_AF, alu_in->to_reg ? alu_in->rm : alu_in->reg);
                        } else if (peel_hdr_edge && deopt_active) {
                            commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                              first_deopt_part, max_deopt_part, start);
                            deopt_kill = -1;
                        }
                        emit_branch_cbz_target(next->target, i + 1, nz, sf, alu_in->rm);
                        fused = true;
                    } else if (alu_in->sub == ALU_TEST && alu_in->has_imm) {
                        u64 mask = sf ? (u64)alu_in->imm : (u32)alu_in->imm;
                        if (mask && (mask & (mask - 1)) == 0 &&
                            can_emit_branch_tbz_target(next->target, i + 1, list)) {
                            if (cmp_jcc_deopt) {
                                if (deopt_active) {
                                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                      first_deopt_part, max_deopt_part, start);
                                    deopt_kill = -1;
                                }
                                if (jcc_spf)
                                    mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->to_reg ? alu_in->reg : alu_in->rm);
                                if (jcc_saf)
                                    mov_reg(jcc_deopt.sz == 8, R_AF, alu_in->to_reg ? alu_in->rm : alu_in->reg);
                            } else if (peel_hdr_edge && deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            fused = try_emit_branch_tbz_target(next->target, i + 1, nz, alu_in->rm, __builtin_ctzll(mask), list);
                        }
                    }
                } else if (alu_in->sz == 1 || alu_in->sz == 2) {
                    if (alu_in->sub == ALU_TEST && alu_in->has_imm) {
                        u64 mask = (alu_in->sz == 1) ? ((u32)alu_in->imm & 0xffu) : ((u32)alu_in->imm & 0xffffu);
                        if (mask && (mask & (mask - 1)) == 0 &&
                            can_emit_branch_tbz_target(next->target, i + 1, list)) {
                            int gpr = alu_in->high_rm ? (alu_in->rm - 4) : alu_in->rm;
                            int bit = __builtin_ctzll(mask) + (alu_in->high_rm ? 8 : 0);
                            if (cmp_jcc_deopt) {
                                if (deopt_active) {
                                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                      first_deopt_part, max_deopt_part, start);
                                    deopt_kill = -1;
                                }
                                if (jcc_spf)
                                    mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->to_reg ? alu_in->reg : alu_in->rm);
                            } else if (peel_hdr_edge && deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            fused = try_emit_branch_tbz_target(next->target, i + 1, nz, gpr, bit, list);
                        }
                    } else if (!alu_in->high_rm) {
                        u32 mask = (alu_in->sz == 1) ? 0xffu : 0xffffu;
                        u32 zmask = (alu_in->sz == 1) ? tr_zext8_mask : tr_zext16_mask;
                        if (((zmask >> alu_in->rm) & 1u) &&
                            ((alu_in->sub == ALU_TEST && !alu_in->has_imm && alu_in->reg == alu_in->rm && !alu_in->high_reg) ||
                             (alu_in->sub == ALU_CMP && alu_in->has_imm && (((u32)alu_in->imm & mask) == 0)))) {
                            if (peel_hdr_edge && deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            emit_branch_cbz_target(next->target, i + 1, nz, 0, alu_in->rm);
                            fused = true;
                        }
                    }
                }
            } else if (next->op == OP_JCC && (live_after[i + 1] == 0 || cmp_jcc_deopt || peel_hdr_edge) &&
                       !alu_in->memop && alu_in->rm_reg && !alu_in->high_rm && (alu_in->sz == 4 || alu_in->sz == 8)) {
                if ((next->cc == 8 || next->cc == 9 || next->cc == 12 || next->cc == 13) &&
                    ((alu_in->sub == ALU_TEST && !alu_in->has_imm && alu_in->reg == alu_in->rm && !alu_in->high_reg) ||
                     (alu_in->sub == ALU_CMP && alu_in->has_imm && alu_in->imm == 0))) {
                    int signbit = (alu_in->sz == 8) ? 63 : 31;
                    int nz = (next->cc == 8 || next->cc == 12) ? 1 : 0;
                    if (can_emit_branch_tbz_target(next->target, i + 1, list)) {
                        if (cmp_jcc_deopt) {
                            if (deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            if (jcc_spf) mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->rm);
                        } else if (peel_hdr_edge && deopt_active) {
                            commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                              first_deopt_part, max_deopt_part, start);
                            deopt_kill = -1;
                        }
                        fused = try_emit_branch_tbz_target(next->target, i + 1, nz, alu_in->rm, signbit, list);
                    }
                } else if (alu_in->sub == ALU_CMP && alu_in->has_imm) {
                    int sf = (alu_in->sz == 8) ? 1 : 0;
                    u64 uimm = sf ? (u64)alu_in->imm : (u32)alu_in->imm;
                    u64 all1 = sf ? ~0ULL : 0xffffffffULL;
                    if (next->cc == 2 || next->cc == 3) {
                        if (uimm == (1ULL << (sf ? 63 : 31)) &&
                            can_emit_branch_tbz_target(next->target, i + 1, list)) {
                            if (cmp_jcc_deopt) {
                                if (deopt_active) {
                                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                      first_deopt_part, max_deopt_part, start);
                                    deopt_kill = -1;
                                }
                                if (jcc_spf) mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->rm);
                            } else if (peel_hdr_edge && deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            fused = try_emit_branch_tbz_target(next->target, i + 1, next->cc == 3 ? 1 : 0, alu_in->rm, sf ? 63 : 31, list);
                        }
                        if (!fused && uimm >= 4096 && (uimm & (uimm - 1)) == 0 &&
                            !((uimm & 0xfffULL) == 0 && (uimm >> 12) < 4096)) {
                            u64 mask = (~(uimm - 1)) & all1;
                            u32 enc;
                            if (logimm(mask, sf, &enc)) {
                                if (cmp_jcc_deopt) {
                                    if (deopt_active) {
                                        commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                          first_deopt_part, max_deopt_part, start);
                                        deopt_kill = -1;
                                    }
                                    if (jcc_spf) mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->rm);
                                } else if (peel_hdr_edge && deopt_active) {
                                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                      first_deopt_part, max_deopt_part, start);
                                    deopt_kill = -1;
                                }
                                E((u32)sf << 31 | 3u << 29 | 0x12000000u | enc | (u32)alu_in->rm << 5 | XZR);
                                emit_branch_cond_target(next->target, i + 1, next->cc == 2 ? 0 : 1);
                                fused = true;
                            }
                        }
                    } else if (next->cc == 6 || next->cc == 7) {
                        if (uimm == (all1 >> 1) &&
                            can_emit_branch_tbz_target(next->target, i + 1, list)) {
                            if (cmp_jcc_deopt) {
                                if (deopt_active) {
                                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                      first_deopt_part, max_deopt_part, start);
                                    deopt_kill = -1;
                                }
                                if (jcc_spf) mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->rm);
                            } else if (peel_hdr_edge && deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            fused = try_emit_branch_tbz_target(next->target, i + 1, next->cc == 7 ? 1 : 0, alu_in->rm, sf ? 63 : 31, list);
                        }
                        if (!fused && uimm >= 4095 && uimm != all1 && (((uimm + 1) & uimm) == 0)) {
                            u64 mask = (~uimm) & all1;
                            u32 enc;
                            if (logimm(mask, sf, &enc)) {
                                if (cmp_jcc_deopt) {
                                    if (deopt_active) {
                                        commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                          first_deopt_part, max_deopt_part, start);
                                        deopt_kill = -1;
                                    }
                                    if (jcc_spf) mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->rm);
                                } else if (peel_hdr_edge && deopt_active) {
                                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                      first_deopt_part, max_deopt_part, start);
                                    deopt_kill = -1;
                                }
                                E((u32)sf << 31 | 3u << 29 | 0x12000000u | enc | (u32)alu_in->rm << 5 | XZR);
                                emit_branch_cond_target(next->target, i + 1, next->cc == 6 ? 0 : 1);
                                fused = true;
                            }
                        }
                    }
                } else if (alu_in->sub == ALU_ADD && alu_in->has_imm && !alu_in->memop &&
                           (next->cc == 2 || next->cc == 3) && live_after[i + 1] == 0) {
                    int sf = (alu_in->sz == 8) ? 1 : 0;
                    i64 simm = sf ? (i64)alu_in->imm : (i64)(i32)alu_in->imm;
                    if (simm < 0) {
                        u64 mag = 0ULL - (u64)simm;
                        int sh12 = -1;
                        u32 imm12 = 0;
                        if (mag < 4096) {
                            sh12 = 0;
                            imm12 = (u32)mag;
                        } else if ((mag & 0xfffULL) == 0 && (mag >> 12) < 4096) {
                            sh12 = 1;
                            imm12 = (u32)(mag >> 12);
                        }
                        if (sh12 >= 0) {
                            add_imm_sh(sf, 1, 1, alu_in->rm, alu_in->rm, imm12, sh12);
                            emit_branch_cond_target(next->target, i + 1, next->cc == 2 ? 2 : 3);
                            fused = true;
                        }
                    }
                }
            }
            if (!fused && (cmp_jcc_deopt || peel_hdr_edge) && x86_to_arm_cc[next->cc] >= 0) {
                if (alu_in->memop) {
                    // Load may #PF: emit CMP before committing prior FlagDeopt or overwriting R_PF/R_AF.
                    emit_int(alu_in, insn_reads(next));
                    if (deopt_active) {
                        commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                          first_deopt_part, max_deopt_part, start);
                        deopt_kill = -1;
                    }
                    if (cmp_jcc_deopt) {
                        if (jcc_mem_save & 1)
                            mov_reg(jcc_deopt.sz == 8, R_PF, S0);
                        if (jcc_mem_save & 2)
                            mov_reg(jcc_deopt.sz == 8, R_AF, S0);
                        if (jcc_spf)
                            mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->reg);
                        if (jcc_saf)
                            mov_reg(jcc_deopt.sz == 8, R_AF, alu_in->reg);
                    }
                } else {
                    if (deopt_active) {
                        commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                          first_deopt_part, max_deopt_part, start);
                        deopt_kill = -1;
                    }
                    if (cmp_jcc_deopt) {
                        if (jcc_spf)
                            mov_reg(jcc_deopt.sz == 8, R_PF, alu_in->to_reg ? alu_in->reg : alu_in->rm);
                        if (jcc_saf)
                            mov_reg(jcc_deopt.sz == 8, R_AF, alu_in->to_reg ? alu_in->rm : alu_in->reg);
                    }
                    emit_int(alu_in, insn_reads(next));
                }
                insn_arm[i + 1] = NULL;
                stats.op_insns[OP_JCC]++;
                stats.insns++;
                emit_branch_cond_target(next->target, i + 1, x86_to_arm_cc[next->cc]);
                if (cmp_jcc_deopt) {
                    deopt_cur = jcc_deopt;
                    deopt_cur.arm_lo = (u16)(tr_cc - start);
                    deopt_kill = jcc_kill2;
                    deopt_active = true;
                } else if (peel_hdr_flive != 0) {
                    emit_int(alu_in, peel_hdr_flive);
                }
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                i++;
                goto check_non_adj;
            }
            if (fused) {
                if (cmp_jcc_deopt) {
                    deopt_cur = jcc_deopt;
                    deopt_cur.arm_lo = (u16)(tr_cc - start);
                    deopt_kill = jcc_kill2;
                    deopt_active = true;
                } else if (peel_hdr_edge && peel_hdr_flive != 0) {
                    emit_int(alu_in, peel_hdr_flive);
                }
                insn_arm[i + 1] = NULL;
                stats.op_insns[OP_JCC]++;
                stats.insns++;
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                i++;
                goto check_non_adj;
            }
            if ((alu_in->sub == ALU_CMP || alu_in->sub == ALU_TEST) && !alu_in->lock &&
                next->op == OP_JCC && (next->cc == 10 || next->cc == 11) && live_after[i + 1] == 0 &&
                (!deopt_active || i == deopt_kill)) {
                int src_r;
                if (alu_in->sub == ALU_TEST && !alu_in->memop && alu_in->rm_reg &&
                    !alu_in->has_imm && !alu_in->high_rm && !alu_in->high_reg && alu_in->reg == alu_in->rm) {
                    src_r = alu_in->rm;
                } else {
                    tr_emit_cmp_test_low8(alu_in, S0);
                    src_r = S0;
                }
                if (deopt_active) {
                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                      first_deopt_part, max_deopt_part, start);
                    deopt_kill = -1;
                }
                emit_parity_branch_from(src_r, next->cc, next->target, i + 1, list);
                insn_arm[i + 1] = NULL;
                stats.op_insns[OP_JCC]++;
                stats.insns++;
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                i++;
                goto check_non_adj;
            }
            if (alu_in->sub == ALU_TEST && !alu_in->memop && alu_in->rm_reg &&
                !alu_in->has_imm && !alu_in->high_rm && !alu_in->high_reg && alu_in->reg == alu_in->rm &&
                next->op == OP_SETCC && next->rm_reg && (next->cc == 10 || next->cc == 11) &&
                live_after[i + 1] == 0) {
                tr_emit_parity_from_reg(S0, alu_in->rm, next->cc == 11);
                gpr_write(next->rm, 1, next->high_rm, S0);
                insn_arm[i + 1] = NULL;
                stats.op_insns[OP_SETCC]++;
                stats.insns++;
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                i++;
                goto check_non_adj;
            }
        }
        // DEC/INC reg + JE/JNE cold-exit flag sinking.
        if (!single && !run_done && !peel_self_loop && !deopt_active && !cfg.all_flags_live &&
            in->op == OP_INCDEC && in->rm_reg && !in->memop && !in->lock &&
            (in->sz == 4 || in->sz == 8) && !in->high_rm &&
            i + 1 < span_end && list[i + 1].op == OP_JCC && (list[i + 1].cc == 4 || list[i + 1].cc == 5)) {
            const Insn *next = &list[i + 1];
            u8 tlive = tgt_idx[i + 1] >= 0 ? live_before[tgt_idx[i + 1]] : ext_tgt_live[i + 1];
            u8 flive = fall_idx[i + 1] >= 0 ? live_before[fall_idx[i + 1]] : ext_fall_live[i + 1];
            int sf = (in->sz == 8) ? 1 : 0;
            bool is_dec = (in->sub != 0);
            if (next->cc == 4 && flive == 0 && tlive != 0 && incdec_exit_count < 32 &&
                pend_count + incdec_exit_count + 16 < MAX_PENDING) {
                add_imm(sf, is_dec, 0, in->rm, in->rm, 1);
                insn_arm[i + 1] = NULL;
                stats.op_insns[OP_JCC]++;
                stats.insns++;
                incdec_exits[incdec_exit_count].cbz_site = tr_cc;
                incdec_exits[incdec_exit_count].target = next->target;
                incdec_exits[incdec_exit_count].target_idx = forward_target_idx(next->target, i + 1);
                incdec_exits[incdec_exit_count].is_dec = is_dec;
                incdec_exit_count++;
                cbz(0, sf, in->rm, 0);
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                i++;
                goto check_non_adj;
            }
            if (next->cc == 5 && tlive == 0 && flive != 0) {
                add_imm(sf, is_dec, 0, in->rm, in->rm, 1);
                insn_arm[i + 1] = NULL;
                stats.op_insns[OP_JCC]++;
                stats.insns++;
                emit_branch_cbz_target(next->target, i + 1, 1, sf, in->rm);
                movimm(S0, 0x4);
                rmif(S0, 0, 0xD);
                mov_reg(0, R_PF, XZR);
                if (is_dec)
                    mov_reg(1, R_AF, XZR);
                else
                    movimm(R_AF, 0x10);
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                i++;
                goto check_non_adj;
            }
        }
        if (!single && !run_done && (!deopt_active || i == deopt_kill) && in->op == OP_SHD &&
            !(keep_stk_hoist && peel_stk_nf_mask[i]) &&
            !in->lock && (in->sz == 4 || in->sz == 8) && in->has_imm && i + 1 < span_end) {
            int sh_bits = in->sz * 8, sh_n = (int)in->imm & (sh_bits - 1);
            const Insn *next = &list[i + 1];
            if (sh_n != 0 && next->op == OP_SETCC && next->rm_reg &&
                (next->cc == 2 || next->cc == 3) && live_after[i + 1] == 0) {
                int sf = in->sz == 8;
                bool right = in->sub == 1;
                int bit = right ? (sh_n - 1) : (sh_bits - sh_n);
                if (!in->rm_reg) {
                    Addr a = addr_prepare(in, in->sz);
                    ldst(1, in->sz, S0, a);
                    ubfx(sf, S3, S0, bit, 1);
                    if (right)
                        extr(sf, S2, in->reg, S0, sh_n);
                    else
                        extr(sf, S2, S0, in->reg, sh_bits - sh_n);
                    ldst(0, in->sz, S2, a);
                } else {
                    ubfx(sf, S3, in->rm, bit, 1);
                    if (right)
                        extr(sf, in->rm, in->reg, in->rm, sh_n);
                    else
                        extr(sf, in->rm, in->rm, in->reg, sh_bits - sh_n);
                }
                if (deopt_active) {
                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                      first_deopt_part, max_deopt_part, start);
                    deopt_kill = -1;
                }
                if (next->cc == 3) {
                    movimm(S1, 1);
                    logic_reg(0, 2, 0, S3, S3, S1);
                }
                gpr_write(next->rm, 1, next->high_rm, S3);
                insn_arm[i + 1] = NULL;
                stats.op_insns[OP_SETCC]++;
                stats.insns++;
                byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, next);
                tr_track_update(in);
                tr_track_update(next);
                tr_alignment_update(in);
                tr_alignment_update(next);
                stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                i++;
                goto check_non_adj;
            }
        }
        if (!single && !run_done && in->op == OP_BT && in->sub == 0 && !in->lock &&
            (in->sz == 4 || in->sz == 8) && i + 1 < span_end) {
            const Insn *next = &list[i + 1];
            if (!in->memop && in->rm_reg && next->op == OP_JCC && (next->cc == 2 || next->cc == 3) && live_after[i + 1] == 0) {
                int nz = (next->cc == 2) ? 1 : 0;
                bool fused = false;
                if (in->has_imm) {
                    int bit = (int)in->imm & (in->sz * 8 - 1);
                    fused = try_emit_branch_tbz_target(next->target, i + 1, nz, in->rm, bit, list);
                } else {
                    var_shift(in->sz == 8, 1, S3, in->rm, in->reg);
                    if (!try_emit_branch_tbz_target(next->target, i + 1, nz, S3, 0, list)) {
                        u32 enc;
                        logimm(1ULL, 0, &enc);
                        E(0x72000000u | enc | (u32)S3 << 5 | XZR);
                        emit_branch_cond_target(next->target, i + 1, nz ? 1 : 0);
                    }
                    fused = true;
                }
                if (fused) {
                    insn_arm[i + 1] = NULL;
                    stats.op_insns[OP_JCC]++;
                    stats.insns++;
                    tr_track_update(in);
                    tr_track_update(next);
                    tr_alignment_update(in);
                    tr_alignment_update(next);
                    stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                    stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                    i++;
                    goto check_non_adj;
                }
            }
            if (tr_can_fuse_bt_adc0(in, next) && (!deopt_active || i == deopt_kill)) {
                if (live_after[i + 1] == 0) {
                    tr_emit_bt_bit_to_s3(in);
                    if (deopt_active) {
                        commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                          first_deopt_part, max_deopt_part, start);
                        deopt_kill = -1;
                    }
                    add_reg(next->sz == 8, 0, 0, next->rm, next->rm, S3, 0);
                    insn_arm[i + 1] = NULL;
                    stats.op_insns[OP_ALU]++;
                    stats.insns++;
                    tr_track_update(in);
                    tr_track_update(next);
                    tr_alignment_update(in);
                    tr_alignment_update(next);
                    stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                    stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                    i++;
                    goto check_non_adj;
                }
                u32 d_slots = (deopt_active ? 1u : 0u) + (mmx_deopt_active ? 1u : 0u) + 2u;
                if (tr_precise_flags && !tr_no_flag_deopt && !cfg.all_flags_live &&
                    arch_live_after[i + 1] == 0 && next->rm < 16 &&
                    deopt_cnt + d_slots <= 255u &&
                    flag_deopt_used[cur_part] + d_slots <= first_deopt_part + max_deopt_part &&
                    (u32)(tr_cc - start) < 65000u) {
                    FlagDeopt bt_deopt;
                    memset(&bt_deopt, 0, sizeof bt_deopt);
                    bt_deopt.op = FDEOPT_ADD;
                    bt_deopt.sz = next->sz;
                    bt_deopt.dst = next->rm;
                    bt_deopt.src = FDEOPT_REG_AF;
                    bool bspf = false, bsaf = false;
                    int bkill = find_flag_deopt_kill_ex(list, i + 2, span_end, ph_hi, live_before, page, list, count,
                                                        F_ARITH, false, true, &bt_deopt, &bspf, &bsaf);
                    if (bkill >= i + 2 && !bsaf) {
                        tr_emit_bt_bit_to_s3(in);
                        if (deopt_active) {
                            commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                              first_deopt_part, max_deopt_part, start);
                            deopt_kill = -1;
                        }
                        mov_reg(next->sz == 8, R_AF, S3);
                        add_reg(next->sz == 8, 0, 0, next->rm, next->rm, S3, 0);
                        if (bspf)
                            mov_reg(next->sz == 8, R_PF, next->rm);
                        deopt_cur = bt_deopt;
                        deopt_cur.arm_lo = (u16)(tr_cc - start);
                        deopt_kill = bkill;
                        deopt_active = true;
                        insn_arm[i + 1] = NULL;
                        stats.op_insns[OP_ALU]++;
                        stats.insns++;
                        tr_track_update(in);
                        tr_track_update(next);
                        tr_alignment_update(in);
                        tr_alignment_update(next);
                        stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                        stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                        i++;
                        goto check_non_adj;
                    }
                }
                if (deopt_active && i == deopt_kill) {
                    tr_emit_bt_bit_to_s3(in);
                    commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                      first_deopt_part, max_deopt_part, start);
                    deopt_kill = -1;
                    tr_emit_adc0_with_s3_flags(next->sz, next->rm, live_after[i + 1]);
                    insn_arm[i + 1] = NULL;
                    stats.op_insns[OP_ALU]++;
                    stats.insns++;
                    tr_track_update(in);
                    tr_track_update(next);
                    tr_alignment_update(in);
                    tr_alignment_update(next);
                    stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                    stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                    i++;
                    goto check_non_adj;
                }
            }
        }
        if (!single && !run_done && in->op == OP_SSE && in->sub == 0 &&
            (in->opc == 0x2E || in->opc == 0x2F) && (in->pfx == 0 || in->pfx == 0x66) && i + 1 < span_end) {
            const Insn *next = &list[i + 1];
            if (i + 2 < span_end && next->op == OP_JCC && next->cc == 10 &&
                list[i + 2].op == OP_JCC && (list[i + 2].cc == 4 || list[i + 2].cc == 5) &&
                live_after[i + 2] == 0) {
                const Insn *next2 = &list[i + 2];
                if (next2->cc == 5 && next->target == next2->target) {
                    tr_emit_fcmp_only(in);
                    tr_sse_mark_neon_used();
                    emit_branch_cond_target(next2->target, i + 2, 1); // NE
                    insn_arm[i + 1] = NULL;
                    insn_arm[i + 2] = NULL;
                    stats.op_insns[OP_JCC] += 2;
                    stats.insns += 2;
                    tr_track_update(in);
                    tr_track_update(next);
                    tr_track_update(next2);
                    tr_alignment_update(in);
                    tr_alignment_update(next);
                    tr_alignment_update(next2);
                    stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                    stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                    stk_cache_update_ex(next2, keep_stk_hoist && peel_stk_nf_mask[i + 2]);
                    i += 2;
                    goto check_non_adj;
                } else if ((tgt_idx[i + 1] >= 0 ? live_before[tgt_idx[i + 1]] : ext_tgt_live[i + 1]) == 0) {
                    tr_emit_fcmp_only(in);
                    tr_sse_mark_neon_used();
                    emit_branch_cond_target(next->target, i + 1, 6); // VS
                    emit_branch_cond_target(next2->target, i + 2, next2->cc == 4 ? 0 : 1); // EQ / NE
                    insn_arm[i + 1] = NULL;
                    insn_arm[i + 2] = NULL;
                    stats.op_insns[OP_JCC] += 2;
                    stats.insns += 2;
                    tr_track_update(in);
                    tr_track_update(next);
                    tr_track_update(next2);
                    tr_alignment_update(in);
                    tr_alignment_update(next);
                    tr_alignment_update(next2);
                    stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                    stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                    stk_cache_update_ex(next2, keep_stk_hoist && peel_stk_nf_mask[i + 2]);
                    i += 2;
                    goto check_non_adj;
                }
            }
            if (live_after[i + 1] == 0 &&
                (next->op == OP_JCC ||
                 ((next->op == OP_SETCC || next->op == OP_CMOV) && (next->rm_reg || !tr_precise_flags)))) {
                int fcc = fcmp_x86_to_arm_cc(next->cc);
                if (fcc >= 0) {
                    tr_emit_fcmp_only(in);
                    tr_sse_mark_neon_used();
                    if (next->op == OP_JCC) {
                        emit_branch_cond_target(next->target, i + 1, fcc);
                    } else if (next->op == OP_SETCC) {
                        cset(S0, fcc);
                        if (next->rm_reg)
                            gpr_write(next->rm, 1, next->high_rm, S0);
                        else
                            ldst(0, 1, S0, addr_prepare(next, 1));
                    } else { // OP_CMOV
                        int src = next->rm;
                        if (!next->rm_reg) {
                            ldst(1, next->sz, S0, addr_prepare(next, next->sz));
                            src = S0;
                        }
                        if (next->sz >= 4) {
                            csel(next->sz == 8, next->reg, src, next->reg, fcc);
                        } else {
                            csel(0, S1, src, next->reg, fcc);
                            bfi(1, next->reg, S1, 0, 16);
                        }
                    }
                    insn_arm[i + 1] = NULL;
                    stats.op_insns[next->op & 127]++;
                    stats.insns++;
                    tr_track_update(in);
                    tr_track_update(next);
                    tr_alignment_update(in);
                    tr_alignment_update(next);
                    stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                    stk_cache_update_ex(next, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                    i++;
                    goto check_non_adj;
                }
            }
        }
        switch (in->op) {
            case OP_CALL:
            case OP_CALLI:
                emit_control(in, i, live_after[i]);
                tr_sse_state_forget();
                tr_osxsave_checked = false;
                break;
            case OP_JCC:
            case OP_JRCXZ:
            case OP_JMP:
            case OP_JMPI:
            case OP_RET:
                emit_control(in, i, live_after[i]);
                break;
            case OP_BAD:
                emit_stop(in->rip, in->why);
                break;
            case OP_UD:
                svc(in->sub == 1 ? SVC_UD2 : SVC_UD);
                break;
            case OP_SSE:
            case OP_LDMXCSR:
            case OP_STMXCSR: {
                int sha_n = (in->op == OP_SSE && !single && !run_done && !mmx_deopt_active && i + 2 < span_end)
                    ? tr_try_emit_sha256_pair_fusion(list, i, span_end, is_target) : 0;
                if (sha_n > 0) {
                    tr_sse_mark_neon_used();
                    for (int k = 1; k < sha_n; k++) {
                        insn_arm[i + k] = NULL;
                        stats.op_insns[list[i + k].op & 127]++;
                        stats.insns++;
                    }
                    for (int k = 0; k < sha_n; k++) {
                        byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, &list[i + k]);
                        tr_track_update(&list[i + k]);
                        tr_alignment_update(&list[i + k]);
                        stk_cache_update_ex(&list[i + k], keep_stk_hoist && peel_stk_nf_mask[i + k]);
                    }
                    i += sha_n - 1;
                    goto check_non_adj;
                }
                if (in->op == OP_SSE && !single && !run_done && i + 2 < span_end &&
                    tr_try_emit_pshufd_punpckldq_fusion(in, &list[i + 1], &list[i + 2])) {
                    tr_sha256_cache_before_insn(&list[i + 1]);
                    tr_sha256_cache_before_insn(&list[i + 2]);
                    tr_sse_mark_neon_used();
                    insn_arm[i + 1] = NULL;
                    insn_arm[i + 2] = NULL;
                    for (int k = 1; k < 3; k++) {
                        stats.op_insns[list[i + k].op & 127]++;
                        stats.insns++;
                    }
                    for (int k = 0; k < 3; k++) {
                        byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, &list[i + k]);
                        tr_track_update(&list[i + k]);
                        tr_alignment_update(&list[i + k]);
                        stk_cache_update_ex(&list[i + k], keep_stk_hoist && peel_stk_nf_mask[i + k]);
                    }
                    i += 2;
                    goto check_non_adj;
                }
                int w_mm = -1, w_mm2 = -1;
                bool defer_mmx = false;
                int new_mmx_kill = -1;
                // Deferred MMX stores leave live architectural mm0..mm7 only in volatile d28,
                // so FDEOPT_MMX_SPILL is mandatory under both precise_flags and FAST_FLAGS (an async
                // IRQ, #PF, SMC, or boundary stop at the next x86 instruction otherwise loses the value).
                bool emit_p1_mmx_guard = (ph_kind == 2 && i == loop_L && peel_mmx_loop_spill_mm >= 0 &&
                                          !tr_no_flag_deopt && !cfg.all_flags_live && !run_done);
                u32 p1_guard_lo = (u32)(tr_cc - start);
                u32 mmx_slots = (mmx_deopt_active ? 1u : 0u) + (emit_p1_mmx_guard ? 2u : 1u) + 2u;
                bool mmx_room = !tr_no_flag_deopt && !cfg.all_flags_live &&
                                (!mmx_deopt_active || i == mmx_deopt_kill) &&
                                deopt_cnt + mmx_slots <= 255u &&
                                flag_deopt_used[cur_part] + mmx_slots <= first_deopt_part + max_deopt_part &&
                                (u32)(tr_cc - start) < 65000u;
                if (!single && !run_done && tr_insn_is_mmx_op(in, &w_mm) && w_mm >= 0) {
                    if (i + 1 < span_end && list[i + 1].rm_reg &&
                        tr_insn_is_mmx_op(&list[i + 1], &w_mm2) && w_mm2 == w_mm &&
                        !(list[i + 1].sub == 0 && list[i + 1].opc == 0x6F &&
                          (list[i + 1].reg & 7) == (list[i + 1].rm & 7))) {
                        if (mmx_room && tr_sse_mmx_ready(w_mm)) {
                            defer_mmx = true;
                            new_mmx_kill = i + 1;
                        }
                    } else if (i + 2 < span_end &&
                               list[i + 1].op == OP_SSE && list[i + 1].sub == 0 && list[i + 1].pfx == 0 &&
                               list[i + 1].opc == 0x7F && !list[i + 1].rm_reg && (list[i + 1].reg & 7) == w_mm &&
                               mmx_overwrites_blind(&list[i + 2], w_mm)) {
                        if (mmx_room && tr_sse_mmx_ready(w_mm)) {
                            defer_mmx = true;
                            new_mmx_kill = i + 2;
                        }
                    } else if ((ph_kind == 1 || ph_kind == 2) && peel_mmx_loop_spill_mm == w_mm &&
                               i == peel_mmx_loop_tail_idx) {
                        if (mmx_room && tr_sse_mmx_ready(w_mm)) {
                            defer_mmx = true;
                            new_mmx_kill = loop_R;
                        }
                    }
                    if (defer_mmx)
                        tr_mmx_set_defer_store(true);
                }
                emit_sse(in, live_after[i]);
                if (defer_mmx)
                    tr_mmx_set_defer_store(false);
                if (mmx_deopt_active && i >= mmx_deopt_kill) {
                    commit_deopt_slot(&mmx_deopt_active, &mmx_deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                      first_deopt_part, max_deopt_part, start);
                    mmx_deopt_kill = -1;
                }
                if (emit_p1_mmx_guard &&
                    deopt_cnt + 2u <= 255u &&
                    flag_deopt_used[cur_part] + 2u <= first_deopt_part + max_deopt_part) {
                    u32 p1_hi = (u32)(tr_cc - start);
                    if (p1_hi > p1_guard_lo && p1_hi <= 65535u) {
                        FlagDeopt fd = {
                            .arm_lo = (u16)p1_guard_lo,
                            .arm_hi = (u16)p1_hi,
                            .op = FDEOPT_MMX_SPILL,
                            .dst = (u8)peel_mmx_loop_spill_mm,
                        };
                        flag_deopt[flag_deopt_used[cur_part]++] = fd;
                        deopt_cnt++;
                    }
                }
                if (new_mmx_kill > i && !mmx_deopt_active) {
                    memset(&mmx_deopt_cur, 0, sizeof mmx_deopt_cur);
                    mmx_deopt_cur.op = FDEOPT_MMX_SPILL;
                    mmx_deopt_cur.dst = (u8)w_mm;
                    mmx_deopt_cur.arm_lo = (u16)(tr_cc - start);
                    mmx_deopt_kill = new_mmx_kill;
                    mmx_deopt_active = true;
                }
                if (in->op == OP_SSE && in->sub != 5)
                    tr_sse_mark_neon_used();
                break;
            }
            case OP_VEX:
                emit_vex(in, live_after[i]);
                break;
            case OP_X87:
                tr_ad_cache_set_enabled(false);
                if (tr_x87_resident) {
                    emit_x87_res(in);
                    tr_ad_cache_forget();
                    tr_ad_page = ~0ULL;
                } else {
                    emit_x87(in);
                }
                tr_ad_cache_set_enabled(true);
                tr_sse_state_forget();
                break;
            case OP_SYSCALL:
            case OP_SYSRET:
            case OP_IRET:
            case OP_INT:
            case OP_INT3:
            case OP_HLT:
            case OP_CPUID:
            case OP_RDTSC:
            case OP_RDTSCP:
            case OP_RDMSR:
            case OP_WRMSR:
            case OP_CLI:
            case OP_STI:
                emit_monitor_op(in);
                tr_sse_state_forget();
                tr_osxsave_checked = false;
                break;
            case OP_MOV_CR:
                if (!in->to_reg && tr_cpl == 0) {
                    if (in->reg == 2) {
                        Addr a = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, cr2)};
                        ldst(0, 8, in->rm, a);
                        break;
                    }
                    if (in->reg == 4) {
                        // Fast-path CR4 writes (e.g. XNU's CR4.PGE toggle TLB flushes) when only supported CR4_OK bits are set
                        // and no view/paging mode bit (PSE, PAE, OSXSAVE, SMEP) changes.
                        // Keep emit_monitor_op(in) last for consistent terminator layout.
                        const u64 cr4_ok = (1ULL << 2) | (1ULL << 3) | (1ULL << 4) | (1ULL << 5) | (1ULL << 6) |
                            (1ULL << 7) | (1ULL << 8) | (1ULL << 9) | (1ULL << 10) | (1ULL << 16) | (1ULL << 17) |
                            (1ULL << 18) | (1ULL << 20);
                        const u64 cr4_mode = (1ULL << 4) | (1ULL << 5) | (1ULL << 18) | (1ULL << 20);
                        Addr a = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, cr4)};
                        movimm(S0, ~cr4_ok);
                        logic_reg(1, 0, 0, S1, in->rm, S0);
                        u32 *slow1 = tr_cc;
                        cbz(1, 1, S1, 0); // unsupported CR4 bit -> monitor stop/fallback
                        ldst(1, 8, S2, a);
                        logic_reg(1, 2, 0, S1, S2, in->rm);
                        movimm(S0, cr4_mode);
                        logic_reg(1, 0, 0, S1, S1, S0);
                        u32 *slow2 = tr_cc;
                        cbz(1, 1, S1, 0); // mode-changing CR4 bit -> monitor view/shadow switch
                        ldst(0, 8, in->rm, a);
                        u32 *done = tr_cc;
                        b_rel(0);
                        *slow1 |= ((u32)(tr_cc - slow1) & 0x7ffff) << 5;
                        *slow2 |= ((u32)(tr_cc - slow2) & 0x7ffff) << 5;
                        emit_monitor_op(in);
                        *done |= (u32)(tr_cc - done) & 0x3ffffff;
                        break;
                    }
                    if (in->reg == 0) {
                        // XNU frequently rewrites CR0 with the identical value (e.g. setting CR0.TS when already set).
                        Addr a = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, cr0)};
                        ldst(1, 8, S0, a);
                        logic_reg(1, 2, 0, S1, S0, in->rm);
                        u32 *same = tr_cc;
                        cbz(0, 1, S1, 0);
                        emit_monitor_op(in);
                        *same |= ((u32)(tr_cc - same) & 0x7ffff) << 5;
                        break;
                    }
                    if (in->reg == 3 && !(walk_paging_flags & TR_WALK_LEGACY32)) {
                        // XNU's Meltdown/KPTI fix (macOS 10.13.2 through 26+): user mode runs on a shadow PML4 holding minimal
                        // kernel mappings, switching via per-CPU gs:[CPU_UCR3] on kernel->user exit (immediately before swapgs)
                        // and gs:[CPU_KERNEL_CR3] (or gs:[reg+off]) on user->kernel entry. Keeping the full kernel tables is
                        // architecturally identical to CPL3 (which cannot access supervisor pages) and eliminates both CR3
                        // switches and duplicate shadow views on every syscall/interrupt.
                        if (i && !cfg.keep_kernel_tables && !tr_compat) {
                            const Insn *p = &list[i - 1];
                            bool gs_load = (p->op == OP_MOV && p->seg == 2 && p->to_reg && p->reg == in->rm && !p->rm_reg);
                            if (gs_load) {
                                if (p->disp == 0x138)
                                    break;
                                bool followed_by_swapgs = false;
                                if ((in->next & ~0xfffULL) == page && ((in->next + 15) & ~0xfffULL) == page) {
                                    Insn n1;
                                    x86_decode(in->next, &n1);
                                    if (n1.op == OP_SWAPGS) {
                                        followed_by_swapgs = true;
                                    } else if ((n1.op == OP_POP || n1.op == OP_MOV) &&
                                               (n1.next & ~0xfffULL) == page && ((n1.next + 15) & ~0xfffULL) == page) {
                                        Insn n2;
                                        x86_decode(n1.next, &n2);
                                        if (n2.op == OP_SWAPGS)
                                            followed_by_swapgs = true;
                                    }
                                }
                                if (followed_by_swapgs)
                                    break;
                            }
                        }
                        // Same-PML4 fast path: covers all user->kernel KPTI reloads on macOS 10.13-26 regardless of
                        // cpu_data_t offset, plus mov rax,cr3; mov cr3,rax TLB flushes (our shadows stay coherent via WP).
                        // Keep emit_monitor_op(in) last so next_rip_lit() still reads the fall-through stub immediately after.
                        Addr a = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, cr3)};
                        ldst(1, 8, S0, a);
                        logic_reg(1, 2, 0, S1, S0, in->rm);
                        ubfx(1, S1, S1, 12, 40); // compare PML4 frame bits 51:12
                        u32 *slow = tr_cc;
                        cbz(1, 1, S1, 0);        // cbnz -> different address space, take SVC_MOV_CR_WRITE
                        ubfx(1, S0, in->rm, 0, 63); // clear CR3_NOFLUSH bit 63, preserve PCID bits 11:0
                        ldst(0, 8, S0, a);
                        u32 *done = tr_cc;
                        b_rel(0);
                        *slow |= ((u32)(tr_cc - slow) & 0x7ffff) << 5;
                        emit_monitor_op(in);
                        *done |= (u32)(tr_cc - done) & 0x3ffffff;
                        break;
                    }
                    if (in->reg == 8 && !tr_compat) {
                        u32 *slow = NULL;
                        if (tr_hybrid) {
                            Addr ae = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, apic_enabled)};
                            ldst(1, 4, S2, ae);
                            slow = tr_cc;
                            cbz(0, 0, S2, 0);
                        }
                        Addr at = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, apic_tpr)};
                        ldst(1, 4, S0, at);
                        ubfx(0, S1, in->rm, 0, 4);
                        lsl_imm(0, S1, S1, 4);
                        ldst(0, 4, S1, at);
                        add_reg(0, 1, 0, S2, S1, S0, 0); // w22 = new_tpr - old_tpr (no flags!)
                        u32 *done_hi = tr_cc;
                        E(0x36000000u | 31u << 19 | S2); // tbz w22, #31 -> new_tpr >= old_tpr
                        Addr rf = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, rflags_sys)};
                        ldst(1, 8, S0, rf);
                        u32 *done_if = tr_cc;
                        E(0x36000000u | 9u << 19 | S0); // tbz w16, #9 -> IF == 0
                        E(0xD5033BBFu);                 // dmb ish
                        Addr p1 = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, irq_pending)};
                        ldst(1, 4, S0, p1);
                        Addr p2 = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, irq_line)};
                        ldst(1, 4, S1, p2);
                        logic_sh(0, 1, 0, S0, S0, S1, 0, 0);
                        Addr p3 = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, apic_irr_pending)};
                        ldst(1, 4, S1, p3);
                        logic_sh(0, 1, 0, S0, S0, S1, 0, 0);
                        u32 *done_quiet = tr_cc;
                        cbz(0, 0, S0, 0);
                        if (slow)
                            *slow |= ((u32)(tr_cc - slow) & 0x7ffff) << 5;
                        emit_monitor_op(in);
                        *done_hi |= ((u32)(tr_cc - done_hi) & 0x3fff) << 5;
                        *done_if |= ((u32)(tr_cc - done_if) & 0x3fff) << 5;
                        *done_quiet |= ((u32)(tr_cc - done_quiet) & 0x7ffff) << 5;
                        break;
                    }
                }
                emit_monitor_op(in);
                tr_sse_state_forget();
                tr_osxsave_checked = false;
                break;
            case OP_MOV_DR:
            case OP_INVLPG:
            case OP_INVPCID:
            case OP_WBINVD:
            case OP_CLTS:
            case OP_LGDT:
            case OP_LTR:
            case OP_MOV_SEG:
            case OP_IN:
            case OP_OUT:
            case OP_SWAPGS:
            case OP_SYSENTER:
            case OP_SYSEXIT:
            case OP_FAR:
            case OP_LSL:
            case OP_LAR:
            case OP_FXSAVE:
            case OP_FXRSTOR:
            case OP_XSAVE:
            case OP_XRSTOR:
                emit_monitor_op(in);
                tr_sse_state_forget();
                tr_osxsave_checked = false;
                break;
            case OP_RDRAND:
            case OP_RDSEED: {
                // Fast EL0 pop from c->rdrand_buf[--c->rdrand_left]; only trap to SVC_RDRAND on empty buffer (1 in 64).
                movimm(S2, __builtin_offsetof(EngineCtx, rdrand_buf));
                add_reg(1, 0, 0, S2, CTX, S2, 0);
                Addr al = {.base = S2, .imm = (i64)(__builtin_offsetof(EngineCtx, rdrand_left) - __builtin_offsetof(EngineCtx, rdrand_buf))};
                ldst(1, 4, S1, al);
                u32 *refill = tr_cc;
                cbz(0, 0, S1, 0);
                add_imm(0, 1, 0, S1, S1, 1);
                ldst(0, 4, S1, al);
                Addr ab = {.base = S2, .index = S1, .reg_form = true, .shift = true};
                ldst(1, 8, S0, ab);
                u32 *done = tr_cc;
                b_rel(0);
                *refill |= ((u32)(tr_cc - refill) & 0x7ffff) << 5;
                svc(SVC_RDRAND);
                *done |= (u32)(tr_cc - done) & 0x3ffffff;
                gpr_write(in->rm, in->sz, false, S0);
                if (live_after[i]) {
                    msr_nzcv(XZR); // N=0, Z=0, C=0 (x86 CF=1), V=0
                    if (live_after[i] & (F_P | F_A)) {
                        movimm(R_PF, 1);
                        mov_reg(1, R_AF, R_PF);
                    }
                }
                break;
            }
            case OP_RDPID: {
                // RDPID r32/r64 (F3 0F C7 /7): reads IA32_TSC_AUX[31:0] zero-extended;
                // ignores CR4.TSD and REX.W and leaves RFLAGS unchanged.
                Addr a = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, tsc_aux)};
                ldst(1, 4, in->rm, a);
                break;
            }
            case OP_FSGSBASE: {
                // RDFSBASE/RDGSBASE/WRFSBASE/WRGSBASE: requires CR4.FSGSBASE (bit 16), else #UD.
                // 64-bit WR*SBASE requires canonical address, else #GP(0). Never modifies RFLAGS.
                Addr a = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, cr4)};
                ldst(1, 8, S0, a);
                tbz(1, S0, 16, 2); // tbnz x16, #16, +2
                svc(SVC_UD);
                int base_reg = (in->sub & 1) ? R_GS : R_FS;
                if (in->sub < 2) {
                    mov_reg(in->sz == 8 ? 1 : 0, in->rm, base_reg);
                } else if (in->sz == 8) {
                    lsl_imm(1, S0, in->rm, 16);
                    asr_imm(1, S0, S0, 16);
                    logic_reg(1, 2, 0, S0, S0, in->rm); // eor (flags untouched)
                    cbz(0, 1, S0, 2);
                    svc(SVC_GP0);
                    mov_reg(1, base_reg, in->rm);
                } else {
                    mov_reg(0, base_reg, in->rm);
                }
                break;
            }
            case OP_XGETBV: {
                // XGETBV: requires CR4.OSXSAVE (bit 18), else #UD; ECX==0 (XCR0) and ECX==1
                // (XGETBV1: XCR0 & XINUSE, conservative XINUSE=all-1s matching QEMU TCG) are
                // supported, else #GP(0). Preserve RFLAGS (OP_XGETBV has writes == 0).
                // Load cr4 (once per checked region) and full 64-bit xcr0 upfront in parallel so #UD/#GP checks hide load latency.
                Addr axcr0 = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, xcr0)};
                if (!tr_osxsave_checked) {
                    Addr acr = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, cr4)};
                    ldst(1, 8, S0, acr);
                    ldst(1, 8, S1, axcr0);
                    tbz(1, S0, 18, 2); // tbnz x16, #18, +2
                    svc(SVC_UD);
                    tr_osxsave_checked = true;
                } else {
                    ldst(1, 8, S1, axcr0);
                }
                if (!(((tr_const_gpr_mask >> 1) & 1u) && (u32)tr_const_gpr[1] <= 1u)) {
                    lsr_imm(0, S0, 1, 1); // w16 = ecx >> 1 (ignores upper 32b of rcx, preserves flags)
                    cbz(0, 0, S0, 2);     // cbz w16, +2 (ECX == 0 or 1)
                    svc(SVC_GP0);
                }
                mov_reg(0, 0, S1);     // eax = low 32 bits
                lsr_imm(1, 2, S1, 32); // edx = high 32 bits
                break;
            }
            case OP_XSETBV:
                tr_osxsave_checked = false;
                svc(SVC_XSETBV);
                break;
            default:
                if (!single && !run_done && in->op == OP_MOV && stk_is_frame_mem(in) && !in->high_reg) {
                    if (in->to_reg) {
                        int hit = stk_cache_find(in->base, (i32)in->disp, in->sz);
                        if (hit >= 0) {
                            int src_r = stk_cache[hit].gpr_alias >= 0 ? stk_cache[hit].gpr_alias : stk_cache[hit].mirror_reg;
                            if (!(in->sz == 8 && in->reg == src_r))
                                mov_reg(in->sz == 8, in->reg, src_r);
                            stk_cache_kill_gpr(in->reg);
                            if (in->reg != in->base) {
                                if (stk_cache[hit].valid)
                                    stk_cache[hit].gpr_alias = (int8_t)in->reg;
                                else
                                    stk_cache_record(in->base, (i32)in->disp, in->sz, in->reg, false);
                            }
                            byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                            tr_track_update(in);
                            tr_alignment_update(in);
                            goto check_non_adj;
                        }
                        emit_int(in, live_after[i]);
                        stk_cache_kill_gpr(in->reg);
                        if (in->reg != in->base) {
                            bool need_mirror = stk_slot_needs_mirror(list, i, span_end, is_target,
                                                                     in->base, (i32)in->disp, in->sz, in->reg);
                            stk_cache_record(in->base, (i32)in->disp, in->sz, in->reg, need_mirror);
                        }
                        byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                        tr_track_update(in);
                        tr_alignment_update(in);
                        goto check_non_adj;
                    } else if (!in->has_imm) {
                        emit_int(in, live_after[i]);
                        stk_cache_kill_store_ex(in->base, (i32)in->disp, in->sz, keep_stk_hoist && peel_stk_nf_mask[i]);
                        bool need_mirror = stk_slot_needs_mirror(list, i, span_end, is_target,
                                                                 in->base, (i32)in->disp, in->sz, in->reg);
                        stk_cache_record(in->base, (i32)in->disp, in->sz, in->reg, need_mirror);
                        byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                        tr_track_update(in);
                        tr_alignment_update(in);
                        goto check_non_adj;
                    } else {
                        emit_int(in, live_after[i]);
                        stk_cache_kill_store_ex(in->base, (i32)in->disp, in->sz, keep_stk_hoist && peel_stk_nf_mask[i]);
                        if (stk_is_leg32_borrow() &&
                            stk_slot_needs_mirror(list, i, span_end, is_target,
                                                  in->base, (i32)in->disp, in->sz, -1)) {
                            u64 m = in->sz == 8 ? (u64)in->imm : (u32)in->imm;
                            stk_cache_record_scratch_mirror(in->base, (i32)in->disp, in->sz, m ? S0 : XZR);
                        }
                        byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                        tr_track_update(in);
                        tr_alignment_update(in);
                        goto check_non_adj;
                    }
                } else if (!single && !run_done && stk_is_frame_mem(in) &&
                           ((in->op == OP_IMUL) || (in->op == OP_CMOV) ||
                            (in->op == OP_PUSH && !in->has_imm && !in->sub) ||
                            (in->op == OP_MOVSX && in->sz == 8 && in->srcsz == 4) ||
                            (in->op == OP_BSF) || (in->op == OP_BSR) ||
                            (in->op == OP_TZCNT) || (in->op == OP_LZCNT) ||
                            (in->op == OP_POPCNT))) {
                    u8 slot_sz = (in->op == OP_MOVSX) ? in->srcsz : in->sz;
                    int hit = stk_cache_find(in->base, (i32)in->disp, slot_sz);
                    if (hit >= 0) {
                        int src_r = stk_cache[hit].gpr_alias >= 0 ? stk_cache[hit].gpr_alias : stk_cache[hit].mirror_reg;
                        Insn tmp = *in;
                        tmp.memop = false;
                        tmp.rm_reg = true;
                        tmp.rm = (u8)src_r;
                        tmp.high_rm = false;
                        emit_int(&tmp, eff_live);
                        break;
                    }
                } else if (!single && !run_done && in->op == OP_ALU && stk_is_frame_mem(in) &&
                           !in->high_reg && (in->to_reg || in->sub == ALU_CMP || in->sub == ALU_TEST)) {
                    int hit = stk_cache_find(in->base, (i32)in->disp, in->sz);
                    if (hit >= 0) {
                        int src_r = stk_cache[hit].gpr_alias >= 0 ? stk_cache[hit].gpr_alias : stk_cache[hit].mirror_reg;
                        Insn tmp = *in;
                        tmp.memop = false;
                        tmp.rm_reg = true;
                        tmp.rm = (u8)src_r;
                        tmp.high_rm = false;
                        emit_int(&tmp, eff_live);
                        break;
                    }
                } else if (!single && !run_done && stk_is_frame_mem(in) &&
                           !in->lock && (in->sz == 4 || (!tr_compat && in->sz == 8)) &&
                           ((in->op == OP_INCDEC && !in->rm_reg) ||
                            (in->op == OP_ALU && !in->to_reg && !in->rm_reg && !in->high_reg &&
                             (in->sub == ALU_ADD || in->sub == ALU_SUB || in->sub == ALU_AND ||
                              in->sub == ALU_OR || in->sub == ALU_XOR)))) {
                    u8 slot_sz = in->sz;
                    int hit = stk_cache_find(in->base, (i32)in->disp, slot_sz);
                    if (hit >= 0) {
                        int cached_r = stk_cache[hit].gpr_alias >= 0 ? stk_cache[hit].gpr_alias : stk_cache[hit].mirror_reg;
                        if (in->op == OP_INCDEC) {
                            Addr wa = addr_prepare(in, slot_sz);
                            int sf = (slot_sz == 8);
                            add_imm(sf, in->sub, 0, S2, cached_r, 1);
                            ldst(0, slot_sz, S2, wa);
                            if (eff_live) {
                                if (eff_live & F_C)
                                    cset(S4, 2);
                                if (eff_live & F_A)
                                    mov_reg(1, R_AF, cached_r);
                                add_imm(sf, in->sub, 1, XZR, cached_r, 1);
                                if (eff_live & (F_P | F_A))
                                    mov_reg(0, R_PF, S2);
                                if (eff_live & F_C)
                                    rmif(S4, 63, 2);
                            }
                        } else {
                            emit_alu_mem_rmw_cached(in, cached_r, eff_live);
                        }
                        stk_cache_kill_store_ex(in->base, (i32)in->disp, slot_sz, keep_stk_hoist && peel_stk_nf_mask[i]);
                        if (stk_is_leg32_borrow() && slot_sz == 4 &&
                            stk_slot_needs_mirror(list, i, span_end, is_target, in->base, (i32)in->disp, 4, -1))
                            stk_cache_record_scratch_mirror(in->base, (i32)in->disp, 4, S2);
                        byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                        tr_track_update(in);
                        tr_alignment_update(in);
                        goto check_non_adj;
                    }
                }
                if (!single && !run_done && !deopt_active && tr_cpl == 3 && span_end > i + 1) {
                    int rcnt = tr_try_emit_same_addr_rmw_run(list, i, span_end, arch_live_after, live_after);
                    if (rcnt > 0) {
                        emit_rmw_coalesced = true;
                        for (int k = 1; k < rcnt; k++) {
                            insn_arm[i + k] = NULL;
                            stats.op_insns[list[i + k].op & 127]++;
                            stats.insns++;
                        }
                        for (int k = 0; k < rcnt; k++) {
                            byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, &list[i + k]);
                            tr_track_update(&list[i + k]);
                            tr_alignment_update(&list[i + k]);
                        }
                        if (stk_is_leg32_borrow() && stk_is_frame_mem(in) && in->sz == 4) {
                            stk_cache_kill_store_ex(in->base, (i32)in->disp, 4, keep_stk_hoist && peel_stk_nf_mask[i]);
                            if (stk_slot_needs_mirror(list, i + rcnt - 1, span_end, is_target,
                                                      in->base, (i32)in->disp, 4, -1))
                                stk_cache_record_scratch_mirror(in->base, (i32)in->disp, 4, S2);
                        } else {
                            for (int k = 0; k < rcnt; k++)
                                stk_cache_update_ex(&list[i + k], keep_stk_hoist && peel_stk_nf_mask[i + k]);
                        }
                        i += rcnt - 1;
                        goto check_non_adj;
                    }
                }
                tr_muldiv_hi_live = muldiv_hi_live[i] != 0;
                u32 need_slots = (deopt_active ? 2u : 1u) + (mmx_deopt_active ? 1u : 0u);
                if (tr_precise_flags && !tr_no_flag_deopt && !single && !cfg.all_flags_live && !run_done &&
                    (!deopt_active || i == deopt_kill) &&
                    in->op == OP_ALU && (in->sub == ALU_CMP || in->sub == ALU_TEST) && !in->lock &&
                    eff_live != 0 && eff_live != F_Z &&
                    i + 1 < span_end && list[i + 1].op == OP_JCC && list[i + 1].cc == 5 &&
                    deopt_cnt + need_slots <= 255u &&
                    flag_deopt_used[cur_part] + need_slots <= first_deopt_part + max_deopt_part &&
                    pc_map_used[cur_part] + 1u < first_map_part + max_pcmap_part &&
                    (u32)(tr_cc - start) < 65000u) {
                    const Insn *jcc = &list[i + 1];
                    u8 taken_live = tgt_idx[i + 1] >= 0 ? live_before[tgt_idx[i + 1]] : ext_tgt_live[i + 1];
                    if (taken_live == 0) {
                        int kill2 = find_const_eq_kill(list, i + 2, span_end, ph_hi, live_before, page, list, count);
                        if (kill2 >= i + 2) {
                            emit_int(in, F_Z);
                            if (deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                            tr_track_update(in);
                            tr_alignment_update(in);
                            stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                            insn_arm[i + 1] = NULL;
                            stats.op_insns[OP_JCC]++;
                            stats.insns++;
                            emit_branch_cond_target(jcc->target, i + 1, 1);
                            memset(&deopt_cur, 0, sizeof deopt_cur);
                            deopt_cur.op = FDEOPT_CONST_EQ;
                            deopt_cur.arm_lo = (u16)(tr_cc - start);
                            deopt_kill = kill2;
                            deopt_active = true;
                            i++;
                            tr_muldiv_hi_live = true;
                            byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, jcc);
                            tr_track_update(jcc);
                            tr_alignment_update(jcc);
                            stk_cache_update_ex(jcc, keep_stk_hoist && peel_stk_nf_mask[i]);
                            goto check_non_adj;
                        }
                    }
                }
                // AND/OR/XOR + INC/DEC reg -> FDEOPT_F_CF0.
                if (tr_precise_flags && !tr_no_flag_deopt && !single && !cfg.all_flags_live && !run_done &&
                    (!deopt_active || i == deopt_kill) &&
                    in->op == OP_ALU && (in->sub == ALU_AND || in->sub == ALU_OR || in->sub == ALU_XOR) &&
                    !in->lock && (in->sz == 4 || in->sz == 8) && !in->high_reg && !in->high_rm &&
                    i + 1 < span_end && list[i + 1].op == OP_INCDEC && list[i + 1].rm_reg &&
                    !list[i + 1].memop && !list[i + 1].lock &&
                    !(keep_stk_hoist && peel_stk_nf_mask[i] &&
                      ((!in->no_base && in->base == list[i + 1].rm) ||
                       (!in->no_index && in->index == list[i + 1].rm))) &&
                    (list[i + 1].sz == 4 || list[i + 1].sz == 8) &&
                    deopt_cnt + need_slots <= 255u &&
                    flag_deopt_used[cur_part] + need_slots <= first_deopt_part + max_deopt_part &&
                    pc_map_used[cur_part] + 1u < first_map_part + max_pcmap_part &&
                    (u32)(tr_cc - start) < 65000u) {
                    const Insn *next_inc = &list[i + 1];
                    FlagDeopt inc_deopt;
                    bool inc_spf = false, inc_saf = false;
                    if (can_defer_flag_insn(next_inc, &inc_deopt)) {
                        int inc_kill = find_flag_deopt_kill_ex(list, i + 2, span_end, ph_hi, live_before, page, list, count,
                                                               F_ARITH, false, false, &inc_deopt, &inc_spf, &inc_saf);
                        if (inc_kill >= i + 2 && !inc_saf) {
                            emit_int(in, 0);
                            if (deopt_active) {
                                commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                                  first_deopt_part, max_deopt_part, start);
                                deopt_kill = -1;
                            }
                            byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                            tr_track_update(in);
                            tr_alignment_update(in);
                            stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
                            insn_arm[i + 1] = NULL;
                            stats.op_insns[OP_INCDEC]++;
                            stats.insns++;
                            emit_int(next_inc, 0);
                            if (inc_spf)
                                mov_reg(inc_deopt.sz == 8, R_PF, next_inc->rm);
                            deopt_cur = inc_deopt;
                            deopt_cur.flags |= FDEOPT_F_CF0;
                            deopt_cur.arm_lo = (u16)(tr_cc - start);
                            deopt_kill = inc_kill;
                            deopt_active = true;
                            tr_track_update(next_inc);
                            tr_alignment_update(next_inc);
                            stk_cache_update_ex(next_inc, keep_stk_hoist && peel_stk_nf_mask[i + 1]);
                            tr_muldiv_hi_live = true;
                            i++;
                            goto check_non_adj;
                        }
                    }
                }
                // Separated CMP + 1 safe middle insn + JCC: emit only JCC flags and protect middle memop via FlagDeopt.
                if (!single && !run_done && (!deopt_active || i == deopt_kill) &&
                    in->op == OP_ALU && in->sub == ALU_CMP && !in->lock &&
                    (in->sz == 4 || in->sz == 8) && !in->high_reg && !in->high_rm &&
                    i + 2 < span_end && list[i + 1].writes == 0 &&
                    deopt_safe_middle_insn(&list[i + 1], FDEOPT_INC) &&
                    list[i + 2].op == OP_JCC && list[i + 2].cc != 10 && list[i + 2].cc != 11 &&
                    x86_to_arm_cc[list[i + 2].cc] >= 0) {
                    const Insn *mid = &list[i + 1];
                    const Insn *jcc = &list[i + 2];
                    u8 jreads = insn_reads(jcc);
                    if (live_after[i + 2] == 0 && !mid->memop) {
                        emit_int(in, jreads);
                        tr_muldiv_hi_live = true;
                        break;
                    }
                    FlagDeopt sep_deopt;
                    u8 sep_mem_save = 0;
                    bool sep_spf = false, sep_saf = false;
                    int sep_kill = -1;
                    bool sep_ok = tr_precise_flags && !tr_no_flag_deopt && !cfg.all_flags_live &&
                                  deopt_cnt + need_slots <= 255u &&
                                  flag_deopt_used[cur_part] + need_slots <= first_deopt_part + max_deopt_part &&
                                  (u32)(tr_cc - start) < 65000u &&
                                  build_cmp_test_deopt(in, &sep_deopt, &sep_mem_save) && !sep_mem_save &&
                                  !(sep_deopt.dst < 16 && insn_may_write_gpr(mid, sep_deopt.dst)) &&
                                  !(!(sep_deopt.flags & FDEOPT_F_IMM) && insn_may_write_gpr(mid, sep_deopt.src));
                    if (sep_ok && live_after[i + 2] == 0 && mid->memop) {
                        sep_kill = i + 1;
                    } else if (sep_ok && live_after[i + 2] != 0 && arch_live_after[i + 2] == 0) {
                        u8 tlive = tgt_idx[i + 2] >= 0 ? live_before[tgt_idx[i + 2]] : ext_tgt_live[i + 2];
                        if (tlive == 0) {
                            int k2 = find_flag_deopt_kill_ex(list, i + 3, span_end, ph_hi, live_before, page, list, count,
                                                             in->writes, false, false, &sep_deopt, &sep_spf, &sep_saf);
                            if (k2 >= i + 3 && !sep_spf && !sep_saf)
                                sep_kill = k2;
                        }
                    }
                    if (sep_kill > i) {
                        emit_int(in, jreads);
                        if (deopt_active) {
                            commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                              first_deopt_part, max_deopt_part, start);
                            deopt_kill = -1;
                        }
                        deopt_cur = sep_deopt;
                        deopt_cur.arm_lo = (u16)(tr_cc - start);
                        deopt_kill = sep_kill;
                        deopt_active = true;
                        tr_muldiv_hi_live = true;
                        break;
                    }
                }
                FlagDeopt next_deopt;
                int kill2 = -1;
                bool save_dst_pf = false, save_src_af = false;
                if (tr_precise_flags && !tr_no_flag_deopt && !single && !cfg.all_flags_live && !run_done &&
                    (!deopt_active || i == deopt_kill) && eff_live != 0 &&
                    deopt_cnt + need_slots <= 255u &&
                    flag_deopt_used[cur_part] + need_slots <= first_deopt_part + max_deopt_part &&
                    (u32)(tr_cc - start) < 65000u &&
                    can_defer_flag_insn(in, &next_deopt)) {
                    bool pf_res = (next_deopt.flags & (FDEOPT_F_MEMVAL | FDEOPT_F_OLD_PF)) != 0 ||
                                  next_deopt.op == FDEOPT_ROL || next_deopt.op == FDEOPT_ROR ||
                                  next_deopt.op == FDEOPT_IMUL || next_deopt.op == FDEOPT_IMUL_NO_OVF;
                    bool af_res = (next_deopt.src == FDEOPT_REG_AF) ||
                                  next_deopt.op == FDEOPT_ROL || next_deopt.op == FDEOPT_ROR ||
                                  next_deopt.op == FDEOPT_IMUL || next_deopt.op == FDEOPT_IMUL_NO_OVF;
                    bool is_cl_sh = (next_deopt.op >= FDEOPT_SHL_CL && next_deopt.op <= FDEOPT_SAR_CL);
                    u8 need_w = is_cl_sh ? F_ARITH : in->writes;
                    kill2 = find_flag_deopt_kill_ex(list, i + 1, span_end, ph_hi, live_before, page, list, count,
                                                    need_w, pf_res, af_res, &next_deopt, &save_dst_pf, &save_src_af);
                }
                if (kill2 > i) {
                    int nd_dst_gpr = (in->op == OP_ALU && in->to_reg) ? in->reg : in->rm;
                    int nd_src_gpr = (in->op == OP_ALU && in->to_reg) ? in->rm : in->reg;
                    if (!in->memop && deopt_active) {
                        commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                          first_deopt_part, max_deopt_part, start);
                        deopt_kill = -1;
                    }
                    if (next_deopt.op >= FDEOPT_SHL_CL && next_deopt.op <= FDEOPT_SAR_CL) {
                        u32 enc = 0;
                        logimm((next_deopt.sz == 8) ? 63ULL : 31ULL, 0, &enc);
                        E(0x12000000u | enc | (1u << 5) | (u32)S5);
                        u32 *clz = tr_cc;
                        cbz(0, 0, S5, 0);
                        mov_reg(next_deopt.sz == 8, R_PF, nd_dst_gpr);
                        *clz |= ((u32)(tr_cc - clz) & 0x7ffffu) << 5;
                    } else if (next_deopt.flags & FDEOPT_F_OLD_PF) {
                        mov_reg(next_deopt.sz == 8, R_PF, nd_dst_gpr);
                    }
                    if (!in->memop && save_src_af)
                        mov_reg(next_deopt.sz == 8, R_AF, nd_src_gpr);
                    emit_int(in, 0);
                    if (deopt_active) {
                        commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                                          first_deopt_part, max_deopt_part, start);
                        deopt_kill = -1;
                    }
                    if (next_deopt.flags & FDEOPT_F_MEMVAL)
                        mov_reg(next_deopt.sz == 8, R_PF, S2);
                    if (save_dst_pf)
                        mov_reg(next_deopt.sz == 8, R_PF, nd_dst_gpr);
                    if (in->op == OP_ALU && in->to_reg && !in->rm_reg &&
                        (in->sub == ALU_ADD || in->sub == ALU_SUB))
                        mov_reg(next_deopt.sz == 8, R_AF, S0);
                    else if (in->memop && save_src_af)
                        mov_reg(next_deopt.sz == 8, R_AF, nd_src_gpr);
                    deopt_cur = next_deopt;
                    deopt_cur.arm_lo = (u16)(tr_cc - start);
                    deopt_kill = kill2;
                    deopt_active = true;
                } else {
                    emit_int(in, eff_live);
                }
                tr_muldiv_hi_live = true;
                if (!single && !run_done && stk_is_leg32_borrow() &&
                    stk_is_frame_mem(in) && !in->lock && in->sz == 4 &&
                    ((in->op == OP_INCDEC && !in->rm_reg) ||
                     (in->op == OP_ALU && !in->to_reg && !in->rm_reg &&
                      in->sub != ALU_CMP && in->sub != ALU_TEST))) {
                    stk_cache_kill_store_ex(in->base, (i32)in->disp, 4, keep_stk_hoist && peel_stk_nf_mask[i]);
                    if (stk_slot_needs_mirror(list, i, span_end, is_target, in->base, (i32)in->disp, 4, -1))
                        stk_cache_record_scratch_mirror(in->base, (i32)in->disp, 4, S2);
                    byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
                    tr_track_update(in);
                    tr_alignment_update(in);
                    goto check_non_adj;
                }
                break;
        }
        byte_mask_xmm = update_byte_mask_xmm(byte_mask_xmm, in);
        tr_track_update(in);
        tr_alignment_update(in);
        stk_cache_update_ex(in, keep_stk_hoist && peel_stk_nf_mask[i]);
    check_non_adj:;
        if (deopt_active && i >= deopt_kill) {
            commit_deopt_slot(&deopt_active, &deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                              first_deopt_part, max_deopt_part, start);
            deopt_kill = -1;
        }
        if (mmx_deopt_active && i >= mmx_deopt_kill &&
            !(ph_kind == 1 && i == ph_hi && peel_mmx_loop_spill_mm >= 0)) {
            commit_deopt_slot(&mmx_deopt_active, &mmx_deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                              first_deopt_part, max_deopt_part, start);
            mmx_deopt_kill = -1;
        }
        if (keep_stk_hoist && peel_stk_cnt > 0 && peel_stk_reload_count < 32) {
            for (int m = emit_i; m <= i; m++) {
                if (emit_rmw_coalesced && m > emit_i)
                    break;
                if (!peel_stk_nf_mask[m])
                    continue;
                int active_cnt = 0;
                if (ph_kind == 2) {
                    active_cnt = peel_stk_cnt;
                } else {
                    for (int h = 0; h < peel_stk_cnt; h++) {
                        if (peel_stk[h].first_idx <= m)
                            active_cnt++;
                    }
                }
                if (active_cnt <= 0)
                    continue;
                const Insn *st = &list[m];
                if (!st->no_base && st->no_index && !st->seg && !st->addr16 && !st->riprel &&
                    st->disp >= -4095 && st->disp <= 4095) {
                    add_reg(0, 1, 0, S1, st->base, LEG32_BORROW_BASE + 5, 0);
                    if (st->disp > 0)
                        add_imm(0, 0, 0, S1, S1, (u32)st->disp);
                    else if (st->disp < 0)
                        add_imm(0, 1, 0, S1, S1, (u32)(-st->disp));
                } else {
                    int ea_r = addr_reg(st);
                    add_reg(0, 1, 0, S1, ea_r, LEG32_BORROW_BASE + 5, 0);
                }
                lsr_imm(0, S1, S1, 12);
                u32 *cbz_site = tr_cc;
                cbz(0, 0, S1, 0);
                peel_stk_reloads[peel_stk_reload_count++] = (PeelStkReload){
                    .cbz_site = cbz_site,
                    .ret_site = tr_cc,
                    .active_cnt = (u8)active_cnt,
                };
                if (peel_stk_reload_count >= 32)
                    break;
            }
        }
        if (run_done && i + 1 == run_end) {
            *run_done |= (u32)(tr_cc - run_done) & 0x3ffffff;
            run_done = NULL;
            tr_alignment_forget();
            tr_track_forget();
            if ((ph_kind == 1 || ph_kind == 2) && peel_stk_cnt > 0)
                stk_cache_forget_non_hoisted();
            else
                stk_cache_forget();
            tr_sse_state_forget();
            tr_ad_page = ~0ULL;
            byte_mask_xmm = 0;
        }
        const Insn *end_in = &list[i];
        if (i + 1 < count && !is_uncond_term_op(end_in->op) && end_in->next != list[i + 1].rip &&
            !(tr_peel_pass0 && i == ph_hi)) {
            if (tr_ymm_cache_has_dirty())
                tr_ymm_cache_flush_dirty();
            if (ph_kind == 2 && peel_ymm_cnt > 0)
                tr_ymm_cache_drop_unpinned();
            else
                tr_ymm_cache_reset();
            u32 *back = internal_target(end_in->next, i);
            int fwd = back ? -1 : forward_target_idx(end_in->next, i);
            if (try_add_peel_fix(tr_cc, end_in->next, 1)) {
                b_rel(0);
            } else if (back) {
                b_rel((int)(back - tr_cc));
            } else if (fwd >= 0 && fwd_count < MAX_FWD_FIX) {
                add_fwd(tr_cc, fwd, 1);
                b_rel(0);
            } else {
                add_pending(tr_cc, end_in->next, SVC_DIRECT, 1);
                b_rel(0);
            }
        }
    }
    if (tr_ymm_cache_has_dirty())
        tr_ymm_cache_flush_dirty();
    tr_ymm_cache_reset();
    if (run_done)
        *run_done |= (u32)(tr_cc - run_done) & 0x3ffffff;
    int keep_fwd = 0;
    for (int f = 0; f < fwd_count; f++) {
        if (fwd_fix[f].target_idx > ph_hi) {
            fwd_fix[keep_fwd++] = fwd_fix[f];
            continue;
        }
        u32 *to = insn_arm[fwd_fix[f].target_idx];
        if (!to) {
            add_pending(fwd_fix[f].site, list[fwd_fix[f].target_idx].rip,
                        fwd_fix[f].form == 0 ? SVC_JCC : SVC_DIRECT,
                        fwd_fix[f].form);
            continue;
        }
        fix(fwd_fix[f].site, fwd_fix[f].form, to);
    }
    fwd_count = keep_fwd;
    if (ph_kind == 1) {
        const Insn *loop_tail = &list[ph_hi];
        if (!is_uncond_term_op(loop_tail->op)) {
            if (ph_hi + 1 < count) {
                int ep_idx = (loop_tail->next == list[ph_hi + 1].rip) ? (ph_hi + 1) : fall_idx[ph_hi];
                if (ep_idx > ph_hi && peel_mmx_loop_spill_mm >= 0) {
                    mmx_epilogue_fix_site = tr_cc;
                    b_rel(0);
                } else if (ep_idx > ph_hi && fwd_count < MAX_FWD_FIX) {
                    add_fwd(tr_cc, ep_idx, 1);
                    b_rel(0);
                } else {
                    add_pending(tr_cc, loop_tail->next, SVC_DIRECT, 1);
                    b_rel(0);
                }
            } else {
                add_pending(tr_cc, last->next, SVC_DIRECT, 1);
                b_rel(0);
            }
        }
        if (mmx_deopt_active) {
            commit_deopt_slot(&mmx_deopt_active, &mmx_deopt_cur, &deopt_cnt, &flag_deopt_used[cur_part],
                              first_deopt_part, max_deopt_part, start);
            mmx_deopt_kill = -1;
        }
    }
    }
    tr_peel_pass0 = false;
    tr_peel_loop_rip = 0;
    tr_peel_phase_lo = 0;
    tr_zext32_cur = 0;
    u32 *tail = tr_cc;
    if (last_arm)
        stats.op_words[last_op & 127] += (u64)(tr_cc - last_arm);
    if (fallthrough_end) {
        u32 fhit = (!single && !insn_is_terminator(last)) ? map_find(key, last->next) : 0;
        HostBlock *fhb = (fhit && !hblocks[fhit - 1].dead && hblocks[fhit - 1].view == (u32)key &&
                          (!IS_KEY_PFN_USER(key) || (hblocks[fhit - 1].rip & ~0xfffULL) == page)) ? &hblocks[fhit - 1] : NULL;
        u32 *fdst = fhb ? (cc_base + fhb->entry_word) : NULL;
        i64 fd = fdst ? (fdst - tr_cc) : 0;
        if (fdst && fd >= -(1 << 25) && fd < (1 << 25)) {
            b_rel((int)fd);
        } else if (fdst && (u32)(fdst - cc_base >= CC_PART2_WORD) == (u32)cur_part) {
            u32 *isl = get_or_alloc_island(cc_bank(tr_cc), fhb, tr_cc_va(fdst));
            i64 id = isl ? (isl - tr_cc) : 0;
            if (isl && id >= -(1 << 25) && id < (1 << 25)) {
                b_rel((int)id);
            } else {
                svc(SVC_DIRECT);
                stub_lit(last->next);
            }
        } else {
            svc(SVC_DIRECT);
            stub_lit(last->next);
        }
    }
    for (int e = 0; e < incdec_exit_count; e++) {
        fix(incdec_exits[e].cbz_site, 0, tr_cc);
        movimm(S0, 0x4);
        rmif(S0, 0, 0xD);
        mov_reg(0, R_PF, XZR);
        if (incdec_exits[e].is_dec)
            mov_reg(1, R_AF, XZR);
        else
            movimm(R_AF, 0x10);
        int ti = incdec_exits[e].target_idx;
        if (ti >= 0 && insn_arm[ti])
            b_rel((int)(insn_arm[ti] - tr_cc));
        else {
            add_pending(tr_cc, incdec_exits[e].target, SVC_DIRECT, 1);
            b_rel(0);
        }
    }
    for (int r = 0; r < peel_stk_reload_count; r++) {
        fix(peel_stk_reloads[r].cbz_site, 0, tr_cc);
        for (int h = 0; h < peel_stk_reloads[r].active_cnt; h++) {
            Addr ha = {.base = peel_stk[h].base, .imm = peel_stk[h].disp};
            ldst(1, 4, peel_stk[h].reg, ha);
        }
        b_rel((int)(peel_stk_reloads[r].ret_site - tr_cc));
    }
    for (int i = 0; i < pend_count; i++) {
        if (!single) {
            u32 phit = map_find(key, pend[i].target);
            if (phit && !hblocks[phit - 1].dead && hblocks[phit - 1].view == (u32)key &&
                (!IS_KEY_PFN_USER(key) || (hblocks[phit - 1].rip & ~0xfffULL) == page)) {
                HostBlock *phb = &hblocks[phit - 1];
                u32 *pdst = cc_base + phb->entry_word;
                i64 pd = pdst - pend[i].site;
                if (pend[i].form == 1) {
                    if (pd >= -(1 << 25) && pd < (1 << 25)) {
                        fix(pend[i].site, 1, pdst);
                        continue;
                    }
                    if ((u32)(pdst - cc_base >= CC_PART2_WORD) == (u32)cur_part) {
                        u32 *isl = get_or_alloc_island(cc_bank(pend[i].site), phb, tr_cc_va(pdst));
                        i64 id = isl ? (isl - pend[i].site) : 0;
                        if (isl && id >= -(1 << 25) && id < (1 << 25)) {
                            fix(pend[i].site, 1, isl);
                            continue;
                        }
                    }
                }
                if (pend[i].form == 0) {
                    if (pd >= -(1 << 18) && pd < (1 << 18)) {
                        fix(pend[i].site, 0, pdst);
                        continue;
                    }
                    i64 pt = pdst - tr_cc;
                    if (pt >= -(1 << 25) && pt < (1 << 25)) {
                        u32 *tramp = tr_cc;
                        b_rel((int)pt);
                        fix(pend[i].site, 0, tramp);
                        continue;
                    }
                    if ((u32)(pdst - cc_base >= CC_PART2_WORD) == (u32)cur_part) {
                        u32 *isl = get_or_alloc_island(cc_bank(tr_cc), phb, tr_cc_va(pdst));
                        i64 id = isl ? (isl - tr_cc) : 0;
                        if (isl && id >= -(1 << 25) && id < (1 << 25)) {
                            u32 *tramp = tr_cc;
                            b_rel((int)id);
                            fix(pend[i].site, 0, tramp);
                            continue;
                        }
                    }
                }
            }
        }
        u32 *stub = tr_cc;
        svc(pend[i].kind);
        stub_lit(pend[i].target);
        if (pend[i].kind == SVC_JCC)
            E((u32)(stub - pend[i].site));
        fix(pend[i].site, pend[i].form, stub);
    }
    for (int i = 0; i < l1_miss_count; i++) {
        u32 *stub = tr_cc;
        u64 miss_va = l1_miss[i].is_hash_inline ? STUB(tr_stub_lookup) : STUB(PRIV_VA + OFF_STUBS + STUB_OFF_LOOKUP_L1);
        bl_rel((int)((i64)(miss_va - tr_cc_va(tr_cc)) / 4));
        if (l1_miss[i].is_call)
            b_rel((int)(l1_miss[i].br_site - tr_cc));
        else
            br(S2);
        if (l1_miss[i].cbz_rip)
            fix(l1_miss[i].cbz_rip, 0, stub);
        fix(l1_miss[i].cbz0, 0, stub);
        if (l1_miss[i].cbz_base)
            fix(l1_miss[i].cbz_base, 0, stub);
        if (l1_miss[i].cbnz_recheck)
            fix(l1_miss[i].cbnz_recheck, 0, stub);
        fix(l1_miss[i].cbnz_tag, 0, stub);
    }
    for (int k = 0; k < stack_run_count; k++) {
        u32 *stub = tr_cc;
        fix(stack_runs[k].branch_site, stack_runs[k].is_tbz ? 2 : 0, stub);
        tr_track_forget();
        tr_zext32_cur = 0;
        for (int m = 0; m < stack_runs[k].len; m++) {
            const Insn *sin = &list[stack_runs[k].start_idx + m];
            pc_map[pc_map_used[cur_part]].arm_word = (u16)(tr_cc - start);
            pc_map[pc_map_used[cur_part]].rip_off = (u16)(sin->rip - rip);
            pc_map_used[cur_part]++;
            emit_int(sin, 0);
        }
        b_rel((int)(stack_runs[k].resume_at - tr_cc));
    }
    compile_inputs_finish();
    (void)tail;

    // How many blocks a cache keyed by frame would have saved, and of those, 32-bit user code's: i386 libraries aren't in SHARED_USER_BASE.
    bool i386_user = tr_compat && cpl == 3;
    if (i386_user)
        stats.i386_blocks++;
    if (tr_timing && res.frames[0] != ~0ULL && res.frames[0] < cfg.ram_size) {
        bool found = false;
        for (int part = 0; part < 2 && !found; part++) {
            u32 it = frame_head[part][res.frames[0] >> 12];
            for (int look = 0; it && look < 32; look++) {
                HostBlock *other = &hblocks[it - 1];
                if (other->rip == rip) {
                    if (other->dead)
                        stats.again_dead++;
                    else
                        stats.again_live++;
                    if (i386_user)
                        stats.i386_again++;
                    found = true;
                    break;
                }
                it = other->frame[0] == res.frames[0] ? other->next_on_frame[0] : other->next_on_frame[1];
            }
        }
    }

    // Registers the block.
    u32 idx = BLOCK_BASE(cur_part) + hblock_count[cur_part]++;
    HostBlock *hb = &hblocks[idx];
    memset(hb, 0, sizeof *hb);
    hb->rip = rip;
    hb->view = (u32)key; // one reading: the tables can change under this, and which part of the cache it's in goes by this
    hb->entry_word = (u32)(start - cc_base);
    hblock_entry_words[idx] = hb->entry_word;
    last_tr_block = hb;
    hb->frame[0] = res.frames[0];
    hb->frame[1] = res.frames[1];
    hb->page1 = page1_va;
    hb->cpl = (u8)cpl;
    hb->compat = tr_compat;
    hb->avx = tr_has_avx;
    hb->first_word = *start;
    hb->on_frame = hb->on_page = hb->on_view = true;
    if (!single && !no_reuse_block)
        remember_reads(hb, rip);
    link_block(idx);
    BlockEntry *be = &block_table[cur_part ? BLOCK_TABLE_PART2 + (idx - BLOCK_BASE(1)) : idx];
    be->rip = rip;
    be->key = hb->view;
    be->arm_off = (u32)(start - cc_base);
    be->arm_words = (u32)(tr_cc - start);
    be->map_off = map0;
    be->map_count = pc_map_used[cur_part] - map0;
    be->pad = deopt_cnt ? ((deopt0 << 8) | (deopt_cnt & 0xFFu)) : 0u;
    if (!single) {
        map_insert((int)hb->view, rip, idx + 1);
        hb->registered = true;
    }
    __sync_synchronize();
    __atomic_store_n(&ctx_ptr->block_count, hblock_count[0], __ATOMIC_RELEASE);
    __atomic_store_n(&ctx_ptr->block_count_private, hblock_count[1], __ATOMIC_RELEASE);
    cc_cursor[cur_part] = tr_cc;
    sys_icache_invalidate(start, (u8 *)tr_cc - (u8 *)start);
    code_published();
    stats.blocks++;
    stats.words += tr_cc - start;
    stats.exit_words += (u64)(tr_cc - tail);
    res.arm = tr_cc_va(start);
    res.key = key;
    res.page1 = (res.frames[1] != ~0ULL) ? page1_va : 0;
    if (tr_timing)
        stats.translate_ns += mach_absolute_time() - t0;
    return res;
}

// Privileged and rare instructions run in the monitor. Views are per CPL, so CPL-3 code simply takes #GP where it must.
static void emit_monitor_op(const Insn *in) {
    if ((in->op == OP_SWAPGS && tr_compat) || (in->op == OP_MOV_DR && (in->reg >= 8 || in->lock))) {
        svc(SVC_UD);
        return;
    }
    bool cpl0_only = false;
    switch (in->op) {
        case OP_HLT:
        case OP_RDMSR:
        case OP_WRMSR:
        case OP_MOV_CR:
        case OP_MOV_DR:
        case OP_INVLPG:
        case OP_INVPCID:
        case OP_WBINVD:
        case OP_CLTS:
        case OP_SYSRET:
        case OP_SYSEXIT:
        case OP_SWAPGS:
            cpl0_only = true;
            break;
        case OP_LGDT:
            cpl0_only = in->sub <= 1; // sgdt and sidt are not privileged without UMIP, which isn't offered: libsystem reads the CPU number with sidt
            break;
        case OP_LTR:
            cpl0_only = in->sub == 0 || in->sub == 2;
            break;
        default:
            break;
    }
    if (cpl0_only && tr_cpl != 0) {
        svc(SVC_GP0);
        return;
    }
    switch (in->op) {
        case OP_SYSCALL:
            svc(tr_compat ? SVC_UD : SVC_SYSCALL); // as Intel's parts, and TCG with Intel's vendor: no CSTAR path. In hybrid mode TCG decides anyway
            break;
        case OP_SYSENTER:
            svc(SVC_SYSENTER);
            break;
        case OP_SYSEXIT:
            movimm(S0, in->sz == 8);
            svc(SVC_SYSEXIT);
            break;
        case OP_FAR:
            if (in->has_imm) {
                movimm(S0, (u64)in->imm);
                movimm(S1, (u64)in->disp);
            } else if (in->sub) { // both words before anything changes
                Addr a = {.base = addr_reg(in)};
                ldst(1, in->sz, S0, a);
                a.imm = in->sz;
                ldst(1, 2, S1, a);
            }
            movimm(S2, (u64)in->sub | (u64)in->sz << 8 | (u64)(in->has_imm ? 0 : in->imm) << 16);
            svc(SVC_FAR);
            break;
        case OP_SYSRET:
            mov_reg(1, S0, XZR);
            movimm(S0, in->sz == 8);
            svc(SVC_SYSRET);
            break;
        case OP_IRET:
            movimm(S0, in->sz);
            svc(SVC_IRET);
            break;
        case OP_INT:
            movimm(S1, (u64)in->imm);
            svc(SVC_INT);
            break;
        case OP_INT3:
            svc(SVC_INT3);
            break;
        case OP_HLT:
            svc(SVC_HLT);
            break;
        case OP_CPUID:
            svc(SVC_CPUID);
            break;
        case OP_RDTSC:
        case OP_RDTSCP: {
            // tsc_now(), in place. CNTKCTL lets EL0 read the virtual counter, and nothing else runs ARM at EL0.
            Addr a = {.base = CTX};
            E(0xD53BE040u | S0); // mrs x, cntvct_el0
            a.imm = __builtin_offsetof(EngineCtx, tsc_counter_offset);
            ldst(1, 8, S1, a);
            add_reg(1, 0, 0, S0, S0, S1, 0);
            movimm(S1, 125);
            mul(1, S0, S0, S1);
            movimm(S1, 3);
            udiv(1, S0, S0, S1);
            a.imm = __builtin_offsetof(EngineCtx, tsc_ns_offset);
            ldst(1, 8, S1, a);
            add_reg(1, 0, 0, S0, S0, S1, 0);
            a.imm = __builtin_offsetof(EngineCtx, tsc_num);
            ldst(1, 8, S1, a);
            mul(1, S1, S0, S1);
            a.imm = __builtin_offsetof(EngineCtx, tsc_den);
            ldst(1, 8, S2, a);
            udiv(1, S1, S1, S2);
            add_reg(1, 0, 0, S0, S0, S1, 0);
            a.imm = __builtin_offsetof(EngineCtx, tsc_offset);
            ldst(1, 8, S1, a);
            add_reg(1, 0, 0, S0, S0, S1, 0);
            mov_reg(0, 0, S0);
            lsr_imm(1, 2, S0, 32);
            if (in->op == OP_RDTSCP) {
                a.imm = __builtin_offsetof(EngineCtx, tsc_aux);
                ldst(1, 4, 1, a); // low 32 bits of IA32_TSC_AUX into ECX (zero-extending RCX)
            }
            break;
        }
        case OP_RDMSR:
            svc(SVC_RDMSR);
            break;
        case OP_WRMSR: {
            // Fast EL0 path (at CPL 0) for FS_BASE/GS_BASE/KERNEL_GS_BASE (0xC0000100..0xC0000102).
            // Preserves all x86 flags and is atomic with respect to interrupts.
            movimm(S1, 0xC0000100ULL);
            add_reg(0, 1, 0, S1, 1, S1, 0);
            lsr_imm(0, S2, S1, 2);
            u32 *not_fsgs1 = tr_cc;
            cbz(1, 0, S2, 0);
            add_imm(0, 1, 0, S2, S1, 3);
            u32 *not_fsgs2 = tr_cc;
            cbz(0, 0, S2, 0);
            mov_reg(0, S0, 0);
            bfi(1, S0, 2, 32, 32);
            u32 *not_fs = tr_cc;
            cbz(1, 0, S1, 0);
            mov_reg(1, R_FS, S0);
            u32 *done_fs = tr_cc;
            b_rel(0);
            *not_fs |= ((u32)(tr_cc - not_fs) & 0x7ffff) << 5;
            u32 *is_kgs = tr_cc;
            E(0x37000000u | (1u << 19) | S1); // tbnz wS1, #1
            mov_reg(1, R_GS, S0);
            u32 *done_gs = tr_cc;
            b_rel(0);
            *is_kgs |= ((u32)(tr_cc - is_kgs) & 0x3fff) << 5;
            Addr ak = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, kernel_gs_base)};
            ldst(0, 8, S0, ak);
            u32 *done_kgs = tr_cc;
            b_rel(0);
            *not_fsgs1 |= ((u32)(tr_cc - not_fsgs1) & 0x7ffff) << 5;
            *not_fsgs2 |= ((u32)(tr_cc - not_fsgs2) & 0x7ffff) << 5;
            svc(SVC_WRMSR);
            *done_fs |= (u32)(tr_cc - done_fs) & 0x3ffffff;
            *done_gs |= (u32)(tr_cc - done_gs) & 0x3ffffff;
            *done_kgs |= (u32)(tr_cc - done_kgs) & 0x3ffffff;
            break;
        }
        case OP_CLI: {
            if (tr_cpl != 0) { // IOPL is the monitor's to check
                svc(SVC_CLI);
                break;
            }
            Addr a = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, rflags_sys)};
            ldst(1, 8, S0, a);
            movimm(S1, 0x200);
            logic_sh(1, 0, 1, S0, S0, S1, 0, 0); // bic
            ldst(0, 8, S0, a);
            break;
        }
        case OP_STI: {
            if (tr_cpl != 0 || !tr_hybrid) { // the in-VM APIC's vectors are the monitor's to look at
                svc(SVC_STI);
                break;
            }
            // Opens IF and the one-instruction shadow, as the monitor does. With an interrupt already waiting it goes on through the monitor, whose
            // way out takes it; one that arrives later raises an IRQ here, which goes there too.
            Addr a = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, rflags_sys)};
            ldst(1, 8, S0, a);
            u32 *already = tr_cc;
            E(0x37000000u | 9u << 19 | S0); // tbnz x, #9
            movimm(S1, 0x200);
            logic_sh(1, 1, 0, S0, S0, S1, 0, 0);
            ldst(0, 8, S0, a);
            movimm(S1, in->next);
            a.imm = __builtin_offsetof(EngineCtx, irq_shadow_rip);
            ldst(0, 8, S1, a);
            E(0xD5033BBFu); // dmb ish: order IF=1 before checking pending/host IRQ flags
            a.imm = __builtin_offsetof(EngineCtx, irq_pending);
            ldst(1, 4, S0, a);
            a.imm = __builtin_offsetof(EngineCtx, irq_line);
            ldst(1, 4, S1, a);
            logic_sh(0, 1, 0, S0, S0, S1, 0, 0);
            a.imm = __builtin_offsetof(EngineCtx, apic_irr_pending);
            ldst(1, 4, S1, a);
            logic_sh(0, 1, 0, S0, S0, S1, 0, 0);
            u32 *quiet = tr_cc;
            cbz(0, 0, S0, 0);
            svc(SVC_STI);
            *already |= ((u32)(tr_cc - already) & 0x3fff) << 5;
            *quiet |= ((u32)(tr_cc - quiet) & 0x7ffff) << 5;
            break;
        }
        case OP_MOV_CR: {
            int cr = in->reg;
            if (cr != 0 && cr != 2 && cr != 3 && cr != 4 && cr != 8) {
                svc(SVC_UD);
                break;
            }
            if (in->to_reg && cr != 8) { // the context holds them, and only the monitor changes them
                Addr a = {.base = CTX};
                a.imm = cr == 0   ? __builtin_offsetof(EngineCtx, cr0)
                        : cr == 2 ? __builtin_offsetof(EngineCtx, cr2)
                        : cr == 3 ? __builtin_offsetof(EngineCtx, cr3)
                                  : __builtin_offsetof(EngineCtx, cr4);
                ldst(1, tr_compat ? 4 : 8, in->rm, a);
                break;
            }
            if (in->to_reg && cr == 8 && tr_cpl == 0 && !tr_compat) {
                u32 *slow = NULL;
                if (tr_hybrid) {
                    Addr ae = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, apic_enabled)};
                    ldst(1, 4, S0, ae);
                    slow = tr_cc;
                    cbz(0, 0, S0, 0);
                }
                Addr at = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, apic_tpr)};
                ldst(1, 4, S0, at);
                lsr_imm(0, in->rm, S0, 4); // 32-bit lsr zero-extends to 64-bit in->rm
                u32 *done = tr_cc;
                b_rel(0);
                if (slow)
                    *slow |= ((u32)(tr_cc - slow) & 0x7ffff) << 5;
                movimm(S0, 8);
                svc(SVC_MOV_CR_READ);
                mov_reg(1, in->rm, S0);
                *done |= (u32)(tr_cc - done) & 0x3ffffff;
                break;
            }
            movimm(S0, (u64)cr);
            if (in->to_reg) {
                svc(SVC_MOV_CR_READ);
                mov_reg(!tr_compat, in->rm, S0);
            } else {
                mov_reg(!tr_compat, S1, in->rm);
                svc(SVC_MOV_CR_WRITE);
            }
            break;
        }
        case OP_MOV_DR: {
            movimm(S0, (u64)in->reg);
            if (in->to_reg) {
                svc(SVC_MOV_DR_READ);
                mov_reg(!tr_compat, in->rm, S0);
            } else {
                mov_reg(!tr_compat, S1, in->rm);
                svc(SVC_MOV_DR_WRITE);
            }
            break;
        }
        case OP_INVLPG:
            break; // shadows stay coherent via write protection; INVLPG never faults at CPL 0
        case OP_INVPCID:
            svc(SVC_INVPCID);
            break;
        case OP_WBINVD:
            svc(SVC_WBINVD);
            break;
        case OP_CLTS:
            if (!ctx_ptr->clts_on_host) {
                Addr a = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, cr0)};
                ldst(1, 8, S0, a);
                tbz(0, S0, 3, 2); // if CR0.TS is already clear, skip SVC_CLTS
            }
            svc(SVC_CLTS);
            break;
        case OP_LGDT: {
            // Limit word, then base. The load comes before anything changes.
            int r = addr_reg(in);
            if (in->sub <= 1) {
                Addr a = {.base = r};
                ldst(1, 2, S1, a);
                a.imm = 2;
                ldst(1, tr_compat ? 4 : 8, S0, a);
                if (tr_compat && in->sz == 2)
                    ubfx(0, S0, S0, 0, 24);
                svc(in->sub == 0 ? SVC_LGDT : SVC_LIDT);
            } else {
                if (tr_cpl != 0) {
                    Addr cr4a = {.base = CTX, .imm = (i64)__builtin_offsetof(EngineCtx, cr4)};
                    ldst(1, 8, S0, cr4a);
                    tbz(0, S0, 11, 2);
                    svc(SVC_GP0);
                }
                mov_reg(1, S2, r);
                Addr from = {.base = CTX, .imm = in->sub == 2 ? __builtin_offsetof(EngineCtx, gdtr_base) : __builtin_offsetof(EngineCtx, idtr_base)};
                ldst(1, 8, S0, from);
                from.imm = in->sub == 2 ? __builtin_offsetof(EngineCtx, gdtr_limit) : __builtin_offsetof(EngineCtx, idtr_limit);
                ldst(1, 4, S1, from);
                Addr a = {.base = S2};
                ldst(0, 2, S1, a);
                a.imm = 2;
                ldst(0, tr_compat ? 4 : 8, S0, a);
            }
            break;
        }
        case OP_LTR: {
            int mode = in->sub; // 0 ltr, 1 str, 2 lldt, 3 sldt
            bool read = mode == 1 || mode == 3;
            int svcn = mode == 0 ? SVC_LTR : mode == 1 ? SVC_STR : mode == 2 ? SVC_LLDT : SVC_SLDT;
            if (read) {
                svc(svcn);
                if (in->rm_reg)
                    gpr_write(in->rm, in->sz, false, S0);
                else
                    ldst(0, 2, S0, addr_prepare(in, 2));
            } else {
                if (in->rm_reg)
                    mov_reg(1, S0, in->rm);
                else
                    ldst(1, 2, S0, addr_prepare(in, 2));
                svc(svcn);
            }
            break;
        }
        case OP_MOV_SEG: {
            if (in->to_reg) {
                Addr from = {.base = CTX, .imm = (i64)__builtin_offsetof(EngineCtx, seg_sel) + in->sub * 2};
                ldst(1, 2, S0, from);
                if (in->rm_reg)
                    gpr_write(in->rm, in->sz == 2 ? 2 : in->sz, false, S0);
                else
                    ldst(0, 2, S0, addr_prepare(in, 2));
            } else {
                if (in->pop_seg)
                    ldst(1, in->sz, S1, (Addr){.base = 4});
                else if (in->rm_reg)
                    mov_reg(1, S1, in->rm);
                else
                    ldst(1, 2, S1, addr_prepare(in, 2));
                bool can_fast = (in->sub == 0 || in->sub == 3 || in->sub == 4 || in->sub == 5) &&
                                (in->pop_seg ? (tr_cpl == 0) : (tr_cpl == 0 || !tr_compat || in->sub == 4 || in->sub == 5));
                if (can_fast) {
                    // Zero-WP EL0 MOV/POP SEG fast path: unchanged null reloads (64-bit, any CPL),
                    // unchanged valid GDT reloads (CPL 0), and CPL 0 changed FS reloads (0x30 <-> 0x3B).
                    ubfx(0, S2, S1, 0, 16);
                    Addr cur = {.base = CTX, .imm = (i64)__builtin_offsetof(EngineCtx, seg_sel) + in->sub * 2};
                    ldst(1, 2, S3, cur);
                    logic_reg(0, 2, 0, S3, S3, S2);
                    u32 *need_svc_diff = tr_cc;
                    cbz(1, 0, S3, 0); // cbnz w23 -> selector changed
                    u32 *fast_null = NULL;
                    if (!tr_compat || in->sub == 4 || in->sub == 5) {
                        lsr_imm(0, S3, S2, 2);
                        fast_null = tr_cc;
                        cbz(0, 0, S3, 0); // cbz w23 -> unchanged null reload (64-bit all, compat FS/GS)
                    }
                    u32 *need_svc_ti = NULL, *need_svc_mask = NULL, *need_svc_lim = NULL, *need_svc_desc = NULL,
                        *need_svc_cpl = NULL;
                    u32 *done1 = NULL;
                    if (tr_cpl == 0) {
                        need_svc_ti = tr_cc;
                        E(0x37000000u | 2u << 19 | S2); // tbnz w22, #2 -> LDT selector
                        Addr fm = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, seg_fast_mask)};
                        ldst(1, 4, S3, fm);
                        need_svc_mask = tr_cc;
                        E(0x36000000u | (u32)in->sub << 19 | S3); // tbz w23, #in->sub -> need_svc
                        lsr_imm(1, S0, S2, 3);
                        lsl_imm(1, S0, S0, 3);
                        add_imm(1, 0, 0, S3, S0, 7);
                        Addr gl = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, gdtr_limit)};
                        ldst(1, 4, S5, gl);
                        add_reg(1, 1, 0, S3, S5, S3, 0); // x23 = gdtr_limit - (idx + 7), no NZCV write
                        need_svc_lim = tr_cc;
                        tbz(1, S3, 63, 0); // tbnz x23, #63 -> idx + 7 > gdtr_limit
                        Addr gb = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, gdtr_base)};
                        ldst(1, 8, S3, gb);
                        add_reg(1, 0, 0, S3, S3, S0, 0);
                        Addr gd = {.base = S3};
                        ldst(1, 8, S0, gd); // live 64-bit GDT descriptor
                        Addr fd = {.base = CTX, .imm = (i64)__builtin_offsetof(EngineCtx, seg_fast_desc) + in->sub * 8};
                        ldst(1, 8, S5, fd); // expected descriptor (uses S4 scratch internally; S0/S1/S3 intact)
                        if (in->sub == 4) {
                            movimm(S3, 0x00FFFF000000FFFFULL);
                            logic_reg(1, 0, 0, S3, S0, S3);
                            logic_reg(1, 2, 0, S3, S3, S5);
                            need_svc_desc = tr_cc;
                            cbz(1, 1, S3, 0); // cbnz x23 -> attributes/limit changed
                            ubfx(1, R_FS, S0, 16, 24);
                            ubfx(1, S3, S0, 56, 8);
                            bfi(1, R_FS, S3, 24, 8);
                        } else {
                            logic_reg(1, 2, 0, S3, S0, S5);
                            need_svc_desc = tr_cc;
                            cbz(1, 1, S3, 0); // cbnz x23 -> descriptor changed
                            if (in->sub == 5)
                                mov_reg(1, R_GS, XZR);
                        }
                        if (in->pop_seg)
                            add_imm(!tr_compat, 0, 0, 4, 4, (u32)in->sz);
                        done1 = tr_cc;
                        b_rel(0);
                    } else if (fast_null) {
                        need_svc_cpl = tr_cc;
                        b_rel(0);
                    }
                    u32 *done2 = NULL;
                    if (fast_null) {
                        *fast_null |= ((u32)(tr_cc - fast_null) & 0x7ffff) << 5;
                        if (in->sub == 4 || in->sub == 5)
                            mov_reg(1, in->sub == 4 ? R_FS : R_GS, XZR);
                        if (in->pop_seg)
                            add_imm(!tr_compat, 0, 0, 4, 4, (u32)in->sz);
                        done2 = tr_cc;
                        b_rel(0);
                    }
                    u32 *fs_ch_entry = NULL;
                    u32 *fs_ch_null = NULL, *fs_ch_ti = NULL, *fs_ch_lim = NULL, *fs_ch_attr = NULL, *fs_ch_dpl = NULL;
                    u32 *done3 = NULL;
                    if (tr_cpl == 0 && in->sub == 4) {
                        *need_svc_diff |= ((u32)(tr_cc - need_svc_diff) & 0x7ffff) << 5;
                        need_svc_diff = NULL;
                        fs_ch_entry = tr_cc;
                        lsr_imm(0, S3, S2, 2);
                        fs_ch_null = tr_cc; cbz(0, 0, S3, 0); // null -> svc
                        fs_ch_ti = tr_cc; E(0x37000000u | 2u << 19 | S2); // tbnz w22, #2 -> LDT
                        lsr_imm(1, S0, S2, 3);
                        lsl_imm(1, S0, S0, 3);
                        add_imm(1, 0, 0, S3, S0, 7);
                        Addr gl = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, gdtr_limit)};
                        ldst(1, 4, S5, gl);
                        add_reg(1, 1, 0, S3, S5, S3, 0);
                        fs_ch_lim = tr_cc; tbz(1, S3, 63, 0);
                        Addr gb = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, gdtr_base)};
                        ldst(1, 8, S3, gb);
                        add_reg(1, 0, 0, S3, S3, S0, 0);
                        ldst(1, 8, S0, (Addr){.base = S3}); // d = S0
                        ubfx(1, S3, S0, 43, 5); // [P, DPL1, DPL0, S, CODE]
                        movimm(S4, 0x13);
                        logic_reg(0, 0, 0, S5, S3, S4);
                        movimm(S4, 0x12);
                        logic_reg(0, 2, 0, S5, S5, S4);
                        fs_ch_attr = tr_cc; cbz(1, 0, S5, 0); // require P=1, S=1, CODE=0
                        ubfx(0, S4, S3, 2, 2); // DPL
                        movimm(S5, 3);
                        logic_reg(0, 0, 0, S5, S2, S5); // RPL
                        add_reg(0, 1, 0, S5, S4, S5, 0); // DPL - RPL
                        fs_ch_dpl = tr_cc; tbz(1, S5, 31, 0); // require DPL >= RPL
                        ldst(0, 2, S2, cur); // seg_sel[4] = sel
                        Addr sb = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, seg_bad)};
                        ldst(1, 4, S5, sb);
                        movimm(S3, (1u << 4) | (1u << 12));
                        logic_reg(0, 0, 1, S5, S5, S3);
                        add_imm(0, 1, 0, S3, S4, 3);
                        u32 *is_dpl3 = tr_cc; cbz(0, 0, S3, 0);
                        movimm(S3, 1u << 4);
                        logic_reg(0, 1, 0, S5, S5, S3);
                        *is_dpl3 |= ((u32)(tr_cc - is_dpl3) & 0x7ffff) << 5;
                        ldst(0, 4, S5, sb);
                        Addr fm = {.base = CTX, .imm = __builtin_offsetof(EngineCtx, seg_fast_mask)};
                        ldst(1, 4, S5, fm);
                        movimm(S3, 1u << 4);
                        logic_reg(0, 0, 1, S5, S5, S3);
                        ldst(0, 4, S5, fm);
                        ubfx(1, R_FS, S0, 16, 24);
                        ubfx(1, S3, S0, 56, 8);
                        bfi(1, R_FS, S3, 24, 8);
                        if (in->pop_seg)
                            add_imm(!tr_compat, 0, 0, 4, 4, (u32)in->sz);
                        done3 = tr_cc;
                        b_rel(0);
                    }
                    if (need_svc_diff) *need_svc_diff |= ((u32)(tr_cc - need_svc_diff) & 0x7ffff) << 5;
                    if (need_svc_ti) *need_svc_ti |= ((u32)(tr_cc - need_svc_ti) & 0x3fff) << 5;
                    if (need_svc_mask) *need_svc_mask |= ((u32)((fs_ch_entry ? fs_ch_entry : tr_cc) - need_svc_mask) & 0x3fff) << 5;
                    if (need_svc_lim) *need_svc_lim |= ((u32)(tr_cc - need_svc_lim) & 0x3fff) << 5;
                    if (need_svc_desc) *need_svc_desc |= ((u32)((fs_ch_entry ? fs_ch_entry : tr_cc) - need_svc_desc) & 0x7ffff) << 5;
                    if (need_svc_cpl) *need_svc_cpl |= (u32)(tr_cc - need_svc_cpl) & 0x3ffffff;
                    if (fs_ch_null) *fs_ch_null |= ((u32)(tr_cc - fs_ch_null) & 0x7ffff) << 5;
                    if (fs_ch_ti) *fs_ch_ti |= ((u32)(tr_cc - fs_ch_ti) & 0x3fff) << 5;
                    if (fs_ch_lim) *fs_ch_lim |= ((u32)(tr_cc - fs_ch_lim) & 0x3fff) << 5;
                    if (fs_ch_attr) *fs_ch_attr |= ((u32)(tr_cc - fs_ch_attr) & 0x7ffff) << 5;
                    if (fs_ch_dpl) *fs_ch_dpl |= ((u32)(tr_cc - fs_ch_dpl) & 0x3fff) << 5;
                    movimm(S0, (u64)in->sub | (in->pop_seg ? (u64)in->sz << 8 : 0));
                    svc(SVC_MOV_SEG_WRITE);
                    if (done1) *done1 |= (u32)(tr_cc - done1) & 0x3ffffff;
                    if (done2) *done2 |= (u32)(tr_cc - done2) & 0x3ffffff;
                    if (done3) *done3 |= (u32)(tr_cc - done3) & 0x3ffffff;
                    break;
                }
                movimm(S0, (u64)in->sub | (in->pop_seg ? (u64)in->sz << 8 : 0));
                svc(SVC_MOV_SEG_WRITE);
            }
            break;
        }
        case OP_IN:
        case OP_OUT: {
            if (in->has_imm)
                movimm(S0, (u64)in->imm & 0xff);
            else
                ubfx(0, S0, 2, 0, 16);
            movimm(S1, in->sz);
            if (in->op == OP_IN) {
                svc(SVC_IN);
                gpr_write(0, in->sz, false, S0);
            } else {
                mov_reg(1, S2, 0);
                svc(SVC_OUT);
            }
            break;
        }
        case OP_LSL:
        case OP_LAR: {
            if (in->rm_reg)
                ubfx(0, S0, in->rm, 0, 16);
            else
                ldst(1, 2, S0, addr_prepare(in, 2));
            svc(in->op == OP_LSL ? SVC_LSL : SVC_LAR);
            u32 *skip = tr_cc;
            cbz(0, 0, S1, 0);
            gpr_write(in->reg, in->sz, false, S0);
            *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
            break;
        }
        case OP_SWAPGS:
            E(0xF9400000u | (u32)(__builtin_offsetof(EngineCtx, kernel_gs_base) / 8) << 10 | CTX << 5 | S0);
            E(0xF9000000u | (u32)(__builtin_offsetof(EngineCtx, kernel_gs_base) / 8) << 10 | CTX << 5 | R_GS);
            mov_reg(1, R_GS, S0);
            break;
        case OP_FXSAVE:
        case OP_FXRSTOR:
        case OP_XSAVE:
        case OP_XRSTOR: {
            bool is_xsave = (in->op == OP_XSAVE || in->op == OP_XRSTOR);
            bool is_save = (in->op == OP_FXSAVE || in->op == OP_XSAVE);
            // Probe both ends, so the monitor's access cannot fault for the guest's reasons. TS comes before any fault, hence the NEON word first.
            E(0x4F00E400u | V_MEM);
            int r = addr_reg(in);
            if (r != S0)
                mov_reg(1, S0, r);
            movimm(S2, in->sz == 8 && !tr_compat);
            ubfx(1, S1, S0, 0, is_xsave ? 6 : 4);
            cbz(0, 1, S1, 2);
            svc(SVC_GP0);
            int end_off = is_xsave ? 568 : 504;
            Addr a = {.base = S0};
            ldst(1, 8, XZR, a);
            a.imm = end_off;
            ldst(1, 8, XZR, a);
            if (is_save && is_xsave) {
                a.imm = 0;
                ldst(1, 8, S1, a);
                ldst(0, 8, S1, a);
                a.imm = end_off;
                ldst(1, 8, S1, a);
                ldst(0, 8, S1, a);
            } else if (is_save) {
                // fxsave writes its image from here, see emit_fx_inline, where the monitor's own write went to TCG for a frame holding page
                // tables. These two stores keep that: sttr, which nothing else emits, tells the monitor on such a frame whose probe it is.
                a.imm = 0;
                ldst(1, 8, S1, a);
                E(0xF8000800u | S0 << 5 | S1);
                a.imm = end_off;
                ldst(1, 8, S1, a);
                add_imm(1, 0, 0, AD, S0, (u32)end_off);
                E(0xF8000800u | AD << 5 | S1);
            }
            u32 *fast = is_xsave ? 0 : emit_fx_inline(is_save, in->sz == 8);
            svc(in->op == OP_FXSAVE ? SVC_FXSAVE : in->op == OP_FXRSTOR ? SVC_FXRSTOR : in->op == OP_XSAVE ? SVC_XSAVE : SVC_XRSTOR);
            if (fast)
                *fast |= (u32)(tr_cc - fast) & 0x3ffffff;
            break;
        }
        default:
            emit_stop(in->rip, "no monitor path for this instruction");
    }
}

void tr_init(const TrConfig *config) {
    cfg = *config;
    if (cfg.profile_invalidations && (mach_timebase_info(&invalidation_timebase) != KERN_SUCCESS || !invalidation_timebase.denom))
        cfg.profile_invalidations = false;
    stats.invalidation_profile_enabled = cfg.profile_invalidations;
    cc_base = (u32 *)(cfg.priv + OFF_CC);
    tr_cc = cc_base;
    cc_cursor[0] = cc_base;
    cc_cursor[1] = cc_base + CC_PART2_WORD;
    island_cursor[0] = cc_base + (OFF_STUBS - OFF_CC + STUBS_RESERVED_BYTES) / 4;
    island_cursor[1] = cc_base + (OFF_STUBS_0B - OFF_CC + STUBS_RESERVED_BYTES) / 4;
    island_cursor[2] = cc_base + (OFF_STUBS2 - OFF_CC + STUBS_RESERVED_BYTES) / 4;
    shared_hash_used = 0;
    block_table = (BlockEntry *)(cfg.priv + OFF_BLOCKS);
    pc_map = (PcMap *)(cfg.priv + OFF_PCMAP);
    flag_deopt = (FlagDeopt *)(cfg.priv + OFF_FLAG_DEOPT);
    ctx_ptr = (EngineCtx *)(cfg.priv + OFF_CTX);
    compile_inputs_init();
    tr_precise_flags = cfg.precise_flags;
    tr_has_tzcnt = cfg.has_tzcnt_lzcnt;
    tr_has_i8mm = false;
    {
        const char *no_i8mm = getenv("LC_HVDBT_NO_I8MM");
        if (!no_i8mm)
            no_i8mm = getenv("ENGINE_NO_I8MM");
        if (!no_i8mm || strcmp(no_i8mm, "1") != 0) {
            int i8mm = 0;
            size_t len = sizeof(i8mm);
            if (sysctlbyname("hw.optional.arm.FEAT_I8MM", &i8mm, &len, NULL, 0) == 0 && i8mm != 0)
                tr_has_i8mm = true;
        }
    }
    tr_has_cssc = false;
    {
        const char *no_cssc = getenv("LC_HVDBT_NO_CSSC");
        if (!no_cssc || strcmp(no_cssc, "1") != 0) {
            int cssc = 0;
            size_t len = sizeof(cssc);
            if (sysctlbyname("hw.optional.arm.FEAT_CSSC", &cssc, &len, NULL, 0) == 0 && cssc != 0)
                tr_has_cssc = true;
        }
    }
    tr_hybrid = cfg.hybrid;
    tr_x87_mode = cfg.x87_mode;
    tr_x87_stubs_mask = (tr_x87_mode >= X87_MODE_BALANCED) ? 0x7FFFFFu : 0u;
    const char *x87_stubs_env = getenv("ENGINE_X87_STUBS");
    if (x87_stubs_env && x87_stubs_env[0])
        tr_x87_stubs_mask = (x87_stubs_env[0] != '0') ? 0x7FFFFFu : 0u;
    const char *x87_mask_env = getenv("VAG_X87_STUBS_MASK");
    if (x87_mask_env && x87_mask_env[0])
        tr_x87_stubs_mask = (u32)strtoul(x87_mask_env, NULL, 0);
    tr_x87_turbo = (tr_x87_mode >= X87_MODE_BALANCED);
    const char *x87_turbo_env = getenv("VAG_X87_TURBO");
    if (x87_turbo_env && x87_turbo_env[0])
        tr_x87_turbo = x87_turbo_env[0] != '0';
    tr_no_x87_res = (getenv("VAG_X87_RES") && getenv("VAG_X87_RES")[0] == '0') ||
                    (getenv("LC_HVDBT_NO_X87_RES") && getenv("LC_HVDBT_NO_X87_RES")[0] == '1');
    ctx_ptr->x87_res_disabled = tr_no_x87_res ? 1u : 0u;
    const char *l1_env = getenv("VAG_L1_LOOKUP");
    tr_no_l1_lookup = !(l1_env && l1_env[0] == '1');
    tr_no_inline_hash = getenv("VAG_NO_INLINE_HASH") && getenv("VAG_NO_INLINE_HASH")[0] == '1';
    tr_no_fwd_dag = getenv("VAG_FWD_DAG") && getenv("VAG_FWD_DAG")[0] == '0';
    tr_no_flag_deopt = getenv("VAG_FLAG_DEOPT") && getenv("VAG_FLAG_DEOPT")[0] == '0';
    const char *no_afp = getenv("LC_HVDBT_NO_AFP");
    tr_no_afp = (no_afp && strcmp(no_afp, "1") == 0);
    const char *no_ymm_cache = getenv("LC_HVDBT_NO_YMM_CACHE");
    tr_opt_ymm_cache = !(no_ymm_cache && strcmp(no_ymm_cache, "1") == 0);
    const char *no_pm_shrn = getenv("LC_HVDBT_NO_PMOVMSKB_SHRN");
    tr_opt_pmovmskb_shrn = !(no_pm_shrn && strcmp(no_pm_shrn, "1") == 0);
    tr_no_bulk_rep = cfg.no_bulk_rep;
    tr_profile_shift_helpers = cfg.profile_shift_helpers;
    tr_inline_shr8 = cfg.inline_shr8;
    tr_page_rep = cfg.page_rep;
    tr_recip_tables = cfg.recip_tables;
    stats.inline_shr8_enabled = cfg.inline_shr8;
    stats.page_rep_enabled = cfg.page_rep;
    stats.retain_shared_dead_enabled = cfg.retain_shared_dead;
    stats.shared_dead_retained_hints = stats.shared_dead_cleared_hints = 0;
    cc_limit[0] = cfg.code_cache_bytes ? cfg.code_cache_bytes : CC0_SIZE;
    cc_limit[1] = cfg.code_cache_bytes ? cfg.code_cache_bytes : CC_SIZE;
    tr_stub_lookup = cfg.stub_lookup;
    tr_stub_ret_miss = cfg.stub_ret_miss;
    tr_stub_pushf = cfg.stub_pushf;
    tr_stub_sahf = cfg.stub_sahf;
    hblocks = calloc(BLOCKS_MAX + BLOCKS_MAX_1, sizeof(HostBlock));
    free(hblock_entry_words);
    hblock_entry_words = calloc(BLOCKS_MAX + BLOCKS_MAX_1, sizeof(u32));
    last_tr_block = NULL;
    free(shared_hash_views);
    shared_hash_views = NULL;
    stats.invalidation_membership_enabled = cfg.invalidation_membership;
    stats.invalidation_membership_reliable = 0;
    stats.invalidation_membership_bytes = 0;
    if (cfg.invalidation_membership) {
        shared_hash_views = calloc(BLOCKS_MAX, sizeof(*shared_hash_views));
        stats.invalidation_membership_reliable = shared_hash_views != NULL;
        stats.invalidation_membership_bytes = shared_hash_views ? BLOCKS_MAX * sizeof(*shared_hash_views) : 0;
        if (!shared_hash_views)
            stats.invalidation_membership_tracking_failures++;
    }
    block_map = calloc(MAP_SIZE, sizeof(MapEntry));
    frame_head[0] = calloc(cfg.ram_size >> 12, sizeof(u32));
    frame_head[1] = calloc(cfg.ram_size >> 12, sizeof(u32));
    free(frame_first_cr3);
    frame_first_cr3_count = cfg.ram_size >> 12;
    frame_first_cr3 = cfg.share_user_pfn && frame_first_cr3_count ? calloc(frame_first_cr3_count, sizeof(u32)) : NULL;
    dead_slots = calloc(DEAD_SLOTS, sizeof(u32));
    read_copies = mmap(NULL, READ_COPY_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    page_head[0] = calloc(PAGE_HEADS, sizeof(u32));
    page_head[1] = calloc(PAGE_HEADS, sizeof(u32));
}

static inline u32 crc32c64(u64 v);
static bool shared_hash_insert(u32 key, u64 rip, u64 arm) {
    if (!cfg.priv || !(key & KEY_DOMAIN) || !arm)
        return false;
    SharedHashEntry *t = (SharedHashEntry *)(cfg.priv + OFF_SHARED_HASH);
    u32 h = crc32c64(rip ^ ((u64)key << 40)) & (u32)(SHARED_HASH_ENTRIES - 1);
    u32 tomb = ~0u;
    for (u32 n = 0; n < SHARED_HASH_ENTRIES; n++, h = (h + 1) & (u32)(SHARED_HASH_ENTRIES - 1)) {
        u64 erip = t[h].rip;
        if (erip == rip && t[h].key == key) {
            if (t[h].arm != arm) {
                u64 s = t[h].seq;
                __atomic_store_n(&t[h].seq, s + 1ULL, __ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                __atomic_store_n(&t[h].arm, arm, __ATOMIC_RELAXED);
                __atomic_store_n(&t[h].seq, s + 2ULL, __ATOMIC_RELEASE);
            }
            return true;
        }
        if (erip == 1 && tomb == ~0u)
            tomb = h;
        if (erip == 0) {
            if (tomb != ~0u) {
                h = tomb;
            } else {
                // Never rebuild in-place while EL0 readers probe concurrently: cap load factor at 75%
                // until the next parked code-cache reset clears OFF_SHARED_HASH cleanly.
                if (shared_hash_used >= (SHARED_HASH_ENTRIES * 3) / 4)
                    return false;
                shared_hash_used++;
            }
            u64 s = t[h].seq;
            __atomic_store_n(&t[h].seq, s + 1ULL, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            __atomic_store_n(&t[h].arm, arm, __ATOMIC_RELAXED);
            __atomic_store_n(&t[h].key, key, __ATOMIC_RELAXED);
            __atomic_store_n(&t[h].rip, rip, __ATOMIC_RELEASE);
            __atomic_store_n(&t[h].seq, s + 2ULL, __ATOMIC_RELEASE);
            return true;
        }
    }
    return false;
}

TrResult tr_translate(int view, uint64_t cr3, int cpl, bool compat, bool has_avx, uint64_t rip, bool single) {
    fetch_cache_reset();
    tr_compat = compat; // the asking vCPU's: ctx_ptr is the first vCPU's, whatever it is running
    tr_has_avx = has_avx;
    tr_x87_resident = compat && (tr_x87_mode >= X87_MODE_BALANCED) && !tr_no_x87_res;
    tr_fpcr_merges_scalar = !tr_no_afp && ctx_ptr->fpcr_merges_scalar != 0;
    if (view > view_high)
        view_high = view;
    int key = block_key(view, cr3, cpl, rip, single);
    if (!single) {
        u32 hit = map_find(key, rip);
        int hit_key = key;
        // A PFN-shared candidate whose first instruction straddled a 4 KiB boundary was demoted to `view`.
        if (!hit && IS_KEY_PFN_USER(key) && (rip & 0xfffULL) > 4096 - 15) {
            hit = map_find(view, rip);
            if (hit)
                hit_key = view;
        }
        if (hit && hblocks[hit - 1].avx == tr_has_avx) {
            if ((hit_key & KEY_DOMAIN) && cpl == 3)
                stats.shared_found++;
            TrResult r = {0};
            last_tr_block = &hblocks[hit - 1];
            r.arm = tr_cc_va(cc_base + hblocks[hit - 1].entry_word);
            r.frames[0] = hblocks[hit - 1].frame[0];
            r.frames[1] = hblocks[hit - 1].frame[1];
            r.page1 = hblocks[hit - 1].frame[1] != ~0ULL ? hblocks[hit - 1].page1 : 0;
            r.key = hit_key;
            if ((hit_key & KEY_DOMAIN) && !last_tr_block->in_shared_hash) {
                if (shared_hash_insert((u32)hit_key, rip, r.arm))
                    last_tr_block->in_shared_hash = true;
            }
            return r;
        }
    }
    TrResult r = do_translate(key, view, cr3, cpl, rip, single);
    if ((r.key & KEY_DOMAIN) && cpl == 3 && !r.unprotected)
        stats.shared_blocks++;
    if (!single && (r.key & KEY_DOMAIN) && !r.unprotected && !r.fetch_fault_va && r.arm) {
        if (shared_hash_insert((u32)r.key, rip, r.arm) && last_tr_block &&
            last_tr_block->rip == rip && (int)last_tr_block->view == r.key)
            last_tr_block->in_shared_hash = true;
    }
    return r;
}

// The block holding a code cache word. Blocks only grow upward, so the table is sorted.
static HostBlock *block_at(u32 word) {
    if (last_tr_block && last_tr_block->entry_word == word)
        return last_tr_block;
    int part = word >= CC_PART2_WORD;
    u32 first = BLOCK_BASE(part), lo = first, hi = first + hblock_count[part];
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (hblock_entry_words[mid] <= word)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo != first ? &hblocks[lo - 1] : 0;
}

// A cross-key transfer cannot bind permanently to one view's ARM target. Give
// calls AND jumps an ordinary view lookup instead of trapping on every visit.
// The lookup preserves NZCV; keep LR too, whether the original site was BL or
// a jump stub. Nothing else enters this tail: interrupted tails are stepped
// through in the same way as the existing call and lookup stubs.
void tr_lookup_tail(uint64_t site, uint64_t target) {
    u32 *s = cc_host(site), was = *s;
    bool call = (was & 0xFC000000u) == 0x94000000u;
    bool jump = was == (0xD4000001u | SVC_DIRECT << 5) || was == (0xD4000001u | SVC_JCC << 5) || was == (0xD4000001u | SVC_DEAD << 5);
    if (!call && !jump)
        return;
    cur_part = (u32)(s - cc_base) >= CC_PART2_WORD; // in reach of its site
    cc_skip_stubs(cur_part);
    tr_cc = cc_cursor[cur_part];
    u32 *tail = tr_cc;
    i64 dt = tail - s;
    if (dt < -(1 << 25) || dt >= (1 << 25)) {
        // Tail cursor crossed out of +-128 MB reach of site: emit the 5-word lookup tail in the site's bank midpoint island region.
        int bank = cc_bank(s);
        u32 *isl_end = cc_base + (bank_stubs_off(bank) + STUBS_BYTES - OFF_CC) / 4;
        if (island_cursor[bank] + 10 > isl_end)
            return;
        tr_cc = island_cursor[bank];
        tail = tr_cc;
        movimm(S0, target);
        mov_reg(1, S4, LR);
        bl_rel((int)((i64)(STUB(tr_stub_lookup) - tr_cc_va(tr_cc)) / 4));
        mov_reg(1, LR, S4);
        br(S2);
        island_cursor[bank] = tr_cc;
    } else {
        movimm(S0, target);
        mov_reg(1, S4, LR);
        bl_rel((int)((i64)(STUB(tr_stub_lookup) - tr_cc_va(tr_cc)) / 4));
        mov_reg(1, LR, S4);
        br(S2);
        cc_cursor[cur_part] = tr_cc;
    }
    sys_icache_invalidate(tail, (u8 *)tr_cc - (u8 *)tail);
    code_published();
    i64 d = tail - s;
    if (__atomic_compare_exchange_n(s, &was, (call ? 0x94000000u : 0x14000000u) | ((u32)d & 0x3ffffff), false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        sys_icache_invalidate(s, 4);
        if (call)
            stats.call_tails++;
        else
            stats.jump_tails++;
    }
}

void tr_link(uint64_t site, int kind, uint64_t arm, int key, uint64_t target) {
    u32 *s = cc_host(site);
    // A link is forever, so it may only join blocks of one domain: a chain from shared code into one view's code would be wrong in the next.
    // PFN-shared user blocks only share guaranteed mappings within a single 4 KiB page; cross-page transfers use tr_lookup_tail.
    HostBlock *from = block_at((u32)(s - cc_base));
    HostBlock *to = block_at((u32)(cc_host(arm) - cc_base));
    u32 was = *s;
    bool valid_site = (kind == SVC_CALL)
                          ? ((was & 0xFC000000u) == 0x94000000u)
                          : ((was & 0xFFE0001Fu) == 0xD4000001u);
    if (site == arm || !valid_site || !to || cc_base + to->entry_word != cc_host(arm) || to->rip != target)
        return; // revived/mismatched entry or invalid call/jump site: run on as it is
    bool same_domain = from && (int)from->view == key &&
        (!IS_KEY_PFN_USER(key) || (from->rip & ~0xfffULL) == (to->rip & ~0xfffULL));
    if (from && !same_domain && (kind == SVC_CALL || kind == SVC_DIRECT || kind == SVC_JCC)) {
        tr_lookup_tail(site, to->rip);
        return;
    }
    if (!same_domain)
        return;
    i64 d = ((i64)arm - (i64)site) >> 2;
    if (d < -(1 << 25) || d >= (1 << 25)) {
        // Cross-half/cross-bank link inside one code cache part: reuse or allocate a 3-word adrp+add+br island in the site's bank stubs region.
        int part = (u32)(s - cc_base) >= CC_PART2_WORD;
        int arm_part = (u32)(cc_host(arm) - cc_base) >= CC_PART2_WORD;
        if (part != arm_part)
            return;
        u32 *isl = get_or_alloc_island(cc_bank(s), to, arm);
        if (!isl)
            return;
        i64 di = ((i64)tr_cc_va(isl) - (i64)site) >> 2;
        if (di >= -(1 << 25) && di < (1 << 25)) {
            if (__atomic_compare_exchange_n(s, &was, (kind == SVC_CALL ? 0x94000000u : 0x14000000u) | ((u32)di & 0x3ffffff), false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                sys_icache_invalidate(s, 4);
        }
        return;
    }
    if (!__atomic_compare_exchange_n(s, &was, (kind == SVC_CALL ? 0x94000000u : 0x14000000u) | ((u32)d & 0x3ffffff), false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return;
    if (kind == SVC_JCC) { // the stub's fourth word locates the conditional branch: go straight to the block if it reaches
        u32 back = s[3];
        u32 *cond = s - back;
        i64 off = ((i64)arm - (i64)tr_cc_va(cond)) >> 2;
        if (off >= -(1 << 18) && off < (1 << 18)) {
            *cond = (*cond & ~(0x7ffffu << 5)) | ((u32)off & 0x7ffff) << 5;
            size_t span = (size_t)((u8 *)(s + 1) - (u8 *)cond);
            if (span <= 256) {
                sys_icache_invalidate(cond, span);
                return;
            }
            sys_icache_invalidate(cond, 4);
        }
    }
    sys_icache_invalidate(s, 4);
}

static u64 *hash_table(int view) { return (u64 *)(cfg.priv + OFF_HASH + (u64)view * HASH_BYTES); }

static inline u32 crc32c64(u64 v) {
    u32 c = 0;
    __asm__("crc32cx %w0, %w0, %x1" : "+r"(c) : "r"(v));
    return c;
}

static inline u32 view_hash_slot(u64 rip) {
    return (u32)(rip ^ (rip >> 16)) & (HASH_ENTRIES - 1);
}

// A lookup ends at an empty slot, in the stub and in the monitor, so a table must always have some. It is only a cache of the block map: when it fills, start again.
static u32 hash_slots_used[MAX_VIEWS];
static bool hash_has_part1[MAX_VIEWS];

// Keys only: another vCPU may be reading a slot. Release-zeroing every key followed by a seq_cst fence
// ensures concurrent readers' post-load key re-check observes 0 before any subsequent arm overwrite.
static void hash_empty(int view) {
    u64 *t = hash_table(view);
    for (u32 i = 0; i < HASH_ENTRIES; i++)
        __atomic_store_n(&t[i * 2], 0ULL, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    hash_has_part1[view] = false;
}

// Called under the existing translator lock, before publishing any hash value/key. Unknown targets disable the
// optimization until a global hash flush: a missing membership bit must never silently leave an executable lookup.
static void membership_track(int view, u64 rip, u64 arm) {
    if (!stats.invalidation_membership_reliable)
        return;
    u64 base = PRIV_VA + OFF_CC;
    if (view < 0 || view >= MAX_VIEWS || arm < base || ((arm - base) & 3) != 0 || (arm - base) / 4 > UINT32_MAX)
        goto uncertain;
    u32 word = (u32)((arm - base) / 4);
    HostBlock *hb = block_at(word);
    if (!hb || hb->entry_word != word || hb->rip != rip || hb->dead || !hb->registered)
        goto uncertain;
    if (hb->view & KEY_DOMAIN) {
        u64 idx = (u64)(hb - hblocks);
        if (idx >= BLOCKS_MAX)
            goto uncertain;
        shared_hash_views[idx][view / 64] |= 1ULL << (view % 64);
        stats.invalidation_membership_inserts++;
    }
    return;
uncertain:
    stats.invalidation_membership_tracking_failures++;
    stats.invalidation_membership_reliable = 0;
}

static void membership_clear_all(void) {
    if (shared_hash_views) {
        u32 n = hblock_count[0] < BLOCKS_MAX ? hblock_count[0] : (u32)BLOCKS_MAX;
        if (n)
            memset(shared_hash_views, 0, (size_t)n * sizeof(*shared_hash_views));
        stats.invalidation_membership_reliable = 1; // Every hash is empty; future insertions can be tracked from scratch.
    }
}

static void l1_cache_invalidate_rip(u64 rip);
static void l1_cache_clear_all_vcpus(void);

void tr_hash_insert(int view, uint64_t rip, uint64_t arm) {
    if (cfg.invalidation_membership) {
        membership_track(view, rip, arm);
        __atomic_thread_fence(__ATOMIC_RELEASE); // Publish membership before an existing-key value as well as a new key.
    }
    u64 *t = hash_table(view);
    if (hash_slots_used[view] >= HASH_ENTRIES / 4 * 3) {
        hash_empty(view);
        l1_cache_clear_all_vcpus();
        hash_slots_used[view] = 0;
        stats.hash_refills++;
    }
    if (arm >= PRIV_VA + OFF_CC2)
        hash_has_part1[view] = true;
    u32 h = view_hash_slot(rip);
    u32 tombstone = ~0u;
    for (u32 n = 0; n < HASH_ENTRIES; n++, h = (h + 1) & (HASH_ENTRIES - 1)) {
        u64 key = t[h * 2];
        if (key == rip) {
            if (t[h * 2 + 1] != arm) {
                __atomic_store_n(&t[h * 2], 1ULL, __ATOMIC_RELEASE);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                l1_cache_invalidate_rip(rip);
                __atomic_store_n(&t[h * 2 + 1], arm, __ATOMIC_RELAXED);
                __atomic_store_n(&t[h * 2], rip, __ATOMIC_RELEASE);
            }
            return;
        }
        if (key == 1 && tombstone == ~0u)
            tombstone = h; // not yet: rip may be further on, and two entries for it would outlive a kill
        if (key == 0) {
            if (tombstone != ~0u) {
                h = tombstone;
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
            } else {
                hash_slots_used[view]++;
            }
            __atomic_store_n(&t[h * 2 + 1], arm, __ATOMIC_RELAXED);
            __atomic_store_n(&t[h * 2], rip, __ATOMIC_RELEASE);
            return;
        }
    }
}

static void l1_cache_invalidate_rip(u64 rip) {
    if (tr_no_l1_lookup || !cfg.priv || !rip)
        return;
    // Dekker pair with _stub_lookup_l1's stp -> dmb ish -> ldr [hash_slot]:
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    u32 vc = ctx_ptr->vcpu_count ? ctx_ptr->vcpu_count : 1;
    if (vc > MAX_VCPUS)
        vc = MAX_VCPUS;
    u64 slot = (rip ^ (rip >> 4)) & (L1_CACHE_ENTRIES - 1);
    u64 idx = slot * 2;
    for (u32 vi = 0; vi < vc; vi++) {
        u64 *l1 = (u64 *)(cfg.priv + OFF_L1_CACHE + (u64)vi * L1_CACHE_BYTES);
        if ((__atomic_load_n(&l1[idx + 1], __ATOMIC_RELAXED) & 0x0000FFFFFFFFFFFFULL) == rip)
            __atomic_store_n(&l1[idx + 1], 0ULL, __ATOMIC_RELEASE);
    }
}

static void l1_cache_clear_all_vcpus(void) {
    if (tr_no_l1_lookup || !cfg.priv)
        return;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    u32 vc = ctx_ptr->vcpu_count ? ctx_ptr->vcpu_count : 1;
    if (vc > MAX_VCPUS)
        vc = MAX_VCPUS;
    for (u32 vi = 0; vi < vc; vi++) {
        u64 *l1 = (u64 *)(cfg.priv + OFF_L1_CACHE + (u64)vi * L1_CACHE_BYTES);
        for (size_t i = 0; i < L1_CACHE_ENTRIES; i++)
            __atomic_store_n(&l1[i * 2 + 1], 0ULL, __ATOMIC_RELEASE);
    }
}

static void hash_remove(int view, u64 rip) {
    u64 *t = hash_table(view);
    u32 h = view_hash_slot(rip);
    for (u32 n = 0; n < HASH_ENTRIES; n++, h = (h + 1) & (HASH_ENTRIES - 1)) {
        u64 key = t[h * 2];
        if (key == 0)
            return;
        if (key == rip) {
            __atomic_store_n(&t[h * 2], 1ULL, __ATOMIC_RELEASE); // tombstone: nonzero and never a valid target of a lookup that matters
            l1_cache_invalidate_rip(rip);
            return;
        }
    }
}

// The disabled path continues to use hash_remove unchanged, with no per-probe profiling branch.
static void hash_remove_profiled(int view, u64 rip) {
    u64 *t = hash_table(view);
    u32 h = view_hash_slot(rip);
    u64 probes = 0, removed = 0;
    for (u32 n = 0; n < HASH_ENTRIES; n++, h = (h + 1) & (HASH_ENTRIES - 1)) {
        u64 key = t[h * 2];
        probes++;
        if (key == 0)
            break;
        if (key == rip) {
            __atomic_store_n(&t[h * 2], 1ULL, __ATOMIC_RELEASE);
            l1_cache_invalidate_rip(rip);
            removed = 1;
            break;
        }
    }
    stats.invalidation_hash_view_visits++;
    stats.invalidation_hash_probes += probes;
    stats.invalidation_hash_removals += removed;
}

// Conservative bits can outlive a hash entry or view. Never remove a different block that now has the same RIP.
static void hash_remove_entry(int view, u64 rip, u64 arm, bool sample) {
    u64 *t = hash_table(view);
    u32 h = view_hash_slot(rip);
    u64 probes = 0, removed = 0;
    for (u32 n = 0; n < HASH_ENTRIES; n++, h = (h + 1) & (HASH_ENTRIES - 1)) {
        u64 key = t[h * 2];
        probes++;
        if (!key)
            break;
        if (key == rip) {
            if (t[h * 2 + 1] == arm) {
                __atomic_store_n(&t[h * 2], 1ULL, __ATOMIC_RELEASE);
                l1_cache_invalidate_rip(rip);
                removed = 1;
            }
            break;
        }
    }
    stats.invalidation_membership_view_visits++;
    stats.invalidation_membership_stale_visits += !removed;
    stats.invalidation_membership_removals += removed;
    if (sample) {
        stats.invalidation_hash_view_visits++;
        stats.invalidation_hash_probes += probes;
        stats.invalidation_hash_removals += removed;
    }
}

static void invalidate_shared_hashes(u32 idx, bool sample) {
    HostBlock *hb = &hblocks[idx];
    hb->in_shared_hash = false;
    if (cfg.priv && (hb->view & KEY_DOMAIN)) {
        SharedHashEntry *st = (SharedHashEntry *)(cfg.priv + OFF_SHARED_HASH);
        u32 sh = crc32c64(hb->rip ^ ((u64)hb->view << 40)) & (u32)(SHARED_HASH_ENTRIES - 1);
        for (u32 n = 0; n < SHARED_HASH_ENTRIES; n++, sh = (sh + 1) & (u32)(SHARED_HASH_ENTRIES - 1)) {
            u64 erip = st[sh].rip;
            if (!erip)
                break;
            if (erip == hb->rip && st[sh].key == hb->view) {
                u64 s = st[sh].seq;
                __atomic_store_n(&st[sh].seq, s + 1ULL, __ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                __atomic_store_n(&st[sh].rip, 1ULL, __ATOMIC_RELEASE);
                __atomic_store_n(&st[sh].seq, s + 2ULL, __ATOMIC_RELEASE);
                break;
            }
        }
    }
    if (cfg.invalidation_membership && stats.invalidation_membership_reliable && idx < BLOCKS_MAX) {
        for (u32 group = 0; group < MAX_VIEWS / 64; group++) {
            u64 bits = shared_hash_views[idx][group];
            while (bits) {
                u32 bit = (u32)__builtin_ctzll(bits);
                bits &= bits - 1;
                hash_remove_entry((int)(group * 64 + bit), hb->rip, tr_cc_va(cc_base + hb->entry_word), sample);
            }
        }
    } else {
        if (cfg.invalidation_membership)
            stats.invalidation_membership_full_scans++;
        for (int view = 0; view <= view_high; view++) {
            if (sample)
                hash_remove_profiled(view, hb->rip);
            else
                hash_remove(view, hb->rip);
        }
    }
}

static void kill_block(u32 idx) {
    HostBlock *hb = &hblocks[idx];
    if (hb->dead)
        return;
    bool sample = cfg.profile_invalidations && (++stats.invalidation_profiled_kills & 255) == 0;
    if (sample) {
        stats.invalidation_sampled_kills++;
        stats.invalidation_sampled_shared += (hb->view & KEY_DOMAIN) != 0;
    }
    hb->dead = true;
    if (hb->registered) {
        if (sample) {
            stats.invalidation_sampled_registered++;
            u64 began = mach_absolute_time();
            map_remove((int)hb->view, hb->rip);
            stats.invalidation_map_unlink_ns += invalidation_ns(mach_absolute_time() - began);
            began = mach_absolute_time();
            if (hb->view & KEY_DOMAIN)
                invalidate_shared_hashes(idx, true);
            else
                hash_remove_profiled((int)hb->view, hb->rip);
            stats.invalidation_hash_fanout_ns += invalidation_ns(mach_absolute_time() - began);
        } else {
            map_remove((int)hb->view, hb->rip);
            if (hb->view & KEY_DOMAIN)
                invalidate_shared_hashes(idx, false);
            else
                hash_remove((int)hb->view, hb->rip);
        }
    }
    if (shared_hash_views && idx < BLOCKS_MAX)
        memset(shared_hash_views[idx], 0, sizeof(*shared_hash_views));
    // Keep eager removal of every lookup to this entry and entry poisoning: SVC_DEAD starts with view_lookup,
    // and dead-block reuse can revive an entry. Conservative membership never makes lookup entries lazy.
    u32 *entry = cc_base + hb->entry_word;
    *entry = WORD_DEAD;
    if (sample) {
        u64 began = mach_absolute_time();
        sys_icache_invalidate(entry, 4);
        stats.invalidation_icache_ns += invalidation_ns(mach_absolute_time() - began);
    } else
        sys_icache_invalidate(entry, 4);
    stats.invalidated++;
    if (hb->read_bytes)
        dead_slots[dead_slot(hb->view, hb->rip)] = idx + 1;
}

int tr_invalidate_frame(uint64_t gpa, uint32_t why) {
    fetch_cache_reset();
    int n = 0;
    stats.kill_calls[why]++;
    if (gpa >= cfg.ram_size)
        return 0;
    u32 fr = (u32)(gpa >> 12);
    if (frame_first_cr3 && fr < frame_first_cr3_count)
        frame_first_cr3[fr] = 0;
    u64 frame = gpa & ~0xfffULL;
    for (int part = 0; part < 2; part++) {
        u32 it = frame_head[part][fr];
        frame_head[part][fr] = 0;
        while (it) {
            HostBlock *hb = &hblocks[it - 1];
            u32 next = hb->frame[0] == frame ? hb->next_on_frame[0] : hb->next_on_frame[1];
            hb->on_frame = false;
            if (!hb->dead) {
                if (hb->rip >> 47)
                    stats.killed_kernel[why]++;
                kill_block(it - 1);
                n++;
            }
            it = next;
        }
    }
    stats.killed[why] += (u64)n;
    return n;
}

void tr_view_forget(int view) {
    fetch_cache_reset();
    if (hash_slots_used[view] != 0) {
        hash_empty(view);
        hash_slots_used[view] = 0;
        l1_cache_clear_all_vcpus();
    }
    stats.hash_forgets++;
}

int tr_invalidate_view_va(int view, uint64_t va, uint32_t why, bool unmoved, bool keeper) {
    fetch_cache_reset();
    int n = 0;
    u64 page = va & ~0xfffULL;
    u32 slot = page_slot(page);
    for (int part = 0; part < 2; part++) {
        u32 *link = &page_head[part][slot];
        while (*link) {
            HostBlock *hb = &hblocks[*link - 1];
            u32 *next = &hb->next_on_page[(hb->rip >> 12 & (PAGE_HEADS - 1)) == slot ? 0 : 1];
            if (hb->dead) { // dead blocks leave here, which keeps the chains as short as the live blocks on these pages
                hb->on_page = false;
                *link = *next;
                continue;
            }
            u64 first = hb->rip & ~0xfffULL;
            bool here = first == page || (hb->frame[1] != ~0ULL && hb->page1 == page);
            if (here && (IS_KEY_PFN_USER(hb->view) || ((hb->view & KEY_DOMAIN) && !keeper))) { // only this view's sight of it changed: the block stands for the others
                hash_remove(view, hb->rip);
                l1_cache_invalidate_rip(hb->rip);
            } else if (here && ((int)hb->view == view || (hb->view & KEY_DOMAIN))) {
                if (hb->rip >> 47)
                    stats.killed_kernel[why]++;
                kill_block(*link - 1);
                n++;
                hb->on_page = false;
                *link = *next;
                continue;
            }
            link = next;
        }
    }
    stats.kill_calls[why]++;
    stats.killed[why] += (u64)n;
    if (unmoved)
        stats.killed_unmoved[why] += (u64)n;
    return n;
}

int tr_invalidate_view_va_batch(const uint64_t *vas, const uint64_t *metas, uint32_t count) {
    int total = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t m = metas[i];
        int view = (int)(m & 0xffffu);
        uint32_t why = (uint32_t)((m >> 16) & 0xffu);
        bool unmoved = ((m >> 24) & 1u) != 0;
        bool keeper = ((m >> 25) & 1u) != 0;
        total += tr_invalidate_view_va(view, vas[i], why, unmoved, keeper);
    }
    return total;
}

void tr_view_drop(int view) {
    fetch_cache_reset();
    stats.kill_calls[KILL_VIEW_DROP]++;
    for (u32 it = view_head[view]; it; it = hblocks[it - 1].next_in_view) {
        hblocks[it - 1].on_view = false;
        if (!hblocks[it - 1].dead) {
            if (hblocks[it - 1].rip >> 47)
                stats.killed_kernel[KILL_VIEW_DROP]++;
            kill_block(it - 1);
            stats.killed[KILL_VIEW_DROP]++;
        }
    }
    view_head[view] = 0;
    if (hash_slots_used[view] != 0) {
        memset(hash_table(view), 0, HASH_BYTES);
        hash_slots_used[view] = 0;
        l1_cache_clear_all_vcpus();
    }
    hash_has_part1[view] = false;
}

void tr_flush_all(void) {
    if (ctx_ptr->vcpu_count > 1) { // other vCPUs are running in this cache: the host gets them out first, and calls tr_flush_parked
        fprintf(stderr, "engine stop: code cache reset with other vCPUs running\n");
        abort();
    }
    tr_flush_parked(false);
}

// After new code is written and its cache maintenance done, before any lookup or
// link can lead another vCPU there: see EngineCtx.code_gen. Under the translator lock.
static void code_published(void) {
    static u64 generation;
    u64 g = ++generation;
    u64 n = ctx_ptr->vcpu_count ? ctx_ptr->vcpu_count : 1;
    if (n > MAX_VCPUS)
        n = MAX_VCPUS;
    for (u64 i = 0; i < n; i++)
        __atomic_store_n(&((EngineCtx *)(cfg.priv + OFF_CTX + i * CTX_SLOT))->code_gen, g, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_SEQ_CST); // before a hash key or an existing key's new value
}

static void clear_code_span(u32 *from, u32 *to) {
    if (to <= from)
        return;
    memset(from, 0, (size_t)((u8 *)to - (u8 *)from));
    sys_icache_invalidate(from, (size_t)((u8 *)to - (u8 *)from));
}

static void clear_code_range(int part, u32 *from, u32 *to) {
    if (to <= from)
        return;
    if (!part) {
        u32 *s0_lo = cc_base + (OFF_STUBS - OFF_CC) / 4;
        u32 *s0_hi = s0_lo + STUBS_BYTES / 4;
        u32 *s1_lo = cc_base + (OFF_STUBS_0B - OFF_CC) / 4;
        u32 *s1_hi = s1_lo + STUBS_BYTES / 4;
        u32 *cur = from;
        if (cur < s0_lo && to > s0_lo) {
            clear_code_span(cur, s0_lo);
            cur = s0_hi;
        } else if (cur >= s0_lo && cur < s0_hi) {
            cur = s0_hi;
        }
        if (cur < s1_lo && to > s1_lo) {
            clear_code_span(cur, s1_lo);
            cur = s1_hi;
        } else if (cur >= s1_lo && cur < s1_hi) {
            cur = s1_hi;
        }
        if (cur < to)
            clear_code_span(cur, to);
        return;
    }
    u32 *s_lo = cc_base + (OFF_STUBS2 - OFF_CC) / 4;
    u32 *s_hi = s_lo + STUBS_BYTES / 4;
    u32 *cur = from;
    if (cur < s_lo && to > s_lo) {
        clear_code_span(cur, s_lo);
        cur = s_hi;
    } else if (cur >= s_lo && cur < s_hi) {
        cur = s_hi;
    }
    if (cur < to)
        clear_code_span(cur, to);
}

static void clear_islands(int part) {
    if (!part) {
        u32 *s0_lo = cc_base + (OFF_STUBS - OFF_CC) / 4;
        u32 *s1_lo = cc_base + (OFF_STUBS_0B - OFF_CC) / 4;
        u32 *isl0 = s0_lo + STUBS_RESERVED_BYTES / 4;
        clear_code_span(isl0, island_cursor[0]);
        island_cursor[0] = isl0;
        u32 *isl1 = s1_lo + STUBS_RESERVED_BYTES / 4;
        clear_code_span(isl1, island_cursor[1]);
        island_cursor[1] = isl1;
        return;
    }
    u32 *s_lo = cc_base + (OFF_STUBS2 - OFF_CC) / 4;
    u32 *isl_base = s_lo + STUBS_RESERVED_BYTES / 4;
    clear_code_span(isl_base, island_cursor[2]);
    island_cursor[2] = isl_base;
}

static void clear_code(int part, u32 *from, u32 *to) {
    clear_code_range(part, from, to);
    clear_islands(part);
}

void tr_flush_parked(bool everything) {
    fetch_cache_reset();
    everything = everything || part_full(0);
    ctx_ptr->tr_flushed = 1;
    memset(frame_head[1], 0, (cfg.ram_size >> 12) * sizeof(u32));
    memset(page_head[1], 0, PAGE_HEADS * sizeof(u32));
    if (everything) {
        memset(frame_head[0], 0, (cfg.ram_size >> 12) * sizeof(u32));
        memset(page_head[0], 0, PAGE_HEADS * sizeof(u32));
        memset(block_map, 0, MAP_SIZE * sizeof(MapEntry));
        map_live = map_dead = 0;
        memset(view_head, 0, sizeof view_head);
    } else {
        // Every live registered Part 1 block belongs to an active view's view_head list.
        // Walking view_head[0..view_high] skips dropped views and dead Part 1 blocks.
        for (int v = 0; v <= view_high; v++) {
            for (u32 it = view_head[v]; it; it = hblocks[it - 1].next_in_view) {
                HostBlock *hb = &hblocks[it - 1];
                if (!hb->dead && hb->registered)
                    map_remove((int)hb->view, hb->rip);
            }
            view_head[v] = 0;
        }
    }
    flush_dead_slots(everything);
    for (int v = 0; v <= view_high; v++) {
        if (hash_slots_used[v] && (everything || hash_has_part1[v])) {
            memset(hash_table(v), 0, HASH_BYTES);
            hash_slots_used[v] = 0;
            hash_has_part1[v] = false;
        }
    }
    if (cfg.priv)
        memset(cfg.priv + OFF_L1_CACHE, 0, L1_CACHE_TOTAL_BYTES);
    // On a full flush, Part 0 indices will be reused so membership bits must be cleared.
    // On a private-only flush, Part 0 stays intact and its indices are not reused; existing
    // membership bits remain a valid superset of any surviving Part 0 view-hash entries.
    if (everything)
        membership_clear_all();
    // Return the entire reused span to zeros (UDF #0) and invalidate icache
    // while all vCPUs are parked. A core may prefetch past the cursor before
    // the next translation lands there; on Apple M3/M4 (H15/H16, CTR_EL0.DIC=1),
    // a remote vCPU can enter a newly translated block via an OP_CALL return
    // direct link (`b P`) without passing through `_stub_lookup` or executing
    // ISB (see monitor-code-fault.h). Leaving prior-epoch ARM64 instructions in
    // place past a lazy guard lets that stale fetch execute silently instead of
    // trapping UDF #0 -> retry_unknown_code_fetch() -> ISB (proven by the
    // PCMark 7 .NET JIT 0xc0000005 minidump on Apple M4 Max).
    clear_code(1, cc_base + CC_PART2_WORD, cc_cursor[1]);
    cc_cursor[1] = cc_base + CC_PART2_WORD;
    if (everything) {
        clear_code(0, cc_base, cc_cursor[0]);
        if (cfg.priv) {
            memset(cfg.priv + OFF_SHARED_HASH, 0, SHARED_HASH_BYTES);
            shared_hash_used = 0;
        }
        cc_cursor[0] = cc_base;
    }
    hblock_count[1] = 0;
    last_tr_block = NULL;
    pc_map_used[1] = (OFF_PCMAP2 - OFF_PCMAP) / sizeof(PcMap);
    flag_deopt_used[1] = (OFF_FLAG_DEOPT2 - OFF_FLAG_DEOPT) / sizeof(FlagDeopt);
    read_copied[1] = READ_COPY_BYTES / 2;
    ctx_ptr->block_count_private = 0;
    if (everything) {
        stats.cache_resets++;
        if (frame_first_cr3)
            memset(frame_first_cr3, 0, frame_first_cr3_count * sizeof(u32));
        hblock_count[0] = 0;
        pc_map_used[0] = 0;
        flag_deopt_used[0] = 0;
        read_copied[0] = 1;
        ctx_ptr->block_count = 0;
        return;
    }
    stats.cache_private_resets++;
}

TrStats tr_stats(void) { return stats; }

