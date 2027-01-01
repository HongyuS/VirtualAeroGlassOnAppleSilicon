// EL1 monitor. Runs inside the VM beside translated x86 code, which stays at EL0 in both x86 rings: guest kernel code never
// holds EL1, so a wild kernel store cannot reach this monitor's tables. Fast x86 paths (syscall, faults, iret, CR3, page-table
// writes) finish here; only translation misses, devices and unknown MSRs reach the host through mon_hvc.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "engine_abi.h"
#include "compat_segments.h"
#include "monitor-code-fault.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;

register EngineCtx *c __asm__("x18");

void mon_hvc(void);
void mon_fp_save(void *);
void mon_fp_restore(void *);
void mon_fp_save_all(void *);
u64 mon_read_d28(void);
void mon_ymm_save(void *);
void mon_ymm_restore(void *);
void mon_x87_spill(void *);
void mon_x87_reload(const void *);
void mon_xmm8_15_save(void *);
void mon_xmm8_15_restore(const void *);
_Static_assert(YMM_PINNED == 8 && V_YMM_HI == 16, "update mon_ymm_save and mon_ymm_restore in Monitor/vectors.s");
void mon_enter_guest(void);
_Noreturn void mon_restart(void);

static inline void sysreg_isb(void) { __asm__ volatile("isb"); }
#define RSR(name) ({ u64 v_; __asm__ volatile("mrs %0, " #name : "=r"(v_)); v_; })
#define WSR(name, v) __asm__ volatile("msr " #name ", %0" : : "r"((u64)(v)))

void *memset(void *d, int v, unsigned long n) {
    u8 *p = d;
    u8 b = (u8)v;
    if (n >= 16 && !((u64)p & 7)) {
        u64 w = (u64)b * 0x0101010101010101ULL;
        u64 *p64 = (u64 *)p;
        while (n >= 32) {
            p64[0] = w;
            p64[1] = w;
            p64[2] = w;
            p64[3] = w;
            p64 += 4;
            n -= 32;
        }
        while (n >= 8) {
            *p64++ = w;
            n -= 8;
        }
        p = (u8 *)p64;
    }
    while (n--)
        *p++ = b;
    return d;
}
void *memcpy(void *d, const void *s, unsigned long n) {
    u8 *p = d;
    const u8 *q = s;
    if (n >= 16 && !(((u64)p | (u64)q) & 7)) {
        u64 *p64 = (u64 *)p;
        const u64 *q64 = (const u64 *)q;
        while (n >= 32) {
            u64 v0 = q64[0], v1 = q64[1], v2 = q64[2], v3 = q64[3];
            p64[0] = v0;
            p64[1] = v1;
            p64[2] = v2;
            p64[3] = v3;
            p64 += 4;
            q64 += 4;
            n -= 32;
        }
        while (n >= 8) {
            *p64++ = *q64++;
            n -= 8;
        }
        p = (u8 *)p64;
        q = (const u8 *)q64;
    }
    while (n--)
        *p++ = *q++;
    return d;
}
static inline void pool_zero_page(u64 *p) {
    u64 dczid = RSR(dczid_el0);
    if (!(dczid & 0x10ULL) && (dczid & 0xfULL) == 4ULL) {
        // 64-byte DC ZVA line (Apple Silicon): zeroes recycled shadow pages
        // without DRAM Read-For-Ownership traffic while holding mon_lock.
        u8 *b = (u8 *)p;
        for (u32 off = 0; off < 4096; off += 256) {
            __asm__ volatile(
                "dc zva, %0\n"
                "dc zva, %1\n"
                "dc zva, %2\n"
                "dc zva, %3\n"
                : : "r"(b + off), "r"(b + off + 64), "r"(b + off + 128), "r"(b + off + 192)
                : "memory");
        }
        return;
    }
    for (u32 i = 0; i < 512; i += 8) {
        p[i + 0] = 0;
        p[i + 1] = 0;
        p[i + 2] = 0;
        p[i + 3] = 0;
        p[i + 4] = 0;
        p[i + 5] = 0;
        p[i + 6] = 0;
        p[i + 7] = 0;
    }
}

#define POOL_SLAB_CAP 32u
#define POOL_SLAB_BATCH 16u
#define RMAP_SLAB_CAP 128u
#define RMAP_SLAB_BATCH 64u
#define MAX_CONC_MIRRORS MAX_VIEWS

// ---- One vCPU's own state ----
// x18 picks the vCPU. EngineCtx is reachable from EL0, so what the monitor keeps for itself sits at a fixed distance from it, in EL1 memory, with the stack at the
// slot's top. The defines keep the old names: this state was statics, and a static in this file is now shared by every vCPU, so it must either move here or be locked.
typedef struct {
    u64 rip, cr3, arm, pt_seq;
    u32 view, rgen, rs_epoch;
} JumpCacheEntry;

typedef struct {
    u32 leaf, subleaf, eax, ebx, ecx, edx;
    u64 stamp, xcr0;
    u8 cr4_osxsave;
} CpuidCacheEntry;

typedef struct {
    bool mon_resync, walk_any_tables, evicting, batch_tlbi, batch_tlbi_va, batch_tlbi_va_dirty, batch_inv, event_delivered, code_cache_reset;
    u32 zap_why, deliver_depth;
    u64 pt_step_slot, *pt_step_pte, pt_step_va;
    u64 note_wait_cr3, note_wait_status;
    u64 rs_saved[MAX_VIEWS]; // where this vCPU's return stack stood when it left each view. 0: not been there yet
    u32 lock_depth, rs_epoch;
    u64 smc_held; // frame + 1: this vCPU's one-off store to a code frame hasn't run yet, so nobody may protect that frame again
    u64 shadow_step_rip;
    bool shadow_stepping; // stepping an x86 instruction in the interrupt shadow, not just its first ARM word
    bool tracked_new; // a fill just started protecting a guest table, so what it read of that table may predate the protection
#define KPIN_N 4
#define UPIN_N 8
    u32 kpin[KPIN_N]; // pinned kernel views (idx + 1); only mutated under mon_lock so view_evict/view_pinned read race-free
    u32 upin[UPIN_N]; // pinned user views (idx + 1); lock-free hit scans avoid mon_lock on hot context switches
    u32 kpin_age[KPIN_N];
    u32 upin_age[UPIN_N];
    u32 pin_clock;
    u32 pending_drops[8]; // evicted views whose HC_VIEW_DROP runs after mon_unlock()
    u32 pending_drop_count;
    u32 xfl;
    u32 lock_site;
    u64 lock_from;
    u64 code_retry_pc;
    u32 code_retry_count;
    u32 rs_gen_seen[MAX_VIEWS];
    u64 lstar_rip, lstar_arm, lstar_cr3;
    u32 lstar_view, lstar_rgen, last_shared_view, last_shared_gen, last_kern_view, last_kern_gen;
    u64 sysenter_rip, sysenter_arm, sysenter_cr3;
    u32 sysenter_view, sysenter_rgen;
    u64 gdt_base_va, gdt_page_gpa, gdt_cr3;
    u32 gdt_pt_seq, last_x_view, last_x_pt_seq, last_x_evict_seq;
    u64 idt_base_va, idt_page_gpa, idt_cr3;
    u32 idt_pt_seq, tss_pt_seq;
    u64 tss_base_va, tss_page_gpa, tss_cr3;
    u64 pf_rip, pf_arm, pf_cr3;
    u32 pf_view, pf_rgen, irq_view, irq_rgen;
    u64 irq_rip, irq_arm, irq_cr3;
    u64 last_x_va, last_x_gpa;
    u64 hv_hc_va_cached;
    u64 hv_hc_gpa_cached;
    u32 hlt_poll_ticks;
    u64 hlt_sleep_ticks;
    u64 vp_runtime_last;
    struct HvFastStimer {
        u64 config;
        u64 count;
        u64 exp_ns;
        u64 deadline_cnt;
        u64 saved_exp_ns;
        u64 saved_cfg;
        u64 saved_cnt;
        u64 pending_exp_time;
        bool fast_owned;
        bool checked_host_cfg;
        bool msg_pending;
    } stimer[4];
    u64 hv_synic_simp;
    u64 hv_synic_sint[16];
    u32 hv_synic_sint_valid_mask;
    bool hv_synic_simp_valid;
    u32 hv_stimer_reset_gen;
    u32 kpin_hint, upin_hint;
    JumpCacheEntry jcache[16];
    u64 xsave_va_page, xsave_gpa_page, xsave_cr3, xsave_pt_seq;
    u32 xsave_uflag, xsave_writable;
    bool last_tr_single;
    bool hw_bp_ok, hw_bp_active;
    CpuidCacheEntry cpuid_cache[16];
    u64 cpuid_stamp, cpuid_cr4, cpuid_xcr0, cpuid_lma;
    u8 fx_area[832] __attribute__((aligned(16))); // fxsave/xsave save formats, one at a time
    // Directory entries this vCPU cleared in its own address space from a 32-bit kernel, kept for it as a TLB keeps them
    // until its next CR0, CR3 or CR4 write or INVLPG: see pt_retain_begin. pt_old is the slot's value before the store being applied.
    u64 pt_old, retain_cr3, retain_slot[4], retain_val[4];
    bool pt_old_valid;
    u32 retain_n;
    // Fine-grained concurrent shadow PT state (per-vCPU; read_active isolated on its own cache line).
    u32 read_active __attribute__((aligned(64)));
    u32 read_depth;
    u32 held_mirror_cnt;
    u32 held_mirror_locks[2];
    u32 held_pt_cnt;
    u16 held_pt_locks[MAX_VIEWS];
    u32 held_rmap_lock; // bucket + 1, or 0
    u32 held_rmap2m_lock; // bucket + 1, or 0
    u8 held_pool_alloc_lock;
    u8 held_rmap_alloc_lock;
    u8 held_rmap2m_alloc_lock;
    u8 in_zap_table_local;
    u32 pool_slab_cnt;
    u32 pool_slab[32];
    u32 rmap_slab_cnt;
    u32 rmap_slab[128];
    u64 wow64_xmm8_15[8][2] __attribute__((aligned(16)));
    bool wow64_xmm_saved;
    bool deopt_synced;
    u64 deopt_synced_elr;
    u64 l1_gen;
} MonCpu;
_Static_assert(MAX_CONC_MIRRORS == MAX_VIEWS && POOL_SLAB_CAP == 32 && RMAP_SLAB_CAP == 128, "MonCpu slab/lock sizes");
_Static_assert(sizeof(MonCpu) <= CTX_SLOT / 2, "the rest of the slot is the stack");
_Static_assert(sizeof(EngineCtx) <= CTX_SLOT, "EngineCtx outgrew its slot");
_Static_assert(OFF_MON_CPU + MAX_VCPUS * CTX_SLOT <= OFF_PT, "per-vCPU slots run past their region");
_Static_assert(OFF_CTX + MAX_VCPUS * CTX_SLOT <= OFF_CTX_END, "contexts run past their region");
_Static_assert(OFF_RSTACKS + MAX_VCPUS * MAX_VIEWS * RSTACK_SLOT <= PRIV_SIZE, "return stacks run past private memory");
_Static_assert(OFF_SHADOW_POOL + SHADOW_POOL_BYTES <= OFF_HASH, "shadow pool overlaps view hash tables");
_Static_assert(OFF_PCMAP + PCMAP_BYTES <= OFF_BLOCKS2, "Part 0 pcmap overlaps Part 1 blocks");
_Static_assert(OFF_PCMAP2 + PCMAP_BYTES_1 <= OFF_SHADOW_META, "code cache tables overlap shadow_meta");
_Static_assert(OFF_FLAG_DEOPT2 + FLAG_DEOPT_BYTES_1 <= OFF_HOSTMEM_REMAP, "flag_deopt overlaps hostmem_remap");
_Static_assert(OFF_HOSTMEM_REMAP + HOSTMEM_REMAP_TABLE_BYTES <= OFF_HOSTMEM_LEAF_BITS, "hostmem_remap overlaps hostmem_leaf_bits");
_Static_assert(OFF_HOSTMEM_LEAF_BITS + HOSTMEM_LEAF_BITS_BYTES <= PRIV_SIZE, "hostmem_leaf_bits overflows PRIV_SIZE");
_Static_assert(sizeof(FlagDeopt) == 16, "FlagDeopt size");
_Static_assert(OFF_PAGEINFO + (MAX_RAM_BYTES >> 12) <= OFF_SHARED_HASH, "page_info overlaps shared_hash");
typedef struct HvFastStimer HvFastStimer;
#define me ((MonCpu *)((u64)c + (OFF_MON_CPU - OFF_CTX)))
#define c0 ((EngineCtx *)(PRIV_VA + OFF_CTX)) // what the host publishes once for the VM lives in the first context
#define cpu_index() ((u32)(((u64)c - (PRIV_VA + OFF_CTX)) / CTX_SLOT))
#define mon_resync (me->mon_resync)
#define walk_any_tables (me->walk_any_tables)
#define evicting (me->evicting)
#define event_delivered (me->event_delivered)
#define code_cache_reset (me->code_cache_reset)
#define zap_why (me->zap_why)
#define deliver_depth (me->deliver_depth)
#define pt_step_slot (me->pt_step_slot)
#define pt_step_pte (me->pt_step_pte)
#define pt_step_va (me->pt_step_va)
#define note_wait_cr3 (me->note_wait_cr3)
#define note_wait_status (me->note_wait_status)
#define xfl (me->xfl)

// ---- Shared state ----
// Two-tier / 5-level deadlock-free shadow PT lock hierarchy:
//   Level 0: Distributed per-vCPU Dekker RW-lock (`mon_lock` = exclusive writer, `mon_read_lock` = zero-contention reader).
//   Level 1: Striped guest-PT-frame mirror seqlocks (`mirror_locks[1024]`).
//   Level 2: Striped per-(view, 2 MiB VA) shadow-slot locks (`pt_locks[1024]`), acquired in ascending bucket order.
//   Level 3: Striped reverse-map frame locks (`rmap_locks[1024]`, `rmap2m_locks[256]`).
//   Level 4: Leaf-only global slab-refill locks (`pool_alloc_lock`, `rmap_alloc_lock`, `rmap2m_alloc_lock`).
// Setting LC_HVDBT_GLOBAL_MON_LOCK=1 (c->global_mon_lock) forces every path back to exclusive `mon_lock`.
static u32 mon_lock_word __attribute__((aligned(64)));
static u32 mon_lock_owner __attribute__((aligned(64)));
static u32 pool_alloc_lock_word __attribute__((aligned(64)));
static u32 rmap_alloc_lock_word __attribute__((aligned(64)));
static u32 rmap2m_alloc_lock_word __attribute__((aligned(64)));
static u64 l1_recycle_gen;
static u32 split_cas_lock __attribute__((aligned(64)));
static inline void hostcall(u64 code);
static void inv_batch_flush(void);
static void flush_pending_view_drops(void);
_Noreturn static void stop(u64 reason, u64 rip, u64 a, u64 b, u64 d);
#define smp (c0->vcpu_count > 1)

typedef struct {
    u32 word;
    u32 pad[15];
} __attribute__((aligned(64))) PadLock;
_Static_assert(sizeof(PadLock) == 64, "PadLock must be one 64-byte cache line");

#define PT_LOCK_BUCKETS 1024u
#define MIRROR_LOCK_BUCKETS 1024u
#define RMAP_LOCK_BUCKETS 1024u
#define RMAP2M_LOCK_BUCKETS 256u
#define PT_LOCKS_OFF OFF_STRIPED_LOCKS
#define MIRROR_LOCKS_OFF (PT_LOCKS_OFF + (u64)PT_LOCK_BUCKETS * 64ULL)
#define RMAP_LOCKS_OFF (MIRROR_LOCKS_OFF + (u64)MIRROR_LOCK_BUCKETS * 64ULL)
#define RMAP2M_LOCKS_OFF (RMAP_LOCKS_OFF + (u64)RMAP_LOCK_BUCKETS * 64ULL)
_Static_assert(RMAP2M_LOCKS_OFF + (u64)RMAP2M_LOCK_BUCKETS * 64ULL <= PRIV_SIZE, "striped locks overflow PRIV_SIZE");

static PadLock *const pt_locks = (PadLock *)(PRIV_VA + PT_LOCKS_OFF);
static PadLock *const mirror_locks = (PadLock *)(PRIV_VA + MIRROR_LOCKS_OFF);
static PadLock *const rmap_locks = (PadLock *)(PRIV_VA + RMAP_LOCKS_OFF);
static PadLock *const rmap2m_locks = (PadLock *)(PRIV_VA + RMAP2M_LOCKS_OFF);

static inline u32 pt_lock_bucket(u32 view, u64 va_2m) {
    return ((u32)(va_2m ^ (va_2m >> 10) ^ (va_2m >> 20)) ^ (view * 131u)) & (PT_LOCK_BUCKETS - 1u);
}
static inline u32 mirror_lock_bucket(u32 fr) {
    return (fr ^ (fr >> 10)) & (MIRROR_LOCK_BUCKETS - 1u);
}
static inline u32 rmap_lock_bucket(u32 fr) {
    return (fr ^ (fr >> 10)) & (RMAP_LOCK_BUCKETS - 1u);
}
static inline u32 rmap2m_lock_bucket(u32 fr2m) {
    return fr2m & (RMAP2M_LOCK_BUCKETS - 1u);
}

static inline void spin_seq_lock(u32 *word) {
    u32 s = __atomic_load_n(word, __ATOMIC_RELAXED) & ~1u;
    if (__builtin_expect(__atomic_compare_exchange_n(word, &s, s + 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED), 1))
        return;
    u64 waiting_from = RSR(cntvct_el0), last_yield = waiting_from;
    for (u32 spins = 1;; spins++) {
        s = __atomic_load_n(word, __ATOMIC_RELAXED);
        if (!(s & 1u) &&
            __atomic_compare_exchange_n(word, &s, s + 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            __atomic_fetch_add(&c0->stat_mon_wait, RSR(cntvct_el0) - waiting_from, __ATOMIC_RELAXED);
            return;
        }
        __asm__ volatile("yield");
        if (!(spins & 0xFFF)) {
            u64 now = RSR(cntvct_el0);
            if (now - last_yield >= 12000) {
                last_yield = now;
                hostcall(HC_YIELD);
            }
        }
    }
}
static inline void spin_seq_unlock(u32 *word) {
    u32 next_seq = __atomic_load_n(word, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(word, next_seq, __ATOMIC_RELEASE);
}

static inline void mirror_lock_acquire(u32 b) {
    if (!smp || me->lock_depth)
        return;
    spin_seq_lock(&mirror_locks[b].word);
    me->held_mirror_locks[0] = b;
    me->held_mirror_cnt = 1u;
}
static inline void mirror_lock_acquire_many(const u32 *buckets, u32 cnt) {
    if (!smp || me->lock_depth)
        return;
    for (u32 i = 0; i < cnt; i++) {
        spin_seq_lock(&mirror_locks[buckets[i]].word);
        me->held_mirror_locks[me->held_mirror_cnt++] = buckets[i];
    }
}
static inline void mirror_locks_release_all(void) {
    while (me->held_mirror_cnt) {
        u32 b = me->held_mirror_locks[--me->held_mirror_cnt];
        spin_seq_unlock(&mirror_locks[b].word);
    }
}
static inline void mirror_lock_release(void) { mirror_locks_release_all(); }
static inline void pt_lock_acquire_one(u32 b) {
    if (!smp || me->lock_depth)
        return;
    spin_seq_lock(&pt_locks[b].word);
    me->held_pt_locks[0] = (u16)b;
    me->held_pt_cnt = 1u;
}
static inline void pt_lock_acquire_bitset(const u64 *bmask) {
    if (!smp || me->lock_depth)
        return;
    for (u32 w = 0; w < PT_LOCK_BUCKETS / 64u; w++) {
        u64 m = bmask[w];
        while (m) {
            u32 bit = (u32)__builtin_ctzll(m);
            m &= m - 1ULL;
            u32 b = (w << 6) | bit;
            spin_seq_lock(&pt_locks[b].word);
            me->held_pt_locks[me->held_pt_cnt++] = (u16)b;
        }
    }
}
static inline void pt_locks_release_all(void) {
    while (me->held_pt_cnt) {
        u32 b = me->held_pt_locks[--me->held_pt_cnt];
        spin_seq_unlock(&pt_locks[b].word);
    }
}
static inline void rmap_lock_acquire(u32 b) {
    if (!smp || me->lock_depth)
        return;
    spin_seq_lock(&rmap_locks[b].word);
    me->held_rmap_lock = b + 1u;
}
static inline void rmap_lock_release(void) {
    if (me->held_rmap_lock) {
        u32 b = me->held_rmap_lock - 1u;
        me->held_rmap_lock = 0;
        spin_seq_unlock(&rmap_locks[b].word);
    }
}
static inline void rmap2m_lock_acquire(u32 b) {
    if (!smp || me->lock_depth)
        return;
    spin_seq_lock(&rmap2m_locks[b].word);
    me->held_rmap2m_lock = b + 1u;
}
static inline void rmap2m_lock_release(void) {
    if (me->held_rmap2m_lock) {
        u32 b = me->held_rmap2m_lock - 1u;
        me->held_rmap2m_lock = 0;
        spin_seq_unlock(&rmap2m_locks[b].word);
    }
}
static inline void pool_alloc_lock_acquire(void) {
    if (!smp || me->lock_depth)
        return;
    spin_seq_lock(&pool_alloc_lock_word);
    me->held_pool_alloc_lock = 1u;
}
static inline void pool_alloc_lock_release(void) {
    if (me->held_pool_alloc_lock) {
        me->held_pool_alloc_lock = 0;
        spin_seq_unlock(&pool_alloc_lock_word);
    }
}
static inline void rmap_alloc_lock_acquire(void) {
    if (!smp || me->lock_depth)
        return;
    spin_seq_lock(&rmap_alloc_lock_word);
    me->held_rmap_alloc_lock = 1u;
}
static inline void rmap_alloc_lock_release(void) {
    if (me->held_rmap_alloc_lock) {
        me->held_rmap_alloc_lock = 0;
        spin_seq_unlock(&rmap_alloc_lock_word);
    }
}
static inline void rmap2m_alloc_lock_acquire(void) {
    if (!smp || me->lock_depth)
        return;
    spin_seq_lock(&rmap2m_alloc_lock_word);
    me->held_rmap2m_alloc_lock = 1u;
}
static inline void rmap2m_alloc_lock_release(void) {
    if (me->held_rmap2m_alloc_lock) {
        me->held_rmap2m_alloc_lock = 0;
        spin_seq_unlock(&rmap2m_alloc_lock_word);
    }
}

static inline void mon_read_lock(void) {
    if (!smp || me->lock_depth)
        return;
    if (me->read_depth++)
        return;
    if (__builtin_expect(!(__atomic_load_n(&mon_lock_word, __ATOMIC_RELAXED) & 1u), 1)) {
        // Dekker pair with mon_lock(): SEQ_CST store (STLR) + SEQ_CST load (LDAR) ordered on ARMv8.
        __atomic_store_n(&me->read_active, 1u, __ATOMIC_SEQ_CST);
        if (__builtin_expect(!(__atomic_load_n(&mon_lock_word, __ATOMIC_SEQ_CST) & 1u), 1))
            return;
        __atomic_store_n(&me->read_active, 0u, __ATOMIC_RELEASE);
    }
    u64 waiting_from = RSR(cntvct_el0), last_yield = waiting_from;
    for (u32 spins = 1;; spins++) {
        if (!(__atomic_load_n(&mon_lock_word, __ATOMIC_RELAXED) & 1u)) {
            __atomic_store_n(&me->read_active, 1u, __ATOMIC_SEQ_CST);
            if (!(__atomic_load_n(&mon_lock_word, __ATOMIC_SEQ_CST) & 1u)) {
                __atomic_fetch_add(&c0->stat_mon_wait, RSR(cntvct_el0) - waiting_from, __ATOMIC_RELAXED);
                return;
            }
            __atomic_store_n(&me->read_active, 0u, __ATOMIC_RELEASE);
        }
        __asm__ volatile("yield");
        if (!(spins & 0xFFF)) {
            u64 now = RSR(cntvct_el0);
            if (now - last_yield >= 12000) {
                last_yield = now;
                hostcall(HC_YIELD);
            }
        }
    }
}
static inline void mon_read_unlock(void) {
    if (!smp || me->lock_depth)
        return;
    if (me->read_depth && !--me->read_depth)
        __atomic_store_n(&me->read_active, 0u, __ATOMIC_RELEASE);
}

static inline void mon_lock(void) {
    if (!smp || me->lock_depth++)
        return;
    if (me->read_depth)
        stop(STOP_MONITOR_FAULT, 0, 0x10cd, me->read_depth, c->elr);
    u64 waiting_from = 0, last_yield = 0;
    // mon_lock_word is a TTAS writer seqlock: even = no exclusive writer, odd = writer active.
    u32 s = __atomic_load_n(&mon_lock_word, __ATOMIC_RELAXED) & ~1u;
    if (__builtin_expect(__atomic_compare_exchange_n(&mon_lock_word, &s, s + 1u, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED), 1)) {
        __atomic_store_n(&mon_lock_owner, cpu_index(), __ATOMIC_RELAXED);
    } else {
        waiting_from = last_yield = RSR(cntvct_el0);
        for (u32 spins = 1;; spins++) {
            s = __atomic_load_n(&mon_lock_word, __ATOMIC_RELAXED);
            if (!(s & 1u) &&
                __atomic_compare_exchange_n(&mon_lock_word, &s, s + 1u, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                __atomic_store_n(&mon_lock_owner, cpu_index(), __ATOMIC_RELAXED);
                break;
            }
            __asm__ volatile("yield");
            if (!(spins & 0xFFF)) {
                u64 now = RSR(cntvct_el0);
                if (now - last_yield >= 12000) {
                    last_yield = now;
                    hostcall(HC_YIELD);
                }
            }
        }
    }
    if (!c->global_mon_lock) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        u32 my_cpu = cpu_index();
        u32 ncpus = c0->vcpu_count;
        for (u32 cpu = 0; cpu < ncpus; cpu++) {
            if (cpu == my_cpu)
                continue;
            MonCpu *om = (MonCpu *)(PRIV_VA + OFF_MON_CPU + (u64)cpu * CTX_SLOT);
            if (__builtin_expect(__atomic_load_n(&om->read_active, __ATOMIC_SEQ_CST) != 0, 0)) {
                if (!waiting_from)
                    waiting_from = last_yield = RSR(cntvct_el0);
                for (u32 rspins = 1; __atomic_load_n(&om->read_active, __ATOMIC_ACQUIRE) != 0; rspins++) {
                    __asm__ volatile("yield");
                    if (!(rspins & 0xFFF)) {
                        u64 now = RSR(cntvct_el0);
                        if (now - last_yield >= 12000) {
                            last_yield = now;
                            hostcall(HC_YIELD);
                        }
                    }
                }
            }
        }
    }
    u64 now = RSR(cntvct_el0);
    if (waiting_from)
        __atomic_fetch_add(&c0->stat_mon_wait, now - waiting_from, __ATOMIC_RELAXED);
    me->lock_from = now;
    me->lock_site = 0;
}
static inline void mon_unlock(void) {
    if (smp && me->lock_depth && !--me->lock_depth) {
        __atomic_fetch_add(&c0->stat_mon_hold[me->lock_site], RSR(cntvct_el0) - me->lock_from, __ATOMIC_RELAXED);
        u32 next_seq = __atomic_load_n(&mon_lock_word, __ATOMIC_RELAXED) + 1u;
        __atomic_store_n(&mon_lock_word, next_seq, __ATOMIC_RELEASE);
        if (c->inv_count)
            inv_batch_flush();
        if (me->pending_drop_count)
            flush_pending_view_drops();
    }
}
// The shadow pool and its lists go wrong silently without the lock, and show up much later as a loop that nothing can report.
#define LOCK_REQUIRED() \
    do { \
        if (smp && !me->lock_depth) \
            stop(STOP_MONITOR_FAULT, 0, 0x10cc, 0, c->elr); \
    } while (0)
#define LOCK_OR_READ_REQUIRED() \
    do { \
        if (smp && !me->lock_depth && !me->read_depth) \
            stop(STOP_MONITOR_FAULT, 0, 0x10ce, 0, c->elr); \
    } while (0)
static inline void mon_unlock_all(void) {
    if (!smp)
        return;
    // Release any fine-grained locks strictly in reverse lock-hierarchy order (4 -> 3 -> 2 -> 1 -> 0).
    rmap2m_alloc_lock_release();
    rmap_alloc_lock_release();
    pool_alloc_lock_release();
    rmap2m_lock_release();
    rmap_lock_release();
    pt_locks_release_all();
    mirror_lock_release();
    if (me->read_depth) {
        me->read_depth = 0;
        __atomic_store_n(&me->read_active, 0u, __ATOMIC_RELEASE);
    }
    if (me->lock_depth) {
        me->lock_depth = 0;
        u32 next_seq = __atomic_load_n(&mon_lock_word, __ATOMIC_RELAXED) + 1u;
        __atomic_store_n(&mon_lock_word, next_seq, __ATOMIC_RELEASE);
        if (c->inv_count)
            inv_batch_flush();
        if (me->pending_drop_count)
            flush_pending_view_drops();
    }
}
// Bumped when blocks die, so that every other vCPU drops its return stacks at its next way out of the monitor, which any x86 serialising event or interrupt passes through.
static u32 rs_epoch_shared __attribute__((aligned(64)));
// Monotonic sequence bumped on every page-table mutation or view/shadow drop so handle_data_abort can reuse its unlocked x86_walk safely.
static u64 pt_write_seq;

// ---- Host calls ----

static inline void hostcall(u64 code) {
    if (code != HC_CPUID)
        me->cpuid_stamp++;
    register u64 x0 __asm__("x0") = code;
    __asm__ volatile("hvc #1" : : "r"(x0) : "memory");
}

static u64 priv_ipa = PRIV_IPA;
// ---- Layout ----
#define PRIV(off) ((void *)(PRIV_VA + (off)))
#define RAM(gpa) ((void *)(RAM_ALIAS_VA + (gpa)))
#define IPA_TO_VA(ipa) (PRIV_VA + ((ipa) - priv_ipa))
#define VA_TO_IPA(va) (priv_ipa + ((va) - PRIV_VA))
#define SPSR_NZCV_C (1ULL << 29)
#define SPSR_I (1ULL << 7)
#define SPSR_SS (1ULL << 21)

#define PTE_BLOCK 1ULL
#define PTE_VALID 3ULL
#define PTE_AF (1ULL << 10)
#define PTE_SH (3ULL << 8)
#define PTE_NG (1ULL << 11)
#define PTE_CONT (1ULL << 52)
#define PTE_UXN (1ULL << 54)
#define PTE_PXN (1ULL << 53)
#define AP_RW (1ULL << 6) // EL0 and EL1 read/write
#define AP_RO (3ULL << 6) // EL0 and EL1 read only
#define PTE_X_MARK (1ULL << 55) // software: code was translated from this page in this view. Valid in invalid entries too.
#define PTE_ADDR 0x0000FFFFFFFFF000ULL
static inline bool is_table_desc(u64 e) { return (e & 3ULL) == PTE_VALID; }
static inline bool is_block_desc(u64 e) { return (e & 3ULL) == PTE_BLOCK; }

#define X_P 1ULL
#define X_RW 2ULL
#define X_US 4ULL
#define X_A 0x20ULL
#define X_D 0x40ULL
#define X_PS 0x80ULL
#define X_NX (1ULL << 63)
#define X_ADDR 0x000FFFFFFFFFF000ULL

#define RFLAGS_FIXED 2ULL
#define RF_CF 1ULL
#define RF_PF 4ULL
#define RF_AF 0x10ULL
#define RF_ZF 0x40ULL
#define RF_SF 0x80ULL
#define RF_TF 0x100ULL
#define RF_IF 0x200ULL
#define RF_DF 0x400ULL
#define RF_OF 0x800ULL
#define RF_IOPL 0x3000ULL
#define RF_NT 0x4000ULL
#define RF_RF 0x10000ULL
#define RF_VM 0x20000ULL
#define RF_AC 0x40000ULL
#define RF_ARITH (RF_CF | RF_PF | RF_AF | RF_ZF | RF_SF | RF_OF)

// ---- Views: an x86 address space seen from one privilege level ----
typedef struct {
    u64 cr3; // masked: table address
    u32 cpl, valid; // cpl: 4 added in compatibility mode, whose code at any rip decodes differently
    u32 sees_shared, pin_count; // sees_shared: lookup table may hold shared blocks; pin_count: vCPUs pinning this view (under mon_lock)
    u64 root0, root1; // VA of shadow roots
    u64 ttbr0, ttbr1;
    u64 hash_va;
    u64 last_used;
    u32 keeper, ring_peer; // ring_peer: 1-based View index for same-CR3 opposite-ring peer (0 = unset)
    u32 shared_slot_mask;
    u32 shared_slot_key[32]; // active 1 GB shared user directory domain keys for EL0 _stub_lookup_shared
    u32 kern_pml4_count;
    u32 kern_pml4_idx[4];
    u32 kern_pml4_key[4]; // active CPL0 kernel PML4 domain keys for EL0 _stub_lookup_shared
    u32 shared_slot_gen, kern_pml4_gen, rs_gen, shared_pt_epoch;
    u64 asid_id; // 8-bit-ASID hosts: generation | ASID, 0 before the first switch in (asid_switch)
    u32 stale_pin;
} View;
static View views[MAX_VIEWS];
static u32 view_count;
static u32 pin_stale_count;
static u32 shadow_evict_seq;
static u32 shared_pt_epoch_seq;
// Each view has a return stack per vCPU: two vCPUs can run one address space at once.
static inline u64 view_rs_top(u32 idx) { return PRIV_VA + engine_off_rstacks(cpu_index()) + (u64)(idx + 1) * RSTACK_SLOT - 16; }

// ---- Shadow page pool ----
typedef struct {
    u64 guest_table; // GPA of the guest table this mirrors; ~0 for a fracture of a large page
    u64 va_base;
    u32 view;
    u32 level; // 3 root .. 0 leaf table
    u32 next_mirror; // pool index + 1: next shadow table mirroring the same guest frame
    u32 prev_mirror; // pool index + 1: previous shadow table mirroring the same guest frame (0 if head)
    u32 writes; // guest writes since the last walk through this table
    u16 rw_count; // live rmap entries in this leaf table (fits in alignment padding before parent)
    u16 xmark_count; // live PTE_X_MARK entries in this leaf table
    u64 *parent; // the shadow entry pointing here; null for roots
} ShadowDesc;

#define POOL_PAGES (SHADOW_POOL_BYTES / 4096)
#define POOL_VA (PRIV_VA + OFF_SHADOW_POOL)
_Static_assert(OFF_PCMAP2 + PCMAP_BYTES_1 <= OFF_SHADOW_META, "shadow_meta overlaps code cache tables");
_Static_assert(OFF_SHADOW_POOL + SHADOW_POOL_BYTES <= PRIV_SIZE, "shadow pool runs past private memory");
static ShadowDesc *const desc = (ShadowDesc *)PRIV(OFF_SHADOW_META);
#define MIRROR_HEAD_OFF OFF_MIRROR_HEAD // u32 per guest frame (up to 512 GB RAM)
#define RMAP_HEAD_OFF OFF_RMAP_HEAD // u32 per guest frame (up to 512 GB RAM)
#define RMAP_NODES_OFF (OFF_SHADOW_META + (32ULL << 20))
typedef struct {
    u32 pte; // pool byte offset / 8
    u32 prev;
    u32 next;
} RmapNode;
typedef struct {
    u32 pte; // pool byte offset / 8
    u32 next;
} Rmap2mNode;
#define RMAP_NODES ((224ULL << 20) / sizeof(RmapNode))
#define RMAP2M_HEAD_OFF OFF_RMAP2M_HEAD
#define RMAP2M_NODES_OFF OFF_RMAP2M_NODES
_Static_assert(POOL_PAGES * sizeof(ShadowDesc) <= (32ULL << 20), "shadow descriptors overlap rmap_nodes");
_Static_assert(RMAP_NODES_OFF + RMAP_NODES * sizeof(RmapNode) <= OFF_PTE_RMAP, "rmap_nodes overlaps pte_rmap");
_Static_assert(OFF_PTE_RMAP + (SHADOW_POOL_BYTES / 8) * sizeof(u32) <= OFF_SHADOW_POOL, "pte_rmap overlaps shadow pool");
_Static_assert(MIRROR_HEAD_OFF + (MAX_RAM_BYTES >> 12) * sizeof(u32) <= RMAP_HEAD_OFF, "mirror_head overlaps rmap_head");
_Static_assert(RMAP_HEAD_OFF + (MAX_RAM_BYTES >> 12) * sizeof(u32) <= OFF_PAGEINFO, "rmap_head overlaps page_info");
_Static_assert(RMAP2M_HEAD_OFF + (MAX_RAM_BYTES >> 21) * sizeof(u32) <= RMAP2M_NODES_OFF, "rmap2m_head overlaps rmap2m_nodes");
_Static_assert(RMAP2M_NODES_OFF + RMAP2M_NODES * sizeof(Rmap2mNode) <= PRIV_SIZE, "rmap2m_nodes overflows PRIV_SIZE");
static u32 *const mirror_head = (u32 *)PRIV(MIRROR_HEAD_OFF);
static u32 *const rmap_head = (u32 *)PRIV(RMAP_HEAD_OFF);
static RmapNode *const rmap_nodes = (RmapNode *)PRIV(RMAP_NODES_OFF);
static u32 *const rmap2m_head = (u32 *)PRIV(RMAP2M_HEAD_OFF);
static Rmap2mNode *const rmap2m_nodes = (Rmap2mNode *)PRIV(RMAP2M_NODES_OFF);
static u32 *const pte_rmap = (u32 *)PRIV(OFF_PTE_RMAP);
static u8 *const page_info = (u8 *)PRIV(OFF_PAGEINFO);
static u32 *const hostmem_remap = (u32 *)PRIV(OFF_HOSTMEM_REMAP);
#define HOSTMEM_LEAF_WORDS (POOL_PAGES / 64u)
#define HOSTMEM_LEAF_L1_WORDS (HOSTMEM_LEAF_WORDS / 64u)
_Static_assert((POOL_PAGES & 4095u) == 0, "POOL_PAGES must be a multiple of 4096 for 2-level hostmem leaf bitmap");
static u64 *const hostmem_leaf_bits = (u64 *)PRIV(OFF_HOSTMEM_LEAF_BITS);
static u64 hostmem_leaf_l1[HOSTMEM_LEAF_L1_WORDS];
static u32 pool_next, pool_free_head, pool_free_count, rmap_next = 1, rmap_free, rmap_free_count;
static u32 rmap2m_next = 1, rmap2m_free, rmap2m_free_count;
static u64 hole_entry_priv, hole_entry_ram; // root-level descriptors for the private slots

static inline u64 *pool_page(u32 idx) { return (u64 *)(POOL_VA + (u64)idx * 4096); }
static inline u32 pool_index(const void *p) { return (u32)(((u64)p - POOL_VA) >> 12); }
static inline void mark_hostmem_leaf(const void *slot) {
    u32 idx = pool_index(slot);
    u32 w = idx >> 6;
    __atomic_fetch_or(&hostmem_leaf_bits[w], 1ULL << (idx & 63u), __ATOMIC_RELEASE);
    __atomic_fetch_or(&hostmem_leaf_l1[w >> 6], 1ULL << (w & 63u), __ATOMIC_RELEASE);
}
// ram_size is the top of RAM: below it there can be holes, which belong to devices.
static inline bool is_ram(u64 gpa) { return gpa < c->ram_size && (page_info[gpa >> 12] & PI_RAM); }
// Single atomic lookup for direct-mapped GPA -> Stage-2 IPA translation.
// Never falls back to raw unmapped BAR4 GPA when a hostmem remap slot is cleared concurrently.
static inline bool resolve_direct_ipa(u64 gpa, u64 *out_ipa, bool *out_is_hostmem) {
    if (out_is_hostmem)
        *out_is_hostmem = false;
    if (gpa < c->ram_size) {
        if ((page_info[gpa >> 12] & PI_DIRECT) != 0) {
            if (out_ipa)
                *out_ipa = gpa;
            return true;
        }
        // Low PCI BARs can lie inside synthetic ram_size, outside RAM.
        // True RAM must continue through its ordinary shadow path.
        if (page_info[gpa >> 12] & PI_RAM)
            return false;
    }
    u64 hm_end = __atomic_load_n(&c0->hostmem_remap_end, __ATOMIC_ACQUIRE);
    if (hm_end) {
        u64 hm_base = __atomic_load_n(&c0->hostmem_remap_base, __ATOMIC_ACQUIRE);
        if (gpa >= hm_base && gpa < hm_end) {
            u64 off4k = (gpa - hm_base) >> 12;
            if (off4k < HOSTMEM_REMAP_ENTRIES) {
                u32 pfn = __atomic_load_n(&hostmem_remap[off4k], __ATOMIC_ACQUIRE);
                if (pfn) {
                    if (out_ipa)
                        *out_ipa = ((u64)pfn << 12) | (gpa & 0xfffULL);
                    if (out_is_hostmem)
                        *out_is_hostmem = true;
                    return true;
                }
                if (__atomic_load_n(&c0->hostmem_bg_mapped, __ATOMIC_ACQUIRE)) {
                    if (out_ipa) {
                        // Dekker protocol paired with host mapHostmemBlob():
                        // publish hostmem_bg_installed=1 (SEQ_CST), then re-read
                        // hostmem_remap[off4k] (SEQ_CST) so a concurrent blob map
                        // either becomes visible here or observes bg_installed=1
                        // and flushes stale background PTEs before returning.
                        __atomic_store_n(&c0->hostmem_bg_installed, 1u, __ATOMIC_SEQ_CST);
                        pfn = __atomic_load_n(&hostmem_remap[off4k], __ATOMIC_SEQ_CST);
                        if (pfn) {
                            *out_ipa = ((u64)pfn << 12) | (gpa & 0xfffULL);
                            if (out_is_hostmem)
                                *out_is_hostmem = true;
                            return true;
                        }
                        if (!__atomic_load_n(&c0->hostmem_bg_mapped, __ATOMIC_ACQUIRE))
                            return false;
                        *out_ipa = gpa;
                    }
                    if (out_is_hostmem)
                        *out_is_hostmem = true;
                    return true;
                }
            }
            return false;
        }
    }
    for (u32 i = 0; i < 4; i++) {
        u64 end = __atomic_load_n(&c0->high_direct_end[i], __ATOMIC_ACQUIRE);
        if (end && gpa >= c0->high_direct_base[i] && gpa < end) {
            if (out_ipa)
                *out_ipa = gpa;
            return true;
        }
    }
    return false;
}
static inline bool is_direct(u64 gpa) {
    return resolve_direct_ipa(gpa, NULL, NULL);
}


#define POOL_MARGIN 16u
#define POOL_CONC_RESERVE (POOL_MARGIN + MAX_VCPUS * 4u)

static inline bool pool_slab_enabled(void) {
    u32 limit = c->pool_limit ? c->pool_limit : POOL_PAGES;
    return smp && !c->global_mon_lock && limit >= 1024u;
}

static void pool_drain_all_slabs(void) {
    LOCK_REQUIRED();
    u32 ncpus = smp ? c0->vcpu_count : 1u;
    for (u32 cpu = 0; cpu < ncpus; cpu++) {
        MonCpu *m = (MonCpu *)(PRIV_VA + OFF_MON_CPU + (u64)cpu * CTX_SLOT);
        while (m->pool_slab_cnt) {
            u32 idx = m->pool_slab[--m->pool_slab_cnt];
            *(u32 *)pool_page(idx) = pool_free_head;
            pool_free_head = idx + 1u;
            pool_free_count++;
        }
    }
}

static bool pool_pop_page_concurrent(u32 *idx_out) {
    LOCK_OR_READ_REQUIRED();
    if (me->pool_slab_cnt) {
        *idx_out = me->pool_slab[--me->pool_slab_cnt];
        return true;
    }
    u32 limit = c->pool_limit ? c->pool_limit : POOL_PAGES;
    pool_alloc_lock_acquire();
    u32 avail = pool_free_count + (limit > pool_next ? limit - pool_next : 0u);
    if (avail <= POOL_CONC_RESERVE) {
        pool_alloc_lock_release();
        return false;
    }
    u32 want = pool_slab_enabled() ? POOL_SLAB_BATCH : 1u;
    u32 can = avail - POOL_CONC_RESERVE;
    if (want > can)
        want = can;
    u32 got = 0, first = 0;
    while (got < want) {
        u32 idx;
        if (pool_free_head) {
            idx = pool_free_head - 1u;
            pool_free_head = *(u32 *)pool_page(idx);
            pool_free_count--;
        } else if (pool_next < limit) {
            idx = pool_next++;
        } else {
            break;
        }
        if (got == 0) {
            first = idx;
        } else if (me->pool_slab_cnt < POOL_SLAB_CAP) {
            me->pool_slab[me->pool_slab_cnt++] = idx;
        } else {
            *(u32 *)pool_page(idx) = pool_free_head;
            pool_free_head = idx + 1u;
            pool_free_count++;
            break;
        }
        got++;
    }
    pool_alloc_lock_release();
    if (!got)
        return false;
    *idx_out = first;
    return true;
}

static void pool_push_page_concurrent(u32 idx) {
    LOCK_OR_READ_REQUIRED();
    if (pool_slab_enabled() && !me->lock_depth) {
        if (me->pool_slab_cnt < POOL_SLAB_CAP) {
            me->pool_slab[me->pool_slab_cnt++] = idx;
            return;
        }
        pool_alloc_lock_acquire();
        *(u32 *)pool_page(idx) = pool_free_head;
        pool_free_head = idx + 1u;
        pool_free_count++;
        for (u32 k = 0; k < POOL_SLAB_BATCH && me->pool_slab_cnt; k++) {
            u32 p = me->pool_slab[--me->pool_slab_cnt];
            *(u32 *)pool_page(p) = pool_free_head;
            pool_free_head = p + 1u;
            pool_free_count++;
        }
        pool_alloc_lock_release();
        return;
    }
    pool_alloc_lock_acquire();
    *(u32 *)pool_page(idx) = pool_free_head;
    pool_free_head = idx + 1u;
    pool_free_count++;
    pool_alloc_lock_release();
}

static u32 pool_alloc(u32 view, u32 level, u64 guest_table, u64 va_base) {
    LOCK_REQUIRED();
    u32 limit = c->pool_limit ? c->pool_limit : POOL_PAGES;
    u32 idx;
    if (me->pool_slab_cnt) {
        idx = me->pool_slab[--me->pool_slab_cnt];
    } else if (pool_free_head) {
        idx = pool_free_head - 1;
        pool_free_head = *(u32 *)pool_page(idx);
        pool_free_count--;
    } else if (pool_next < limit) {
        idx = pool_next++;
    } else {
        pool_drain_all_slabs();
        if (pool_free_head) {
            idx = pool_free_head - 1;
            pool_free_head = *(u32 *)pool_page(idx);
            pool_free_count--;
        } else {
            stop(STOP_SHADOW_FULL, 0, 1, pool_next, 0); // pool_reclaim runs first on every path that allocates
        }
    }
    pool_zero_page(pool_page(idx));
    ShadowDesc *d = &desc[idx];
    d->guest_table = guest_table;
    d->va_base = va_base;
    d->view = view;
    d->level = level;
    d->next_mirror = 0;
    d->prev_mirror = 0;
    d->writes = 0;
    d->rw_count = 0;
    d->xmark_count = 0;
    d->parent = 0;
    if (guest_table != ~0ULL && guest_table < c->ram_size) {
        u32 fr = (u32)(guest_table >> 12);
        u32 old_head = mirror_head[fr];
        d->next_mirror = old_head;
        if (old_head)
            desc[old_head - 1].prev_mirror = idx + 1;
        mirror_head[fr] = idx + 1;
    }
    return idx;
}

// ---- TLB ----
static inline void tlbi_va(u32 asid, u64 va) {
    u64 op = (u64)asid << 48 | ((va >> 12) & 0xFFFFFFFFFFFULL);
    __asm__ volatile("dsb ishst\n tlbi vae1is, %0\n dsb ish\n isb" : : "r"(op));
}
// Local-only TLB invalidate for permission upgrades (AP_RO -> AP_RW): remote cores with stale AP_RO fault harmlessly.
static inline void tlbi_va_local(u32 asid, u64 va) {
    u64 op = (u64)asid << 48 | ((va >> 12) & 0xFFFFFFFFFFFULL);
    __asm__ volatile("dsb ishst\n tlbi vae1, %0\n dsb nsh\n isb" : : "r"(op));
}
static inline void tlbi_va_64k(u32 asid, u64 base_va) {
    u64 base = (u64)asid << 48 | ((base_va >> 12) & 0xFFFFFFFFFFFULL);
    __asm__ volatile("dsb ishst" : : : "memory");
    for (u64 k = 0; k < 16; k++) {
        u64 op = base + k;
        __asm__ volatile("tlbi vae1is, %0" : : "r"(op));
    }
    __asm__ volatile("dsb ish\n isb" : : : "memory");
}
static inline void tlbi_all(void) { __asm__ volatile("dsb ishst\n tlbi vmalle1is\n dsb ish\n isb"); }
// ASIDs. With 16-bit ASIDs (M4) view idx has ASID idx + 1 for good. A host whose ID_AA64MMFR0_EL1.ASIDBits is 0 (M1..M3)
// keeps only ASID[7:0]: fixed per-slot ASIDs would make views 256 apart share TLB entries across x86 address spaces, and
// capping the views at 255 thrashes them on a guest with hundreds of processes (Sequoia). So there a view takes an ASID
// when it is switched in, tagged with a generation; when the 255 run out the generation moves on, the ASID each vCPU is
// running keeps its view, and one broadcast flush clears every other. Linux's arm64 allocator, with mon_lock as its lock.
#define ASID8_MASK 0xFFULL
#define ASID_GEN_ONE 0x100ULL
static bool asid8;
static u64 asid_gen = ASID_GEN_ONE; // written under mon_lock, read without it
static u64 asid_active[MAX_VCPUS]; // per vCPU, the ASID its TTBR0 holds; zeroed by a rollover
static u64 asid_reserved[MAX_VCPUS]; // per vCPU, the ASID it was running at the last rollover
static u64 asid_map[4]; // ASIDs given out this generation; ASID 0 is never one
static u32 asid_next = 1;
// The ASID a TLBI for view v should name. Stale-generation ASIDs are harmless here: a view that lost its ASID at a rollover
// had its entries flushed then and makes none until it is switched in again, and naming another view's ASID only costs a refill.
static inline u32 view_asid(u32 v) {
    return asid8 ? (u32)(__atomic_load_n(&views[v].asid_id, __ATOMIC_RELAXED) & ASID8_MASK) : v + 1;
}

// ---- x86 mode helpers ----
static inline bool is_legacy32(void) { return !(c->efer & (1ULL << 10)); } // MSR_EFER.LMA == 0
static inline bool is_pae32(void) { return is_legacy32() && (c->cr4 & (1ULL << 5)); }
static inline bool is_nonpae32(void) { return is_legacy32() && !(c->cr4 & (1ULL << 5)); }
static inline bool view_is_legacy32(u32 vmode) { return (vmode & 16u) != 0; }
static inline bool view_is_pae32(u32 vmode) { return (vmode & 48u) == 48u; }
static inline bool view_is_nonpae32(u32 vmode) { return (vmode & 48u) == 16u; }
static inline u8 view_walk_mode(u32 vmode) { return !view_is_legacy32(vmode) ? 0u : (view_is_pae32(vmode) ? 1u : 2u); }

// ---- x86 page walk ----
typedef struct {
    bool ok;
    u8 walk_mode; // 0=long64, 1=pae32, 2=nonpae32
    u32 fault_err; // x86 page-fault error code when !ok
    u64 gpa; // of the addressed byte
    u64 *leaf; // alias pointer to the leaf entry
    u64 *chain[4]; // alias pointers to the entries used, chain[3] is the PML4E
    u64 read[4]; // what each held
    int leaf_level;
    bool user, write, nx; // effective permissions
    bool dirty;
    bool all_tracked; // true iff every guest PT frame traversed already had PI_PT set
    u8 retained; // levels whose entry came from this vCPU's retained entries, not from memory
} Walk;

static inline bool canonical(u64 va) { return (u64)((i64)(va << 16) >> 16) == va; }

// Permission logic mirrors the SDM for CR0.WP=1 (enforced at CR0 writes) without SMAP (not advertised, stopped at CR4 writes).
// access: bit 1 write, bit 2 user, bit 4 fetch.
static void track_root(View *v, u64 va, const Walk *w);
// walk_any_tables: the tables may be a dead process's, freed and poisoned: a slot pointing outside RAM just ends the walk

static Walk x86_walk_mode(u64 cr3, u64 va, u32 access, bool set_ad, u8 mode) {
    Walk w = {0};
    w.walk_mode = mode;
    w.user = true;
    w.write = true;
    w.all_tracked = true;
    w.fault_err = access & (2 | 4 | 16);
    if (mode == 1) {
        // 32-bit PAE paging: 32-byte-aligned 4-entry PDPT (level 2), 512x8B PD (level 1, 2 MiB PS), 512x8B PT (level 0).
        va = (u32)va;
        bool nxe = (c->efer & (1ULL << 11)) != 0;
        if (!nxe && !(c->cr4 & (1ULL << 20)))
            w.fault_err &= ~16u;
        u64 pdpt = cr3 & 0xffffffe0ULL;
        if (!is_ram(pdpt)) {
            if (walk_any_tables)
                return w;
            stop(STOP_UNSUPPORTED, 0, 1, pdpt, va);
        }
        if (!(page_info[pdpt >> 12] & PI_PT))
            w.all_tracked = false;
        u64 *ep2 = (u64 *)RAM(pdpt + ((va >> 30) & 3u) * 8u);
        u64 pdpte = *ep2;
        w.chain[3] = NULL;
        w.read[3] = X_P | X_RW | X_US;
        w.chain[2] = ep2;
        w.read[2] = pdpte;
        if (!(pdpte & X_P))
            return w;
        u64 table = pdpte & X_ADDR;
        for (int level = 1; level >= 0; level--) {
            if (!is_ram(table)) {
                if (walk_any_tables)
                    return w;
                stop(STOP_UNSUPPORTED, 0, 1, table, va);
            }
            if (!(page_info[table >> 12] & PI_PT))
                w.all_tracked = false;
            u64 *ep = (u64 *)RAM(table + ((va >> (12 + 9 * level)) & 0x1ffu) * 8u);
            u64 e = *ep;
            w.chain[level] = ep;
            w.read[level] = e;
            if (!(e & X_P))
                return w;
            w.user = w.user && (e & X_US);
            w.write = w.write && (e & X_RW);
            if (nxe && (e & X_NX))
                w.nx = true;
            if (level == 0 || (e & X_PS)) {
                u64 size = 1ULL << (12 + 9 * level);
                u64 base = level ? (e & X_ADDR & ~(size - 1) & ~(1ULL << 12)) : (e & X_ADDR);
                w.gpa = base | (va & (size - 1));
                w.leaf = ep;
                w.leaf_level = level;
                w.dirty = (e & X_D) != 0;
                w.fault_err |= 1;
                if (!(access & 4) && !(c->cr0 & (1ULL << 16)))
                    w.write = true; // Ring 0 ignores R/W when CR0.WP=0
                if ((access & 4) && !w.user)
                    return w;
                if ((access & 2) && !w.write)
                    return w;
                if ((access & 16) && w.nx)
                    return w;
                if ((access & 16) && !(access & 4) && w.user && (c->cr4 & (1ULL << 20)))
                    return w; // SMEP
                if (set_ad) {
                    for (int l = 1; l >= level; l--) {
                        u64 cur = w.read[l];
                        u64 want = cur | X_A | (l == level && (access & 2) ? X_D : 0);
                        if (want != cur) {
                            if (!__atomic_compare_exchange_n(w.chain[l], &cur, want, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                                return x86_walk_mode(cr3, va, access, set_ad, 1);
                            w.read[l] = want;
                        }
                    }
                    w.dirty = w.dirty || (access & 2);
                }
                w.ok = true;
                return w;
            }
            table = e & X_ADDR;
        }
        return w;
    }
    if (mode == 2) {
        // 32-bit non-PAE paging: 1024x4B PD (level 1, optional 4 MiB PSE/PSE-36), 1024x4B PT (level 0). No NX.
        va = (u32)va;
        if (!(c->cr4 & (1ULL << 20)))
            w.fault_err &= ~16u;
        w.chain[3] = NULL;
        w.read[3] = X_P | X_RW | X_US;
        w.chain[2] = NULL;
        w.read[2] = X_P | X_RW | X_US;
        u64 pd = cr3 & 0xfffff000ULL;
        if (!is_ram(pd)) {
            if (walk_any_tables)
                return w;
            stop(STOP_UNSUPPORTED, 0, 1, pd, va);
        }
        if (!(page_info[pd >> 12] & PI_PT))
            w.all_tracked = false;
        u32 *ep1 = (u32 *)RAM(pd + ((va >> 22) & 0x3ffu) * 4u);
        u32 pde = *ep1;
        w.chain[1] = (u64 *)ep1;
        w.read[1] = (u64)pde;
        if (!(pde & X_P))
            return w;
        w.user = (pde & X_US) != 0;
        w.write = (pde & X_RW) != 0;
        if ((c->cr4 & (1ULL << 4)) && (pde & X_PS)) {
            u64 base = (u64)(pde & 0xffc00000u) | (((u64)(pde >> 13) & 0xffu) << 32);
            w.gpa = base | (va & 0x3fffffu);
            w.leaf = (u64 *)ep1;
            w.leaf_level = 1;
            w.dirty = (pde & X_D) != 0;
            w.fault_err |= 1;
            if (!(access & 4) && !(c->cr0 & (1ULL << 16)))
                w.write = true;
            if ((access & 4) && !w.user)
                return w;
            if ((access & 2) && !w.write)
                return w;
            if ((access & 16) && !(access & 4) && w.user && (c->cr4 & (1ULL << 20)))
                return w; // SMEP
            if (set_ad) {
                u32 cur1 = pde;
                u32 want1 = cur1 | (u32)X_A | ((access & 2) ? (u32)X_D : 0u);
                if (want1 != cur1) {
                    if (!__atomic_compare_exchange_n(ep1, &cur1, want1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                        return x86_walk_mode(cr3, va, access, set_ad, 2);
                    w.read[1] = (u64)want1;
                }
                w.dirty = w.dirty || (access & 2);
            }
            w.ok = true;
            return w;
        }
        u64 pt = (u64)(pde & 0xfffff000u);
        if (!is_ram(pt)) {
            if (walk_any_tables)
                return w;
            stop(STOP_UNSUPPORTED, 0, 1, pt, va);
        }
        if (!(page_info[pt >> 12] & PI_PT))
            w.all_tracked = false;
        u32 *ep0 = (u32 *)RAM(pt + ((va >> 12) & 0x3ffu) * 4u);
        u32 pte = *ep0;
        w.chain[0] = (u64 *)ep0;
        w.read[0] = (u64)pte;
        if (!(pte & X_P))
            return w;
        w.user = w.user && (pte & X_US);
        w.write = w.write && (pte & X_RW);
        w.gpa = (u64)(pte & 0xfffff000u) | (va & 0xfffu);
        w.leaf = (u64 *)ep0;
        w.leaf_level = 0;
        w.dirty = (pte & X_D) != 0;
        w.fault_err |= 1;
        if (!(access & 4) && !(c->cr0 & (1ULL << 16)))
            w.write = true;
        if ((access & 4) && !w.user)
            return w;
        if ((access & 2) && !w.write)
            return w;
        if ((access & 16) && !(access & 4) && w.user && (c->cr4 & (1ULL << 20)))
            return w; // SMEP
        if (set_ad) {
            u32 cur1 = pde, want1 = cur1 | (u32)X_A;
            if (want1 != cur1) {
                if (!__atomic_compare_exchange_n(ep1, &cur1, want1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                    return x86_walk_mode(cr3, va, access, set_ad, 2);
                w.read[1] = (u64)want1;
            }
            u32 cur0 = pte, want0 = cur0 | (u32)X_A | ((access & 2) ? (u32)X_D : 0u);
            if (want0 != cur0) {
                if (!__atomic_compare_exchange_n(ep0, &cur0, want0, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                    return x86_walk_mode(cr3, va, access, set_ad, 2);
                w.read[0] = (u64)want0;
            }
            w.dirty = w.dirty || (access & 2);
        }
        w.ok = true;
        return w;
    }
    if (!canonical(va)) {
        w.fault_err = ~0u; // #GP, not #PF
        return w;
    }
    u64 table = cr3 & X_ADDR;
    bool nxe = c->efer & (1ULL << 11);
    for (int level = 3; level >= 0; level--) {
        if (!is_ram(table)) {
            if (walk_any_tables)
                return w;
            stop(STOP_UNSUPPORTED, 0, 1, table, va); // x86 page table outside RAM
        }
        if (!(page_info[table >> 12] & PI_PT))
            w.all_tracked = false;
        u64 *ep = (u64 *)RAM(table + ((va >> (12 + 9 * level)) & 0x1ff) * 8);
        u64 e = *ep;
        if (!(e & X_P) && me->retain_n && (cr3 & X_ADDR) == me->retain_cr3) {
            u64 slot = table + ((va >> (12 + 9 * level)) & 0x1ff) * 8;
            for (u32 k = 0; k < me->retain_n; k++)
                if (me->retain_slot[k] == slot) {
                    e = me->retain_val[k];
                    w.retained |= 1u << level;
                    break;
                }
        }
        w.chain[level] = ep;
        w.read[level] = e;
        if (!(e & X_P))
            return w;
        w.user = w.user && (e & X_US);
        w.write = w.write && (e & X_RW);
        if (nxe && (e & X_NX))
            w.nx = true;
        if (level == 0 || (level < 3 && (e & X_PS))) {
            u64 size = 1ULL << (12 + 9 * level);
            u64 base = level ? (e & X_ADDR & ~(size - 1) & ~(1ULL << 12)) : (e & X_ADDR);
            w.gpa = base | (va & (size - 1));
            w.leaf = ep;
            w.leaf_level = level;
            w.dirty = e & X_D;
            w.fault_err |= 1; // present from here on
            if ((access & 4) && !w.user)
                return w;
            if ((access & 2) && !w.write && ((access & 4) || (c->cr0 & (1ULL << 16))))
                return w;
            if ((access & 16) && w.nx)
                return w;
            if ((access & 16) && !(access & 4) && w.user && (c->cr4 & (1ULL << 20)))
                return w; // SMEP
            if (set_ad) {
                for (int l = 3; l >= level; l--) {
                    if (w.retained & (1u << l))
                        continue; // memory no longer holds it: a TLB sets no bits in a table it only remembers
                    u64 want = w.read[l] | X_A | (l == level && (access & 2) ? X_D : 0);
                    if (want != w.read[l]) {
                        if (!__atomic_compare_exchange_n(w.chain[l], &w.read[l], want, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                            return x86_walk_mode(cr3, va, access, set_ad, 0);
                        w.read[l] = want;
                    }
                }
                w.dirty = w.dirty || (access & 2);
            }
            w.ok = true;
            return w;
        }
        table = e & X_ADDR;
    }
    return w;
}

static inline Walk x86_walk(u64 cr3, u64 va, u32 access, bool set_ad) {
    u8 mode = is_legacy32() ? (is_pae32() ? 1u : 2u) : 0u;
    return x86_walk_mode(cr3, va, access, set_ad, mode);
}

// Guest memory through the walker, for frames and descriptor tables. Returns false on a fault.
static bool guest_read(u64 va, void *out, u32 n, u32 access) {
    u8 *o = out;
    while (n) {
        Walk w = x86_walk(c->cr3, va, access, true);
        if (!w.ok || !is_ram(w.gpa))
            return false;
        u32 chunk = 4096 - (u32)(va & 0xfff);
        if (chunk > n)
            chunk = n;
        memcpy(o, RAM(w.gpa), chunk);
        o += chunk;
        va += chunk;
        n -= chunk;
    }
    return true;
}
static bool guest_write(u64 va, const void *in, u32 n, u32 access) {
    const u8 *o = in;
    while (n) {
        Walk w = x86_walk(c->cr3, va, access | 2, true);
        if (!w.ok || !is_ram(w.gpa))
            return false;
        u32 chunk = 4096 - (u32)(va & 0xfff);
        if (chunk > n)
            chunk = n;
        memcpy(RAM(w.gpa), o, chunk);
        o += chunk;
        va += chunk;
        n -= chunk;
    }
    return true;
}

// ---- rmap: who maps this frame writable ----
static inline bool rmap_slab_enabled(void) {
    return smp && !c->global_mon_lock;
}

static void rmap_drain_all_slabs(void) {
    LOCK_REQUIRED();
    u32 ncpus = smp ? c0->vcpu_count : 1u;
    for (u32 cpu = 0; cpu < ncpus; cpu++) {
        MonCpu *m = (MonCpu *)(PRIV_VA + OFF_MON_CPU + (u64)cpu * CTX_SLOT);
        while (m->rmap_slab_cnt) {
            u32 node = m->rmap_slab[--m->rmap_slab_cnt];
            rmap_nodes[node].next = rmap_free;
            rmap_free = node;
            rmap_free_count++;
        }
    }
}

static u32 rmap_node_alloc_try(void) {
    LOCK_OR_READ_REQUIRED();
    if (me->rmap_slab_cnt)
        return me->rmap_slab[--me->rmap_slab_cnt];
    rmap_alloc_lock_acquire();
    u32 want = (rmap_slab_enabled() && !me->lock_depth) ? RMAP_SLAB_BATCH : 1u;
    u32 first = 0, got = 0;
    while (got < want) {
        u32 node = 0;
        if (rmap_free) {
            node = rmap_free;
            rmap_free = rmap_nodes[node].next;
            rmap_free_count--;
        } else if (rmap_next < RMAP_NODES) {
            node = rmap_next++;
        } else {
            break;
        }
        if (got == 0)
            first = node;
        else if (me->rmap_slab_cnt < RMAP_SLAB_CAP)
            me->rmap_slab[me->rmap_slab_cnt++] = node;
        else {
            rmap_nodes[node].next = rmap_free;
            rmap_free = node;
            rmap_free_count++;
            break;
        }
        got++;
    }
    rmap_alloc_lock_release();
    if (!first && (!smp || me->lock_depth)) {
        rmap_drain_all_slabs();
        if (rmap_free) {
            first = rmap_free;
            rmap_free = rmap_nodes[first].next;
            rmap_free_count--;
        }
    }
    return first;
}

static void rmap_node_free(u32 node) {
    if (!node)
        return;
    if (rmap_slab_enabled() && !me->lock_depth) {
        if (me->rmap_slab_cnt < RMAP_SLAB_CAP) {
            me->rmap_slab[me->rmap_slab_cnt++] = node;
            return;
        }
        rmap_alloc_lock_acquire();
        rmap_nodes[node].next = rmap_free;
        rmap_free = node;
        rmap_free_count++;
        for (u32 k = 0; k < RMAP_SLAB_BATCH && me->rmap_slab_cnt; k++) {
            u32 n = me->rmap_slab[--me->rmap_slab_cnt];
            rmap_nodes[n].next = rmap_free;
            rmap_free = n;
            rmap_free_count++;
        }
        rmap_alloc_lock_release();
        return;
    }
    rmap_alloc_lock_acquire();
    rmap_nodes[node].next = rmap_free;
    rmap_free = node;
    rmap_free_count++;
    rmap_alloc_lock_release();
}

static inline void rmap_insert_node_desc(u64 gpa, u64 *pte, u32 node, ShadowDesc *d) {
    u32 slot_idx = (u32)(((u64)pte - POOL_VA) >> 3);
    u32 fr = (u32)(gpa >> 12);
    rmap_lock_acquire(rmap_lock_bucket(fr));
    u32 old_head = rmap_head[fr];
    rmap_nodes[node].pte = slot_idx;
    rmap_nodes[node].prev = 0;
    rmap_nodes[node].next = old_head;
    if (old_head)
        rmap_nodes[old_head].prev = node;
    rmap_head[fr] = node;
    pte_rmap[slot_idx] = node;
    rmap_lock_release();
    __atomic_fetch_add(&d->rw_count, 1, __ATOMIC_RELAXED);
}

static inline void rmap_insert_node(u64 gpa, u64 *pte, u32 node) {
    rmap_insert_node_desc(gpa, pte, node, &desc[pool_index(pte)]);
}

static inline void rmap_add_desc(u64 gpa, u64 *pte, ShadowDesc *d) {
    if (gpa >= c->ram_size)
        return;
    LOCK_OR_READ_REQUIRED();
    u32 node = rmap_node_alloc_try();
    if (!node)
        stop(STOP_SHADOW_FULL, 0, 2, 0, 0);
    rmap_insert_node_desc(gpa, pte, node, d);
}
static void rmap_add(u64 gpa, u64 *pte) {
    rmap_add_desc(gpa, pte, &desc[pool_index(pte)]);
}
static void rmap_remove(u64 gpa, u64 *pte) {
    if (gpa >= c->ram_size)
        return;
    LOCK_OR_READ_REQUIRED();
    u32 slot_idx = (u32)(((u64)pte - POOL_VA) >> 3);
    u32 fr = (u32)(gpa >> 12);
    rmap_lock_acquire(rmap_lock_bucket(fr));
    u32 node = pte_rmap[slot_idx];
    if (!node) {
        rmap_lock_release();
        return;
    }
    pte_rmap[slot_idx] = 0;
    RmapNode *n = &rmap_nodes[node];
    if (n->prev)
        rmap_nodes[n->prev].next = n->next;
    else
        rmap_head[fr] = n->next;
    if (n->next)
        rmap_nodes[n->next].prev = n->prev;
    rmap_lock_release();
    __atomic_fetch_sub(&desc[pool_index(pte)].rw_count, 1, __ATOMIC_RELAXED);
    rmap_node_free(node);
}

static u32 rmap2m_node_alloc_try(void) {
    LOCK_OR_READ_REQUIRED();
    rmap2m_alloc_lock_acquire();
    u32 node = 0;
    if (rmap2m_free) {
        node = rmap2m_free;
        rmap2m_free = rmap2m_nodes[node].next;
        rmap2m_free_count--;
    } else if (rmap2m_next < RMAP2M_NODES) {
        node = rmap2m_next++;
    }
    rmap2m_alloc_lock_release();
    return node;
}

static void rmap2m_node_free(u32 node) {
    if (!node)
        return;
    rmap2m_alloc_lock_acquire();
    rmap2m_nodes[node].next = rmap2m_free;
    rmap2m_free = node;
    rmap2m_free_count++;
    rmap2m_alloc_lock_release();
}

static inline void rmap2m_insert_node(u64 base_gpa, u64 *pte, u32 node) {
    u32 fr2m = (u32)(base_gpa >> 21);
    rmap2m_nodes[node].pte = (u32)(((u64)pte - POOL_VA) >> 3);
    rmap2m_lock_acquire(rmap2m_lock_bucket(fr2m));
    rmap2m_nodes[node].next = rmap2m_head[fr2m];
    rmap2m_head[fr2m] = node;
    rmap2m_lock_release();
}

static void rmap2m_add(u64 base_gpa, u64 *pte) {
    if (base_gpa >= c->ram_size)
        return;
    LOCK_OR_READ_REQUIRED();
    u32 node = rmap2m_node_alloc_try();
    if (!node)
        stop(STOP_SHADOW_FULL, 0, 2, 0, 0);
    rmap2m_insert_node(base_gpa, pte, node);
}
static void rmap2m_remove(u64 base_gpa, u64 *pte) {
    if (base_gpa >= c->ram_size)
        return;
    LOCK_OR_READ_REQUIRED();
    u32 fr2m = (u32)(base_gpa >> 21), want = (u32)(((u64)pte - POOL_VA) >> 3);
    u32 dead = 0;
    rmap2m_lock_acquire(rmap2m_lock_bucket(fr2m));
    u32 *link = &rmap2m_head[fr2m];
    while (*link) {
        Rmap2mNode *n = &rmap2m_nodes[*link];
        if (n->pte == want) {
            dead = *link;
            *link = n->next;
            break;
        }
        link = &n->next;
    }
    rmap2m_lock_release();
    if (dead)
        rmap2m_node_free(dead);
}

static inline u64 *rmap_pte(u32 v) { return (u64 *)(POOL_VA + (u64)v * 8); }
static u64 pte_va(const u64 *pte, const ShadowDesc *d) {
    u64 idx = ((u64)pte & 0xfff) >> 3;
    u64 va = d->va_base + (idx << (12 + 9 * d->level));
    return va;
}

// Break-Before-Make teardown of a 16-entry (64 KiB) PTE_CONT group in a level-0 shadow page.
static void break_cont_group(u64 *pte, const ShadowDesc *d, bool remove_self_rmap) {
    u64 *grp = (u64 *)((u64)pte & ~127ULL);
    u64 base_va = pte_va(grp, d);
    for (u32 k = 0; k < 16; k++) {
        u64 ge = grp[k];
        if (ge & 1) {
            if ((&grp[k] != pte || remove_self_rmap) && (ge & AP_RO) == AP_RW && (ge & PTE_ADDR) < c->ram_size)
                rmap_remove(ge & PTE_ADDR, &grp[k]);
            grp[k] = ge & PTE_X_MARK;
        }
    }
    tlbi_va_64k(view_asid(d->view), base_va);
    c->stat_hp_64k_breaks++;
}

// Clears writability of every shadow mapping of this frame (4 KiB, 64 KiB PTE_CONT, and 2 MiB L2 Block).
static void write_protect_frame(u64 gpa) {
    if (gpa >= c->ram_size)
        return;
    LOCK_REQUIRED();
    u32 fr = (u32)(gpa >> 12);
    u32 it = rmap_head[fr];
    rmap_head[fr] = 0;
    u64 tlbi_ops[64];
    u32 tlbi_n = 0;
    while (it) {
        RmapNode *n = &rmap_nodes[it];
        u32 slot_idx = n->pte;
        pte_rmap[slot_idx] = 0;
        u64 *pte = rmap_pte(slot_idx);
        u32 next = n->next;
        n->next = rmap_free;
        rmap_free = it;
        rmap_free_count++;
        ShadowDesc *d = &desc[pool_index(pte)];
        d->rw_count--;
        u64 e = *pte;
        if ((e & 1) && (e & PTE_CONT)) {
            if (tlbi_n) {
                __asm__ volatile("dsb ishst" : : : "memory");
                for (u32 k = 0; k < tlbi_n; k++)
                    __asm__ volatile("tlbi vae1is, %0" : : "r"(tlbi_ops[k]));
                __asm__ volatile("dsb ish\n isb" : : : "memory");
                tlbi_n = 0;
            }
            break_cont_group(pte, d, false);
        } else if ((e & 1) && (e & AP_RO) == AP_RW) {
            *pte = (e & ~AP_RW) | AP_RO;
            u64 va = pte_va(pte, d);
            tlbi_ops[tlbi_n++] = (u64)view_asid(d->view) << 48 | ((va >> 12) & 0xFFFFFFFFFFFULL);
            if (tlbi_n == 64) {
                __asm__ volatile("dsb ishst" : : : "memory");
                for (u32 k = 0; k < tlbi_n; k++)
                    __asm__ volatile("tlbi vae1is, %0" : : "r"(tlbi_ops[k]));
                __asm__ volatile("dsb ish\n isb" : : : "memory");
                tlbi_n = 0;
            }
        }
        it = next;
    }
    if (tlbi_n) {
        __asm__ volatile("dsb ishst" : : : "memory");
        for (u32 k = 0; k < tlbi_n; k++)
            __asm__ volatile("tlbi vae1is, %0" : : "r"(tlbi_ops[k]));
        __asm__ volatile("dsb ish\n isb" : : : "memory");
    }
    // Zap-on-Split any writable 2 MiB L2 Block covering this frame.
    u32 fr2m = (u32)(gpa >> 21);
    u32 it2 = rmap2m_head[fr2m];
    rmap2m_head[fr2m] = 0;
    while (it2) {
        Rmap2mNode *n = &rmap2m_nodes[it2];
        u64 *pte = rmap_pte(n->pte);
        u32 next = n->next;
        n->next = rmap2m_free;
        rmap2m_free = it2;
        rmap2m_free_count++;
        ShadowDesc *d = &desc[pool_index(pte)];
        u64 e = *pte;
        if (is_block_desc(e)) {
            *pte = 0;
            tlbi_va(view_asid(d->view), pte_va(pte, d));
            c->stat_hp_2m_splits++;
        }
        it2 = next;
    }
}

// ---- Boundary lookup: ARM pc to x86 rip ----
static inline u64 capture_code_word(u64 pc) {
    u64 w = engine_capture_code_fault(pc, PRIV_VA + OFF_CC, PRIV_VA + OFF_CC + CC_SIZE, CC_SIZE);
    return w ? w : engine_capture_code_fault(pc, PRIV_VA + OFF_CC2, PRIV_VA + OFF_CC2, CC_SIZE);
}

static BlockEntry *find_block(u64 pc) {
    u64 cc = PRIV_VA + OFF_CC;
    if ((pc < cc || pc >= cc + CC0_SIZE) && (pc < PRIV_VA + OFF_CC2 || pc >= PRIV_VA + OFF_CC2 + CC_SIZE))
        return 0;
    if ((pc >= PRIV_VA + OFF_STUBS && pc < PRIV_VA + OFF_STUBS + STUBS_RESERVED_BYTES) ||
        (pc >= PRIV_VA + OFF_STUBS_0B && pc < PRIV_VA + OFF_STUBS_0B + STUBS_RESERVED_BYTES) ||
        (pc >= PRIV_VA + OFF_STUBS2 && pc < PRIV_VA + OFF_STUBS2 + STUBS_RESERVED_BYTES))
        return 0;
    u32 word = (u32)((pc - cc) >> 2);
    BlockEntry *t = (BlockEntry *)PRIV(OFF_BLOCKS);
    bool private_part = word >= CC_PART2_WORD; // two tables, each sorted
    u64 first = private_part ? (OFF_BLOCKS2 - OFF_BLOCKS) / sizeof(BlockEntry) : 0,
        lo = first,
        hi = first + __atomic_load_n(private_part ? &c0->block_count_private : &c0->block_count, __ATOMIC_ACQUIRE);
    while (lo < hi) {
        u64 mid = (lo + hi) / 2;
        if (t[mid].arm_off <= word)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == first)
        return 0;
    BlockEntry *b = &t[lo - 1];
    return word < b->arm_off + b->arm_words ? b : 0;
}

// x86 rip of the instruction containing pc. exact is set when pc is its first word.
static inline u64 stubs_of(u64 pc) {
    if (pc >= PRIV_VA + OFF_CC2)
        return PRIV_VA + OFF_STUBS2;
    return PRIV_VA + (pc >= PRIV_VA + OFF_CC + CC_SIZE ? OFF_STUBS_0B : OFF_STUBS);
} // of the copy in pc's bank
static inline bool in_rep_stub(u64 pc) {
    u64 s = stubs_of(pc);
    return pc >= s + STUB_OFF_REP_MOVS && pc < s + STUB_OFF_REP_PAGE_END;
}
static inline bool in_x87_stub(u64 pc) {
    u64 s = stubs_of(pc);
    return pc >= s + STUB_OFF_X87_START && pc < s + STUB_OFF_X87_END;
}
static bool rep_page_site(u64 pc, bool *movs) {
    u64 s = stubs_of(pc);
    if (pc == s + STUB_OFF_REP_PAGE_MOVS_HEAD) {
        *movs = true;
        return true;
    }
    if (pc == s + STUB_OFF_REP_PAGE_STOS_HEAD) {
        *movs = false;
        return true;
    }
    return false;
}

static u64 rip_of_pc(u64 pc, bool *exact, bool *found) {
    if (in_rep_stub(pc)) { // inside a rep instruction, called from its block; the loop heads are boundaries
        bool e;
        u64 s = stubs_of(pc), rip = rip_of_pc(c->x[R_LR] - 4, &e, found);
        *exact = pc == s + STUB_OFF_REP_MOVS_HEAD || pc == s + STUB_OFF_REP_STOS_HEAD ||
                 pc == s + STUB_OFF_REP_PAGE_MOVS_HEAD || pc == s + STUB_OFF_REP_PAGE_STOS_HEAD;
        return rip;
    }
    if (in_x87_stub(pc)) { // inside an EL0 x87 stub called via bl from its block
        bool e;
        u64 rip = rip_of_pc(c->x[R_LR] - 4, &e, found);
        *exact = false;
        return rip;
    }
    BlockEntry *b = find_block(pc);
    *exact = false;
    *found = b != 0;
    if (!b)
        return 0;
    PcMap *m = (PcMap *)PRIV(OFF_PCMAP) + b->map_off;
    u32 word = (u32)((pc - (PRIV_VA + OFF_CC)) >> 2) - b->arm_off;
    u32 best = 0;
    for (u32 i = 0; i < b->map_count; i++) {
        if (m[i].arm_word <= word)
            best = i;
        else
            break;
    }
    *exact = m[best].arm_word == word;
    return b->rip + m[best].rip_off;
}

static u64 rip_here(u64 pc) {
    bool e, f;
    u64 rip = rip_of_pc(pc, &e, &f);
    if (!f)
        stop(STOP_MONITOR_FAULT, 0, c->esr, c->far, pc);
    return rip;
}

// ---- Resident 32-bit x87 & Stops ----
// Resident 32-bit mode borrows d8..d15 and w8/w9 at EL0 across blocks while keeping
// WoW64 q8..q15 backed up in me->wow64_xmm8_15 and c->x[8..9] untouched by SAVE_ALL.
static void mon_x87_leave_resident(void) {
    u32 mode = c->mon_fp_mode;
    if (mode & MON_FP_RES_X87) {
        if (!(mode & MON_FP_RELOAD_X87))
            mon_x87_spill(c->fp_d);
        c->mon_fp_mode = mode & ~(MON_FP_RES_X87 | MON_FP_RELOAD_X87);
        if (me->wow64_xmm_saved) {
            mon_xmm8_15_restore(me->wow64_xmm8_15);
            me->wow64_xmm_saved = false;
        }
    }
}

static void mon_x87_prepare_enter(void) {
    bool want = c->compat && (c->x87_mode >= X87_MODE_BALANCED) && !c0->x87_res_disabled;
    if (want) {
        if (!(c->mon_fp_mode & MON_FP_RES_X87)) {
            if (!is_legacy32() && !me->wow64_xmm_saved) {
                mon_xmm8_15_save(me->wow64_xmm8_15);
                me->wow64_xmm_saved = true;
            }
            c->mon_fp_mode |= MON_FP_RES_X87 | MON_FP_RELOAD_X87;
        }
    } else {
        mon_x87_leave_resident();
    }
}

static inline void l1_cache_clear_mine(void) {
    u64 *l1 = (u64 *)c->l1_cache_va;
    if (!l1)
        return;
    for (u32 i = 0; i < L1_CACHE_ENTRIES; i++)
        __atomic_store_n(&l1[i * 2 + 1], 0ULL, __ATOMIC_RELAXED);
}

// A stop this instruction can come back from, in hybrid mode. The state is precise at every rip passed to stop: nothing guest-visible changes
// before an instruction's last access. Stops with no rip are about the engine's own limits, and stay final.
static void irq_deliver_now(u64 rip, u32 apic_vector);
static void x87_flush_d(void);
static void x87_fast_sync(void);
static void rflags_sync_deferred(void);
static void hv_stimer_stage_handoff(void);
_Noreturn static void stop(u64 reason, u64 rip, u64 a, u64 b, u64 d) {
    if (reason == STOP_MONITOR_FAULT)
        c->req_a[5] = capture_code_word(d);
    mon_unlock_all();
    rflags_sync_deferred();
    bool resumable = c->hybrid && rip && (reason == STOP_UNTRANSLATED || reason == STOP_UNSUPPORTED || reason == STOP_FALLBACK);
    // A vector already taken from QEMU's APIC goes first. The instruction restarts on return from the handler, and the host never sits on
    // an interrupt it cannot see through a long stay on TCG.
    if (resumable && c->irq_pending && (c->rflags_sys & RF_IF) && rip != c->irq_shadow_rip) {
        irq_deliver_now(rip, 0);
        mon_restart();
    }
    x87_flush_d();
    c->hlt_boundary_next_rip = 0;
    if (resumable)
        hv_stimer_stage_handoff();
    c->req_a[0] = reason;
    c->req_a[1] = rip;
    c->req_a[2] = a;
    c->req_a[3] = b;
    c->req_a[4] = d;
    if (resumable) {
        c->req_r[0] = rip;
        hostcall(HC_FALLBACK);
        mon_resync = true;
        mon_restart();
    }
    for (;;)
        hostcall(HC_STOP);
}

void mon_bug(void) {
    stop(STOP_MONITOR_FAULT, 0, RSR(esr_el1), RSR(far_el1), RSR(elr_el1));
}

// ---- RFLAGS ----
static inline u32 parity_even(u64 v) { return !(__builtin_popcountll(v & 0xff) & 1); }

static inline u64 deopt_read_reg(u8 r, u64 saved_pf, u64 saved_af) {
    if (r == FDEOPT_REG_PF)
        return saved_pf;
    if (r == FDEOPT_REG_AF)
        return saved_af;
    return c->x[r & 15u];
}

static void rflags_sync_deferred(void) {
    if (me->deopt_synced && me->deopt_synced_elr == c->elr)
        return;
    BlockEntry *b = find_block(c->elr);
    if (!b || !(b->pad & 0xFFu))
        return;
    u32 word = (u32)((c->elr - (PRIV_VA + OFF_CC)) >> 2) - b->arm_off;
    u32 cnt = b->pad & 0xFFu;
    FlagDeopt *d = (FlagDeopt *)PRIV(OFF_FLAG_DEOPT) + (b->pad >> 8);
    u64 saved_pf = c->x[R_PF], saved_af = c->x[R_AF];
    bool matched = false;
    for (u32 j = 0; j < cnt; j++) {
        if (word >= d[j].arm_lo && word < d[j].arm_hi) {
            matched = true;
            if (d[j].op == FDEOPT_MMX_SPILL) {
                c->mm[d[j].dst & 7u] = mon_read_d28();
                c->fp_exp[d[j].dst & 7u] = 0xFFFFu;
                continue;
            }
            if (d[j].op == FDEOPT_CONST_EQ) {
                c->spsr = (c->spsr & ~(0xFULL << 28)) | (1ULL << 30) | SPSR_NZCV_C;
                c->x[R_PF] = 0;
                c->x[R_AF] = 0;
                continue;
            }
            if (d[j].op == FDEOPT_IMUL_NO_OVF) {
                c->spsr = (c->spsr & ~(SPSR_NZCV_C | (1ULL << 28))) | SPSR_NZCV_C;
                continue;
            }
            if (d[j].op == FDEOPT_IMUL) {
                u64 sv = deopt_read_reg(d[j].src, saved_pf, saved_af);
                bool ovf;
                if (d[j].sz == 8) {
                    __int128 prod = (__int128)(i64)sv * (__int128)(i64)d[j].imm;
                    ovf = (prod != (__int128)(i64)prod);
                } else {
                    i64 prod = (i64)(i32)sv * (i64)d[j].imm;
                    ovf = (prod != (i64)(i32)prod);
                }
                c->spsr = (c->spsr & ~(SPSR_NZCV_C | (1ULL << 28))) | (ovf ? (1ULL << 28) : SPSR_NZCV_C);
                continue;
            }
            if (d[j].op == FDEOPT_ROL || d[j].op == FDEOPT_ROR) {
                bool w64 = (d[j].sz == 8);
                u64 mask = w64 ? ~0ULL : 0xFFFFFFFFULL;
                int sbit = w64 ? 63 : 31;
                u64 nd = deopt_read_reg(d[j].dst, saved_pf, saved_af) & mask;
                int n = (int)((u32)d[j].imm & (u32)sbit);
                if (n == 0)
                    continue;
                u64 cf = (d[j].op == FDEOPT_ROL) ? (nd & 1ULL) : ((nd >> sbit) & 1ULL);
                u64 spsr_clr = SPSR_NZCV_C, spsr_set = !cf ? SPSR_NZCV_C : 0ULL;
                if (n == 1) {
                    u64 of = (d[j].op == FDEOPT_ROL) ? (((nd >> sbit) ^ cf) & 1ULL)
                                                     : (((nd >> sbit) ^ (nd >> (sbit - 1))) & 1ULL);
                    spsr_clr |= (1ULL << 28);
                    spsr_set |= (of << 28);
                }
                c->spsr = (c->spsr & ~spsr_clr) | spsr_set;
                continue;
            }
            bool w64 = (d[j].sz == 8);
            u64 mask = w64 ? ~0ULL : 0xFFFFFFFFULL;
            int sbit = w64 ? 63 : 31;
            u64 nd = ((d[j].flags & FDEOPT_F_MEMVAL) ? saved_pf : deopt_read_reg(d[j].dst, saved_pf, saved_af)) & mask;
            u64 s = (d[j].flags & FDEOPT_F_IMM) ? ((u64)(i64)d[j].imm & mask) : (deopt_read_reg(d[j].src, saved_pf, saved_af) & mask);
            if (d[j].op == FDEOPT_LOGIC && (d[j].flags & FDEOPT_F_CMP))
                nd = (nd & s) & mask;
            u64 cf = 0, of = 0, af = 0;
            if (d[j].op == FDEOPT_ADD) {
                u64 od = (nd - s) & mask;
                cf = (nd < od) ? 1ULL : 0ULL;
                of = ((~(od ^ s) & (od ^ nd)) >> sbit) & 1ULL;
                af = ((od ^ s ^ nd) >> 4) & 1ULL;
            } else if (d[j].op == FDEOPT_SUB) {
                u64 od = (d[j].flags & FDEOPT_F_CMP) ? nd : ((nd + s) & mask);
                if (d[j].flags & FDEOPT_F_CMP)
                    nd = (od - s) & mask;
                cf = (od < s) ? 1ULL : 0ULL;
                of = (((od ^ s) & (od ^ nd)) >> sbit) & 1ULL;
                af = ((od ^ s ^ nd) >> 4) & 1ULL;
            } else if (d[j].op == FDEOPT_INC) {
                u64 od = (nd - 1ULL) & mask;
                cf = (d[j].flags & FDEOPT_F_CF0) ? 0ULL : (!(c->spsr & SPSR_NZCV_C) ? 1ULL : 0ULL);
                of = ((~(od ^ 1ULL) & (od ^ nd)) >> sbit) & 1ULL;
                af = ((od ^ 1ULL ^ nd) >> 4) & 1ULL;
            } else if (d[j].op == FDEOPT_DEC) {
                u64 od = (nd + 1ULL) & mask;
                cf = (d[j].flags & FDEOPT_F_CF0) ? 0ULL : (!(c->spsr & SPSR_NZCV_C) ? 1ULL : 0ULL);
                of = (((od ^ 1ULL) & (od ^ nd)) >> sbit) & 1ULL;
                af = ((od ^ 1ULL ^ nd) >> 4) & 1ULL;
            } else if (d[j].op == FDEOPT_SHL || d[j].op == FDEOPT_SHR || d[j].op == FDEOPT_SAR ||
                       d[j].op == FDEOPT_SHL_CL || d[j].op == FDEOPT_SHR_CL || d[j].op == FDEOPT_SAR_CL) {
                int bits = w64 ? 64 : 32;
                bool is_cl = (d[j].op >= FDEOPT_SHL_CL && d[j].op <= FDEOPT_SAR_CL);
                int n = is_cl ? (int)(deopt_read_reg(d[j].src, saved_pf, saved_af) & (u64)(bits - 1))
                              : (int)((u32)d[j].imm & (u32)(bits - 1));
                if (n == 0)
                    continue;
                u64 ov = ((d[j].flags & FDEOPT_F_OLD_PF) ? saved_pf : deopt_read_reg(d[j].src, saved_pf, saved_af)) & mask;
                if (d[j].op == FDEOPT_SHL || d[j].op == FDEOPT_SHL_CL) {
                    nd = (ov << n) & mask;
                    cf = (ov >> (bits - n)) & 1ULL;
                    of = (is_cl || n == 1) ? (((nd >> sbit) ^ cf) & 1ULL) : 0ULL;
                } else if (d[j].op == FDEOPT_SHR || d[j].op == FDEOPT_SHR_CL) {
                    nd = ov >> n;
                    cf = (ov >> (n - 1)) & 1ULL;
                    of = (is_cl || n == 1) ? ((ov >> sbit) & 1ULL) : 0ULL;
                } else {
                    nd = (w64 ? (u64)((i64)ov >> n) : (u64)(u32)((i32)(u32)ov >> n)) & mask;
                    cf = (ov >> (n - 1)) & 1ULL;
                    of = 0ULL;
                }
            }
            u64 zf = (nd == 0) ? 1ULL : 0ULL;
            u64 sf = (nd >> sbit) & 1ULL;
            c->spsr = (c->spsr & ~(0xFULL << 28)) |
                      (sf << 31) | (zf << 30) | (!cf ? SPSR_NZCV_C : 0ULL) | (of << 28);
            c->x[R_PF] = nd & 0xFFULL;
            c->x[R_AF] = (nd & 0xFFULL) ^ (af ? 0x10ULL : 0ULL);
        }
    }
    if (matched) {
        me->deopt_synced = true;
        me->deopt_synced_elr = c->elr;
    }
}

static u64 rflags_get(void) {
    rflags_sync_deferred();
    u64 nz = c->spsr, r = c->rflags_sys;
    if (!(nz & SPSR_NZCV_C))
        r |= RF_CF;
    if (nz & (1ULL << 30))
        r |= RF_ZF;
    if (nz & (1ULL << 31))
        r |= RF_SF;
    if (nz & (1ULL << 28))
        r |= RF_OF;
    if (parity_even(c->x[R_PF]))
        r |= RF_PF;
    if ((c->x[R_AF] ^ c->x[R_PF]) & 0x10)
        r |= RF_AF;
    if (c->df < 0)
        r |= RF_DF;
    return r;
}

static void rflags_set(u64 r) {
    u64 s = c->spsr & ~(0xFULL << 28);
    if (!(r & RF_CF))
        s |= SPSR_NZCV_C;
    if (r & RF_ZF)
        s |= 1ULL << 30;
    if (r & RF_SF)
        s |= 1ULL << 31;
    if (r & RF_OF)
        s |= 1ULL << 28;
    c->spsr = s;
    c->x[R_PF] = (r & RF_PF) ? 0 : 1;
    c->x[R_AF] = c->x[R_PF] ^ (r & RF_AF);
    c->df = (r & RF_DF) ? -1 : 1;
    c->rflags_sys = (r & ~(RF_ARITH | RF_DF)) | RFLAGS_FIXED;
}

// ---- Views ----
static void view_rs_prepare(u32 idx) {
    me->rs_saved[idx] = view_rs_top(idx);
    u64 *sent = (u64 *)view_rs_top(idx);
    sent[0] = ~0ULL; // never equals a canonical return address, so popping the sentinel misses
    sent[1] = 0;
}

static void view_shared_slots_clear(u32 idx) {
    View *v = &views[idx];
    bool had_user = v->shared_slot_mask != 0;
    bool had_pt = v->shared_pt_epoch != 0;
    bool had_kern = v->kern_pml4_count != 0;
    if (!had_user && !had_pt && !had_kern)
        return;
    if (had_user) {
        v->shared_slot_mask = 0;
        for (u32 s = 0; s < 32; s++)
            v->shared_slot_key[s] = 0;
        v->shared_slot_gen++;
    }
    if (had_pt)
        v->shared_pt_epoch = 0;
    if (had_kern) {
        v->kern_pml4_count = 0;
        for (u32 s = 0; s < 4; s++) {
            v->kern_pml4_idx[s] = 0;
            v->kern_pml4_key[s] = 0;
        }
        v->kern_pml4_gen++;
    }
    for (u32 cpu = 0; cpu < c0->vcpu_count; cpu++) {
        EngineCtx *ec = (EngineCtx *)(PRIV_VA + OFF_CTX + (u64)cpu * CTX_SLOT);
        if (ec->view == idx) {
            if (had_user)
                __atomic_store_n(&ec->shared_slot_active, 0, __ATOMIC_RELEASE);
            if (had_pt)
                __atomic_store_n(&ec->shared_pt_epoch, 0, __ATOMIC_RELEASE);
            if (had_kern)
                __atomic_store_n(&ec->kern_pml4_active, 0, __ATOMIC_RELEASE);
        }
    }
}

static bool view_kern_pml4_set(View *v, u32 pml4_idx, u32 key) {
    if (v->cpl != 0 || pml4_idx < 256 || pml4_idx >= 512 || !key)
        return false;
    u32 idx = (u32)(v - views);
    u32 slot = 4;
    for (u32 s = 0; s < v->kern_pml4_count; s++) {
        if (v->kern_pml4_idx[s] == pml4_idx) {
            slot = s;
            break;
        }
    }
    if (slot == 4) {
        if (v->kern_pml4_count >= 4)
            return false;
        slot = v->kern_pml4_count++;
    }
    if (v->kern_pml4_idx[slot] == pml4_idx && v->kern_pml4_key[slot] == key) {
        if (c->view == idx && (!c->kern_pml4_active || c->kern_pml4_idx[slot] != pml4_idx || c->kern_pml4_key[slot] != key)) {
            for (u32 s = 0; s < 4; s++) {
                c->kern_pml4_idx[s] = v->kern_pml4_idx[s];
                c->kern_pml4_key[s] = v->kern_pml4_key[s];
            }
            __atomic_store_n(&c->kern_pml4_active, 1, __ATOMIC_RELEASE);
        }
        return true;
    }
    v->kern_pml4_idx[slot] = pml4_idx;
    v->kern_pml4_key[slot] = key;
    v->kern_pml4_gen++;
    for (u32 cpu = 0; cpu < c0->vcpu_count; cpu++) {
        EngineCtx *ec = (EngineCtx *)(PRIV_VA + OFF_CTX + (u64)cpu * CTX_SLOT);
        if (ec->view == idx) {
            if (!ec->kern_pml4_active) {
                for (u32 s = 0; s < 4; s++) {
                    ec->kern_pml4_idx[s] = v->kern_pml4_idx[s];
                    ec->kern_pml4_key[s] = v->kern_pml4_key[s];
                }
                __atomic_store_n(&ec->kern_pml4_active, 1, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&ec->kern_pml4_key[slot], key, __ATOMIC_RELEASE);
                __atomic_store_n(&ec->kern_pml4_idx[slot], pml4_idx, __ATOMIC_RELEASE);
            }
        }
    }
    return true;
}

static void view_shared_slot_set(View *v, u32 slot, u32 key) {
    if (v->cpl != 3 || slot >= 31 || !key)
        return;
    u32 idx = (u32)(v - views);
    if (v->shared_slot_key[slot] == key && (v->shared_slot_mask & (1u << slot))) {
        if (c->view == idx && (!c->shared_slot_active || c->shared_slot_key[slot] != key)) {
            for (u32 s = 0; s < 32; s++)
                c->shared_slot_key[s] = v->shared_slot_key[s];
            __atomic_store_n(&c->shared_slot_active, 1, __ATOMIC_RELEASE);
        }
        return;
    }
    v->shared_slot_key[slot] = key;
    v->shared_slot_mask |= (1u << slot);
    v->shared_slot_gen++;
    for (u32 cpu = 0; cpu < c0->vcpu_count; cpu++) {
        EngineCtx *ec = (EngineCtx *)(PRIV_VA + OFF_CTX + (u64)cpu * CTX_SLOT);
        if (ec->view == idx) {
            if (!ec->shared_slot_active) {
                for (u32 s = 0; s < 32; s++)
                    ec->shared_slot_key[s] = v->shared_slot_key[s];
                __atomic_store_n(&ec->shared_slot_active, 1, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&ec->shared_slot_key[slot], key, __ATOMIC_RELEASE);
            }
        }
    }
}

static void view_shared_pt_set(View *v, u64 rip, u32 key) {
    if (v->cpl != 3 || !key || !engine_shared_user_pt_address(rip))
        return;
    u32 idx = (u32)(v - views);
    if (!v->shared_pt_epoch) {
        u32 ep = ++shared_pt_epoch_seq;
        if (ep >= (1u << 18)) {
            for (u32 i = 0; i < view_count; i++)
                views[i].shared_pt_epoch = 0;
            for (u32 cpu = 0; cpu < c0->vcpu_count; cpu++) {
                EngineCtx *ec = (EngineCtx *)(PRIV_VA + OFF_CTX + (u64)cpu * CTX_SLOT);
                __atomic_store_n(&ec->shared_pt_epoch, 0, __ATOMIC_RELEASE);
                for (u32 k = 0; k < 256; k++)
                    ec->shared_pt_cache[k] = 0;
            }
            ep = shared_pt_epoch_seq = 1;
        }
        v->shared_pt_epoch = ep;
        for (u32 cpu = 0; cpu < c0->vcpu_count; cpu++) {
            EngineCtx *ec = (EngineCtx *)(PRIV_VA + OFF_CTX + (u64)cpu * CTX_SLOT);
            if (ec->view == idx)
                __atomic_store_n(&ec->shared_pt_epoch, ep, __ATOMIC_RELEASE);
        }
    }
    if (c->view == idx) {
        u32 slot2m = (u32)((rip - SHARED_USER_BASE) >> 21);
        u64 entry = ((u64)((v->shared_pt_epoch << 14) | slot2m) << 32) | (u64)key;
        __atomic_store_n(&c->shared_pt_cache[slot2m & 255u], entry, __ATOMIC_RELEASE);
        if (c->shared_pt_epoch != v->shared_pt_epoch)
            __atomic_store_n(&c->shared_pt_epoch, v->shared_pt_epoch, __ATOMIC_RELEASE);
    }
}

static u64 shared_hash_lookup(u32 key, u64 rip) {
    const SharedHashEntry *t = (const SharedHashEntry *)PRIV(OFF_SHARED_HASH);
    u32 h;
    u64 hk = rip ^ ((u64)key << 40);
    __asm__ volatile(".arch_extension crc\n crc32cx %w0, wzr, %x1" : "=r"(h) : "r"(hk));
    h &= (u32)(SHARED_HASH_ENTRIES - 1);
    for (u32 n = 0; n < SHARED_HASH_ENTRIES; n++, h = (h + 1) & (u32)(SHARED_HASH_ENTRIES - 1)) {
        u64 seq1 = __atomic_load_n(&t[h].seq, __ATOMIC_ACQUIRE);
        u64 erip = __atomic_load_n(&t[h].rip, __ATOMIC_ACQUIRE);
        if (!erip)
            return 0;
        if (erip == rip && __atomic_load_n(&t[h].key, __ATOMIC_RELAXED) == key) {
            if (seq1 & 1ULL)
                return 0;
            u64 arm = __atomic_load_n(&t[h].arm, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&t[h].seq, __ATOMIC_RELAXED) == seq1 &&
                __atomic_load_n(&t[h].rip, __ATOMIC_RELAXED) == rip &&
                __atomic_load_n(&t[h].key, __ATOMIC_RELAXED) == key)
                return arm;
            return 0;
        }
    }
    return 0;
}

static void view_build(u32 idx, u64 key, u32 cpl) {
    View *v = &views[idx];
    v->cr3 = key;
    v->cpl = cpl;
    v->stale_pin = 0;
    v->ring_peer = 0;
    v->pin_count = 0;
    v->shared_slot_mask = 0;
    v->shared_pt_epoch = 0;
    for (u32 s = 0; s < 32; s++)
        v->shared_slot_key[s] = 0;
    v->kern_pml4_count = 0;
    for (u32 s = 0; s < 4; s++) {
        v->kern_pml4_idx[s] = 0;
        v->kern_pml4_key[s] = 0;
    }
    bool leg32 = view_is_legacy32(cpl);
    u64 r0_gt = leg32 ? (key & ~0xfffULL) : (key & X_ADDR);
    u64 r1_gt = leg32 ? ~0ULL : (key & X_ADDR);
    u32 r0 = pool_alloc(idx, 3, r0_gt, 0);
    u32 r1 = pool_alloc(idx, 3, r1_gt, 0xFFFF000000000000ULL); // upper half of the same guest table (unused in legacy32)
    v->root0 = (u64)pool_page(r0);
    v->root1 = (u64)pool_page(r1);
    ((u64 *)v->root0)[(PRIV_VA >> 39) & 0x1ff] = hole_entry_priv;
    ((u64 *)v->root0)[(RAM_ALIAS_VA >> 39) & 0x1ff] = hole_entry_ram;
    v->ttbr0 = VA_TO_IPA(v->root0) | (u64)view_asid(idx) << 48;
    v->ttbr1 = VA_TO_IPA(v->root1);
    v->hash_va = PRIV_VA + OFF_HASH + (u64)idx * HASH_BYTES;
    view_rs_prepare(idx);
    // The monitor is about to fetch through this root. Unlike a guest access, a walk that sees the private slot before these stores reach memory can't refault
    // and retry: it is a fatal instruction abort at EL1.
    __asm__ volatile("dsb ishst");
    __atomic_store_n(&v->valid, 1, __ATOMIC_RELEASE);
}


static void zap_table(u32 idx);
static void reset_all_return_stacks(void);
static inline u32 view_asid(u32 v);

static inline u32 active_kpins(void) { return c0->vcpu_count <= 8 ? KPIN_N : 2; }
static inline u32 active_upins(void) { return c0->vcpu_count <= 8 ? UPIN_N : 2; }

static void flush_pending_view_drops(void) {
    u32 n = me->pending_drop_count;
    if (!n)
        return;
    me->pending_drop_count = 0;
    for (u32 i = 0; i < n; i++) {
        u32 vid = me->pending_drops[i];
        c->req_a[0] = vid;
        hostcall(HC_VIEW_DROP);
        __atomic_store_n(&views[vid].valid, 0, __ATOMIC_RELEASE);
    }
}

// Takes the least recently used view for reuse, or returns MAX_VIEWS if none may go. A view that keeps a shared kernel domain's marks stays.
static inline bool view_pinned(u32 idx) {
    return views[idx].pin_count != 0;
}

static void view_drop(u32 best);

static bool keepers_release_stale(void);

static u32 view_evict(void) {
    u32 best = MAX_VIEWS;
    for (u32 i = 0; i < view_count; i++) {
        if (views[i].valid != 1 || views[i].keeper || views[i].pin_count || i == c->view)
            continue;
        if (best != MAX_VIEWS && views[i].last_used >= views[best].last_used)
            continue;
        best = i;
    }
    if (best == MAX_VIEWS)
        return best;
    view_drop(best);
    return best;
}

static void view_drop(u32 best) {
    __atomic_fetch_add(&pt_write_seq, 1, __ATOMIC_RELEASE);
    __atomic_fetch_add(&shadow_evict_seq, 1, __ATOMIC_RELEASE);
    View *v = &views[best];
    if (v->stale_pin) {
        v->stale_pin = 0;
        __atomic_fetch_sub(&pin_stale_count, 1, __ATOMIC_RELEASE);
    }
    c->stat_view_evictions++;
    // Code marks need no invalidation one by one: the host drops all the view's own blocks together.
    evicting = true;
    zap_table(pool_index((void *)v->root0));
    zap_table(pool_index((void *)v->root1));
    evicting = false;
    __asm__ volatile("dsb ishst\n tlbi aside1is, %0\n dsb ish\n isb" : : "r"((u64)view_asid(best) << 48));
    view_shared_slots_clear(best);
    __atomic_store_n(&v->ring_peer, 0, __ATOMIC_RELEASE);
    for (u32 i = 0; i < view_count; i++)
        if (__atomic_load_n(&views[i].ring_peer, __ATOMIC_RELAXED) == best + 1u)
            __atomic_store_n(&views[i].ring_peer, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&v->rs_gen, 1, __ATOMIC_RELEASE);
    __atomic_add_fetch(&l1_recycle_gen, 1, __ATOMIC_RELEASE);
    if (smp && me->pending_drop_count < 8) {
        // Reserve slot as dropping (valid == 2) and run HC_VIEW_DROP after mon_unlock()
        // so host translatorLock waits never serialize other vCPUs on mon_lock.
        __atomic_store_n(&v->valid, 2, __ATOMIC_RELEASE);
        me->pending_drops[me->pending_drop_count++] = best;
    } else {
        c->req_a[0] = best;
        hostcall(HC_VIEW_DROP);
        __atomic_store_n(&v->valid, 0, __ATOMIC_RELEASE);
    }
}

// zap_why, for the tally: what the next zaps are for
static void zap_entry(u64 *e, const ShadowDesc *d);

// Every path that allocates shadow tables comes through here first, while it holds no pointer into them. Old views go first; if the running
// view and the keepers fill the pool alone, their shadows are dropped and refill on demand, and their translations go with their marks.
static void shadow_drop_all(void) {
    __atomic_fetch_add(&pt_write_seq, 1, __ATOMIC_RELEASE);
    __atomic_fetch_add(&shadow_evict_seq, 1, __ATOMIC_RELEASE);
    for (u32 i = 0; i < view_count; i++) {
        if (views[i].valid != 1)
            continue;
        ShadowDesc *d0 = &desc[pool_index((void *)views[i].root0)], *d1 = &desc[pool_index((void *)views[i].root1)];
        for (int n = 0; n < 256; n++) {
            u64 *r0 = (u64 *)views[i].root0 + n, *r1 = (u64 *)views[i].root1 + 256 + n;
            if (*r0)
                zap_entry(r0, d0);
            if (*r1)
                zap_entry(r1, d1);
        }
    }
    for (u32 g = 0; g < HOSTMEM_LEAF_L1_WORDS; g++) {
        u64 l1 = hostmem_leaf_l1[g];
        if (!l1)
            continue;
        hostmem_leaf_l1[g] = 0;
        while (l1) {
            u32 sub = (u32)__builtin_ctzll(l1);
            l1 &= l1 - 1;
            hostmem_leaf_bits[(g << 6) + sub] = 0;
        }
    }
    tlbi_all();
    reset_all_return_stacks();
}

// Targeted zap of ONLY shadow L0 PTEs pointing into the virtio-gpu hostmem bounce arena / BAR4 window.
// Preserves all guest RAM shadow page tables, rmap tracking, and return stacks across all views.
static void shadow_drop_hostmem(void) {
    LOCK_REQUIRED();
    u64 arena_end = __atomic_load_n(&c0->hostmem_arena_end, __ATOMIC_ACQUIRE);
    u64 arena_base = arena_end ? __atomic_load_n(&c0->hostmem_arena_base, __ATOMIC_ACQUIRE) : 0;
    u64 hm_end = __atomic_load_n(&c0->hostmem_remap_end, __ATOMIC_ACQUIRE);
    u64 hm_base = hm_end ? __atomic_load_n(&c0->hostmem_remap_base, __ATOMIC_ACQUIRE) : 0;
    bool zapped_any = false;
    for (u32 g = 0; g < HOSTMEM_LEAF_L1_WORDS; g++) {
        u64 l1 = hostmem_leaf_l1[g];
        if (!l1)
            continue;
        hostmem_leaf_l1[g] = 0;
        while (l1) {
            u32 sub = (u32)__builtin_ctzll(l1);
            l1 &= l1 - 1;
            u32 w = (g << 6) + sub;
            u64 bits = hostmem_leaf_bits[w];
            if (!bits)
                continue;
            hostmem_leaf_bits[w] = 0;
            while (bits) {
                u32 bit = (u32)__builtin_ctzll(bits);
                bits &= bits - 1;
                u32 idx = (w << 6) + bit;
                if (idx >= pool_next)
                    continue;
                ShadowDesc *d = &desc[idx];
                u64 *leaf = pool_page(idx);
                if (d->level != 0 || !d->parent || !is_table_desc(*d->parent) ||
                    (*d->parent & PTE_ADDR) != VA_TO_IPA((u64)leaf))
                    continue;
                for (u32 j = 0; j < 512; j++) {
                    u64 v = leaf[j];
                    if (!(v & 1))
                        continue;
                    u64 pa = v & PTE_ADDR;
                    bool is_hm = (arena_end && pa >= arena_base && pa < arena_end) ||
                                 (hm_end && pa >= hm_base && pa < hm_end);
                    if (!is_hm)
                        continue;
                    leaf[j] = v & PTE_X_MARK;
                    zapped_any = true;
                }
            }
        }
    }
    if (zapped_any)
        tlbi_all();
}

static void pool_reclaim(void) {
    LOCK_REQUIRED();
    u32 limit = c->pool_limit ? c->pool_limit : POOL_PAGES;
    if (pool_free_count + (limit > pool_next ? limit - pool_next : 0) < POOL_MARGIN)
        pool_drain_all_slabs();
    if (!rmap_free && rmap_next + 4096 >= RMAP_NODES)
        rmap_drain_all_slabs();
    while (pool_free_count + (limit > pool_next ? limit - pool_next : 0) < POOL_MARGIN ||
           (!rmap_free && rmap_next + 4096 >= RMAP_NODES)) {
        c->stat_pool_reclaim++;
        zap_why = KILL_RECLAIM;
        if (view_evict() != MAX_VIEWS)
            continue;
        shadow_drop_all();
        if (pool_free_count + (limit > pool_next ? limit - pool_next : 0) < POOL_MARGIN ||
            (!rmap_free && rmap_next + 4096 >= RMAP_NODES))
            stop(STOP_SHADOW_FULL, 0, 2, pool_free_count, 0);
    }
}

static View *view_find_locked(u64 cr3_key, u32 cpl) {
    static u16 hints[4096]; // the last view found under this hash, so that a guest crossing tables at every syscall doesn't scan them all under the lock
    for (;;) {
        u16 *hint = &hints[(cr3_key >> 12 ^ cr3_key >> 24 ^ ((cr3_key >> 5) & 0x7f) ^ cpl * 37) & 4095];
        View *hinted = &views[*hint];
        if (hinted->cr3 == cr3_key && hinted->cpl == cpl && hinted->valid == 1)
            return hinted;
        for (u32 i = 0; i < view_count; i++)
            if (views[i].cr3 == cr3_key && views[i].cpl == cpl && views[i].valid == 1) {
                *hint = (u16)i;
                return &views[i];
            }
        pool_reclaim();
        u32 idx = MAX_VIEWS;
        for (u32 i = 0; i < view_count; i++)
            if (__atomic_load_n(&views[i].valid, __ATOMIC_ACQUIRE) == 0) {
                idx = i;
                break;
            }
        if (idx == MAX_VIEWS) {
            if (view_count < MAX_VIEWS) {
                idx = view_count++;
            } else {
                idx = view_evict();
                if (idx == MAX_VIEWS && keepers_release_stale())
                    idx = view_evict();
                if (idx == MAX_VIEWS) {
                    if (smp) {
                        bool any_dropping = false;
                        for (u32 i = 0; i < view_count; i++)
                            if (__atomic_load_n(&views[i].valid, __ATOMIC_ACQUIRE) == 2) {
                                any_dropping = true;
                                break;
                            }
                        if (any_dropping && me->lock_depth == 1) {
                            mon_unlock();
                            hostcall(HC_YIELD);
                            mon_lock();
                            me->lock_site = 1;
                            continue;
                        }
                    }
                    stop(STOP_UNSUPPORTED, 0, 2, 0, 0); // every view is a keeper or running
                }
                if (views[idx].valid == 2) {
                    if (smp && me->lock_depth == 1) {
                        // Drop mon_lock so HC_VIEW_DROP(idx) runs unlocked, then re-acquire and re-check.
                        mon_unlock();
                        mon_lock();
                        me->lock_site = 1;
                        continue;
                    }
                    flush_pending_view_drops();
                }
            }
        }
        view_build(idx, cr3_key, cpl);
        *hint = (u16)idx;
        return &views[idx];
    }
}

static inline View *view_pin_fast(u64 cr3_key, u32 cpl) {
    bool user = (cpl & 3) == 3;
    u32 *pins = user ? me->upin : me->kpin;
    u32 *ages = user ? me->upin_age : me->kpin_age;
    u32 *hintp = user ? &me->upin_hint : &me->kpin_hint;
    u32 n = user ? active_upins() : active_kpins();
    u32 h = *hintp;
    if (h < n) {
        u32 p = pins[h];
        if (p) {
            View *v = &views[p - 1];
            if (v->cr3 == cr3_key && v->cpl == cpl) {
                ages[h] = ++me->pin_clock;
                return v;
            }
        }
    }
    for (u32 j = 0; j < n; j++) {
        u32 p = pins[j];
        if (p) {
            View *v = &views[p - 1];
            if (v->cr3 == cr3_key && v->cpl == cpl) {
                ages[j] = ++me->pin_clock;
                *hintp = j;
                return v;
            }
        }
    }
    return 0;
}

static void view_activate(View *v, bool need_isb);

// Select, pin (evicting LRU slot if full), and optionally activate+isb under one mon_lock critical section.
static View *view_pin_miss(u64 cr3_key, u32 cpl, bool activate) {
    mon_lock();
    me->lock_site = 1;
    View *v = view_find_locked(cr3_key, cpl);
    u32 vi1 = (u32)(v - views) + 1;
    bool user = (cpl & 3) == 3;
    u32 *pins = user ? me->upin : me->kpin;
    u32 *ages = user ? me->upin_age : me->kpin_age;
    u32 n = user ? active_upins() : active_kpins();
    u32 slot = n;
    for (u32 j = 0; j < n; j++) {
        if (pins[j] == vi1) {
            slot = j;
            break;
        }
        if (!pins[j] && slot == n)
            slot = j;
    }
    if (slot == n) {
        u32 cur1 = c->view + 1;
        u32 best_j = 0;
        u32 best_age = ~0U;
        for (u32 j = 0; j < n; j++) {
            if (!activate && pins[j] == cur1)
                continue; // never unpin the currently-active root while still running on it
            if (ages[j] <= best_age) {
                best_age = ages[j];
                best_j = j;
            }
        }
        slot = best_j;
        if (pins[slot]) {
            static u64 unpin_stamp;
            views[pins[slot] - 1].last_used = ++unpin_stamp;
        }
    }
    u32 old_vi1 = pins[slot];
    if (old_vi1 != vi1) {
        if (old_vi1)
            views[old_vi1 - 1].pin_count--;
        views[vi1 - 1].pin_count++;
        pins[slot] = vi1;
    }
    ages[slot] = ++me->pin_clock;
    if (activate) {
        view_activate(v, true);
    }
    mon_unlock();
    return v;
}

// A pinned view can't go away, so hot context switches and CPL changes touch nothing shared and stay off mon_lock.
static View *view_find(u64 cr3_key, u32 cpl) {
    View *v = view_pin_fast(cr3_key, cpl);
    if (v)
        return v;
    return view_pin_miss(cr3_key, cpl, false);
}

// The view that keeps code marks for a shared kernel domain: whichever view first translated from it. It is not evicted, so a write to a
// kernel PTE always meets a mark, however many views have come and gone. Shortcut: a fixed table, more slots than kernels use.
#define MAX_DOMAIN_KEEPERS 64u
static struct {
    u64 target;
    u32 view;
} domain_keepers[MAX_DOMAIN_KEEPERS];
static u32 domain_keeper_count;
static View *domain_keeper(u64 pml4e_target, View *requester) {
    for (u32 i = 0; i < domain_keeper_count; i++)
        if (domain_keepers[i].target == pml4e_target)
            return &views[domain_keepers[i].view];
    if (domain_keeper_count == MAX_DOMAIN_KEEPERS)
        stop(STOP_UNSUPPORTED, 0, 16, pml4e_target, 0);
    domain_keepers[domain_keeper_count].target = pml4e_target;
    domain_keepers[domain_keeper_count].view = (u32)(requester - views);
    domain_keeper_count++;
    requester->keeper = 1;
    return requester;
}

// Bit 6 (64u): set only when an AVX-capable VM currently has AVX disabled (CR4.OSXSAVE=0 or XCR0[2:1]!=3),
// keeping steady-state AVX-enabled views and non-AVX VMs at v->cpl == 0 / 3 for shared-domain lookups.
static inline bool view_avx_disabled(void) {
    return c->avx_cap != 0 && !((c->cr4 & (1ULL << 18)) != 0 && (c->xcr0 & 6ULL) == 6ULL);
}

static inline u32 view_mode(void) {
    return c->cpl | (c->compat ? 4u : 0u) | ((c->cpl == 0 && !(c->cr0 & (1ULL << 16))) ? 8u : 0u) |
           (is_legacy32() ? 16u : 0u) | (is_pae32() ? 32u : 0u) | (view_avx_disabled() ? 64u : 0u);
}
// The table alone: shadows are always in step, so a PCID separates nothing here, and XNU gives one address space a PCID per CPU, which would be a view per CPU.
// In 32-bit PAE, CR3 is 32-byte aligned and multiple 32-bit processes can share one 4 KiB page for their 32-byte PDPTs.
static inline u64 cr3_key(u64 cr3) {
    return is_pae32() ? (cr3 & 0xffffffe0ULL) : (is_legacy32() ? (cr3 & 0xfffff000ULL) : (cr3 & X_ADDR));
}

static View *view_current(void) { return &views[c->view]; }

static u32 asid_find(void) {
    for (u32 n = 0; n < 255; n++) {
        u32 a = (asid_next + n - 1) % 255 + 1;
        if (!(asid_map[a >> 6] >> (a & 63) & 1))
            return a;
    }
    return 0;
}
static void asid_rollover(void) {
    for (u32 i = 0; i < 4; i++)
        asid_map[i] = 0;
    u32 n = smp ? c0->vcpu_count : 1;
    for (u32 i = 0; i < n; i++) {
        u64 a = __atomic_exchange_n(&asid_active[i], 0, __ATOMIC_RELAXED);
        if (!a) // it has not switched since the last rollover: still running what it ran then
            a = asid_reserved[i];
        if (a)
            asid_map[(a & ASID8_MASK) >> 6] |= 1ULL << (a & 63);
        asid_reserved[i] = a;
    }
    tlbi_all();
}
static u64 asid_new(View *v) {
    LOCK_REQUIRED();
    u64 asid = v->asid_id, gen = asid_gen;
    if (asid) {
        u64 fresh = gen | (asid & ASID8_MASK);
        bool reserved = false;
        u32 n = smp ? c0->vcpu_count : 1;
        for (u32 i = 0; i < n; i++)
            if (asid_reserved[i] == asid) { // a vCPU was running it at the rollover: it stays this view's
                asid_reserved[i] = fresh;
                reserved = true;
            }
        if (reserved)
            return fresh;
        u32 a = (u32)(asid & ASID8_MASK);
        if (!(asid_map[a >> 6] >> (a & 63) & 1)) { // nobody took it this generation, and the rollover flushed it
            asid_map[a >> 6] |= 1ULL << (a & 63);
            return fresh;
        }
    }
    u32 a = asid_find();
    if (!a) {
        gen += ASID_GEN_ONE;
        __atomic_store_n(&asid_gen, gen, __ATOMIC_RELAXED);
        asid_rollover();
        a = asid_find();
        if (!a) // more vCPUs than ASIDs
            stop(STOP_UNSUPPORTED, 0, 18, 0, 0);
    }
    asid_map[a >> 6] |= 1ULL << (a & 63);
    asid_next = a + 1;
    return gen | a;
}
// v's ASID for this vCPU's TTBR0, current in this generation. Without mon_lock when v already has one.
static u32 asid_switch(View *v) {
    if (!asid8)
        return (u32)(v - views) + 1;
    u32 cpu = cpu_index();
    u64 a = __atomic_load_n(&v->asid_id, __ATOMIC_ACQUIRE);
    u64 old = __atomic_load_n(&asid_active[cpu], __ATOMIC_RELAXED);
    // The exchange in asid_rollover and this compare-exchange are on the same word: either the rollover sees a and keeps it,
    // or this fails and takes the lock.
    if (old && a && !((a ^ __atomic_load_n(&asid_gen, __ATOMIC_RELAXED)) >> 8) &&
        __atomic_compare_exchange_n(&asid_active[cpu], &old, a, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return (u32)(a & ASID8_MASK);
    mon_lock();
    a = v->asid_id;
    if (!a || ((a ^ asid_gen) >> 8)) {
        a = asid_new(v);
        __atomic_store_n(&v->asid_id, a, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&asid_active[cpu], a, __ATOMIC_RELAXED);
    mon_unlock();
    return (u32)(a & ASID8_MASK);
}
static inline u64 view_ttbr0(View *v, u32 asid) { return (v->ttbr0 & ~(0xFFFFULL << 48)) | (u64)asid << 48; }

static void view_activate(View *v, bool need_isb) {
    View *old = view_current();
    if (old == v)
        return;
    ShadowDesc *dr0 = &desc[pool_index((void *)v->root0)];
    if (__atomic_load_n(&dr0->writes, __ATOMIC_RELAXED))
        __atomic_store_n(&dr0->writes, 0u, __ATOMIC_RELAXED);
    u32 asid = asid_switch(v); // first: it may take mon_lock, whose release can run deferred work
    u32 vi = (u32)(v - views);
    if (((u64 *)v->root0)[(PRIV_VA >> 39) & 0x1ff] != hole_entry_priv) // caught here, a stomped root is a stop with a name and not an abort at EL1
        stop(STOP_UNSUPPORTED, 0, 17, vi, ((u64 *)v->root0)[(PRIV_VA >> 39) & 0x1ff]);
    me->rs_saved[old - views] = c->x[R_RS];
    u32 vgen = __atomic_load_n(&v->rs_gen, __ATOMIC_ACQUIRE);
    if (!me->rs_saved[vi]) { // built by another vCPU
        view_rs_prepare(vi);
        me->rs_gen_seen[vi] = vgen;
    } else if (me->rs_gen_seen[vi] != vgen) {
        me->rs_saved[vi] = view_rs_top(vi);
        me->rs_gen_seen[vi] = vgen;
    }
    c->x[R_RS] = me->rs_saved[vi];
    c->rs_top = view_rs_top(vi);
    c->x[R_HASH] = v->hash_va;
    c->view = vi;
    if ((v->cpl & 3u) == 3u) {
        u64 lg = __atomic_load_n(&l1_recycle_gen, __ATOMIC_ACQUIRE);
        if (lg != me->l1_gen) {
            l1_cache_clear_mine();
            me->l1_gen = lg;
        }
    }
    if (v->cpl == 3 && v->shared_slot_mask) {
        u32 sgen = v->shared_slot_gen;
        if (me->last_shared_view != vi + 1 || me->last_shared_gen != sgen) {
            for (u32 s = 0; s < 32; s++)
                c->shared_slot_key[s] = v->shared_slot_key[s];
            me->last_shared_view = vi + 1;
            me->last_shared_gen = sgen;
        }
        if (c->shared_slot_active != 1)
            c->shared_slot_active = 1;
    } else if (c->shared_slot_active != 0) {
        c->shared_slot_active = 0;
    }
    u32 want_pt_epoch = (v->cpl == 3) ? v->shared_pt_epoch : 0;
    if (c->shared_pt_epoch != want_pt_epoch)
        c->shared_pt_epoch = want_pt_epoch;
    if (v->cpl == 0 && v->kern_pml4_count) {
        u32 kgen = v->kern_pml4_gen;
        if (me->last_kern_view != vi + 1 || me->last_kern_gen != kgen) {
            for (u32 s = 0; s < 4; s++) {
                c->kern_pml4_idx[s] = v->kern_pml4_idx[s];
                c->kern_pml4_key[s] = v->kern_pml4_key[s];
            }
            me->last_kern_view = vi + 1;
            me->last_kern_gen = kgen;
        }
        if (c->kern_pml4_active != 1)
            c->kern_pml4_active = 1;
    } else if (c->kern_pml4_active != 0) {
        c->kern_pml4_active = 0;
    }
    WSR(ttbr0_el1, view_ttbr0(v, asid));
    if (old->ttbr1 != v->ttbr1)
        WSR(ttbr1_el1, v->ttbr1);
    if (need_isb)
        __asm__ volatile("isb" : : : "memory");
}

// A cached CPL change leaves both views pinned and needs no shared lock.
// Replacing/rotating a pin is different: another CPU can retire the old root
// after view_find drops its pin, while this CPU still fetches monitor code
// through it. Keep selection, pin publication and the hardware TTBR switch in
// one retirement-critical section. The recursive inner lock remains balanced.
static void view_unpin_mine(u32 vid);
static void view_release_keeper(u32 vid);
static void view_drain_stale_pins(void);

static void view_switch(u64 key, u32 mode) {
    view_drain_stale_pins();
    View *v = view_pin_fast(key, mode);
    if (v) {
        view_activate(v, false);
        return;
    }
    view_pin_miss(key, mode, true);
}

static void reset_my_return_stacks(void) {
    for (u32 i = 0; i < view_count; i++) {
        if (me->rs_saved[i])
            me->rs_saved[i] = view_rs_top(i);
        me->rs_gen_seen[i] = __atomic_load_n(&views[i].rs_gen, __ATOMIC_ACQUIRE);
    }
    c->x[R_RS] = c->rs_top;
    l1_cache_clear_mine();
    me->l1_gen = __atomic_load_n(&l1_recycle_gen, __ATOMIC_ACQUIRE);
    me->lstar_arm = 0;
    me->sysenter_arm = 0;
    me->pf_arm = 0;
    me->irq_arm = 0;
    memset(me->jcache, 0, sizeof(me->jcache));
}
static void reset_all_return_stacks(void) {
    reset_my_return_stacks();
    if (smp)
        me->rs_epoch = __atomic_add_fetch(&rs_epoch_shared, 1, __ATOMIC_RELAXED);
}

// ---- Shadow fill ----
static inline bool chunk_2m_clean_ram(u64 base_gpa) {
    if ((base_gpa & 0x1fffffULL) != 0 || base_gpa + (2ULL << 20) > c->ram_size)
        return false;
    const u64 *p = (const u64 *)&page_info[base_gpa >> 12];
    const u64 mask = 0x0F0F0F0F0F0F0F0FULL;
    const u64 want = 0x0404040404040404ULL; // PI_RAM only (no PI_CODE, PI_PT, PI_DIRECT)
    for (u32 k = 0; k < 64; k++) {
        if ((p[k] & mask) != want)
            return false;
    }
    return true;
}

static inline bool chunk_64k_clean_ram(u64 base_gpa) {
    if ((base_gpa & 0xffffULL) != 0 || base_gpa + 65536ULL > c->ram_size)
        return false;
    const u64 *p = (const u64 *)&page_info[base_gpa >> 12];
    const u64 mask = 0x0F0F0F0F0F0F0F0FULL;
    const u64 want = 0x0404040404040404ULL;
    return (p[0] & mask) == want && (p[1] & mask) == want;
}

static u64 *shadow_slot(View *v, u64 va, const Walk *w, int leaf_level_target, u64 **parent_out) {
    if (w->walk_mode != 0)
        va = (u32)va;
    bool high = va >> 47;
    u64 table_va = high ? v->root1 : v->root0;
    u32 vi = (u32)(v - views);
    (void)parent_out;
    for (int level = 3; level > leaf_level_target; level--) {
        u64 *t = (u64 *)table_va;
        u64 *e = &t[(va >> (12 + 9 * level)) & 0x1ff];
        if (level == 1 && is_block_desc(*e)) {
            // Break-Before-Make Zap-on-Split of an existing 2 MiB L2 Block before allocating L0 child table.
            u64 old_blk = *e;
            if ((old_blk & AP_RO) == AP_RW && (old_blk & PTE_ADDR) < c->ram_size)
                rmap2m_remove(old_blk & PTE_ADDR, e);
            *e = 0;
            tlbi_va(view_asid(vi), va & ~0x1fffffULL);
            c->stat_hp_2m_splits++;
        }
        if (!(*e & 1)) {
            int child = level - 1;
            // The child mirrors the guest table this entry points at. Below a large page there is none: it is a fracture.
            u64 gt;
            if (w->walk_mode == 1) { // pae32
                if (level == 3)
                    gt = ~0ULL;
                else if (level == 2)
                    gt = w->read[2] & X_ADDR;
                else
                    gt = w->leaf_level == 0 ? (w->read[1] & X_ADDR) : ~0ULL;
            } else if (w->walk_mode == 2) { // nonpae32
                if (level == 3)
                    gt = ~0ULL;
                else if (level == 2)
                    gt = v->cr3 & 0xfffff000ULL;
                else
                    gt = w->leaf_level == 0 ? (w->read[1] & 0xfffff000ULL) : ~0ULL;
            } else {
                gt = level > w->leaf_level ? (w->read[level] & X_ADDR) : ~0ULL; // what the walk read: the live entry may be gone already
            }
            u64 mask = ~((1ULL << (12 + 9 * (child + 1))) - 1);
            u64 base = va & mask;
            u32 idx = pool_alloc(vi, (u32)child, gt, base);
            desc[idx].parent = e;
            desc[idx].writes = 0;
            if (gt != ~0ULL && gt < c->ram_size && !(page_info[gt >> 12] & PI_PT)) {
                page_info[gt >> 12] |= PI_PT;
                write_protect_frame(gt);
                me->tracked_new = true;
            }
            *e = VA_TO_IPA((u64)pool_page(idx)) | PTE_VALID;
        }
        table_va = IPA_TO_VA(*e & PTE_ADDR);
        ShadowDesc *td = &desc[pool_index((void *)table_va)];
        if (td->writes)
            td->writes = 0;
    }
    return &((u64 *)table_va)[(va >> (12 + 9 * leaf_level_target)) & 0x1ff];
}

static bool try_install_cont_64k(const Walk *w, u64 va, u64 *slot, u64 gpa, bool want_write) {
    if (w->walk_mode == 2)
        return false;
    u64 *grp = (u64 *)((u64)slot & ~127ULL);
    for (u32 k = 0; k < 16; k++)
        if (grp[k])
            return false;
    u32 idx_in_grp = (u32)(slot - grp);
    u64 base64_gpa = gpa - ((u64)idx_in_grp << 12);
    if (!chunk_64k_clean_ram(base64_gpa))
        return false;
    // Cold 64 KiB group: all 16 shadow slots are empty -> direct install with zero BBM/TLBI overhead.
    bool writable;
    if (w->leaf_level >= 1) {
        bool allow_write = w->write || (c->cpl == 0 && !(c->cr0 & (1ULL << 16)));
        if (want_write && (!allow_write || !w->dirty))
            return false;
        writable = allow_write && w->dirty;
    } else {
        if (c->hugepages_disabled & 4u)
            return false;
        u64 *guest_l0 = (u64 *)((u64)w->leaf & ~0xfffULL);
        u32 grp_idx = (u32)(((va >> 12) & 0x1ffu) & ~15u);
        bool upper_write = ((w->walk_mode == 1 ? (w->read[1] & X_RW)
                                               : (w->read[3] & w->read[2] & w->read[1] & X_RW)) != 0) ||
                           (c->cpl != 3 && !(c->cr0 & (1ULL << 16)));
        bool all_rw = upper_write;
        bool all_ro = true;
        for (u32 k = 0; k < 16; k++) {
            u64 ge = __atomic_load_n(&guest_l0[grp_idx + k], __ATOMIC_RELAXED);
            if ((ge & (X_P | X_A)) != (X_P | X_A))
                return false;
            if (c->cpl == 3 && !(ge & X_US))
                return false;
            if ((ge & X_ADDR) != base64_gpa + ((u64)k << 12))
                return false;
            bool page_w = upper_write && (ge & X_RW);
            if (page_w) {
                all_ro = false;
                if (!(ge & X_D))
                    return false;
            } else {
                all_rw = false;
            }
        }
        if (!all_rw && !all_ro)
            return false;
        if (want_write && !all_rw)
            return false;
        writable = all_rw;
    }
    u32 nodes[16];
    if (writable) {
        for (u32 k = 0; k < 16; k++) {
            nodes[k] = rmap_node_alloc_try();
            if (!nodes[k]) {
                for (u32 j = 0; j < k; j++)
                    rmap_node_free(nodes[j]);
                return false;
            }
        }
    }
    u64 attr = PTE_VALID | PTE_CONT | PTE_AF | PTE_SH | PTE_NG | PTE_PXN | PTE_UXN | (writable ? AP_RW : AP_RO);
    ShadowDesc *grp_desc = &desc[pool_index(grp)];
    for (u32 k = 0; k < 16; k++) {
        u64 kgpa = base64_gpa + ((u64)k << 12);
        grp[k] = kgpa | attr;
        if (writable)
            rmap_insert_node_desc(kgpa, &grp[k], nodes[k], grp_desc);
    }
    c->stat_hp_64k_fills++;
    return true;
}

static u64 *try_install_block_2m_slot(View *v, u64 va, u64 *l1_slot, const Walk *w, bool want_write) {
    u64 base_gpa = w->gpa & ~0x1fffffULL;
    u64 old1 = *l1_slot;
    if ((old1 & 1) && !is_block_desc(old1))
        return 0;
    bool allow_write = w->write || (c->cpl == 0 && !(c->cr0 & (1ULL << 16)));
    bool have_rmap2m = (u64)rmap2m_free_count + (RMAP2M_NODES - rmap2m_next) >= 16;
    bool writable = (want_write || have_rmap2m) && allow_write && w->dirty;
    if (writable && !have_rmap2m)
        return 0;
    if (is_block_desc(old1) && (old1 & PTE_ADDR) == base_gpa &&
        (!writable || (old1 & AP_RO) == AP_RW))
        return l1_slot;
    if (is_block_desc(old1) && (old1 & PTE_ADDR) != base_gpa) {
        if ((old1 & AP_RO) == AP_RW && (old1 & PTE_ADDR) < c->ram_size)
            rmap2m_remove(old1 & PTE_ADDR, l1_slot);
        *l1_slot = 0;
        tlbi_va(view_asid((u32)(v - views)), va & ~0x1fffffULL);
        old1 = 0;
    }
    bool was_rw = is_block_desc(old1) && (old1 & AP_RO) == AP_RW && (old1 & PTE_ADDR) == base_gpa;
    *l1_slot = base_gpa | PTE_BLOCK | PTE_AF | PTE_SH | PTE_NG | PTE_PXN | PTE_UXN | (writable ? AP_RW : AP_RO);
    if (writable && !was_rw)
        rmap2m_add(base_gpa, l1_slot);
    else if (!writable && was_rw)
        rmap2m_remove(base_gpa, l1_slot);
    if (!(old1 & 1))
        c->stat_hp_2m_fills++;
    return l1_slot;
}

static void track_root(View *v, u64 va, const Walk *w);

// Installs a 4 KB (or 64 KiB PTE_CONT) entry into an already-located shadow leaf slot.
static u64 *shadow_install_slot(u64 va, u64 *slot, const Walk *w, bool want_write) {
    u64 old = *slot;
    u64 gpa = w->gpa & ~0xfffULL;
    if ((old & 1) && (old & PTE_CONT)) {
        if ((old & PTE_ADDR) == gpa && (!want_write || (old & AP_RO) == AP_RW))
            return slot;
        break_cont_group(slot, &desc[pool_index(slot)], true);
        old = *slot;
    }
    u8 pi = gpa < c->ram_size ? page_info[gpa >> 12] : 0;
    if (!old && gpa < c->ram_size && !(c->hugepages_disabled & 2u) && !(pi & PI_DIRECT) && !(smp && me->tracked_new) &&
        try_install_cont_64k(w, va, slot, gpa, want_write))
        return slot;
    u64 ipa = gpa;
    bool is_hm = false;
    if (!is_ram(gpa) && !resolve_direct_ipa(gpa, &ipa, &is_hm)) {
        if (old & 1) {
            if ((old & AP_RO) == AP_RW)
                rmap_remove(old & PTE_ADDR, slot);
            *slot = old & PTE_X_MARK;
            tlbi_va(view_asid(desc[pool_index(slot)].view), va);
        }
        return NULL;
    }
    if (is_hm)
        mark_hostmem_leaf(slot);
    u64 pte = ipa | PTE_VALID | PTE_AF | PTE_SH | PTE_NG | PTE_PXN | PTE_UXN | (old & PTE_X_MARK);
    bool rmap_room = rmap_free != 0 || rmap_next + 4096 < RMAP_NODES;
    bool allow_write = w->write || (c->cpl == 0 && !(c->cr0 & (1ULL << 16)));
    bool writable = (want_write || rmap_room) && allow_write && w->dirty;
    if (writable && (pi & (PI_CODE | PI_PT)))
        writable = false;
    pte |= writable ? AP_RW : AP_RO;
    if ((old & 1) && (old & AP_RO) == AP_RW && (!writable || (old & PTE_ADDR) != ipa))
        rmap_remove(old & PTE_ADDR, slot);
    if ((old & 1) && (old & PTE_ADDR) != ipa) {
        // ARMv8 Break-Before-Make: changing a valid 4 KiB descriptor's output address
        // must break to invalid and broadcast TLBI before installing the new GPA.
        *slot = old & PTE_X_MARK;
        tlbi_va(view_asid(desc[pool_index(slot)].view), va);
    }
    bool was_rw = (old & 1) && (old & AP_RO) == AP_RW && (old & PTE_ADDR) == ipa;
    *slot = pte;
    if (was_rw && !writable)
        tlbi_va(view_asid(desc[pool_index(slot)].view), va);
    if (writable && !was_rw && gpa < c->ram_size && !(pi & PI_DIRECT)) // nothing write-protects these, and there can be far more than rmap holds
        rmap_add(gpa, slot);
    return slot;
}

// Installs a shadow mapping for va: 2 MiB L2 Block (for clean x86 large pages), 64 KiB PTE_CONT, or 4 KiB leaf.
static u64 *shadow_install(View *v, u64 va, const Walk *w, bool want_write) {
    if (w->walk_mode != 0)
        va = (u32)va;
    track_root(v, va, w);
    if (w->leaf_level >= 1 && !(c->hugepages_disabled & 1u)) {
        u64 base_gpa = w->gpa & ~0x1fffffULL;
        if (chunk_2m_clean_ram(base_gpa)) {
            u64 *l1_slot = shadow_slot(v, va, w, 1, 0);
            if (chunk_2m_clean_ram(base_gpa)) {
                u64 *installed2m = try_install_block_2m_slot(v, va, l1_slot, w, want_write);
                if (installed2m)
                    return installed2m;
            }
        }
    }
    return shadow_install_slot(va, shadow_slot(v, va, w, 0, 0), w, want_write);
}

// Prefill empty neighbor slots in an already-allocated shadow leaf table while mon_lock is held.
// Write faults prefill an 8-page (32 KB) chunk; read faults expand to a 32-page (128 KB) chunk,
// installing zero-rmap AP_RO entries in the outer 24 pages ONLY for genuinely read-only guest pages
// (!allow_w) so writable heap/stack pages never suffer spurious dirty-upgrade faults.
static void shadow_prefill_neighbors(u64 *slot, const Walk *w, bool want_write) {
    u64 *leaf = (u64 *)((u64)slot & ~0xfffULL);
    u32 idx = (u32)(((u64)slot & 0xfffULL) >> 3);
    u32 base8 = idx & ~7u;
    bool wp_off = (c->cpl == 0 && !(c->cr0 & (1ULL << 16)));
    u64 ram_size = c->ram_size;
    u64 rmap_gpas[8];
    u32 rmap_js[8];
    u32 rmap_rnodes[8];
    u32 rmap_cnt = 0;
    if (w->leaf_level >= 1) {
        bool allow_w = w->write || wp_off;
        u32 base = (!want_write && !allow_w) ? (idx & ~31u) : base8;
        u32 end = (!want_write && !allow_w) ? (base + 32) : (base8 + 8);
        bool can_rw = allow_w && w->dirty && (me->rmap_slab_cnt >= 8 || rmap_free != 0 || rmap_next + 4096 < RMAP_NODES);
        u64 chunk_gpa = (w->gpa & ~0xfffULL) - (u64)(idx - base) * 4096;
        for (u32 j = base; j < end; j++) {
            if (j == idx || leaf[j])
                continue;
            u64 gj = chunk_gpa + (u64)(j - base) * 4096;
            u64 ipaj = gj;
            bool is_hmj = false;
            if (!is_ram(gj) && !resolve_direct_ipa(gj, &ipaj, &is_hmj))
                continue;
            if (is_hmj)
                mark_hostmem_leaf(leaf);
            u8 pij = gj < ram_size ? __atomic_load_n(&page_info[gj >> 12], __ATOMIC_ACQUIRE) : 0;
            bool in8 = (j >= base8 && j < base8 + 8);
            bool rwj = in8 && can_rw && !(pij & (PI_CODE | PI_PT));
            u32 rnode = 0;
            if (rwj && gj < ram_size && !(pij & PI_DIRECT)) {
                rnode = rmap_node_alloc_try();
                if (!rnode)
                    rwj = false;
            }
            leaf[j] = ipaj | PTE_VALID | PTE_AF | PTE_SH | PTE_NG | PTE_PXN | PTE_UXN | (rwj ? AP_RW : AP_RO);
            if (rnode) {
                rmap_gpas[rmap_cnt] = gj;
                rmap_js[rmap_cnt] = j;
                rmap_rnodes[rmap_cnt++] = rnode;
            }
        }
        if (rmap_cnt) {
            ShadowDesc *leaf_desc = &desc[pool_index(leaf)];
            for (u32 k = 0; k < rmap_cnt; k++)
                rmap_insert_node_desc(rmap_gpas[k], &leaf[rmap_js[k]], rmap_rnodes[k], leaf_desc);
        }
        return;
    }
    if (w->leaf_level == 0 && w->walk_mode == 2) {
        ShadowDesc *leaf_desc = &desc[pool_index(leaf)];
        const u32 *gpt = (const u32 *)((u64)w->leaf & ~0xfffULL) + (((leaf_desc->va_base >> 21) & 1u) ? 512u : 0u);
        bool parent_user = (w->read[1] & X_US) != 0;
        bool parent_write = (w->read[1] & X_RW) != 0;
        bool need_user = c->cpl == 3;
        if (need_user && !parent_user)
            return;
        bool expand_ro = !want_write && !w->write && !wp_off;
        u32 base = expand_ro ? (idx & ~31u) : base8;
        u32 end = expand_ro ? (base + 32) : (base8 + 8);
        bool rmap_room = me->rmap_slab_cnt >= 8 || rmap_free != 0 || rmap_next + 4096 < RMAP_NODES;
        for (u32 j = base; j < end; j++) {
            if (j == idx || leaf[j])
                continue;
            u32 ge = __atomic_load_n(&gpt[j], __ATOMIC_RELAXED);
            if ((ge & (u32)(X_P | X_A)) != (u32)(X_P | X_A))
                continue;
            if (need_user && !(ge & (u32)X_US))
                continue;
            bool in8 = (j >= base8 && j < base8 + 8);
            bool allow_w = (parent_write && (ge & (u32)X_RW)) || wp_off;
            if (!in8 && allow_w)
                continue; // never install AP_RO on writable outer pages (avoids dirty-upgrade storms)
            u64 gj = (u64)(ge & 0xfffff000u);
            u64 ipaj = gj;
            bool is_hmj = false;
            if (!is_ram(gj) && !resolve_direct_ipa(gj, &ipaj, &is_hmj))
                continue;
            if (is_hmj)
                mark_hostmem_leaf(leaf);
            u8 pij = gj < ram_size ? __atomic_load_n(&page_info[gj >> 12], __ATOMIC_ACQUIRE) : 0;
            bool rwj = in8 && allow_w && (ge & (u32)X_D) && rmap_room && !(pij & (PI_CODE | PI_PT));
            u32 rnode = 0;
            if (rwj && gj < ram_size && !(pij & PI_DIRECT)) {
                rnode = rmap_node_alloc_try();
                if (!rnode)
                    rwj = false;
            }
            leaf[j] = ipaj | PTE_VALID | PTE_AF | PTE_SH | PTE_NG | PTE_PXN | PTE_UXN | (rwj ? AP_RW : AP_RO);
            if (rnode) {
                rmap_gpas[rmap_cnt] = gj;
                rmap_js[rmap_cnt] = j;
                rmap_rnodes[rmap_cnt++] = rnode;
            }
        }
        if (rmap_cnt) {
            for (u32 k = 0; k < rmap_cnt; k++)
                rmap_insert_node_desc(rmap_gpas[k], &leaf[rmap_js[k]], rmap_rnodes[k], leaf_desc);
        }
        return;
    }
    const u64 *gpt = (const u64 *)((u64)w->leaf & ~0xfffULL);
    bool parent_user = w->walk_mode == 1
        ? ((w->read[1] & X_US) != 0)
        : ((w->read[3] & w->read[2] & w->read[1] & X_US) != 0);
    bool parent_write = w->walk_mode == 1
        ? ((w->read[1] & X_RW) != 0)
        : ((w->read[3] & w->read[2] & w->read[1] & X_RW) != 0);
    bool need_user = c->cpl == 3;
    if (need_user && !parent_user)
        return;
    bool expand_ro = !want_write && !w->write && !wp_off;
    u32 base = expand_ro ? (idx & ~31u) : base8;
    u32 end = expand_ro ? (base + 32) : (base8 + 8);
    bool rmap_room = me->rmap_slab_cnt >= 8 || rmap_free != 0 || rmap_next + 4096 < RMAP_NODES;
    for (u32 j = base; j < end; j++) {
        if (j == idx || leaf[j])
            continue;
        u64 ge = __atomic_load_n(&gpt[j], __ATOMIC_RELAXED);
        if ((ge & (X_P | X_A)) != (X_P | X_A))
            continue;
        if (need_user && !(ge & X_US))
            continue;
        bool in8 = (j >= base8 && j < base8 + 8);
        bool allow_w = (parent_write && (ge & X_RW)) || wp_off;
        if (!in8 && allow_w)
            continue; // never install AP_RO on writable outer pages (avoids dirty-upgrade storms)
        u64 gj = ge & X_ADDR;
        u64 ipaj = gj;
        bool is_hmj = false;
        if (!is_ram(gj) && !resolve_direct_ipa(gj, &ipaj, &is_hmj))
            continue;
        if (is_hmj)
            mark_hostmem_leaf(leaf);
        u8 pij = gj < ram_size ? __atomic_load_n(&page_info[gj >> 12], __ATOMIC_ACQUIRE) : 0;
        bool rwj = in8 && allow_w && (ge & X_D) && rmap_room && !(pij & (PI_CODE | PI_PT));
        u32 rnode = 0;
        if (rwj && gj < ram_size && !(pij & PI_DIRECT)) {
            rnode = rmap_node_alloc_try();
            if (!rnode)
                rwj = false;
        }
        leaf[j] = ipaj | PTE_VALID | PTE_AF | PTE_SH | PTE_NG | PTE_PXN | PTE_UXN | (rwj ? AP_RW : AP_RO);
        if (rnode) {
            rmap_gpas[rmap_cnt] = gj;
            rmap_js[rmap_cnt] = j;
            rmap_rnodes[rmap_cnt++] = rnode;
        }
    }
    if (rmap_cnt) {
        ShadowDesc *leaf_desc = &desc[pool_index(leaf)];
        for (u32 k = 0; k < rmap_cnt; k++)
            rmap_insert_node_desc(rmap_gpas[k], &leaf[rmap_js[k]], rmap_rnodes[k], leaf_desc);
    }
}

static void track_root(View *v, u64 va, const Walk *w) {
    (void)va;
    (void)w;
    u64 gt = v->cr3 & ~0xfffULL;
    if (gt < c->ram_size && !(page_info[gt >> 12] & PI_PT)) {
        page_info[gt >> 12] |= PI_PT;
        write_protect_frame(gt);
        me->tracked_new = true;
    }
}

// ---- Delivering x86 events ----
// For the tally: what processes start, how they end, and their faults. Rare, so a host call each. shortcut: one wait4 tracked per address space, and the next
// return in that space counts as its return, which another thread of the same process could get wrong.
static void note_process_syscall(u64 next) {
    u64 n = c->x[0];
    bool console_write = (n == 0x2000004 || n == 0x200018d) && c->x[7] <= 2;
    if (!c->hybrid || (!console_write && n != 0x2000001 && n != 0x2000007 && n != 0x2000190 && n != 0x200003b && n != 0x20000f4 && n != 0x2000037))
        return;
    c->req_a[0] = 1;
    c->req_a[1] = next;
    hostcall(HC_NOTE);
    if (n == 0x2000007 || n == 0x2000190) {
        note_wait_cr3 = c->cr3;
        note_wait_status = c->x[6];
    }
}
static void note_wait_returned(u64 rip, u64 user_flags) {
    if (!note_wait_cr3 || note_wait_cr3 != c->cr3)
        return;
    c->req_a[0] = 2;
    c->req_a[1] = rip;
    c->req_a[2] = note_wait_status;
    c->req_a[3] = user_flags & 1; // CF: Darwin's way of saying rax is an errno
    note_wait_cr3 = 0;
    hostcall(HC_NOTE);
}

static inline void note_event(u32 kind, u64 rip, u64 a, u32 vector) {
    if (!c->hybrid)
        return;
    EngineEvent *e = &c->events[c->event_next++ % EVENT_RING];
    e->kind = kind;
    e->vector = vector;
    e->rip = rip;
    e->a = a;
    e->cr3 = c->cr3;
}

static u64 translate_here(u64 rip, u64 site, u32 kind, bool single);
static void reset_all_return_stacks(void);
static void deliver(u32 vector, u32 err, bool has_err, u64 ret_rip, bool sw_int);

static void raise_gp(u32 err, u64 rip) { deliver(13, err, true, rip, false); }

static void shim_fault(u32 vector, u32 err, u64 rip, u64 cr2) {
    c->req_a[5] = cr2;
    stop(STOP_GUEST_FAULT_NO_IDT, rip, vector, err, cr2);
}

static void raise_pf(u64 va, u32 err, u64 rip) {
    if (is_legacy32())
        va = (u32)va;
    if (!c->model_kernel)
        shim_fault(14, err, rip, va);
    c->cr2 = va;
    c->stat_pf_delivered++;
    deliver(14, err, true, rip, false);
}

// ---- Translation requests ----
// The view's indirect-branch table answers for control transfers made here too: a hit was validated at translation time, and any later
// change to that mapping invalidates the entry (PTE_X_MARK). No host exit, no walk.
static u64 view_lookup(u64 rip) {
    const u64 *t = (const u64 *)c->x[R_HASH];
    u32 h = (u32)(rip ^ (rip >> 16)) & (HASH_ENTRIES - 1);
    for (u32 n = 0; n < HASH_ENTRIES; n++, h = (h + 1) & (HASH_ENTRIES - 1)) {
        u64 key = __atomic_load_n(&t[h * 2], __ATOMIC_ACQUIRE);
        if (!key)
            return 0;
        if (key == rip) {
            u64 arm = __atomic_load_n(&t[h * 2 + 1], __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&t[h * 2], __ATOMIC_RELAXED) == rip)
                return arm;
            return 0;
        }
    }
    return 0;
}

static inline void code_changed(u32 *word) {
    __asm__ volatile("dc cvau, %0\n dsb ish\n ic ivau, %0\n dsb ish\n isb" : : "r"(word) : "memory");
}

// tr_link, for a target this view already knows, with no way out of the VM. Half of all host calls in a fork loop did only this.
static void link_here(u64 site, u32 kind, u64 arm, u64 target) {
    BlockEntry *from = find_block(site), *to = find_block(arm);
    u32 *s = (u32 *)site, was = *s;
    bool valid_site = (kind == SVC_CALL)
                          ? ((was & 0xFC000000u) == 0x94000000u)
                          : ((was & 0xFFE0001Fu) == 0xD4000001u);
    if (site == arm || !valid_site || !to || to->rip != target ||
        (PRIV_VA + OFF_CC + (u64)to->arm_off * 4ULL) != arm)
        return; // as in tr_link: dead/revived or mismatched target/site
    // PFN-shared user blocks are only guaranteed to share the same mapping within a single 4 KiB page;
    // cross-page transfers use a per-view lookup tail so each process resolves its own neighbor page.
    bool same_domain = from && from->key == to->key &&
        (!IS_KEY_PFN_USER(from->key) || (from->rip & ~0xfffULL) == (to->rip & ~0xfffULL));
    if (from && !same_domain && (kind == SVC_CALL || kind == SVC_DIRECT || kind == SVC_JCC)) {
        c->req_a[0] = site;
        c->req_a[1] = to->rip;
        hostcall(HC_CALL_TAIL);
        return;
    }
    if (!same_domain)
        return; // a link is forever, so it may only join blocks of one domain
    i64 d = ((i64)arm - (i64)site) >> 2;
    if (d < -(1 << 25) || d >= (1 << 25)) // the parts of the cache are out of reach of each other
        return;
    if (!__atomic_compare_exchange_n(s, &was, (kind == SVC_CALL ? 0x94000000u : 0x14000000u) | ((u32)d & 0x3ffffff), false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return;
    code_changed(s);
    if (kind == SVC_JCC) { // as in tr_link: straight from the conditional branch if it reaches
        u32 *cond = s - s[3];
        i64 off = ((i64)arm - (i64)cond) >> 2;
        if (off >= -(1 << 18) && off < (1 << 18)) {
            *cond = (*cond & ~(0x7ffffu << 5)) | ((u32)off & 0x7ffff) << 5;
            code_changed(cond);
        }
    }
    c->stat_links_here++;
}

// ---- Shared user translation domains ----
// A view may look up a shared block only while its own tables lead to the shared directory: zap_entry has it forget them when that slot changes. The directory's
// contents can change for every view at once, and only the keeper sees that: its shadow carries the code marks, and it stays while it maps the directory.
static struct {
    u64 directory, first_cr3;
    u64 va; // an address inside the domain, where keepers_release_stale walks a keeper's tables
    u32 first_view, keeper; // keeper is valid once shared
} shared_seen[SHARED_USER_DIRS + 256];
#define SHARED_SEEN (SHARED_USER_DIRS + 256)
static u32 shared_seen_next, shared_seen_used;

static int shared_row_lookup_or_add(u64 directory, const View *v, u64 rip) {
    for (u32 i = 0; i < shared_seen_used; i++) {
        if (shared_seen[i].directory != directory)
            continue;
        for (u32 d = 0; d < c0->shared_dir_count; d++)
            if (c0->shared_dirs[d] == directory)
                return (int)i;
        if (shared_seen[i].first_cr3 == v->cr3 || c0->shared_dir_count == SHARED_USER_DIRS)
            return -1;
        u32 nd = c0->shared_dir_count;
        c0->shared_dirs[nd] = directory;
        __atomic_store_n(&c0->shared_dir_count, nd + 1, __ATOMIC_RELEASE);
        View *first = &views[shared_seen[i].first_view];
        shared_seen[i].keeper = first->valid == 1 && first->cr3 == shared_seen[i].first_cr3 && first->cpl == v->cpl ? shared_seen[i].first_view : (u32)(v - views);
        views[shared_seen[i].keeper].keeper = 1;
        return (int)i;
    }
    for (u32 n = 0; n < SHARED_SEEN; n++, shared_seen_next = (shared_seen_next + 1) % SHARED_SEEN) { // a row in use as shared stays
        bool in_use = false;
        for (u32 d = 0; d < c0->shared_dir_count; d++)
            in_use = in_use || c0->shared_dirs[d] == shared_seen[shared_seen_next].directory;
        if (!in_use)
            break;
    }
    shared_seen[shared_seen_next].directory = directory;
    shared_seen[shared_seen_next].first_cr3 = v->cr3;
    shared_seen[shared_seen_next].first_view = (u32)(v - views);
    shared_seen[shared_seen_next].va = rip;
    if (shared_seen_next + 1 > shared_seen_used)
        shared_seen_used = shared_seen_next + 1;
    shared_seen_next = (shared_seen_next + 1) % SHARED_SEEN;
    return -1;
}

// Whether the rip's directory (or L1 2 MB page table on macOS 10.6-10.12) is shared, deciding it now if a second address space has just reached it. Returns its row, or -1.
static int shared_row(const Walk *w, const View *v, u64 rip) {
    bool compat = c->compat && engine_shared_compat_address(rip);
    if (view_avx_disabled() || !c->share_user || (c->cpl != 3 && !(compat && c->cpl == 0)) ||
        (!compat && (c->compat || !engine_shared_user_address(rip))) ||
        w->leaf_level > (compat ? 0 : 1))
        return -1;
    if (compat) {
        u64 directory = engine_shared_compat_domain(rip, w->read[1] & X_ADDR);
        if (c->cpl == 0)
            directory |= SHARED_COMPAT_KERNEL;
        return shared_row_lookup_or_add(directory, v, rip);
    }
    int row = shared_row_lookup_or_add(w->read[2] & X_ADDR, v, rip);
    if (row >= 0)
        return row;
    if (w->leaf_level == 0 && engine_shared_user_pt_address(rip))
        return shared_row_lookup_or_add(engine_shared_user_pt_domain(rip, w->read[1] & X_ADDR), v, rip);
    return -1;
}

static inline void mark_x_slot(u64 *slot) {
    if ((*slot & 1) && (*slot & PTE_CONT))
        break_cont_group(slot, &desc[pool_index(slot)], true);
    if (!(*slot & PTE_X_MARK)) {
        *slot |= PTE_X_MARK;
        desc[pool_index(slot)].xmark_count++;
    }
}

static inline u64 shared_domain_of_walk(const Walk *own, u64 va, u64 directory) {
    bool compat = (directory & SHARED_COMPAT_TAG) != 0;
    bool user_pt = engine_shared_is_user_pt_domain(directory);
    bool is_l1 = compat || user_pt;
    if (!own->ok || own->leaf_level > (is_l1 ? 0 : 1))
        return ~0ULL; // matches no domain: a failed walk must never pass for one, or shadow_slot follows its missing entries
    if (compat)
        return engine_shared_compat_domain(va, own->read[1] & X_ADDR) | (directory & SHARED_COMPAT_KERNEL);
    if (user_pt)
        return engine_shared_user_pt_domain(va, own->read[1] & X_ADDR);
    return own->read[2] & X_ADDR;
}

// Puts the code mark for a shared page on the keeper, choosing a new one if this one has stopped mapping the directory. Its zap then killed what it marked.
static void shared_mark(int row, u64 va, View *v) {
    u64 directory = shared_seen[row].directory;
    View *k = &views[shared_seen[row].keeper];
    walk_any_tables = true; // it may be a dead process's, with its tables freed and poisoned
    Walk own = x86_walk(k->cr3, va, 0, false);
    walk_any_tables = false;
    u64 identity = shared_domain_of_walk(&own, va, directory);
    if (k->valid != 1 || identity != directory) {
        k->keeper = 0;
        shared_seen[row].keeper = (u32)(v - views);
        k = v;
        k->keeper = 1;
        own = x86_walk(k->cr3, va, 0, false);
        if (shared_domain_of_walk(&own, va, directory) != directory)
            return; // the block's own page is gone from under it: its next use faults
    }
    k->keeper = 1; // keepers_release_stale may have released it, and its slot may hold a new view since
    track_root(k, va, &own);
    mark_x_slot(shadow_slot(k, va, &own, 0, 0));
}

// Every view is a keeper or running: frees one for view_evict. A shared domain's keeper stays only while it maps the domain: once its tables
// lead elsewhere, the zap that changed them killed what it had marked (shared_mark hands the role on lazily, at the domain's next mark).
// Processes that came and went leave such keepers behind, one per domain, and on a host with 8-bit ASIDs (255 views) live and stale keepers
// alike can fill every view. First releases each keeper that maps none of the active domains it keeps and is no kernel domain's keeper. If
// none, the least recently used user-domain keeper loses its shadow as shadow_drop_all would take it, with zaps that kill what it marked,
// and its role: shared_mark gives the role to the next view that marks there. True if a view may now go.
static void keeper_drop_shadow(u32 k);
static bool keepers_release_stale(void) {
    static u8 needed[MAX_VIEWS];
    for (u32 i = 0; i < view_count; i++)
        needed[i] = 0;
    for (u32 i = 0; i < domain_keeper_count; i++)
        needed[domain_keepers[i].view] = 1;
    for (u32 r = 0; r < shared_seen_used; r++) {
        u64 directory = shared_seen[r].directory;
        u32 k = shared_seen[r].keeper;
        if (k >= view_count || needed[k] || views[k].valid != 1 || !views[k].keeper)
            continue;
        bool active = false;
        for (u32 d = 0; d < c0->shared_dir_count && !active; d++)
            active = c0->shared_dirs[d] == directory;
        if (!active)
            continue;
        u64 va = shared_seen[r].va;
        walk_any_tables = true; // as in shared_mark: it may be a dead process's tables
        Walk own = x86_walk(views[k].cr3, va, 0, false);
        walk_any_tables = false;
        if (shared_domain_of_walk(&own, va, directory) == directory)
            needed[k] = 1;
    }
    bool any = false;
    for (u32 i = 0; i < view_count; i++)
        if (views[i].valid == 1 && views[i].keeper && !needed[i]) {
            views[i].keeper = 0;
            any = true;
        }
    if (any)
        return true;
    for (u32 i = 0; i < domain_keeper_count; i++)
        needed[domain_keepers[i].view] = 2;
    u32 best = MAX_VIEWS;
    for (u32 i = 0; i < view_count; i++) {
        if (views[i].valid != 1 || !views[i].keeper || needed[i] == 2 || views[i].pin_count || i == c->view)
            continue;
        if (best != MAX_VIEWS && views[i].last_used >= views[best].last_used)
            continue;
        best = i;
    }
    if (best == MAX_VIEWS)
        return false;
    keeper_drop_shadow(best);
    views[best].keeper = 0;
    return true;
}

// Zaps every entry of view k's shadow while it is still a keeper, so that each code mark it carries takes its translations with it.
static void keeper_drop_shadow(u32 k) {
    __atomic_fetch_add(&pt_write_seq, 1, __ATOMIC_RELEASE);
    __atomic_fetch_add(&shadow_evict_seq, 1, __ATOMIC_RELEASE);
    zap_why = KILL_RECLAIM;
    View *v = &views[k];
    ShadowDesc *d0 = &desc[pool_index((void *)v->root0)], *d1 = &desc[pool_index((void *)v->root1)];
    for (int n = 0; n < 256; n++) {
        u64 *r0 = (u64 *)v->root0 + n, *r1 = (u64 *)v->root1 + 256 + n;
        if (*r0)
            zap_entry(r0, d0);
        if (*r1)
            zap_entry(r1, d1);
    }
    __asm__ volatile("dsb ishst\n tlbi aside1is, %0\n dsb ish\n isb" : : "r"((u64)view_asid(k) << 48));
    reset_all_return_stacks();
}

static void view_unpin_mine(u32 vid) {
    if (vid == c->view)
        return;
    u32 vi1 = vid + 1u;
    u32 un = active_upins(), kn = active_kpins();
    for (u32 j = 0; j < un; j++) {
        if (me->upin[j] == vi1) {
            me->upin[j] = 0;
            if (views[vid].pin_count)
                views[vid].pin_count--;
        }
    }
    for (u32 j = 0; j < kn; j++) {
        if (me->kpin[j] == vi1) {
            me->kpin[j] = 0;
            if (views[vid].pin_count)
                views[vid].pin_count--;
        }
    }
}

static void view_release_keeper(u32 vid) {
    keeper_drop_shadow(vid);
    for (u32 k = 0; k < domain_keeper_count; ) {
        if (domain_keepers[k].view == vid)
            domain_keepers[k] = domain_keepers[--domain_keeper_count];
        else
            k++;
    }
    views[vid].keeper = 0;
}

static void view_drain_stale_pins(void) {
    if (__builtin_expect(__atomic_load_n(&pin_stale_count, __ATOMIC_RELAXED) == 0, 1))
        return;
    if (me->lock_depth || me->read_depth)
        return;
    u32 un = active_upins(), kn = active_kpins();
    bool found = false;
    for (u32 j = 0; j < un && !found; j++) {
        u32 p = me->upin[j];
        if (p && (p - 1u) != c->view && __atomic_load_n(&views[p - 1u].stale_pin, __ATOMIC_ACQUIRE))
            found = true;
    }
    for (u32 j = 0; j < kn && !found; j++) {
        u32 p = me->kpin[j];
        if (p && (p - 1u) != c->view && __atomic_load_n(&views[p - 1u].stale_pin, __ATOMIC_ACQUIRE))
            found = true;
    }
    if (!found)
        return;
    mon_lock();
    for (int pass = 0; pass < 2; pass++) {
        u32 *pins = pass ? me->kpin : me->upin;
        u32 n = pass ? kn : un;
        for (u32 j = 0; j < n; j++) {
            u32 p = pins[j];
            if (!p)
                continue;
            u32 vid = p - 1u;
            if (vid == c->view || !views[vid].stale_pin)
                continue;
            pins[j] = 0;
            if (views[vid].pin_count)
                views[vid].pin_count--;
            if (views[vid].pin_count == 0) {
                views[vid].stale_pin = 0;
                __atomic_fetch_sub(&pin_stale_count, 1, __ATOMIC_RELEASE);
                if (views[vid].valid == 1) {
                    u64 gt = desc[pool_index((void *)views[vid].root0)].guest_table;
                    if (views[vid].keeper)
                        view_release_keeper(vid);
                    view_drop(vid);
                    c->stat_pt_unshadow++;
                    if (gt != ~0ULL && gt < c->ram_size && !mirror_head[gt >> 12])
                        __atomic_and_fetch(&page_info[gt >> 12], (u8)~PI_PT, __ATOMIC_RELEASE);
                }
            }
        }
    }
    mon_unlock();
}

// The stack grows down from the top of this vCPU's slot toward its MonCpu, with nothing between. Going past would write over this vCPU's own state and show up as anything at all.
static inline void stack_check(void) {
    u64 sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    u64 used = (u64)me + CTX_SLOT - sp;
    if (used > c->stat_stack_deepest) {
        c->stat_stack_deepest = used;
        if (used > CTX_SLOT - sizeof(MonCpu) - 4096)
            stop(STOP_MONITOR_FAULT, 0, 0x57ACC, sp, used);
    }
}

static void apic_timer_check(void);
static void hv_stimer_check(void);
static void hv_stimer_adopt_from_host(void);
static void hv_drain_host_sync(void);
static void hv_stimer_sync_reset(void);
static inline u64 hv_stimer_earliest_deadline(void);
static void apic_merge_host(void);
static u32 apic_ready_vector(void);
static void sync_host_irq(bool can_acknowledge);

static u64 translate_here(u64 rip, u64 site, u32 kind, bool single) {
    stack_check();
    if (is_legacy32())
        rip = (u32)rip;
    me->last_tr_single = false;
    u32 attempts = 0;
    bool no_busy = false;
again:;
    View *v = view_current();
    if (!single) {
        if (!c->tr_flushed) {
            u64 hit = view_lookup(rip);
            if (hit && *(u32 *)hit != 0 && *(u32 *)hit != (0xD4000001u | SVC_DEAD << 5)) {
                bool far_site = false;
                if (site && kind) {
                    i64 d = ((i64)hit - (i64)site) >> 2;
                    if (d < -(1 << 25) || d >= (1 << 25))
                        far_site = true;
                }
                if (!far_site) {
                    if (site && kind)
                        link_here(site, kind, hit, rip);
                    return hit;
                }
            }
        }
        // Lock-free fast path targeting an already-validated shared kernel PML4 or shared 1 GB user directory
        // in this view: avoids x86_walk() and mon_lock() for both direct links and indirect/return lookups.
        if (!is_legacy32() && !c->tr_flushed && !view_avx_disabled()) {
            u32 fast_key = 0;
            if (c->cpl == 0 && (rip >> 47) && c->kern_pml4_active) {
                u32 pml4 = (u32)((rip >> 39) & 0x1ff);
                for (u32 s = 0; s < 4; s++) {
                    if (c->kern_pml4_idx[s] == pml4) {
                        fast_key = c->kern_pml4_key[s];
                        break;
                    }
                }
            } else if (c->cpl == 3 && !c->compat && c->shared_slot_active && engine_shared_user_address(rip)) {
                fast_key = c->shared_slot_key[(rip - SHARED_USER_BASE) >> 30];
            }
            if (!fast_key && c->cpl == 3 && !c->compat && c->shared_pt_epoch && engine_shared_user_pt_address(rip)) {
                u32 slot2m = (u32)((rip - SHARED_USER_BASE) >> 21);
                u64 entry = c->shared_pt_cache[slot2m & 255u];
                if ((u32)(entry >> 32) == ((c->shared_pt_epoch << 14) | slot2m))
                    fast_key = (u32)entry;
            }
            if (fast_key) {
                u64 arm = shared_hash_lookup(fast_key, rip);
                if (arm && *(u32 *)arm != 0 && *(u32 *)arm != (0xD4000001u | SVC_DEAD << 5)) {
                    if (!site || !kind)
                        return arm;
                    i64 d = ((i64)arm - (i64)site) >> 2;
                    if (d >= -(1 << 25) && d < (1 << 25)) {
                        link_here(site, kind, arm, rip);
                        return arm;
                    }
                }
            }
        }
        if (!site && !kind)
            kind = SVC_LOOKUP_MISS;
    }
    Walk w = x86_walk(c->cr3, rip, 16 | (c->cpl == 3 ? 4 : 0), true);
    if (!w.ok) {
        if (w.fault_err == ~0u) {
            if (!c->model_kernel)
                shim_fault(13, 0, rip, rip);
            raise_gp(0, rip);
        } else
            raise_pf(rip, w.fault_err, rip);
        return c->elr;
    }
    if (c->hybrid && !is_ram(w.gpa))
        stop(STOP_FALLBACK, rip, FB_FETCH_NOT_RAM, w.gpa, 0);
    if (c->hybrid && (c->dr[7] & 0xffULL)) {
        for (u32 i = 0; i < 4; i++) {
            if (!((c->dr[7] >> (i * 2)) & 3ULL))
                continue;
            u64 bp_va = c->compat ? (u32)c->dr[i] : c->dr[i];
            if ((bp_va & ~0xfffULL) == (rip & ~0xfffULL) ||
                ((c->dr[7] >> (16 + i * 4)) & 3ULL) != 0)
                stop(STOP_FALLBACK, rip, FB_DR, i, bp_va);
        }
    }
    int shared = -1;
    bool need_shared_row = false;
    bool take_pre_lock = false;
    if (!single && c->share_user && !is_legacy32() && !view_avx_disabled()) {
        bool compat_shared = c->compat && engine_shared_compat_address(rip) && w.leaf_level <= 0;
        bool user64_shared = !c->compat && c->cpl == 3 && engine_shared_user_address(rip) && w.leaf_level <= 1;
        bool kern64_shared = !c->compat && c->cpl == 0 && (rip >> 47);
        if (compat_shared) {
            take_pre_lock = true;
        } else if (kern64_shared) {
            if (!is_legacy32() && !c->tr_flushed) {
                u32 dk = 0x40000000u | (u32)((w.read[3] >> 12) & 0x3FFFFFFFu);
                u64 arm = shared_hash_lookup(dk, rip);
                if (arm && *(u32 *)arm != 0 && *(u32 *)arm != (0xD4000001u | SVC_DEAD << 5))
                    take_pre_lock = true;
            }
        } else if (user64_shared) {
            u64 directory = w.read[2] & X_ADDR;
            u64 pt_dir = (w.leaf_level == 0 && engine_shared_user_pt_address(rip)) ? engine_shared_user_pt_domain(rip, w.read[1] & X_ADDR) : 0;
            u32 nd = __atomic_load_n(&c0->shared_dir_count, __ATOMIC_ACQUIRE);
            u32 reg_dk = 0;
            for (u32 d = 0; d < nd; d++) {
                u64 sd = c0->shared_dirs[d];
                if (sd == directory) {
                    reg_dk = 0x40000000u | (u32)((directory >> 12) & 0x3FFFFFFFu);
                    break;
                }
                if (pt_dir && sd == pt_dir)
                    reg_dk = 0xC0000000u | d;
            }
            if (!reg_dk) {
                take_pre_lock = true;
            } else {
                need_shared_row = true;
                if (!is_legacy32() && !c->tr_flushed) {
                    u64 arm = shared_hash_lookup(reg_dk, rip);
                    if (arm && *(u32 *)arm != 0 && *(u32 *)arm != (0xD4000001u | SVC_DEAD << 5))
                        take_pre_lock = true;
                }
            }
        }
    }
    if (take_pre_lock) {
        mon_lock();
        me->lock_site = 2;
        shared = shared_row(&w, v, rip);
        need_shared_row = false;
        if (!is_legacy32() && !c->tr_flushed && !view_avx_disabled()) {
            u32 domain_key = 0;
            bool is_kern_shared = false;
            bool is_l2_user = false;
            if (c->share_user && !view_avx_disabled() && c->cpl == 0 && (rip >> 47)) {
                domain_key = 0x40000000u | (u32)((w.read[3] >> 12) & 0x3FFFFFFFu);
                is_kern_shared = true;
            } else if (shared >= 0) {
                u64 sdir = shared_seen[shared].directory;
                if (sdir & (SHARED_COMPAT_TAG | SHARED_USER_PT_TAG)) {
                    for (u32 d = 0; d < c0->shared_dir_count; d++) {
                        if (c0->shared_dirs[d] == sdir) {
                            domain_key = 0xC0000000u | d;
                            break;
                        }
                    }
                } else {
                    domain_key = 0x40000000u | (u32)((sdir >> 12) & 0x3FFFFFFFu);
                    is_l2_user = true;
                }
            }
            if (domain_key) {
                u64 arm = shared_hash_lookup(domain_key, rip);
                if (arm && *(u32 *)arm != 0 && *(u32 *)arm != (0xD4000001u | SVC_DEAD << 5)) {
                    bool far_site = false;
                    if (site) {
                        i64 d = ((i64)arm - (i64)site) >> 2;
                        if (d < -(1 << 25) || d >= (1 << 25))
                            far_site = true;
                    }
                    if (!far_site) {
                        bool el0_cached = false;
                        if (is_kern_shared) {
                            el0_cached = view_kern_pml4_set(v, (u32)((rip >> 39) & 0x1ff), domain_key);
                        } else if (is_l2_user) {
                            view_shared_slot_set(v, (u32)((rip - SHARED_USER_BASE) >> 30), domain_key);
                            el0_cached = true;
                        } else if (shared >= 0 && engine_shared_is_user_pt_domain(shared_seen[shared].directory)) {
                            view_shared_pt_set(v, rip, domain_key);
                            el0_cached = true;
                        }
                        // For SVC_LOOKUP_MISS (site == 0), only skip HC_TRANSLATE when EL0 _stub_lookup_shared
                        // will hit on subsequent indirect calls/returns; otherwise let HC_TRANSLATE populate v->hash_va.
                        if (site || el0_cached) {
                            pool_reclaim();
                            track_root(v, rip, &w);
                            int track_lvl = is_kern_shared ? 2 : (is_l2_user ? 1 : 0);
                            shadow_slot(v, rip, &w, track_lvl, 0);
                            v->sees_shared = 1;
                            mon_unlock();
                            if (site)
                                link_here(site, kind, arm, rip);
                            return arm;
                        }
                    }
                }
            }
        }
        mon_unlock();
    }
    // Lock-free EL1 fast path for same-page direct links inside PFN-shared Windows DLLs:
    // avoids HC_TRANSLATE + global translatorLock when target is already live in OFF_SHARED_HASH.
    if (!single && c->hybrid && !c->tr_flushed && !view_avx_disabled() &&
        site != 0 && kind != 0 && is_ram(w.gpa)) {
        bool is_leg32_kern = is_legacy32() && c->cpl == 0 && (u32)rip >= 0x80000000u;
        u64 fgpa = w.gpa & ~0xfffULL;
        u64 pfn = fgpa >> 12;
        if ((c->cpl == 3 || is_leg32_kern) && pfn <= 0x00FFFFFFULL &&
            (__atomic_load_n(&page_info[pfn], __ATOMIC_ACQUIRE) & PI_CODE)) {
            u32 pfn_key = KEY_PFN_USER | (c->compat ? KEY_PFN_COMPAT : 0u) |
                          (is_leg32_kern ? KEY_PFN_KERN : 0u) | (u32)pfn;
            u64 arm = shared_hash_lookup(pfn_key, rip);
            if (arm && *(u32 *)arm != 0 && *(u32 *)arm != (0xD4000001u | SVC_DEAD << 5)) {
                BlockEntry *from = find_block(site);
                BlockEntry *to = find_block(arm);
                i64 d = ((i64)arm - (i64)site) >> 2;
                if (from && to && from->key == pfn_key && to->key == pfn_key &&
                    to->rip == rip && (PRIV_VA + OFF_CC + (u64)to->arm_off * 4ULL) == arm &&
                    (from->rip & ~0xfffULL) == (rip & ~0xfffULL) &&
                    d >= -(1 << 25) && d < (1 << 25)) {
                    u64 fva = rip & ~0xfffULL;
                    bool tracked = (me->last_x_view == c->view + 1 && me->last_x_va == fva &&
                                    me->last_x_gpa == fgpa &&
                                    __atomic_load_n(&pt_write_seq, __ATOMIC_ACQUIRE) == me->last_x_pt_seq &&
                                    __atomic_load_n(&shadow_evict_seq, __ATOMIC_ACQUIRE) == me->last_x_evict_seq);
                    if (!tracked) {
                        mon_lock();
                        me->lock_site = 3;
                        bool held_by_peer = false;
                        for (u32 cpu = 0; smp && cpu < c0->vcpu_count; cpu++) {
                            MonCpu *m = (MonCpu *)(PRIV_VA + OFF_MON_CPU + cpu * CTX_SLOT);
                            if (m != me && __atomic_load_n(&m->smc_held, __ATOMIC_ACQUIRE) == fgpa + 1) {
                                held_by_peer = true;
                                break;
                            }
                        }
                        if (!held_by_peer && (page_info[pfn] & PI_CODE)) {
                            pool_reclaim();
                            track_root(v, rip, &w);
                            mark_x_slot(shadow_slot(v, rip, &w, 0, 0));
                            bool moved = false;
                            if (smp) {
                                Walk now = x86_walk(c->cr3, rip, 16 | (c->cpl == 3 ? 4 : 0), true);
                                moved = !now.ok || (now.gpa & ~0xfffULL) != fgpa;
                            }
                            if (moved) {
                                mon_unlock();
                                goto again;
                            }
                            if (*(u32 *)arm != 0 && *(u32 *)arm != (0xD4000001u | SVC_DEAD << 5)) {
                                me->last_x_view = c->view + 1;
                                me->last_x_va = fva;
                                me->last_x_gpa = fgpa;
                                me->last_x_pt_seq = __atomic_load_n(&pt_write_seq, __ATOMIC_ACQUIRE);
                                me->last_x_evict_seq = __atomic_load_n(&shadow_evict_seq, __ATOMIC_ACQUIRE);
                                tracked = true;
                            }
                        }
                        mon_unlock();
                    }
                    if (tracked) {
                        link_here(site, kind, arm, rip);
                        return arm;
                    }
                }
            }
        }
    }
    if (!single && is_ram(w.gpa)) {
        u64 fgpa = w.gpa & ~0xfffULL;
        if (!(__atomic_load_n(&page_info[fgpa >> 12], __ATOMIC_ACQUIRE) & PI_CODE)) {
            mon_lock();
            me->lock_site = 3;
            bool held_by_peer = false;
            for (u32 cpu = 0; smp && cpu < c0->vcpu_count; cpu++) {
                MonCpu *m = (MonCpu *)(PRIV_VA + OFF_MON_CPU + cpu * CTX_SLOT);
                if (m != me && __atomic_load_n(&m->smc_held, __ATOMIC_ACQUIRE) == fgpa + 1) {
                    held_by_peer = true;
                    break;
                }
            }
            if (!held_by_peer && !(page_info[fgpa >> 12] & PI_CODE)) {
                pool_reclaim();
                write_protect_frame(fgpa);
                __atomic_store_n(&page_info[fgpa >> 12], page_info[fgpa >> 12] | PI_CODE, __ATOMIC_RELEASE);
            }
            mon_unlock();
        }
    }
    c->req_a[0] = c->view;
    c->req_a[1] = rip;
    c->req_a[2] = site;
    c->req_a[3] = kind;
    // rip is an x86 boundary with all state in place: while another vCPU holds the translator, an interrupt may be
    // taken here instead of waiting for it, and the instruction asks again on return.
    bool may_busy = c->hybrid && smp && !single && !no_busy && (c->rflags_sys & RF_IF) && rip != c->irq_shadow_rip;
    c->req_a[4] = (u64)single | (may_busy ? 2 : 0);
    c->req_a[5] = c->cr3;
    hostcall(HC_TRANSLATE);
    if (may_busy && c->req_r[3] == TR_BUSY && !c->req_r[0] && !c->req_r[1]) {
        apic_merge_host();
        apic_timer_check();
        hv_stimer_check();
        if (__atomic_load_n(&c->irq_line, __ATOMIC_ACQUIRE) && !c->irq_pending)
            sync_host_irq(true);
        u32 vector = apic_ready_vector();
        if (vector || c->irq_pending) {
            irq_deliver_now(rip, vector);
            mon_restart();
        }
        no_busy = true; // nothing to take after all: wait for the translator this time
        goto again;
    }
    u64 fault = c->req_r[0] ? 0 : c->req_r[1];
    if (fault) {
        if (!c->model_kernel)
            shim_fault(14, 0x10, rip, fault - 1);
        Walk f = x86_walk(c->cr3, fault - 1, 16 | (c->cpl == 3 ? 4 : 0), false);
        if (c->hybrid && f.ok) // mapped, but the rest of the instruction is not in RAM
            stop(STOP_FALLBACK, rip, FB_FETCH_NOT_RAM, f.gpa, 0);
        raise_pf(fault - 1, f.fault_err, rip);
        return c->elr;
    }
    if (c->tr_flushed) {
        c->tr_flushed = 0;
        code_cache_reset = true;
        reset_all_return_stacks();
    }
    if (single) {
        me->last_tr_single = true;
        return c->req_r[0]; // runs once and stays unregistered: nothing to protect, and its page must stay writable
    }
    if (c->req_r[0] && !c->req_r[3] && !need_shared_row && (c->req_r[2] & 1)) {
        u64 fgpa = c->req_r[2] & ~1ULL;
        u64 fva = rip & ~0xfffULL;
        if (me->last_x_view == c->view + 1 && me->last_x_va == fva && me->last_x_gpa == fgpa &&
            (__atomic_load_n(&page_info[fgpa >> 12], __ATOMIC_ACQUIRE) & PI_CODE) &&
            __atomic_load_n(&pt_write_seq, __ATOMIC_ACQUIRE) == me->last_x_pt_seq &&
            __atomic_load_n(&shadow_evict_seq, __ATOMIC_ACQUIRE) == me->last_x_evict_seq)
            return c->req_r[0];
    }
    mon_lock();
    me->lock_site = 3;
    // A vCPU writing a code frame gets to finish first. Otherwise another calling into that frame translates and protects it again before the one-off store runs, and the
    // store faults for ever. It lets go at its next monitor entry, one instruction away, so this is short and needs nothing from here.
    for (u32 cpu = 0; smp && cpu < c0->vcpu_count; cpu++) {
        MonCpu *m = (MonCpu *)(PRIV_VA + OFF_MON_CPU + cpu * CTX_SLOT);
        u64 held = __atomic_load_n(&m->smc_held, __ATOMIC_ACQUIRE);
        if (m != me && held && (held == (c->req_r[2] & ~1ULL) + 1 || held == (c->req_r[3] & ~1ULL) + 1)) {
            mon_unlock();
            __asm__ volatile("yield");
            if (c->stop_requested) // that vCPU may itself be waiting for this one to leave the code cache, which it can do here
                hostcall(HC_PARK);
            if (c->tr_flushed) { // and what the host translated above went with it
                c->tr_flushed = 0;
                code_cache_reset = true;
                reset_all_return_stacks();
                site = 0;
                kind = 0;
                goto again;
            }
            mon_lock();
            cpu = ~0u; // and look at them all again
        }
    }
    pool_reclaim();
    bool newly_code = false;
    // Every frame code was read from is write-protected, so a later store invalidates it, and every page-table entry on the
    // way is tracked by marking the leaf slot.
    for (int i = 2; i < 4; i++) {
        u64 fr = c->req_r[i];
        if (!(fr & 1))
            continue;
        u64 gpa = fr & ~1ULL;
        if (!(page_info[gpa >> 12] & PI_CODE)) {
            write_protect_frame(gpa); // then the mark: the translator reads a frame only once it sees that
            __atomic_store_n(&page_info[gpa >> 12], page_info[gpa >> 12] | PI_CODE, __ATOMIC_RELEASE);
            newly_code = true;
        }
    }
    if (!c->req_r[0]) { // the host refused until the frame was protected, which it is now
        mon_unlock();
        if (++attempts >= 8) { // a writer keeps opening it: one instruction from a one-off block is progress
            single = true;
            site = 0;
            kind = 0;
        }
        goto again;
    }
    if (need_shared_row) {
        shared = shared_row(&w, v, rip);
        need_shared_row = false;
    }
    track_root(v, rip, &w);
    u64 page1_va = (c->req_r[0] && c->req_r[3])
                       ? c->req_r[1]
                       : (is_legacy32() ? (u32)((rip & ~0xfffULL) + 4096) : ((rip & ~0xfffULL) + 4096));
    if (shared >= 0) { // this view just needs its own path down to the shared directory/PT slot, so a change above it reaches zap_entry
        u64 sdir = shared_seen[shared].directory;
        bool is_l2_user = !(sdir & (SHARED_COMPAT_TAG | SHARED_USER_PT_TAG));
        int track_lvl = is_l2_user ? 1 : 0;
        shadow_slot(v, rip, &w, track_lvl, 0);
        v->sees_shared = 1;
        shared_mark(shared, rip, v);
        if (c->req_r[3])
            shared_mark(shared, page1_va, v);
        if (is_l2_user) {
            view_shared_slot_set(v, (u32)((rip - SHARED_USER_BASE) >> 30),
                0x40000000u | (u32)((sdir >> 12) & 0x3FFFFFFFu));
        } else if (engine_shared_is_user_pt_domain(sdir)) {
            for (u32 d = 0; d < c0->shared_dir_count; d++) {
                if (c0->shared_dirs[d] == sdir) {
                    view_shared_pt_set(v, rip, 0xC0000000u | d);
                    break;
                }
            }
        }
    } else if (!is_legacy32() && !view_avx_disabled() && c->share_user && c->cpl == 0 && (rip >> 47)) {
        // As for a shared user domain: only the keeper's marks kill, as this view may well be a process about to exit, which would take the kernel's translations with it.
        shadow_slot(v, rip, &w, 2, 0);
        v->sees_shared = 1;
        View *keeper = domain_keeper(w.read[3] & X_ADDR, v);
        mark_x_slot(shadow_slot(keeper, rip, &w, 0, 0));
        if (c->req_r[3]) {
            u64 next = page1_va;
            Walk w2 = x86_walk(c->cr3, next, 0, false);
            if (w2.ok)
                mark_x_slot(shadow_slot(keeper, next, &w2, 0, 0));
        }
        view_kern_pml4_set(v, (u32)((rip >> 39) & 0x1ff),
            0x40000000u | (u32)((w.read[3] >> 12) & 0x3FFFFFFFu));
    } else {
        mark_x_slot(shadow_slot(v, rip, &w, 0, 0));
        if (!is_legacy32() && !view_avx_disabled() && c->cpl == 0 && (rip >> 47)) { // shared with other views: the domain's keeper must see writes to this mapping too
            View *keeper = domain_keeper(w.read[3] & X_ADDR, v);
            if (keeper != v)
                mark_x_slot(shadow_slot(keeper, rip, &w, 0, 0));
        }
        if (c->req_r[3]) { // a straddling instruction: a change to the next page's mapping must invalidate this block as well
            u64 next = page1_va;
            Walk w2 = x86_walk(c->cr3, next, 0, false);
            if (w2.ok) {
                track_root(v, next, &w2);
                mark_x_slot(shadow_slot(v, next, &w2, 0, 0));
            }
        }
    }
    if (smp) {
        // The host read tables with nothing protecting them, and a frame's mark may have gone since. From here a store or remap finds this block, and anything earlier
        // shows now: look again, and if it moved or the frame needed marking again, what was translated may be stale.
        Walk now = x86_walk(c->cr3, rip, 16 | (c->cpl == 3 ? 4 : 0), true);
        bool moved = !now.ok || (now.gpa & ~0xfffULL) != (c->req_r[2] & ~1ULL);
        if (c->req_r[3]) { // a block that runs onto the next page
            u64 next_va = page1_va;
            Walk next = x86_walk(c->cr3, next_va, 16 | (c->cpl == 3 ? 4 : 0), false);
            moved = moved || !next.ok || (next.gpa & ~0xfffULL) != (c->req_r[3] & ~1ULL);
        }
        if (newly_code || moved) {
            u64 r2 = c->req_r[2], r3 = c->req_r[3];
            mon_unlock();
            c->req_a[1] = KILL_STORE;
            c->req_a[0] = r2 & ~1ULL;
            hostcall(HC_SMC);
            if (r3 & 1) {
                c->req_a[0] = r3 & ~1ULL;
                hostcall(HC_SMC);
            }
            reset_all_return_stacks();
            // Over again, unless another vCPU keeps storing to this frame, as with code and busy data on one page. Then one instruction, from a one-off block no store can take
            // away, is progress however often that happens.
            site = 0;
            kind = 0;
            single = ++attempts >= 8;
            goto again;
        }
    }
    if (!c->req_r[3] && (c->req_r[2] & 1)) {
        me->last_x_view = c->view + 1;
        me->last_x_va = rip & ~0xfffULL;
        me->last_x_gpa = c->req_r[2] & ~1ULL;
        me->last_x_pt_seq = __atomic_load_n(&pt_write_seq, __ATOMIC_ACQUIRE);
        me->last_x_evict_seq = __atomic_load_n(&shadow_evict_seq, __ATOMIC_ACQUIRE);
    }
    mon_unlock();
    return c->req_r[0];
}

// ---- Page-table writes ----


static inline void mmu_xmark_zap(u64 old, u32 view) {
    if (c->profile_mmu_observations && zap_why < KILL_KINDS)
        c->stat_mmu_xmark_zaps[zap_why * 4 + (views[view].keeper != 0) * 2 + (old & 1)]++;
}

static void inv_batch_flush(void) {
    if (!c->inv_count)
        return;
    hostcall(HC_VIEW_INVALIDATE_BATCH);
    c->inv_count = 0;
    reset_all_return_stacks();
}

static void inv_batch_queue(u32 view, u64 va, u32 why, bool unmoved, bool keeper) {
    u32 n = c->inv_count;
    if (n >= INV_BATCH_MAX) {
        inv_batch_flush();
        n = 0;
    }
    c->inv_va[n] = va;
    c->inv_meta[n] = (u64)(view & 0xffffu) | ((u64)(why & 0xffu) << 16) | ((u64)(unmoved ? 1u : 0u) << 24) | ((u64)(keeper ? 1u : 0u) << 25);
    c->inv_count = n + 1;
}

// Downgrades all writable (AP_RW) shadow data mappings under a higher-level entry to AP_RO
// without disturbing PTE_X_MARK or invalidating translated code blocks. Used when a live
// higher-level guest PT entry clears X_RW (1->0) or a 2 MiB/1 GiB PS=1 entry clears X_D (1->0)
// while preserving (X_P | X_US | X_PS | X_NX | X_ADDR).
static bool downgrade_table_rw(u32 idx) {
    ShadowDesc *d = &desc[idx];
    u64 *t = pool_page(idx);
    bool changed = false;
    if (d->level == 0) {
        // Scan all 512 entries (not gated on d->rw_count) because PI_DIRECT and
        // high-direct AP_RW leaf entries are intentionally omitted from rmap/rw_count.
        for (int i = 0; i < 512; i += 4) {
            if ((t[i] | t[i + 1] | t[i + 2] | t[i + 3]) == 0)
                continue;
            for (int k = 0; k < 4; k++) {
                u64 sv = t[i + k];
                if ((sv & 1) && (sv & AP_RO) == AP_RW) {
                    if (sv & PTE_CONT) {
                        break_cont_group(&t[i + k], d, true);
                        changed = true;
                    } else {
                        if ((sv & PTE_ADDR) < c->ram_size)
                            rmap_remove(sv & PTE_ADDR, &t[i + k]);
                        t[i + k] = sv | AP_RO;
                        changed = true;
                    }
                }
            }
        }
        return changed;
    }
    for (int i = 0; i < 512; i++) {
        u64 sv = t[i];
        if (!sv)
            continue;
        if (d->level == 1 && is_block_desc(sv)) {
            if ((sv & AP_RO) == AP_RW) {
                if ((sv & PTE_ADDR) < c->ram_size)
                    rmap2m_remove(sv & PTE_ADDR, &t[i]);
                t[i] = sv | AP_RO;
                changed = true;
            }
        } else if (is_table_desc(sv)) {
            if (downgrade_table_rw(pool_index((void *)IPA_TO_VA(sv & PTE_ADDR))))
                changed = true;
        }
    }
    return changed;
}

static void downgrade_entry_rw(u64 *e, const ShadowDesc *d) {
    LOCK_REQUIRED();
    u64 v = *e;
    if (d->level == 1 && is_block_desc(v)) {
        if ((v & AP_RO) == AP_RW) {
            if ((v & PTE_ADDR) < c->ram_size)
                rmap2m_remove(v & PTE_ADDR, e);
            *e = v | AP_RO;
            tlbi_va(view_asid(d->view), pte_va(e, d));
        }
        return;
    }
    if (is_table_desc(v)) {
        if (downgrade_table_rw(pool_index((void *)IPA_TO_VA(v & PTE_ADDR)))) {
            __asm__ volatile("dsb ishst\n tlbi aside1is, %0\n dsb ish\n isb"
                             : : "r"((u64)view_asid(d->view) << 48) : "memory");
        }
    }
}

// Classifies a higher-level (level 1=PD, 2=PDPT, 3=PML4) guest PT slot mutation for both
// non-destructive preservation and tally diagnostics:
//   0: live-to-live preserved (same64 / sw bits / X_A 0->1 / non-leaf X_D / X_RW 0->1)
//   1: live-to-live RW-clear or 2M/1G PS=1 D-clear (needs AP_RW->AP_RO downgrade only)
//   2: live-to-live PFN/ADDR changed
//   3: live-to-live PS changed (2M/1G split or collapse)
//   4: live-to-live US, NX, or X_A 1->0 (working-set aging) changed
//   5: present -> non-present (or non-present -> non-present on non-empty shadow)
//   6: unknown old value (sub-64b / unaligned / split / pt_retain_release)
static inline u32 classify_high_pt_write(u32 level, bool has_vals, u64 old_val, u64 next_val) {
    if (!has_vals)
        return 6u;
    if (!(next_val & X_P))
        return 5u;
    if (!(old_val & X_P))
        return 2u;
    u64 diff = old_val ^ next_val;
    if (diff & X_ADDR)
        return 2u;
    if (diff & X_PS)
        return 3u;
    if ((diff & (X_US | X_NX)) || ((old_val & X_A) && !(next_val & X_A)))
        return 4u;
    bool rw_cleared = ((old_val & X_RW) != 0) && ((next_val & X_RW) == 0);
    bool is_leaf_ps = (level == 1u || level == 2u) && ((next_val & X_PS) != 0);
    bool dirty_cleared = is_leaf_ps && ((old_val & X_D) != 0) && ((next_val & X_D) == 0);
    return (rw_cleared || dirty_cleared) ? 1u : 0u;
}

static void zap_entry(u64 *e, const ShadowDesc *d) {
    u64 v = *e;
    if (!v)
        return;
    if (d->level == 0 && (v & 1) && (v & PTE_CONT) && !evicting && !me->batch_tlbi) {
        break_cont_group(e, d, true);
        return;
    }
    *e = 0;
    if (d->level == 0) {
        u64 va = pte_va(e, d);
        if (v & 1) {
            if ((v & AP_RO) == AP_RW && (v & PTE_ADDR) < c->ram_size)
                rmap_remove(v & PTE_ADDR, e);
            if (!evicting && !me->batch_tlbi) {
                if (me->batch_tlbi_va) {
                    if (!me->batch_tlbi_va_dirty) {
                        __asm__ volatile("dsb ishst" : : : "memory");
                        me->batch_tlbi_va_dirty = true;
                    }
                    u64 op = ((u64)view_asid(d->view) << 48) | ((va >> 12) & ((1ULL << 44) - 1));
                    __asm__ volatile("tlbi vae1is, %0" : : "r"(op) : "memory");
                } else {
                    tlbi_va(view_asid(d->view), va);
                }
            }
        }
        if (v & PTE_X_MARK) {
            desc[pool_index(e)].xmark_count--;
            __atomic_fetch_add(&shadow_evict_seq, 1, __ATOMIC_RELEASE);
            if (!evicting) {
                mmu_xmark_zap(v, d->view);
                bool unmoved = false;
                if ((v & 1) && zap_why == KILL_PT_FLOOD) {
                    walk_any_tables = true;
                    u8 wmode = view_walk_mode(views[d->view].cpl);
                    Walk now = x86_walk_mode(views[d->view].cr3, va, 0, false, wmode);
                    walk_any_tables = false;
                    unmoved = now.ok && (now.gpa & ~0xfffULL) == (v & PTE_ADDR);
                }
                bool keeper = views[d->view].keeper || !c->share_user;
                if (me->batch_inv || (smp && me->lock_depth)) {
                    inv_batch_queue(d->view, va, zap_why, unmoved, keeper);
                } else {
                    c->req_a[0] = d->view;
                    c->req_a[1] = va;
                    c->req_a[2] = zap_why;
                    c->req_a[3] = unmoved;
                    c->req_a[4] = keeper;
                    hostcall(HC_VIEW_INVALIDATE_VA);
                    reset_all_return_stacks();
                }
            }
        }
    } else if (d->level == 1 && is_block_desc(v)) {
        if ((v & AP_RO) == AP_RW && (v & PTE_ADDR) < c->ram_size)
            rmap2m_remove(v & PTE_ADDR, e);
        if (!evicting && !me->batch_tlbi) {
            if (me->batch_tlbi_va) {
                if (!me->batch_tlbi_va_dirty) {
                    __asm__ volatile("dsb ishst" : : : "memory");
                    me->batch_tlbi_va_dirty = true;
                }
                u64 op = ((u64)view_asid(d->view) << 48) | ((pte_va(e, d) >> 12) & ((1ULL << 44) - 1));
                __asm__ volatile("tlbi vae1is, %0" : : "r"(op) : "memory");
            } else {
                tlbi_va(view_asid(d->view), pte_va(e, d));
            }
        }
    } else if (is_table_desc(v)) {
        bool kernel_slot = false;
        if (d->level == 3) {
            u32 pml4_i = (u32)(((u64)e & 0xfff) >> 3);
            if (pml4_i >= 256) {
                View *vv = &views[d->view];
                if (vv->kern_pml4_count) {
                    for (u32 s = 0; s < vv->kern_pml4_count; s++) {
                        if (vv->kern_pml4_idx[s] == pml4_i) {
                            kernel_slot = true;
                            break;
                        }
                    }
                    if (!kernel_slot && vv->kern_pml4_count >= 4)
                        kernel_slot = true;
                } else if ((vv->cpl & 3) == 0) {
                    kernel_slot = true;
                }
                if (!kernel_slot && vv->sees_shared && !evicting)
                    c->stat_view_forget_skip++;
            }
        }
        bool compat_parent = false;
        // Follow the actual shared-table edge, not every low-address parent
        // mutation. XNU's based copy windows change unrelated kernel mappings
        // constantly; forgetting all translations there defeats kernel sharing.
        // Higher-level removal visits these level-1 edges through zap_table.
        if (d->level == 1 && views[d->view].sees_shared && !evicting &&
            (views[d->view].cpl & 4) && pte_va(e, d) < (1ULL << 32)) {
            const ShadowDesc *child = &desc[pool_index((void *)IPA_TO_VA(v & PTE_ADDR))];
            u64 domain = engine_shared_compat_domain(pte_va(e, d), child->guest_table);
            if (!(views[d->view].cpl & 3))
                domain |= SHARED_COMPAT_KERNEL;
            for (u32 i = 0; i < c0->shared_dir_count; i++) {
                if (c0->shared_dirs[i] == domain) {
                    compat_parent = true;
                    break;
                }
            }
        }
        bool user_pt_parent = false;
        if (d->level == 1 && views[d->view].sees_shared && !evicting &&
            !(views[d->view].cpl & 4) && (views[d->view].cpl & 3) == 3) {
            u64 sva = pte_va(e, d);
            if (sva >= SHARED_USER_BASE && sva < SHARED_USER_END) {
                const ShadowDesc *child = &desc[pool_index((void *)IPA_TO_VA(v & PTE_ADDR))];
                u64 domain = engine_shared_user_pt_domain(sva, child->guest_table);
                for (u32 i = 0; i < c0->shared_dir_count; i++) {
                    if (c0->shared_dirs[i] == domain) {
                        user_pt_parent = true;
                        break;
                    }
                }
            }
        }
        bool user_shared_slot = false;
        if (d->level == 2) {
            u64 sva = pte_va(e, d);
            if (sva >= SHARED_USER_BASE && sva < SHARED_USER_END) {
                u32 sidx = (u32)((sva - SHARED_USER_BASE) >> 30);
                user_shared_slot = (sidx < 32) ? ((views[d->view].shared_slot_mask & (1u << sidx)) != 0) : true;
            }
        }
        if ((kernel_slot || compat_parent || user_pt_parent || user_shared_slot) && views[d->view].sees_shared && !evicting) { // what its lookups mean may have changed
            views[d->view].sees_shared = 0;
            view_shared_slots_clear(d->view);
            __atomic_fetch_add(&shadow_evict_seq, 1, __ATOMIC_RELEASE);
            // Execute HC_VIEW_FORGET synchronously under mon_lock (same mon_lock -> translatorLock
            // order as HC_SMC) so peer vCPUs cannot read stale hash_va entries or race with new inserts
            // after mon_unlock().
            c->req_a[0] = d->view;
            hostcall(HC_VIEW_FORGET);
            // Reset return stack only for the affected view instead of all 512 views across all vCPUs.
            u32 ngen = __atomic_add_fetch(&views[d->view].rs_gen, 1, __ATOMIC_RELEASE);
            if (d->view == c->view) {
                c->x[R_RS] = c->rs_top;
                me->rs_saved[d->view] = c->rs_top;
                me->rs_gen_seen[d->view] = ngen;
            }
        }
        zap_table(pool_index((void *)IPA_TO_VA(v & PTE_ADDR)));
    }
}

static void zap_table(u32 idx) {
    LOCK_REQUIRED();
    bool prev_batch = me->batch_tlbi;
    bool prev_inv = me->batch_inv;
    me->batch_tlbi = true;
    me->batch_inv = true;
    ShadowDesc *d = &desc[idx];
    if (!prev_batch && !evicting) {
        // The parent slot pointing here is already zeroed under mon_lock.
        // Flush the view's TLB and walk caches across all cores BEFORE clearing
        // children or recycling pages onto pool_free_head (which writes non-zero
        // freelist links into t[0]).
        __asm__ volatile("dsb ishst\n tlbi aside1is, %0\n dsb ish\n isb"
                         : : "r"((u64)view_asid(d->view) << 48) : "memory");
    }
    u64 *t = pool_page(idx);
    if (d->level == 3) {
        for (int i = 0; i < 512; i++) {
            if (!d->va_base && (u64)i == ((PRIV_VA >> 39) & 0x1ff))
                continue; // the private slots of root0 are not shadows; root1 holds kernel mappings
            if (!d->va_base && (u64)i == ((RAM_ALIAS_VA >> 39) & 0x1ff))
                continue;
            if (t[i])
                zap_entry(&t[i], d);
        }
    } else if (d->level == 0) {
        if (evicting) {
            // pool_alloc() zeroes every recycled page; skip leaf tables with zero live rmap entries completely.
            if (d->rw_count) {
                for (int i = 0; i < 512 && d->rw_count; i += 4) {
                    if ((t[i] | t[i + 1] | t[i + 2] | t[i + 3]) == 0)
                        continue;
                    for (int k = 0; k < 4; k++) {
                        u64 v = t[i + k];
                        if ((v & 1) && (v & AP_RO) == AP_RW && (v & PTE_ADDR) < c->ram_size)
                            rmap_remove(v & PTE_ADDR, &t[i + k]);
                    }
                }
            }
        } else if (d->rw_count || d->xmark_count) {
            // Already flushed TLB via tlbi aside1is above and pool_alloc() zeroes on reuse:
            // skip leaf tables with neither live rmap entries nor PTE_X_MARKs completely.
            for (int i = 0; i < 512 && (d->rw_count || d->xmark_count); i += 4) {
                if ((t[i] | t[i + 1] | t[i + 2] | t[i + 3]) == 0)
                    continue;
                if (t[i])
                    zap_entry(&t[i], d);
                if (t[i + 1])
                    zap_entry(&t[i + 1], d);
                if (t[i + 2])
                    zap_entry(&t[i + 2], d);
                if (t[i + 3])
                    zap_entry(&t[i + 3], d);
            }
        }
    } else {
        for (int i = 0; i < 512; i += 4) {
            if ((t[i] | t[i + 1] | t[i + 2] | t[i + 3]) == 0)
                continue;
            if (t[i])
                zap_entry(&t[i], d);
            if (t[i + 1])
                zap_entry(&t[i + 1], d);
            if (t[i + 2])
                zap_entry(&t[i + 2], d);
            if (t[i + 3])
                zap_entry(&t[i + 3], d);
        }
    }
    me->batch_tlbi = prev_batch;
    me->batch_inv = prev_inv;
    if (!prev_inv && (!smp || !me->lock_depth))
        inv_batch_flush();
    if (d->guest_table != ~0ULL && d->guest_table < c->ram_size) {
        u32 fr = (u32)(d->guest_table >> 12);
        if (d->prev_mirror)
            desc[d->prev_mirror - 1].next_mirror = d->next_mirror;
        else if (mirror_head[fr] == idx + 1)
            mirror_head[fr] = d->next_mirror;
        if (d->next_mirror)
            desc[d->next_mirror - 1].prev_mirror = d->prev_mirror;
        d->next_mirror = 0;
        d->prev_mirror = 0;
        d->guest_table = ~0ULL;
    }

    *(u32 *)t = pool_free_head;
    pool_free_head = idx + 1;
    pool_free_count++;
}

// A guest wrote a tracked table: drop every shadow entry that mirrors the slot. The next access refaults and refills.
// A frame written many times with no walk through it in between has stopped being a page table (a freed one reused as data, say). Unshadow
// it, or every store to it would trap for as long as the frame lives.
#define PT_FLOOD_WRITES 64
static inline bool pt_flood_decision(ShadowDesc *d, bool nobody_home) {
    if (!(d->level < 3 && d->parent))
        return false;
    bool has_code = c->hybrid && d->level == 0 && d->xmark_count > 0;
    u32 max_writes = has_code ? 128u : PT_FLOOD_WRITES;
    bool threshold = ++d->writes > max_writes;
    if (c->keeper_inactive_guard && nobody_home && views[d->view].keeper) {
        if (!threshold) {
            c->stat_keeper_inactive_suppressed++;
            return false; // Keep tracking: the caller still zaps the written slot, including all affected execute marks.
        }
        c->stat_keeper_inactive_threshold_fallbacks++;
    }
    u32 nh_limit = has_code ? 32u : c->nobody_home_flood_writes;
    if (nobody_home && !views[d->view].keeper && nh_limit && d->writes <= nh_limit)
        return false;
    if (!(threshold || nobody_home))
        return false;
    if (c->profile_mmu_observations) {
        u32 cause = threshold ? (nobody_home ? 2 : 0) : 1;
        c->stat_mmu_flood_decisions[cause * 2 + (views[d->view].keeper != 0)]++;
    }
    return true;
}

// When a vCPU in a 32-bit kernel (compatibility mode, CPL 0) clears a present page-directory-pointer entry (1 GB) of
// its own active address space, keep that entry for its own walks and in its own view until the next CR0, CR3, CR4,
// INVLPG, or INVPCID (emulating TLB persistence while awaiting CR3 swap); see NF/VirtualIntelMacOnAppleSilicon@21f1bf68.
static void pt_retain_forget(u64 gpa_slot) {
    for (u32 k = 0; k < me->retain_n; k++)
        if (me->retain_slot[k] == gpa_slot) {
            me->retain_n--;
            me->retain_slot[k] = me->retain_slot[me->retain_n];
            me->retain_val[k] = me->retain_val[me->retain_n];
            return;
        }
}
static bool pt_retain_begin(u64 gpa_slot) {
    bool known = me->pt_old_valid;
    u64 old = me->pt_old;
    me->pt_old_valid = false;
    if (me->retain_n)
        pt_retain_forget(gpa_slot);
    if (!known || !c->hybrid || !c->compat || c->cpl != 0 || !(old & X_P) || (old & X_PS) || !is_ram(gpa_slot))
        return false;
    if (__atomic_load_n((u64 *)RAM(gpa_slot), __ATOMIC_RELAXED) & X_P)
        return false;
    u64 root = c->cr3 & X_ADDR;
    if (me->retain_n == 4 || (me->retain_n && me->retain_cr3 != root))
        return false;
    u32 fr = (u32)(gpa_slot >> 12), i = (u32)((gpa_slot & 0xfff) >> 3);
    bool mine = false;
    for (u32 it = mirror_head[fr]; it && !mine; it = desc[it - 1].next_mirror)
        mine = desc[it - 1].view == c->view && desc[it - 1].level == 2 && (pool_page(it - 1)[i] & 1);
    if (!mine)
        return false;
    me->retain_cr3 = root;
    me->retain_slot[me->retain_n] = gpa_slot;
    me->retain_val[me->retain_n++] = old;
    return true;
}
static void pt_slot_changed(u64 gpa_slot);
// The CR0, CR3 or CR4 write, or the INVLPG/INVPCID, that ends what a TLB would have kept.
static void pt_retain_release(void) {
    if (!me->retain_n)
        return;
    u64 slots[4];
    u32 n = me->retain_n;
    for (u32 k = 0; k < n; k++)
        slots[k] = me->retain_slot[k];
    me->retain_n = 0;
    mon_lock();
    for (u32 k = 0; k < n; k++)
        pt_slot_changed(slots[k]);
    mon_unlock();
}

static void pt_slot_changed_ex(u64 gpa_slot, bool same64, bool exec_same64,
                               bool has_vals, u64 old_val, u64 next_val) {
    if (!same64)
        __atomic_fetch_add(&pt_write_seq, 1, __ATOMIC_RELEASE);
    bool retain = (me->pt_old_valid || me->retain_n) && pt_retain_begin(gpa_slot);
    u32 fr = (u32)(gpa_slot >> 12), i = (u32)((gpa_slot & 0xfff) >> 3);
    bool prev_tlbi_va = me->batch_tlbi_va;
    bool prev_inv = me->batch_inv;
    me->batch_tlbi_va = true;
    me->batch_inv = true;
    zap_why = KILL_PT_LEAF;
    for (u32 it = mirror_head[fr], next; it; it = next) {
        ShadowDesc *d = &desc[it - 1];
        u64 *t = pool_page(it - 1);
        next = d->next_mirror;
        if (retain && d->view == c->view)
            continue;
        u32 vmode = views[d->view].cpl;
        bool v_leg32 = view_is_legacy32(vmode);
        bool v_pae32 = view_is_pae32(vmode);
        bool v_nonpae32 = view_is_nonpae32(vmode);
        if (v_nonpae32) {
            // An 8-byte gpa_slot covers two adjacent 4-byte guest entries k0 and k0+1 (both share the same half/quad).
            u32 k0 = (u32)(((gpa_slot & 0xfffULL) >> 2) & ~1ULL);
            if (d->level == 0 && (k0 >> 9) != ((d->va_base >> 21) & 1u))
                continue;
            if (d->level == 1 && (k0 >> 8) != ((d->va_base >> 30) & 3u))
                continue;
        }
        if (!v_nonpae32 && d->level == 0 && t[i] && exec_same64 && (t[i] & PTE_X_MARK) && c->hybrid) {
            u64 v = t[i];
            t[i] = PTE_X_MARK;
            if (v & 1) {
                if ((v & AP_RO) == AP_RW && (v & PTE_ADDR) < c->ram_size)
                    rmap_remove(v & PTE_ADDR, &t[i]);
                if (!me->batch_tlbi_va_dirty) {
                    __asm__ volatile("dsb ishst" : : : "memory");
                    me->batch_tlbi_va_dirty = true;
                }
                u64 op = ((u64)view_asid(d->view) << 48) | ((pte_va(&t[i], d) >> 12) & ((1ULL << 44) - 1));
                __asm__ volatile("tlbi vae1is, %0" : : "r"(op) : "memory");
            }
            continue;
        }
        // Live-to-live non-exec-changing writes on higher-level (L1=PD, L2=PDPT) entries preserve
        // shadow tables and PTE_X_MARK (downgrading AP_RW->AP_RO only when X_RW or PS=1 X_D clears)
        // before pt_flood_decision so active kernel tables are never flood-unshadowed or mass-killed.
        if (!v_nonpae32 && c->hybrid && (d->level == 1 || d->level == 2) && t[i] && has_vals) {
            u32 hcls = classify_high_pt_write(d->level, true, old_val, next_val);
            if (hcls <= 1u) {
                c->stat_pt_high_class[d->level - 1u][hcls]++;
                if (hcls == 1u)
                    downgrade_entry_rw(&t[i], d);
                continue;
            }
        }
        // A user table of an address space no vCPU is in: it is being torn down or its frame reused, and every store would trap. It refills if that address space ever runs.
        bool is_user_va = v_leg32 ? (d->va_base < 0x80000000ULL) : ((d->va_base >> 47) == 0);
        bool nobody_home = d->view != c->view && is_user_va && !view_pinned(d->view);
        if (pt_flood_decision(d, nobody_home)) {
            u64 *parent = d->parent;
            ShadowDesc pd = desc[pool_index(parent)];
            c->stat_pt_unshadow++;
            zap_why = KILL_PT_FLOOD;
            if (is_table_desc(*parent) && (*parent & PTE_ADDR) == VA_TO_IPA((u64)t))
                zap_entry(parent, &pd); // zap_table already broadcasts tlbi aside1is for d->view
            else
                zap_table(it - 1);
            zap_why = KILL_PT_LEAF;
            next = mirror_head[fr]; // the list changed; anything still on it restarts, each has a bounded counter
            if (!next)
                page_info[fr] &= ~PI_PT;
            continue;
        }
        if (d->level == 3) {
            View *v = &views[d->view];
            if (v_pae32) {
                if (d->va_base == 0 && gpa_slot >= v->cr3 && gpa_slot < v->cr3 + 32ULL) {
                    u64 *r = (u64 *)v->root0;
                    if (r[0]) {
                        ShadowDesc rd = *d;
                        rd.level = 3;
                        zap_why = KILL_PT_TABLE;
                        zap_entry(&r[0], &rd);
                        zap_why = KILL_PT_LEAF;
                        __asm__ volatile("dsb ishst\n tlbi aside1is, %0\n dsb ish\n isb" : : "r"((u64)view_asid(d->view) << 48));
                        next = d->next_mirror;
                    }
                }
                continue;
            }
            if (v_nonpae32)
                continue; // PD is mirrored at level == 1 (1 GiB quads)
            ShadowDesc *dr0 = &desc[pool_index((void *)v->root0)];
            if (d == dr0 && d->view != c->view && v->valid == 1) {
                // The user half of a root going to zero with nobody in it: the address space is gone and its frame is being cleared, one trap per slot. It rebuilds if it was not gone.
                if (i < 256 && !*(u64 *)RAM((u64)fr << 12 | (u64)i << 3) && !v->keeper) {
                    if (view_pinned(d->view))
                        view_unpin_mine(d->view);
                    if (!view_pinned(d->view)) {
                        view_drop(d->view);
                        zap_why = KILL_PT_LEAF;
                        next = mirror_head[fr];
                        if (!next)
                            page_info[fr] &= ~PI_PT;
                        continue;
                    }
                }
                // Repeated writes to an inactive root (e.g. a freed PML4 reused as user data or kernel pool) flood-drop the view.
                u32 root_limit = (c->cpl == 3) ? 16u : PT_FLOOD_WRITES;
                if (++dr0->writes > root_limit) {
                    if (view_pinned(d->view))
                        view_unpin_mine(d->view);
                    if (!view_pinned(d->view)) {
                        if (v->keeper)
                            view_release_keeper(d->view);
                        view_drop(d->view);
                        c->stat_pt_unshadow++;
                        zap_why = KILL_PT_LEAF;
                        next = mirror_head[fr];
                        if (!next)
                            page_info[fr] &= ~PI_PT;
                        continue;
                    }
                    if (!v->stale_pin) {
                        v->stale_pin = 1;
                        __atomic_fetch_add(&pin_stale_count, 1, __ATOMIC_RELEASE);
                    }
                }
            }
            u64 *r = (i < 256) ? (u64 *)v->root0 : (u64 *)v->root1;
            if (i == ((PRIV_VA >> 39) & 0x1ff) || i == ((RAM_ALIAS_VA >> 39) & 0x1ff))
                continue;
            if (r[i]) {
                ShadowDesc rd = *d;
                rd.level = 3;
                u32 hcls = classify_high_pt_write(3u, has_vals, old_val, next_val);
                c->stat_pt_high_class[2][hcls]++;
                if (c->hybrid && hcls <= 1u) {
                    if (hcls == 1u)
                        downgrade_entry_rw(&r[i], &rd);
                    continue;
                }
                zap_why = KILL_PT_TABLE;
                zap_entry(&r[i], &rd); // zap_table already broadcasts tlbi aside1is for d->view
                zap_why = KILL_PT_LEAF;
                next = d->next_mirror;
            }
            continue;
        }
        if (v_nonpae32) {
            u32 k0 = (u32)(((gpa_slot & 0xfffULL) >> 2) & ~1ULL);
            if (d->level == 0) {
                u32 half = (u32)((d->va_base >> 21) & 1u);
                for (u32 k = k0; k <= k0 + 1u; k++) {
                    if ((k >> 9) == half) {
                        u32 s = k & 511u;
                        if (t[s]) {
                            zap_why = KILL_PT_LEAF;
                            zap_entry(&t[s], d);
                        }
                    }
                }
            } else if (d->level == 1) {
                u32 quad = (u32)((d->va_base >> 30) & 3u);
                bool zapped = false;
                for (u32 k = k0; k <= k0 + 1u; k++) {
                    if ((k >> 8) == quad) {
                        u32 base_s = (k & 255u) * 2u;
                        for (u32 sub = 0; sub < 2u; sub++) {
                            if (t[base_s + sub]) {
                                zap_why = KILL_PT_TABLE;
                                zap_entry(&t[base_s + sub], d);
                                zapped = true;
                            }
                        }
                    }
                }
                if (zapped) {
                    zap_why = KILL_PT_LEAF;
                    __asm__ volatile("dsb ishst\n tlbi aside1is, %0\n dsb ish\n isb" : : "r"((u64)view_asid(d->view) << 48));
                    c->stat_pt_writes_zap++;
                    next = d->next_mirror;
                }
            }
            continue;
        }
        if (t[i]) {
            // Only an exact pre-store value returned by the opt-in aligned64
            // atomic exchange supplies this witness. Still run every flood,
            // root-retirement and higher-level action above/as before: repeated
            // identical stores may be a freed table being overwritten as data.
            if (same64 && d->level == 0) {
                c->stat_pte_same64_leaf_skips++;
                if (t[i] & PTE_X_MARK)
                    c->stat_pte_same64_xmark_skips++;
                continue;
            }
            if (exec_same64 && d->level == 0 && (t[i] & PTE_X_MARK)) {
                // Only X_A (0->1)/X_D/X_RW or software bits changed; the page stays
                // present, executable, with identical X_US and physical frame (X_A 1->0 working-set aging
                // is excluded so PTE_X_MARK is invalidated and future fetches re-set X_A). Drop only the
                // data shadow PTE and preserve PTE_X_MARK so live code translations survive without HC_VIEW_INVALIDATE_VA.
                u64 v = t[i];
                t[i] = PTE_X_MARK;
                if (v & 1) {
                    if ((v & AP_RO) == AP_RW && (v & PTE_ADDR) < c->ram_size)
                        rmap_remove(v & PTE_ADDR, &t[i]);
                    if (!me->batch_tlbi_va_dirty) {
                        __asm__ volatile("dsb ishst" : : : "memory");
                        me->batch_tlbi_va_dirty = true;
                    }
                    u64 op = ((u64)view_asid(d->view) << 48) | ((pte_va(&t[i], d) >> 12) & ((1ULL << 44) - 1));
                    __asm__ volatile("tlbi vae1is, %0" : : "r"(op) : "memory");
                }
                continue;
            }
            bool table = d->level > 0;
            if (table && d->level <= 2u) {
                u32 hcls = classify_high_pt_write(d->level, has_vals, old_val, next_val);
                c->stat_pt_high_class[d->level - 1u][hcls]++;
            }
            zap_why = table ? KILL_PT_TABLE : KILL_PT_LEAF;
            zap_entry(&t[i], d);
            if (table) {
                c->stat_pt_writes_zap++;
                next = d->next_mirror;
            }
        }
    }
    me->batch_tlbi_va = prev_tlbi_va;
    if (!prev_tlbi_va && me->batch_tlbi_va_dirty) {
        me->batch_tlbi_va_dirty = false;
        __asm__ volatile("dsb ish\n isb" : : : "memory");
    }
    me->batch_inv = prev_inv;
    if (!prev_inv && (!smp || !me->lock_depth))
        inv_batch_flush();
}

static void pt_slot_changed_impl(u64 gpa_slot, bool same64, bool exec_same64) {
    pt_slot_changed_ex(gpa_slot, same64, exec_same64, false, 0, 0);
}

// All legacy callers retain their original invalidation and retirement behavior.
static void pt_slot_changed(u64 gpa_slot) { pt_slot_changed_ex(gpa_slot, false, false, false, 0, 0); }

// ---- ARM load and store decode, for the forms the translator emits ----
typedef struct {
    u8 bytes, rt, rn;
    bool load, sign, sign32, writeback;
    i64 wb_delta;
} ArmAccess;

static bool arm_decode(u32 w, ArmAccess *a) {
    if ((w & 0x3F000000u) != 0x38000000u && (w & 0x3F000000u) != 0x39000000u)
        return false; // bit 26 set is SIMD; pairs and exclusives live elsewhere
    u32 opc = (w >> 22) & 3, size = w >> 30;
    a->bytes = (u8)(1u << size);
    a->rt = w & 31;
    a->rn = (w >> 5) & 31;
    a->load = opc != 0;
    a->sign = opc >= 2;
    a->sign32 = opc == 3;
    a->writeback = false;
    a->wb_delta = 0;
    if (w & (1u << 24))
        return true; // unsigned immediate
    if (w & (1u << 21)) {
        // Atomics share this space with register offset: only option bits 10 = 2 means a register offset.
        return ((w >> 10) & 3) == 2;
    }
    u32 kind = (w >> 10) & 3;
    if (kind == 2)
        return false; // unprivileged forms are never emitted
    if (kind != 0) {
        a->writeback = true;
        a->wb_delta = (i64)(int32_t)(w << 11) >> 23;
    }
    return true;
}

// Finishes an emulated access: load value into the register, writeback, skip the word.
static void arm_finish(const ArmAccess *a, u64 r) {
    if (a->load && a->rt != 31) {
        if (a->sign) {
            u32 bits = a->bytes * 8u;
            r = (u64)((i64)(r << (64 - bits)) >> (64 - bits));
            if (a->sign32)
                r &= 0xffffffffULL;
        }
        c->x[a->rt] = r;
    }
    if (a->writeback)
        c->x[a->rn] += (u64)a->wb_delta;
    c->elr += 4;
}

// When only the second page refuses a split access, FAR is that page's start, so FAR can't say whether an access is split: work out its real address.
static u64 arm_address(u32 w, const ArmAccess *a) {
    u64 ea = c->x[a->rn]; // rn is never sp: the translator reaches guest memory through general registers
    if (w & (1u << 24)) {
        ea += (u64)((w >> 10) & 0xfff) << (w >> 30);
    } else if (w & (1u << 21)) {
        u32 rm = (w >> 16) & 31, option = (w >> 13) & 7;
        u64 off = rm == 31 ? 0 : c->x[rm];
        if (option == 2)
            off = (u32)off;
        else if (option == 6)
            off = (u64)(i64)(int32_t)off;
        ea += (w & (1u << 12)) ? off << (w >> 30) : off;
    } else if (((w >> 10) & 3) != 1) { // post-index accesses the base as it stands
        ea += (u64)((i64)(int32_t)(w << 11) >> 23);
    }
    return ea;
}
static bool arm_splits(u64 ea, const ArmAccess *a) { return (ea & 0xfff) + a->bytes > 4096; }

static bool is_ram(u64 gpa);
static void pt_slot_changed(u64 gpa);

// A store across a page boundary with a tracked frame on either side. Boots do hundreds of these, mostly file data landing on frames once
// used as tables. Both pages are checked first, so a fault leaves memory as it was.
static void pt_split_store(u64 ea, const ArmAccess *a, u64 val) {
    u64 here = rip_here(c->elr), second = (ea | 0xfff) + 1;
    u32 access = 2 | (c->cpl == 3 ? 4 : 0), first = 4096 - (u32)(ea & 0xfff);
    Walk w1 = x86_walk(c->cr3, ea, access, true);
    if (w1.ok) {
        Walk w2 = x86_walk(c->cr3, second, access, true);
        if (w2.ok && is_ram(w1.gpa) && is_ram(w2.gpa) && !((page_info[w1.gpa >> 12] | page_info[w2.gpa >> 12]) & PI_CODE)) {
            memcpy(RAM(w1.gpa), &val, first);
            memcpy(RAM(w2.gpa), (u8 *)&val + first, a->bytes - first);
            if (page_info[w1.gpa >> 12] & PI_PT)
                pt_slot_changed(w1.gpa & ~7ULL);
            if (page_info[w2.gpa >> 12] & PI_PT)
                pt_slot_changed(w2.gpa & ~7ULL);
            arm_finish(a, 0);
            return;
        }
        if (!w2.ok && w2.fault_err != ~0u) {
            raise_pf(second, w2.fault_err, here);
            return;
        }
    } else if (w1.fault_err != ~0u) {
        raise_pf(ea, w1.fault_err, here);
        return;
    }
    stop(STOP_UNSUPPORTED, here, 5, ea, c->esr); // code on one side, a device or a non-canonical address: TCG has the whole of it
}

static void pt_write_range(u64 gpa, const u8 *buf, u32 len) {
    while (len > 0) {
        u32 off = (u32)(gpa & 7ULL);
        u32 chunk = 8u - off;
        if (chunk > len)
            chunk = len;
        if (off == 0 && chunk == 8u) {
            u64 val;
            memcpy(&val, buf, 8);
            u64 old = __atomic_exchange_n((u64 *)RAM(gpa), val, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&page_info[gpa >> 12], __ATOMIC_ACQUIRE) & PI_PT) {
                me->pt_old = old;
                me->pt_old_valid = true;
                bool same64 = c->pte_same64 && (old == val);
                u64 exec_mask = c->hybrid ? (X_P | X_US | X_NX | X_ADDR) : (X_P | X_US | X_NX | X_A | X_ADDR);
                bool exec_same64 = !same64 && ((old ^ val) & exec_mask) == 0 && (val & X_P) && !(val & X_NX) &&
                                   !((old & X_A) && !(val & X_A));
                pt_slot_changed_impl(gpa, same64, exec_same64);
            }
        } else {
            memcpy(RAM(gpa), buf, chunk);
            if (__atomic_load_n(&page_info[gpa >> 12], __ATOMIC_ACQUIRE) & PI_PT)
                pt_slot_changed(gpa & ~7ULL);
        }
        gpa += chunk;
        buf += chunk;
        len -= chunk;
    }
}

// Emulates wide/SIMD ARM64 stores onto tracked PI_PT frames (GPR STP 8/16B, SIMD STR B/H/S/D/Q 1..16B,
// SIMD STP S/D/Q 8/16/32B) under mon_lock(), avoiding SMP STOP_UNSUPPORTED(5) TCG fallbacks.
static bool try_emulate_pt_wide_store(u64 far) {
    u32 word = *(u32 *)c->elr;
    u8 buf[32];
    u32 total = 0;
    u32 rn = (word >> 5) & 31u;
    if (rn == 31u)
        return false;
    u64 ea = 0;
    bool writeback = false;
    i64 wb_delta = 0;

    if ((word & 0x7E400000u) == 0x28000000u) {
        // GPR STP / STNP (32-bit W = 8B, 64-bit X = 16B)
        u32 sf = word >> 31;
        u32 elem = sf ? 8u : 4u;
        u32 mode = (word >> 23) & 3u;
        i64 imm = (i64)((int32_t)(word << 10) >> 25) * (i64)elem;
        ea = c->x[rn] + (mode == 1u ? 0 : (u64)imm);
        if (mode == 1u || mode == 3u) {
            writeback = true;
            wb_delta = imm;
        }
        u32 rt1 = word & 31u, rt2 = (word >> 10) & 31u;
        u64 v1 = rt1 == 31u ? 0 : c->x[rt1];
        u64 v2 = rt2 == 31u ? 0 : c->x[rt2];
        if (sf) {
            memcpy(buf, &v1, 8);
            memcpy(buf + 8, &v2, 8);
            total = 16u;
        } else {
            u32 w1 = (u32)v1, w2 = (u32)v2;
            memcpy(buf, &w1, 4);
            memcpy(buf + 4, &w2, 4);
            total = 8u;
        }
    } else if ((word & 0x3E400000u) == 0x2C000000u) {
        // SIMD/FP STP / STNP (S = 8B, D = 16B, Q = 32B VSTP128)
        u32 opc = word >> 30;
        if (opc == 3u)
            return false;
        u32 elem = 4u << opc;
        u32 mode = (word >> 23) & 3u;
        i64 imm = (i64)((int32_t)(word << 10) >> 25) * (i64)elem;
        ea = c->x[rn] + (mode == 1u ? 0 : (u64)imm);
        if (mode == 1u || mode == 3u) {
            writeback = true;
            wb_delta = imm;
        }
        u32 rt1 = word & 31u, rt2 = (word >> 10) & 31u;
        u64 vregs[32][2] __attribute__((aligned(16)));
        mon_fp_save_all(vregs);
        memcpy(buf, vregs[rt1], elem);
        memcpy(buf + elem, vregs[rt2], elem);
        total = elem * 2u;
    } else if ((word & 0x3F000000u) == 0x3C000000u || (word & 0x3F000000u) == 0x3D000000u) {
        // SIMD/FP STR / STUR (B=1B, H=2B, S=4B, D=8B, Q=16B)
        u32 size = word >> 30;
        u32 opc = (word >> 22) & 3u;
        u32 scale;
        if (opc == 0u)
            scale = size;
        else if (opc == 2u && size == 0u)
            scale = 4u;
        else
            return false;
        total = 1u << scale;
        if (word & (1u << 24)) {
            ea = c->x[rn] + ((u64)((word >> 10) & 0xfffu) << scale);
        } else if (word & (1u << 21)) {
            if (((word >> 10) & 3u) != 2u)
                return false;
            u32 rm = (word >> 16) & 31u;
            u32 option = (word >> 13) & 7u;
            u32 sbit = (word >> 12) & 1u;
            u64 off = rm == 31u ? 0 : c->x[rm];
            if (option == 2u)
                off = (u32)off;
            else if (option == 6u)
                off = (u64)(i64)(int32_t)off;
            else if (option != 3u)
                return false;
            ea = c->x[rn] + (off << (sbit ? scale : 0u));
        } else {
            u32 kind = (word >> 10) & 3u;
            if (kind == 2u)
                return false;
            i64 imm9 = (i64)(int32_t)(word << 11) >> 23;
            if (kind == 0u) {
                ea = c->x[rn] + (u64)imm9;
            } else {
                writeback = true;
                wb_delta = imm9;
                ea = c->x[rn] + (kind == 3u ? (u64)imm9 : 0);
            }
        }
        u32 rt = word & 31u;
        u64 vregs[32][2] __attribute__((aligned(16)));
        mon_fp_save_all(vregs);
        memcpy(buf, vregs[rt], total);
    } else {
        return false;
    }

    if (total == 0 || !canonical(ea) || far < ea || far >= ea + total)
        return false;

    u32 access = 2u | (c->cpl == 3 ? 4u : 0u);
    u32 first = 4096u - (u32)(ea & 0xfffULL);
    bool split = total > first;
    u64 second = (ea | 0xfffULL) + 1ULL;
    if (split && !canonical(second))
        return false;

    Walk w1 = x86_walk(c->cr3, ea, access, true);
    if (!w1.ok) {
        if (w1.fault_err != ~0u) {
            raise_pf(ea, w1.fault_err, rip_here(c->elr));
            mon_unlock();
            return true;
        }
        return false;
    }
    Walk w2 = {0};
    if (split) {
        w2 = x86_walk(c->cr3, second, access, true);
        if (!w2.ok) {
            if (w2.fault_err != ~0u) {
                raise_pf(second, w2.fault_err, rip_here(c->elr));
                mon_unlock();
                return true;
            }
            return false;
        }
    }
    if (!is_ram(w1.gpa) || (__atomic_load_n(&page_info[w1.gpa >> 12], __ATOMIC_ACQUIRE) & PI_CODE))
        return false;
    if (split && (!is_ram(w2.gpa) || (__atomic_load_n(&page_info[w2.gpa >> 12], __ATOMIC_ACQUIRE) & PI_CODE)))
        return false;

    if (split) {
        pt_write_range(w1.gpa, buf, first);
        pt_write_range(w2.gpa, buf + first, total - first);
    } else {
        pt_write_range(w1.gpa, buf, total);
    }
    if (writeback)
        c->x[rn] += (u64)wb_delta;
    c->elr += 4;
    mon_unlock();
    return true;
}

// ---- Virtual local APIC ----
// The hot registers answer here without leaving the VM. Registers that need another CPU or a level-triggered EOI go to the host.
static inline bool vapic_owns(u64 gpa) { return c->apic_enabled && !c->apic_x2apic && (gpa & ~0xfffULL) == c->apic_base; }

static inline u32 apic_highest(const u32 *bits) {
    for (int i = 7; i >= 0; i--)
        if (bits[i])
            return (u32)i * 32 + 31 - (u32)__builtin_clz(bits[i]);
    return 0;
}

static u32 apic_ppr(void) {
    u32 isr = apic_highest(c->apic_isr), tpr = c->apic_tpr;
    return (tpr >> 4) >= (isr >> 4) ? tpr : (isr & 0xf0);
}

static inline bool apic_host_any_relaxed(void) {
    _Static_assert((offsetof(EngineCtx, apic_host_irr) & 7u) == 0 &&
                   (offsetof(EngineCtx, apic_host_level) & 7u) == 0 &&
                   (offsetof(EngineCtx, apic_host_auto_eoi) & 7u) == 0,
                   "apic_host_irr/apic_host_level/apic_host_auto_eoi must be 8-byte aligned");
    typedef u64 __attribute__((__may_alias__)) u64_ma;
    const u64_ma *irr64 = (const u64_ma *)c->apic_host_irr;
    const u64_ma *lvl64 = (const u64_ma *)c->apic_host_level;
    const u64_ma *aeoi64 = (const u64_ma *)c->apic_host_auto_eoi;
    return (__atomic_load_n(&irr64[0], __ATOMIC_RELAXED) |
            __atomic_load_n(&irr64[1], __ATOMIC_RELAXED) |
            __atomic_load_n(&irr64[2], __ATOMIC_RELAXED) |
            __atomic_load_n(&irr64[3], __ATOMIC_RELAXED) |
            __atomic_load_n(&lvl64[0], __ATOMIC_RELAXED) |
            __atomic_load_n(&lvl64[1], __ATOMIC_RELAXED) |
            __atomic_load_n(&lvl64[2], __ATOMIC_RELAXED) |
            __atomic_load_n(&lvl64[3], __ATOMIC_RELAXED) |
            __atomic_load_n(&aeoi64[0], __ATOMIC_RELAXED) |
            __atomic_load_n(&aeoi64[1], __ATOMIC_RELAXED) |
            __atomic_load_n(&aeoi64[2], __ATOMIC_RELAXED) |
            __atomic_load_n(&aeoi64[3], __ATOMIC_RELAXED)) != 0ULL;
}

static void apic_merge_host(void) {
    for (int i = 0; i < 8; i++) {
        u32 edge = __atomic_load_n(&c->apic_host_irr[i], __ATOMIC_RELAXED);
        u32 lvl = __atomic_load_n(&c->apic_host_level[i], __ATOMIC_RELAXED);
        u32 aeoi = __atomic_load_n(&c->apic_host_auto_eoi[i], __ATOMIC_RELAXED);
        if (edge | lvl | aeoi) {
            if (edge)
                edge = __atomic_exchange_n(&c->apic_host_irr[i], 0, __ATOMIC_ACQ_REL);
            if (lvl)
                lvl = __atomic_exchange_n(&c->apic_host_level[i], 0, __ATOMIC_ACQ_REL);
            if (aeoi)
                aeoi = __atomic_exchange_n(&c->apic_host_auto_eoi[i], 0, __ATOMIC_ACQ_REL);
            c->apic_irr[i] |= (edge | lvl | aeoi);
            c->apic_tmr[i] = (c->apic_tmr[i] & ~(edge | aeoi)) | lvl;
            c->apic_auto_eoi[i] = (c->apic_auto_eoi[i] & ~(edge | lvl)) | aeoi;
            __atomic_store_n(&c->apic_irr_pending, 1, __ATOMIC_RELEASE);
        }
    }
}

static void apic_update_pending_flag(void) {
    u32 local_any = 0;
    for (int i = 0; i < 8; i++)
        local_any |= c->apic_irr[i];
    if (local_any) {
        __atomic_store_n(&c->apic_irr_pending, 1, __ATOMIC_RELEASE);
        return;
    }
    // Dekker store-then-scan paired with engine_ctx_post_vector_ex()'s SEQ_CST
    // fetch_or-then-store so apic_irr_pending can never stay 0 while a host vector
    // sits queued in apic_host_*.
    __atomic_store_n(&c->apic_irr_pending, 0, __ATOMIC_SEQ_CST);
    u32 host_any = 0;
    for (int i = 0; i < 8; i++)
        host_any |= __atomic_load_n(&c->apic_host_irr[i], __ATOMIC_SEQ_CST) |
                    __atomic_load_n(&c->apic_host_level[i], __ATOMIC_SEQ_CST) |
                    __atomic_load_n(&c->apic_host_auto_eoi[i], __ATOMIC_SEQ_CST);
    if (host_any)
        __atomic_store_n(&c->apic_irr_pending, 1, __ATOMIC_RELEASE);
}

// The vector that may be delivered now, or 0.
static u32 apic_ready_vector(void) {
    if (!c->apic_enabled || !(c->apic_svr & 0x100))
        return 0;
    u32 v = apic_highest(c->apic_irr);
    if (!v || (v & 0xf0) <= (apic_ppr() & 0xf0))
        return 0;
    return v;
}

static inline void apic_set_irr_ex(u32 vector, bool auto_eoi) {
    u32 word = vector / 32;
    u32 bit = 1u << (vector & 31);
    c->apic_irr[word] |= bit;
    c->apic_tmr[word] &= ~bit;
    if (auto_eoi)
        c->apic_auto_eoi[word] |= bit;
    else
        c->apic_auto_eoi[word] &= ~bit;
    __atomic_store_n(&c->apic_irr_pending, 1, __ATOMIC_RELEASE);
}

static inline void apic_set_irr(u32 vector) {
    apic_set_irr_ex(vector, false);
}

static inline u64 apic_cnt(void) { return RSR(cntvct_el0); }
// The APIC timer runs at 1 GHz before its divider, like the TSC here: 125/3 of the 24 MHz counter.
static inline u64 apic_ticks_to_cnt(u64 ticks) { return ticks * 3 / 125; }

static inline u64 min_nonzero_u64(u64 a, u64 b) {
    if (!a)
        return b;
    if (!b)
        return a;
    return a < b ? a : b;
}

static void vtimer_arm_earliest(void) {
    u64 apic_dl = (c->apic_deadline_cnt && !(c->apic_lvt_timer & 0x10000))
        ? c->apic_deadline_cnt : 0ULL;
    u64 st_dl = hv_stimer_earliest_deadline();
    __atomic_store_n(&c->hv_stimer_deadline_cnt, st_dl, __ATOMIC_RELEASE);
    u64 best = min_nonzero_u64(apic_dl, st_dl);
    if (best != 0) {
        WSR(cntv_cval_el0, best);
        WSR(cntv_ctl_el0, 1);
    } else {
        WSR(cntv_ctl_el0, 2);
    }
}

static void apic_timer_arm(void) {
    vtimer_arm_earliest();
}

static void apic_timer_start(void) {
    u32 div = c->apic_tdcr & 0xb;
    u32 shift = ((div & 3) | ((div >> 1) & 4));
    shift = shift == 7 ? 0 : shift + 1;
    c->apic_timer_shift = shift;
    c->apic_timer_start_cnt = apic_cnt();
    c->apic_deadline_cnt = c->apic_tmict ? c->apic_timer_start_cnt + (apic_ticks_to_cnt((u64)c->apic_tmict << shift) | 1) : 0;
    apic_timer_arm();
}

// Called when the counter passed the deadline. Sets the vector and rearms a periodic timer.
static void apic_timer_check(void) {
    if (!c->apic_deadline_cnt || apic_cnt() < c->apic_deadline_cnt)
        return;
    u32 lvt = c->apic_lvt_timer;
    if (!(lvt & 0x10000))
        apic_set_irr(lvt & 0xff);
    c->stat_apic_timer++;
    if (((lvt >> 17) & 3) == 1 && c->apic_tmict) {
        u64 period = apic_ticks_to_cnt((u64)c->apic_tmict << c->apic_timer_shift) | 1;
        u64 next = c->apic_deadline_cnt + period, now = apic_cnt();
        if (next <= now) // missed ticks do not queue, as on hardware a period only fires once per IRR
            next = now + period;
        c->apic_timer_start_cnt = next - period;
        c->apic_deadline_cnt = next;
    } else
        c->apic_deadline_cnt = 0;
    apic_timer_arm();
}

static bool vapic_read_reg(u32 reg, u64 *out, bool is_msr) {
    if (reg >= 0x100 && reg < 0x180) {
        *out = c->apic_isr[(reg - 0x100) >> 4];
        return true;
    }
    if (reg >= 0x180 && reg < 0x200) {
        *out = c->apic_tmr[(reg - 0x180) >> 4];
        return true;
    }
    if (reg >= 0x200 && reg < 0x280) {
        apic_merge_host();
        *out = c->apic_irr[(reg - 0x200) >> 4];
        return true;
    }
    switch (reg) {
        case 0x20:
            *out = c->apic_x2apic ? c->apic_id_x2 : c->apic_id;
            return true;
        case 0x30:
            *out = 0x00050014;
            return true;
        case 0x80:
            *out = c->apic_tpr;
            return true;
        case 0x90:
            *out = 0;
            return true;
        case 0xA0:
            *out = apic_ppr();
            return true;
        case 0xB0:
            *out = 0;
            return true;
        case 0xD0:
            *out = c->apic_ldr;
            return true;
        case 0xE0:
            if (is_msr)
                return false;
            *out = c->apic_dfr;
            return true;
        case 0xF0:
            *out = c->apic_svr;
            return true;
        case 0x280:
            *out = 0;
            return true;
        case 0x300:
            *out = is_msr ? (((u64)c->apic_icr_hi << 32) | c->apic_icr_lo) : c->apic_icr_lo;
            return true;
        case 0x310:
            if (is_msr)
                return false;
            *out = c->apic_icr_hi;
            return true;
        case 0x320:
            *out = c->apic_lvt_timer;
            return true;
        case 0x330:
        case 0x340:
        case 0x350:
        case 0x360:
        case 0x370:
            *out = c->apic_lvt[(reg - 0x330) >> 4];
            return true;
        case 0x380:
            *out = c->apic_tmict;
            return true;
        case 0x390: {
            if (!c->apic_deadline_cnt) {
                *out = 0;
                return true;
            }
            u64 now = apic_cnt();
            if (now >= c->apic_deadline_cnt) {
                *out = 0;
                return true;
            }
            *out = (u32)((c->apic_deadline_cnt - now) * 125 / 3 >> c->apic_timer_shift);
            return true;
        }
        case 0x3E0:
            *out = c->apic_tdcr;
            return true;
        default:
            *out = 0;
            return !is_msr;
    }
}

static bool vapic_write_reg(u32 reg, u64 val, bool is_msr) {
    u32 v = (u32)val;
    switch (reg) {
        case 0x20:
            if (is_msr)
                return false;
            c->apic_id = v;
            return true;
        case 0x30:
        case 0x90:
        case 0xA0:
            return true;
        case 0x80:
            c->apic_tpr = v & 0xff;
            return true;
        case 0xB0: { // EOI
            u32 vec = apic_highest(c->apic_isr);
            if (vec) {
                c->apic_isr[vec / 32] &= ~(1u << (vec & 31));
                // Do not clear apic_tmr on EOI: hardware and QEMU keep TMR until that
                // vector is re-accepted with a different trigger mode, so level-triggered
                // IO-APIC interrupts still broadcast EOI if handed back to TCG mid-flight.
                if ((c->apic_tmr[vec / 32] & (1u << (vec & 31))) && !(c->apic_svr & 0x1000)) {
                    c->req_a[0] = vec;
                    hostcall(HC_APIC_EOI);
                }
            }
            return true;
        }
        case 0xD0:
            if (is_msr)
                return false;
            c->apic_ldr = v;
            return true;
        case 0xE0:
            if (is_msr)
                return false;
            c->apic_dfr = v;
            return true;
        case 0xF0:
            c->apic_svr = v & 0x1ff;
            return true;
        case 0x280:
            return true;
        case 0x300: {
            u32 hi = is_msr ? (u32)(val >> 32) : c->apic_icr_hi;
            c->apic_icr_lo = v & ~0x1000u; // delivery status always idle
            c->apic_icr_hi = hi;
            u32 mode = (v >> 8) & 7, dest_mode = (v >> 11) & 1, shorthand = (v >> 18) & 3, vec = v & 0xff;
            if (mode == 0 && vec >= 16) {
                u32 me_idx = cpu_index(), ncpu = c0->vcpu_count;
                u64 remote_mask = 0;
                bool send_self = false, matched = false;
                if (shorthand == 1) {
                    send_self = true;
                    matched = true;
                } else if (shorthand == 2) {
                    send_self = true;
                    remote_mask = (ncpu < 64 ? ((1ULL << ncpu) - 1) : ~0ULL) & ~(1ULL << me_idx);
                    matched = true;
                } else if (shorthand == 3) {
                    remote_mask = (ncpu < 64 ? ((1ULL << ncpu) - 1) : ~0ULL) & ~(1ULL << me_idx);
                    matched = true;
                } else if (dest_mode == 0) {
                    u32 dest = is_msr ? hi : (hi >> 24);
                    bool bcast = is_msr ? (dest == 0xffffffffu) : (dest == 0xffu);
                    for (u32 i = 0; i < ncpu; i++) {
                        EngineCtx *ec = (EngineCtx *)(PRIV_VA + OFF_CTX + (u64)i * CTX_SLOT);
                        if (!__atomic_load_n(&ec->apic_enabled, __ATOMIC_ACQUIRE)) {
                            if (bcast) {
                                matched = false;
                                break;
                            }
                            continue;
                        }
                        if (bcast || (is_msr ? (ec->apic_id_x2 == dest) : ((ec->apic_id >> 24) == dest))) {
                            matched = true;
                            if (i == me_idx)
                                send_self = true;
                            else
                                remote_mask |= 1ULL << i;
                        }
                    }
                } else {
                    // Logical destination mode (x2APIC cluster, xAPIC flat DFR==0xF, xAPIC cluster DFR==0x0).
                    u32 dest = is_msr ? hi : (hi >> 24);
                    for (u32 i = 0; i < ncpu; i++) {
                        EngineCtx *ec = (EngineCtx *)(PRIV_VA + OFF_CTX + (u64)i * CTX_SLOT);
                        if (!__atomic_load_n(&ec->apic_enabled, __ATOMIC_ACQUIRE)) {
                            matched = false;
                            break;
                        }
                        bool hit = false;
                        if (is_msr) {
                            u32 ldr = ec->apic_ldr;
                            hit = ((ldr >> 16) == (dest >> 16)) && ((ldr & 0xffffu & dest) != 0);
                        } else {
                            u32 dfr = ec->apic_dfr >> 28;
                            u32 ldr = ec->apic_ldr >> 24;
                            if (dfr == 0xfu)
                                hit = (ldr & dest) != 0;
                            else if (dfr == 0x0u)
                                hit = (((dest >> 4) == 0xfu) || ((ldr >> 4) == (dest >> 4))) &&
                                      ((ldr & 0xfu & dest) != 0);
                        }
                        if (hit) {
                            matched = true;
                            if (i == me_idx)
                                send_self = true;
                            else
                                remote_mask |= 1ULL << i;
                        }
                    }
                }
                if (matched) {
                    if (remote_mask) {
                        c->req_a[0] = remote_mask;
                        c->req_a[1] = vec;
                        hostcall(HC_APIC_KICK);
                        if (c->req_r[0]) { // one or more targets are on TCG: let QEMU deliver atomically
                            c->req_a[0] = (u64)hi << 32 | v;
                            hostcall(HC_APIC_ICR);
                            return true;
                        }
                    }
                    if (send_self) {
                        apic_set_irr(vec);
                        c->stat_ipi_self++;
                    }
                    return true;
                }
            }
            c->req_a[0] = (u64)hi << 32 | v;
            hostcall(HC_APIC_ICR);
            return true;
        }
        case 0x310:
            if (is_msr)
                return false;
            c->apic_icr_hi = v;
            return true;
        case 0x320:
            c->apic_lvt_timer = v;
            apic_timer_arm();
            return true;
        case 0x330:
        case 0x340:
        case 0x350:
        case 0x360:
        case 0x370:
            c->apic_lvt[(reg - 0x330) >> 4] = v;
            return true;
        case 0x380:
            c->apic_tmict = v;
            apic_timer_start();
            return true;
        case 0x390:
            return true;
        case 0x3E0: {
            c->apic_tdcr = v & 0xb;
            u32 shift = (c->apic_tdcr & 3) | ((c->apic_tdcr >> 1) & 4);
            c->apic_timer_shift = shift == 7 ? 0 : shift + 1;
            return true;
        }
        case 0x3F0:
            if (!is_msr)
                return false;
            apic_set_irr(v & 0xff);
            c->stat_ipi_self++;
            return true;
        default:
            if (reg >= 0x100 && reg < 0x280)
                return true;
            return !is_msr;
    }
}

static u32 vapic_read(u32 off) {
    u64 out = 0;
    vapic_read_reg(off & 0xff0, &out, false);
    return (u32)out;
}

static void vapic_write(u32 off, u32 v) {
    vapic_write_reg(off & 0xff0, v, false);
}

// ---- Faults ----
// Mask virtual IRQs while software-stepping one ARM instruction in EL0: otherwise a pending IRQ
// (e.g. from another vCPU's boundary kick) is taken before ELR_EL1 executes, livelocking ELR.
static inline void bp_off(void) {
    if (me->hw_bp_active) {
        WSR(dbgbcr0_el1, 0);
        WSR(mdscr_el1, 0);
        me->hw_bp_active = false;
        c->spsr &= ~SPSR_I;
    }
}
static void step_on(void) {
    c->spsr |= SPSR_SS | SPSR_I;
    if (!c->stepping) { // MDSCR_EL1.SS with SPSR.SS clear would trap at once, so it is only on while stepping
        WSR(mdscr_el1, 1);
        c->stepping = 1;
    }
}
static void step_off(void) {
    bp_off();
    c->spsr &= ~(SPSR_SS | SPSR_I);
    if (c->stepping) {
        WSR(mdscr_el1, 0);
        c->stepping = 0;
    }
}

// Hybrid lazy APIC TPR sync (legacy non-vapic mode): raising or repeating TPR cannot unmask a pending QEMU interrupt
// (QEMU pulls c->apic_tpr on HC_IRQ / MMIO / exit). Lowering TPR only exits to QEMU when a
// higher-priority IRR vector is known to be waiting or irq_line is already asserted.
static inline void hybrid_write_tpr(u32 new_tpr) {
    new_tpr &= 0xffu;
    if (__atomic_load_n(&c->hybrid_apic_vapic, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&c->apic_tpr, new_tpr, __ATOMIC_RELEASE);
        c->req_a[0] = c->hybrid_apic_page + 0x80;
        c->req_a[1] = 4;
        c->req_a[2] = 1;
        c->req_a[3] = new_tpr;
        c->req_a[4] = 0;
        hostcall(HC_MMIO);
        return;
    }
    u32 old_tpr = __atomic_load_n(&c->apic_tpr, __ATOMIC_RELAXED);
    if (new_tpr != old_tpr)
        __atomic_store_n(&c->apic_tpr, new_tpr, __ATOMIC_SEQ_CST);
    if (!c->hybrid || !c->hybrid_apic_page)
        return;
    u32 irr_prio = __atomic_load_n(&c->apic_irr_prio, __ATOMIC_SEQ_CST);
    bool irq_live = __atomic_load_n(&c->irq_line, __ATOMIC_SEQ_CST) != 0;
    bool unmasked = (new_tpr & 0xf0u) < (old_tpr & 0xf0u) && (irr_prio > (new_tpr & 0xf0u) || irq_live);
    bool masked_live = (new_tpr & 0xf0u) > (old_tpr & 0xf0u) && irq_live && irr_prio <= (new_tpr & 0xf0u);
    if (unmasked || masked_live) {
        c->req_a[0] = c->hybrid_apic_page + 0x80;
        c->req_a[1] = 4;
        c->req_a[2] = 1;
        c->req_a[3] = new_tpr;
        c->req_a[4] = 0;
        hostcall(HC_MMIO);
    }
}

static void hybrid_apic_eoi_fast(bool *did_fast) {
    u32 isrv = apic_highest(c->apic_isr);
    if (!isrv) {
        if (did_fast)
            *did_fast = true;
        return;
    }
    bool level = (c->apic_tmr[isrv >> 5] >> (isrv & 31)) & 1u;
    bool fast_ok = false;
    if (!level && !__atomic_load_n(&c->hybrid_apic_vapic, __ATOMIC_RELAXED)) {
        u32 wi = isrv >> 5, bm = 1u << (isrv & 31);
        c->apic_isr[wi] &= ~bm;
        u32 next_isrv = apic_highest(c->apic_isr);
        u32 tpr_p = c->apic_tpr & 0xf0u;
        u32 isr_p = next_isrv & 0xf0u;
        u32 new_ppr = tpr_p >= isr_p ? tpr_p : isr_p;
        __atomic_store_n(&c->hybrid_eoi_pending, 1u, __ATOMIC_SEQ_CST);
        u32 irr_prio = __atomic_load_n(&c->apic_irr_prio, __ATOMIC_SEQ_CST);
        // Remote IRQs/IPIs assert c->irq_line without updating apic_irr_prio.
        if ((irr_prio == 0 || irr_prio <= new_ppr) &&
            !__atomic_load_n(&c->irq_line, __ATOMIC_SEQ_CST)) {
            fast_ok = true;
        } else {
            c->apic_isr[wi] |= bm;
            __atomic_store_n(&c->hybrid_eoi_pending, 0u, __ATOMIC_RELEASE);
        }
    }
    if (!fast_ok) {
        c->req_a[0] = isrv;
        hostcall(HC_APIC_EOI);
    }
    if (did_fast)
        *did_fast = fast_ok;
}

// pt_step_slot: nonzero while one store runs on a temporarily writable page-table page

static void shadow_write_finish(void);

// Timing wraps the two existing call sites, not x86_walk itself: recursive A/D retries remain inside their caller's sample.
// Counter reads are deliberately not serialized; these are sampled diagnostic ticks, not instruction-cycle measurements.
typedef struct {
    u64 began;
    bool sampled; // CNTVCT zero is a valid sample, not a disabled sentinel.
} MmuWalkSample;

static inline MmuWalkSample mmu_walk_begin(bool locked) {
    if (!c->profile_mmu_observations)
        return (MmuWalkSample){0, false};
    if (!c->stat_mmu_counter_hz)
        c->stat_mmu_counter_hz = RSR(cntfrq_el0);
    u64 count = locked ? ++c->stat_mmu_locked_rewalk_calls : ++c->stat_mmu_first_walk_calls;
    bool sample = (count & 255) == 0;
    return (MmuWalkSample){sample ? RSR(cntvct_el0) : 0, sample};
}

static inline void mmu_walk_end(bool locked, MmuWalkSample sample) {
    if (!sample.sampled)
        return;
    u64 elapsed = RSR(cntvct_el0) - sample.began;
    if (locked) {
        c->stat_mmu_locked_rewalk_samples++;
        c->stat_mmu_locked_rewalk_ticks += elapsed;
    } else {
        c->stat_mmu_first_walk_samples++;
        c->stat_mmu_first_walk_ticks += elapsed;
    }
}

static inline void mmu_observe_store(u32 kind, u64 before, u64 after) {
    if (!c->profile_mmu_observations)
        return;
    if (!(kind & 1)) { // The value actually stored by W-sized LSE/plain stores, including wraparound.
        before = (u32)before;
        after = (u32)after;
    }
    c->stat_mmu_store_observed[kind]++;
    c->stat_mmu_store_unchanged[kind] += before == after;
}

static inline bool walk_still_valid(const Walk *w) {
    // Allow only a concurrent 0->1 X_A set by another walker; reject X_A cleared 1->0
    // (e.g. working-set aging) and any other bit change.
    if (w->walk_mode == 2) {
        for (int l = 1; l >= w->leaf_level; l--) {
            u32 cur = __atomic_load_n((const u32 *)w->chain[l], __ATOMIC_ACQUIRE);
            u32 orig = (u32)w->read[l];
            if (((cur ^ orig) & ~(u32)X_A) != 0 || ((orig & (u32)X_A) && !(cur & (u32)X_A)))
                return false;
        }
        return true;
    }
    if (w->walk_mode == 1) {
        if (__atomic_load_n(w->chain[2], __ATOMIC_ACQUIRE) != w->read[2])
            return false;
        for (int l = 1; l >= w->leaf_level; l--) {
            u64 cur = __atomic_load_n(w->chain[l], __ATOMIC_ACQUIRE);
            u64 orig = w->read[l];
            if (((cur ^ orig) & ~X_A) != 0 || ((orig & X_A) && !(cur & X_A)))
                return false;
        }
        return true;
    }
    for (int l = 3; l >= w->leaf_level; l--) {
        if (!(w->retained & (1u << l))) {
            u64 cur = __atomic_load_n(w->chain[l], __ATOMIC_ACQUIRE);
            u64 orig = w->read[l];
            if (((cur ^ orig) & ~X_A) != 0 || ((orig & X_A) && !(cur & X_A)))
                return false;
        }
    }
    return true;
}

static inline bool pte_arch_same(u64 old_val, u64 next_val, u32 lvl) {
    if (!(old_val & X_P) && !(next_val & X_P))
        return true;
    u64 mask = lvl == 0u ? (X_P | X_RW | X_US | X_NX | X_ADDR) : (X_P | X_RW | X_US | X_PS | X_NX | X_ADDR);
    if (((old_val ^ next_val) & mask) != 0)
        return false;
    // Reject X_A 1->0 (working-set aging) so future accesses fault back to EL1 and re-set X_A.
    return !((old_val & X_A) && !(next_val & X_A));
}

static inline void shadow_init_l0_concurrent(u32 idx, u32 vi, u64 gt, u64 va_base, u64 *l1_slot) {
    pool_zero_page(pool_page(idx));
    ShadowDesc *d = &desc[idx];
    d->guest_table = gt;
    d->va_base = va_base;
    d->view = vi;
    d->level = 0;
    d->next_mirror = 0;
    d->prev_mirror = 0;
    d->writes = 0;
    d->rw_count = 0;
    d->xmark_count = 0;
    d->parent = l1_slot;
    if (gt != ~0ULL && gt < c->ram_size) {
        u32 fr = (u32)(gt >> 12);
        u32 old_head = mirror_head[fr];
        d->next_mirror = old_head;
        if (old_head)
            desc[old_head - 1].prev_mirror = idx + 1u;
        mirror_head[fr] = idx + 1u;
    }
    __asm__ volatile("dsb ishst" : : : "memory");
    __atomic_store_n(l1_slot, VA_TO_IPA((u64)pool_page(idx)) | PTE_VALID, __ATOMIC_RELEASE);
}

// Concurrent shadow fill under mon_read_lock + per-(view, 2 MiB) pt_lock (+ per-vCPU pool/rmap slabs).
// Returns true if the fault was completely handled (or should retry); returns false to fall back to exclusive mon_lock().
static bool handle_data_abort_fill_concurrent(View *v, u64 far, const Walk *w_in, u32 access, bool write, bool perm) {
    Walk lw = *w_in;
    Walk *wp = &lw;
    u32 vi = (u32)(v - views);
    mon_read_lock();
    u64 gt_root = is_pae32() ? (v->cr3 & ~0xfffULL) : (v->cr3 & X_ADDR);
    if (gt_root < c->ram_size && !(__atomic_load_n(&page_info[gt_root >> 12], __ATOMIC_ACQUIRE) & PI_PT)) {
        mon_read_unlock();
        return false;
    }
    // Walk existing upper shadow levels L3 -> L2 -> L1 (immutable while mon_read_lock is held).
    u64 table_va = (far >> 47) ? v->root1 : v->root0;
    u64 v3 = __atomic_load_n(&((u64 *)table_va)[(far >> 39) & 0x1ff], __ATOMIC_ACQUIRE);
    if (!is_table_desc(v3)) {
        mon_read_unlock();
        return false;
    }
    u64 l2_va = IPA_TO_VA(v3 & PTE_ADDR);
    ShadowDesc *d2 = &desc[pool_index((void *)l2_va)];
    if (__atomic_load_n(&d2->writes, __ATOMIC_RELAXED))
        __atomic_store_n(&d2->writes, 0u, __ATOMIC_RELAXED);
    u64 v2 = __atomic_load_n(&((u64 *)l2_va)[(far >> 30) & 0x1ff], __ATOMIC_ACQUIRE);
    if (!is_table_desc(v2)) {
        mon_read_unlock();
        return false;
    }
    u64 l1_va = IPA_TO_VA(v2 & PTE_ADDR);
    ShadowDesc *d1 = &desc[pool_index((void *)l1_va)];
    if (__atomic_load_n(&d1->writes, __ATOMIC_RELAXED))
        __atomic_store_n(&d1->writes, 0u, __ATOMIC_RELAXED);
    u64 *l1_slot = &((u64 *)l1_va)[(far >> 21) & 0x1ff];

    // If L1 slot needs a brand-new L0 table mirroring a guest L0 table frame, acquire mirror_lock BEFORE pt_lock (Level 1 -> Level 2).
    u64 l1_peek = __atomic_load_n(l1_slot, __ATOMIC_ACQUIRE);
    bool want_2m_peek = wp->leaf_level >= 1 && !(c->hugepages_disabled & 1u) && chunk_2m_clean_ram(wp->gpa & ~0x1fffffULL);
    u64 held_gt = ~0ULL;
    if (!want_2m_peek && !is_table_desc(l1_peek)) {
        u64 gt = wp->leaf_level == 0 ? (wp->read[1] & X_ADDR) : ~0ULL;
        if (gt != ~0ULL && gt < c->ram_size) {
            if (!(__atomic_load_n(&page_info[gt >> 12], __ATOMIC_ACQUIRE) & PI_PT)) {
                mon_read_unlock();
                return false; // needs brand-new PI_PT write-protection + tracked_new under exclusive mon_lock
            }
            mirror_lock_acquire(mirror_lock_bucket((u32)(gt >> 12)));
            if (!(__atomic_load_n(&page_info[gt >> 12], __ATOMIC_ACQUIRE) & PI_PT)) {
                mirror_lock_release();
                mon_read_unlock();
                return false; // PI_PT was concurrently cleared; fall back to mon_lock() to re-protect
            }
            held_gt = gt;
        }
    }

    pt_lock_acquire_one(pt_lock_bucket(vi, far >> 21));

    if (!walk_still_valid(wp)) {
        MmuWalkSample ws = mmu_walk_begin(true);
        *wp = x86_walk(c->cr3, far, access, true);
        mmu_walk_end(true, ws);
        if (!wp->ok || (!is_ram(wp->gpa) && !is_direct(wp->gpa))) {
            pt_locks_release_all();
            mirror_lock_release();
            mon_read_unlock();
            return true; // retry guest access
        }
    }

    u64 gpa = wp->gpa & ~0xfffULL;
    u8 pi = gpa < c->ram_size ? __atomic_load_n(&page_info[gpa >> 12], __ATOMIC_ACQUIRE) : 0;
    if (write && (pi & (PI_CODE | PI_PT))) {
        pt_locks_release_all();
        mirror_lock_release();
        mon_read_unlock();
        return false;
    }

    u32 asid = view_asid(vi);
    // Path A: 2 MiB L2 Block install / upgrade.
    if (wp->leaf_level >= 1 && !(c->hugepages_disabled & 1u)) {
        u64 base_gpa = wp->gpa & ~0x1fffffULL;
        if (chunk_2m_clean_ram(base_gpa)) {
            u64 old1 = *l1_slot;
            if (!(old1 & 1) || is_block_desc(old1)) {
                bool allow_write = wp->write || (c->cpl == 0 && !(c->cr0 & (1ULL << 16)));
                if (is_block_desc(old1) && (old1 & PTE_ADDR) == base_gpa &&
                    (!write || (old1 & AP_RO) == AP_RW || !allow_write || !wp->dirty)) {
                    if (perm)
                        c->stat_dirty++;
                    else
                        c->stat_fills++;
                    pt_locks_release_all();
                    mirror_lock_release();
                    mon_read_unlock();
                    if (perm)
                        tlbi_va_local(asid, far & ~0x1fffffULL);
                    else
                        __asm__ volatile("dsb ishst");
                    return true;
                }
                bool writable = allow_write && wp->dirty;
                bool was_rw = is_block_desc(old1) && (old1 & AP_RO) == AP_RW && (old1 & PTE_ADDR) == base_gpa;
                u32 rnode2m = (writable && !was_rw) ? rmap2m_node_alloc_try() : 0u;
                if (!writable || was_rw || rnode2m != 0u) {
                    if (is_block_desc(old1) && (old1 & PTE_ADDR) != base_gpa) {
                        if ((old1 & AP_RO) == AP_RW && (old1 & PTE_ADDR) < c->ram_size)
                            rmap2m_remove(old1 & PTE_ADDR, l1_slot);
                        *l1_slot = 0;
                        tlbi_va(asid, far & ~0x1fffffULL);
                        old1 = 0;
                        was_rw = false;
                    }
                    *l1_slot = base_gpa | PTE_BLOCK | PTE_AF | PTE_SH | PTE_NG | PTE_PXN | PTE_UXN | (writable ? AP_RW : AP_RO);
                    if (writable && !was_rw)
                        rmap2m_insert_node(base_gpa, l1_slot, rnode2m);
                    else if (!writable && was_rw)
                        rmap2m_remove(base_gpa, l1_slot);
                    if (!(old1 & 1))
                        c->stat_hp_2m_fills++;
                    if (perm)
                        c->stat_dirty++;
                    else {
                        c->stat_fills++;
                        if (__builtin_expect(c->profile_el1 != 0, 0))
                            c->prof_fill_kind[(far >> 47) ? 2 : engine_shared_user_address(far) ? 1 : far < (1ULL << 32) ? 3 : 0]++;
                    }
                    pt_locks_release_all();
                    mirror_lock_release();
                    mon_read_unlock();
                    if (perm)
                        tlbi_va_local(asid, far & ~0x1fffffULL);
                    else
                        __asm__ volatile("dsb ishst");
                    return true;
                }
            }
        }
    }

    // Path B: L0 Shadow Table (4 KiB / 64 KiB PTE_CONT + neighbor prefill).
    u64 l1e = *l1_slot;
    if (!is_table_desc(l1e)) {
        u64 gt = wp->leaf_level == 0 ? (wp->read[1] & X_ADDR) : ~0ULL;
        if (gt != ~0ULL && gt < c->ram_size && gt != held_gt) {
            pt_locks_release_all();
            mirror_lock_release();
            mon_read_unlock();
            return false; // need mirror_lock(gt) before pt_lock
        }
        u32 idx;
        if (!pool_pop_page_concurrent(&idx)) {
            pt_locks_release_all();
            mirror_lock_release();
            mon_read_unlock();
            return false; // pool low: fall back to mon_lock() -> pool_reclaim()
        }
        if (is_block_desc(l1e)) {
            // Break-Before-Make Zap-on-Split of existing 2 MiB L2 Block before publishing L0 child table.
            if ((l1e & AP_RO) == AP_RW && (l1e & PTE_ADDR) < c->ram_size)
                rmap2m_remove(l1e & PTE_ADDR, l1_slot);
            *l1_slot = 0;
            tlbi_va(asid, far & ~0x1fffffULL);
            c->stat_hp_2m_splits++;
        }
        shadow_init_l0_concurrent(idx, vi, gt, far & ~0x1fffffULL, l1_slot);
        l1e = *l1_slot;
    }
    mirror_lock_release();

    u64 *shadow_l0 = (u64 *)IPA_TO_VA(l1e & PTE_ADDR);
    ShadowDesc *d0 = &desc[pool_index(shadow_l0)];
    if (__atomic_load_n(&d0->writes, __ATOMIC_RELAXED))
        __atomic_store_n(&d0->writes, 0u, __ATOMIC_RELAXED);
    u64 *slot = &shadow_l0[(far >> 12) & 0x1ffu];
    u64 old = *slot;
    bool allow_write = wp->write || (c->cpl == 0 && !(c->cr0 & (1ULL << 16)));
    bool writable = allow_write && wp->dirty && !(pi & (PI_CODE | PI_PT));
    bool need_rmap = writable && gpa < c->ram_size && !(pi & PI_DIRECT);
    u32 rnode = 0;

    if ((old & 1) && (old & PTE_CONT)) {
        if ((old & PTE_ADDR) == gpa && (!write || (old & AP_RO) == AP_RW)) {
            if (perm)
                c->stat_dirty++;
            else {
                shadow_prefill_neighbors(slot, wp, write);
                c->stat_fills++;
            }
            pt_locks_release_all();
            mon_read_unlock();
            if (perm)
                tlbi_va_local(asid, far);
            else
                __asm__ volatile("dsb ishst");
            return true;
        }
        if (need_rmap) {
            rnode = rmap_node_alloc_try();
            if (!rnode) {
                pt_locks_release_all();
                mon_read_unlock();
                return false;
            }
        }
        break_cont_group(slot, d0, true);
        old = *slot;
    }

    bool did_cont = false;
    if (!old && gpa < c->ram_size && !(c->hugepages_disabled & 2u) && !(pi & PI_DIRECT) &&
        try_install_cont_64k(wp, far, slot, gpa, write)) {
        if (rnode)
            rmap_node_free(rnode);
        did_cont = true;
    } else {
        u64 ipa = gpa;
        bool is_hm = false;
        if (!is_ram(gpa) && !resolve_direct_ipa(gpa, &ipa, &is_hm)) {
            if (rnode)
                rmap_node_free(rnode);
            pt_locks_release_all();
            mon_read_unlock();
            return true; // concurrently unmapped; retry guest access
        }
        if (is_hm)
            mark_hostmem_leaf(slot);
        bool was_rw = (old & 1) && (old & AP_RO) == AP_RW && (old & PTE_ADDR) == ipa;
        if (need_rmap && !was_rw && !rnode) {
            rnode = rmap_node_alloc_try();
            if (!rnode) {
                pt_locks_release_all();
                mon_read_unlock();
                return false;
            }
        }
        u64 pte = ipa | PTE_VALID | PTE_AF | PTE_SH | PTE_NG | PTE_PXN | PTE_UXN | (old & PTE_X_MARK) | (writable ? AP_RW : AP_RO);
        if ((old & 1) && (old & AP_RO) == AP_RW && (!writable || (old & PTE_ADDR) != ipa))
            rmap_remove(old & PTE_ADDR, slot);
        if ((old & 1) && (old & PTE_ADDR) != ipa) {
            // ARMv8 Break-Before-Make on 4 KiB output-address change.
            *slot = old & PTE_X_MARK;
            tlbi_va(asid, far);
        }
        *slot = pte;
        if (was_rw && !writable)
            tlbi_va(asid, far);
        if (need_rmap && !was_rw) {
            rmap_insert_node_desc(gpa, slot, rnode, d0);
            rnode = 0;
        }
        if (rnode)
            rmap_node_free(rnode);
    }

    if (perm) {
        c->stat_dirty++;
    } else {
        if (!did_cont)
            shadow_prefill_neighbors(slot, wp, write);
        c->stat_fills++;
        if (__builtin_expect(c->profile_el1 != 0, 0))
            c->prof_fill_kind[(far >> 47) ? 2 : engine_shared_user_address(far) ? 1 : far < (1ULL << 32) ? 3 : 0]++;
    }
    pt_locks_release_all();
    mon_read_unlock();
    if (perm)
        tlbi_va_local(asid, far);
    else
        __asm__ volatile("dsb ishst");
    return true;
}

static inline void mirror_unlink_locked(u32 fr, u32 idx) {
    ShadowDesc *d = &desc[idx];
    if (d->prev_mirror)
        desc[d->prev_mirror - 1].next_mirror = d->next_mirror;
    else if (mirror_head[fr] == idx + 1u)
        mirror_head[fr] = d->next_mirror;
    if (d->next_mirror)
        desc[d->next_mirror - 1].prev_mirror = d->prev_mirror;
    d->next_mirror = 0;
    d->prev_mirror = 0;
}

static inline void l0_scan_page(const u64 *t, bool *has_xmark, bool *has_rw) {
    u64 or_all = 0, any_rw = 0;
    for (u32 j = 0; j < 512u; j++) {
        u64 e = t[j];
        or_all |= e;
        any_rw |= (u64)((e & (1ULL | AP_RO)) == (1ULL | AP_RW));
    }
    *has_xmark = (or_all & PTE_X_MARK) != 0;
    *has_rw = any_rw != 0;
}

static void l0_deferred_cleanup(u32 idx, bool has_rw) {
    if (has_rw) {
        u64 *t = pool_page(idx);
        for (u32 j = 0; j < 512u; j++) {
            u64 sv = t[j];
            if ((sv & (1ULL | AP_RO)) == (1ULL | AP_RW) && (sv & PTE_ADDR) < c->ram_size)
                rmap_remove(sv & PTE_ADDR, &t[j]);
        }
    }
    pool_push_page_concurrent(idx);
}

// Concurrent PI_PT 64-bit guest page-table write (plain aligned 8B store / 64-bit CAS / SWP / LSE).
// Supports:
//   - Level-0 (PT) leaf updates + concurrent pt_flood / nobody_home L0 unshadow (when zero PTE_X_MARK),
//   - Level-1 (PD) 2 MiB L2 Block zap + concurrent child L0 table unshadow (when zero PTE_X_MARK).
// Runs under mon_read_lock + ascending mirror_locks + ascending pt_locks, deferring 512-entry rmap_remove
// and pool_slab return until after pt_locks & mirror_locks are released (still under mon_read_lock).
static bool handle_data_abort_pt_write_concurrent(u64 far, const Walk *w_in, u32 access) {
    if (me->retain_n != 0)
        return false;
    Walk lw = *w_in;
    Walk *wp = &lw;
    if (!is_ram(wp->gpa))
        return false;
    u32 word = *(u32 *)c->elr;
    ArmAccess a;
    u32 kind = 0; // 1=plain64, 2=cas64, 3=swp64, 4=lse64, 5=plain32, 6=cas32, 7=swp32, 8=lse32
    if (arm_decode(word, &a) && !a.load && !arm_splits(arm_address(word, &a), &a)) {
        if (a.bytes == 8 && !(wp->gpa & 7ULL))
            kind = 1u;
        else if (!is_nonpae32() && a.bytes == 4 && !(wp->gpa & 3ULL))
            kind = 5u;
    } else if (!(wp->gpa & 7ULL) && (word & 0xFFE0FC00u) == 0xC8E0FC00u) {
        kind = 2u;
    } else if (!(wp->gpa & 7ULL) && (word & 0xFFE0FC00u) == 0xF8E08000u) {
        kind = 3u;
    } else if (!(wp->gpa & 7ULL) && (word & 0xFF20CC00u) == 0xF8200000u && !(far & 7ULL)) {
        kind = 4u;
    } else if (!is_nonpae32() && !(wp->gpa & 3ULL)) {
        if ((word & 0xFFE0FC00u) == 0x88E0FC00u)
            kind = 6u;
        else if ((word & 0xFFE0FC00u) == 0xB8E08000u)
            kind = 7u;
        else if ((word & 0xFF20CC00u) == 0xB8200000u && !(far & 3ULL))
            kind = 8u;
    }
    if (!kind)
        return false;

    mon_read_lock();
    if (!walk_still_valid(wp)) {
        MmuWalkSample ws = mmu_walk_begin(true);
        *wp = x86_walk(c->cr3, far, access, true);
        mmu_walk_end(true, ws);
        if (!wp->ok || (!is_ram(wp->gpa) && !is_direct(wp->gpa))) {
            mon_read_unlock();
            return true; // retry guest access
        }
        if (!is_ram(wp->gpa) || (kind >= 5u ? (wp->gpa & 3ULL) : (wp->gpa & 7ULL))) {
            mon_read_unlock();
            return false;
        }
    }
    u32 fr = (u32)(wp->gpa >> 12);
    u8 pi = __atomic_load_n(&page_info[fr], __ATOMIC_ACQUIRE);
    if (!(pi & PI_PT) || (pi & PI_CODE)) {
        mon_read_unlock();
        return false;
    }
    u32 slot_i = (u32)((wp->gpa & 0xfffULL) >> 3);
    u64 *slot8 = (u64 *)RAM(wp->gpa & ~7ULL);

    // Lock-free fast path for CPL0 OS software-bit-only updates to live present PTEs/PDEs/PDPTEs/PML4Es
    // across plain 64/32-bit stores and 64/32-bit atomic CAS/SWP/LSE (Windows MMPTE_HARDWARE SoftwareWsIndex
    // bits [52:62] and AVL bits [9:11]). Leaves every architectural bit (P/RW/US/PWT/PCD/A/D/PS/G/ADDR/NX)
    // bit-for-bit identical: needs zero mirror_locks, zero pt_locks, zero TLBIs, and never unshadows live PTs.
    if (c->hybrid && !is_nonpae32() && c->cpl == 0) {
        const u64 sw_mask = (0x7FFULL << 52) | (0x7ULL << 9);
        u32 rs = (word >> 16) & 31u, rt = word & 31u;
        if (kind == 1u) {
            u64 val = a.rt == 31 ? 0 : c->x[a.rt];
            if ((val & X_P) && !(val & 0x000FFF0000000000ULL) &&
                (val & X_ADDR) >= 0x1000ULL && (val & X_ADDR) < c->ram_size) {
                u64 cur = __atomic_load_n(slot8, __ATOMIC_RELAXED);
                if ((cur & X_P) && ((cur ^ val) & ~sw_mask) == 0 &&
                    __atomic_compare_exchange_n(slot8, &cur, val, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                    if (c->pte_same64) {
                        c->stat_pte_same64_exchanges++;
                        if (cur == val)
                            c->stat_pte_same64_equal++;
                        else
                            c->stat_pte_same64_changed++;
                    }
                    mon_read_unlock();
                    c->stat_pt_writes++;
                    c->stat_pt_sw_lockfree++;
                    arm_finish(&a, 0);
                    return true;
                }
            }
        } else if (kind == 2u) {
            u64 expected = rs == 31u ? 0 : c->x[rs];
            u64 desired = rt == 31u ? 0 : c->x[rt];
            if (expected == desired ||
                ((expected & X_P) && (desired & X_P) && ((expected ^ desired) & ~sw_mask) == 0 &&
                 !(desired & 0x000FFF0000000000ULL) && (desired & X_ADDR) >= 0x1000ULL && (desired & X_ADDR) < c->ram_size)) {
                u64 exp_copy = expected;
                __atomic_compare_exchange_n(slot8, &exp_copy, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                if (rs != 31u)
                    c->x[rs] = exp_copy;
                c->elr += 4;
                mon_read_unlock();
                c->stat_pt_writes++;
                c->stat_pt_sw_lockfree++;
                return true;
            }
        } else if (kind == 3u) {
            u64 desired = rs == 31u ? 0 : c->x[rs];
            if ((desired & X_P) && !(desired & 0x000FFF0000000000ULL) &&
                (desired & X_ADDR) >= 0x1000ULL && (desired & X_ADDR) < c->ram_size) {
                u64 cur = __atomic_load_n(slot8, __ATOMIC_RELAXED);
                if ((cur & X_P) && ((cur ^ desired) & ~sw_mask) == 0 &&
                    __atomic_compare_exchange_n(slot8, &cur, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                    if (rt != 31u)
                        c->x[rt] = cur;
                    c->elr += 4;
                    mon_read_unlock();
                    c->stat_pt_writes++;
                    c->stat_pt_sw_lockfree++;
                    return true;
                }
            }
        } else if (kind == 4u) {
            u32 op = (word >> 12) & 3u;
            u64 v = rs == 31u ? 0 : c->x[rs];
            u64 cur = __atomic_load_n(slot8, __ATOMIC_RELAXED);
            u64 want = op == 0u ? cur + v : op == 1u ? cur & ~v : op == 2u ? cur ^ v : cur | v;
            if (want == cur ||
                ((cur & X_P) && (want & X_P) && ((cur ^ want) & ~sw_mask) == 0 &&
                 !(want & 0x000FFF0000000000ULL) && (want & X_ADDR) >= 0x1000ULL && (want & X_ADDR) < c->ram_size)) {
                if (__atomic_compare_exchange_n(slot8, &cur, want, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                    if (rt != 31u)
                        c->x[rt] = cur;
                    c->elr += 4;
                    mon_read_unlock();
                    c->stat_pt_writes++;
                    c->stat_pt_sw_lockfree++;
                    return true;
                }
            }
        } else {
            u32 shift = (wp->gpa & 4ULL) ? 32u : 0u;
            u64 mask32 = 0xFFFFFFFFULL << shift;
            u64 cur = __atomic_load_n(slot8, __ATOMIC_RELAXED);
            u32 cur32 = (u32)(cur >> shift);
            if (kind == 5u) {
                u32 v32 = (u32)(a.rt == 31 ? 0 : c->x[a.rt]);
                u64 want = (cur & ~mask32) | ((u64)v32 << shift);
                if ((cur & X_P) && (want & X_P) && ((cur ^ want) & ~sw_mask) == 0 &&
                    !(want & 0x000FFF0000000000ULL) && (want & X_ADDR) >= 0x1000ULL && (want & X_ADDR) < c->ram_size &&
                    __atomic_compare_exchange_n(slot8, &cur, want, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                    mon_read_unlock();
                    c->stat_pt_writes++;
                    c->stat_pt_sw_lockfree++;
                    arm_finish(&a, 0);
                    return true;
                }
            } else if (kind == 6u) {
                u32 exp32 = (u32)(rs == 31u ? 0 : c->x[rs]);
                u32 des32 = (u32)(rt == 31u ? 0 : c->x[rt]);
                if (cur32 == exp32) {
                    u64 want = (cur & ~mask32) | ((u64)des32 << shift);
                    if (exp32 == des32 ||
                        ((cur & X_P) && (want & X_P) && ((cur ^ want) & ~sw_mask) == 0 &&
                         !(want & 0x000FFF0000000000ULL) && (want & X_ADDR) >= 0x1000ULL && (want & X_ADDR) < c->ram_size)) {
                        if (__atomic_compare_exchange_n(slot8, &cur, want, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                            if (rs != 31u)
                                c->x[rs] = cur32;
                            c->elr += 4;
                            mon_read_unlock();
                            c->stat_pt_writes++;
                            c->stat_pt_sw_lockfree++;
                            return true;
                        }
                    }
                }
            } else if (kind == 7u) {
                u32 des32 = (u32)(rs == 31u ? 0 : c->x[rs]);
                u64 want = (cur & ~mask32) | ((u64)des32 << shift);
                if ((cur & X_P) && (want & X_P) && ((cur ^ want) & ~sw_mask) == 0 &&
                    !(want & 0x000FFF0000000000ULL) && (want & X_ADDR) >= 0x1000ULL && (want & X_ADDR) < c->ram_size &&
                    __atomic_compare_exchange_n(slot8, &cur, want, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                    if (rt != 31u)
                        c->x[rt] = cur32;
                    c->elr += 4;
                    mon_read_unlock();
                    c->stat_pt_writes++;
                    c->stat_pt_sw_lockfree++;
                    return true;
                }
            } else if (kind == 8u) {
                u32 op = (word >> 12) & 3u;
                u32 v32 = (u32)(rs == 31u ? 0 : c->x[rs]);
                u32 want32 = op == 0u ? cur32 + v32 : op == 1u ? cur32 & ~v32 : op == 2u ? cur32 ^ v32 : cur32 | v32;
                u64 want = (cur & ~mask32) | ((u64)want32 << shift);
                if (want == cur ||
                    ((cur & X_P) && (want & X_P) && ((cur ^ want) & ~sw_mask) == 0 &&
                     !(want & 0x000FFF0000000000ULL) && (want & X_ADDR) >= 0x1000ULL && (want & X_ADDR) < c->ram_size)) {
                    if (__atomic_compare_exchange_n(slot8, &cur, want, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                        if (rt != 31u)
                            c->x[rt] = cur32;
                        c->elr += 4;
                        mon_read_unlock();
                        c->stat_pt_writes++;
                        c->stat_pt_sw_lockfree++;
                        return true;
                    }
                }
            }
        }
    }
    if (kind >= 6u || (kind == 5u && !is_pae32())) {
        mon_read_unlock();
        return false;
    }

    // Determine Level-1 mirror_locks in strictly ascending order.
    u32 b_main = mirror_lock_bucket(fr);
    u32 m_buckets[2];
    u32 nm_locks = 1u;
    m_buckets[0] = b_main;
    u32 it_peek = __atomic_load_n(&mirror_head[fr], __ATOMIC_ACQUIRE);
    if (it_peek && __atomic_load_n(&desc[it_peek - 1u].level, __ATOMIC_RELAXED) == 1u) {
        u64 peek_ge = __atomic_load_n(slot8, __ATOMIC_ACQUIRE);
        if ((peek_ge & X_P) && !(peek_ge & X_PS)) {
            u64 cg = peek_ge & X_ADDR;
            if (cg < c->ram_size) {
                u32 b_child = mirror_lock_bucket((u32)(cg >> 12));
                if (b_child < b_main) {
                    m_buckets[0] = b_child;
                    m_buckets[1] = b_main;
                    nm_locks = 2u;
                } else if (b_child > b_main) {
                    m_buckets[1] = b_child;
                    nm_locks = 2u;
                }
            }
        }
    }
    mirror_lock_acquire_many(m_buckets, nm_locks);

    u32 it = mirror_head[fr];
    if (!it) {
        // Stale PI_PT: mirror list already empty while holding mirror_lock(fr); clear atomically and retry under mon_lock/fault-free.
        __atomic_and_fetch(&page_info[fr], (u8)~PI_PT, __ATOMIC_RELEASE);
        __atomic_fetch_add(&pt_write_seq, 1, __ATOMIC_RELEASE);
        c->stat_pt_stale++;
        mirror_locks_release_all();
        mon_read_unlock();
        return false; // lets mon_lock execute the store without trapping again
    }
    u32 m_idx[MAX_CONC_MIRRORS];
    u64 pt_bmask[PT_LOCK_BUCKETS / 64u];
    memset(pt_bmask, 0, sizeof(pt_bmask));
    u32 nm = 0;
    u32 lvl = desc[it - 1u].level;
    if (lvl > 1u || (!is_pae32() && c->compat && c->cpl == 0 && lvl >= 1u)) {
        mirror_locks_release_all();
        mon_read_unlock();
        return false;
    }
    for (; it; it = desc[it - 1u].next_mirror) {
        if (nm >= MAX_CONC_MIRRORS) {
            mirror_locks_release_all();
            mon_read_unlock();
            return false;
        }
        ShadowDesc *d = &desc[it - 1u];
        if (d->level != lvl) {
            mirror_locks_release_all();
            mon_read_unlock();
            return false;
        }
        u32 pb;
        if (lvl == 1u) {
            bool is_user_tbl = view_is_legacy32(views[d->view].cpl) ? (d->va_base < 0x80000000ULL) : ((d->va_base >> 47) == 0);
            bool nobody_home = d->view != c->view && is_user_tbl && !view_pinned(d->view);
            if (nobody_home || d->writes >= PT_FLOOD_WRITES) {
                mirror_locks_release_all();
                mon_read_unlock();
                return false; // L1 table flood/teardown stays on exclusive mon_lock
            }
            pb = pt_lock_bucket(d->view, (d->va_base >> 21) + (u64)slot_i);
        } else {
            pb = pt_lock_bucket(d->view, d->va_base >> 21);
        }
        pt_bmask[pb >> 6] |= 1ULL << (pb & 63u);
        m_idx[nm] = it - 1u;
        nm++;
    }

    // Acquire all unique pt_locks in strictly ascending order via 128-byte bitset.
    pt_lock_acquire_bitset(pt_bmask);

    // Pre-mutation safety audit holding Level 0 + Level 1 + Level 2 locks.
    u8 m_flags[MAX_CONC_MIRRORS]; // bit 0: nobody_home, bit 1: has_rw
    u32 m_child_idx[MAX_CONC_MIRRORS];
    if (lvl == 0u) {
        for (u32 k = 0; k < nm; k++) {
            ShadowDesc *d = &desc[m_idx[k]];
            u64 *t = pool_page(m_idx[k]);
            bool is_user_tbl = view_is_legacy32(views[d->view].cpl) ? (d->va_base < 0x80000000ULL) : ((d->va_base >> 47) == 0);
            bool nobody_home = d->view != c->view && is_user_tbl && !view_pinned(d->view);
            m_flags[k] = nobody_home ? 1u : 0u;
            m_child_idx[k] = ~0u;
            bool may_flood = (d->writes >= PT_FLOOD_WRITES) ||
                             (nobody_home && !(c->keeper_inactive_guard && views[d->view].keeper));
            if (may_flood) {
                if (!d->parent || !is_table_desc(*d->parent) || (*d->parent & PTE_ADDR) != VA_TO_IPA((u64)t)) {
                    pt_locks_release_all();
                    mirror_locks_release_all();
                    mon_read_unlock();
                    return false;
                }
                u32 vcpl = views[d->view].cpl;
                bool may_need_forget = views[d->view].sees_shared &&
                    (((vcpl & 4) && d->va_base < (1ULL << 32)) ||
                     (!(vcpl & 4) && (vcpl & 3) == 3 && d->va_base >= SHARED_USER_BASE && d->va_base < SHARED_USER_END));
                if (may_need_forget) {
                    pt_locks_release_all();
                    mirror_locks_release_all();
                    mon_read_unlock();
                    return false;
                }
                bool has_xmark = false, has_rw = false;
                l0_scan_page(t, &has_xmark, &has_rw);
                if (has_xmark) {
                    pt_locks_release_all();
                    mirror_locks_release_all();
                    mon_read_unlock();
                    return false;
                }
                if (has_rw)
                    m_flags[k] |= 2u;
            } else if (t[slot_i] & PTE_X_MARK) {
                pt_locks_release_all();
                mirror_locks_release_all();
                mon_read_unlock();
                return false;
            }
        }
    } else {
        for (u32 k = 0; k < nm; k++) {
            ShadowDesc *d = &desc[m_idx[k]];
            u64 *t = pool_page(m_idx[k]);
            u64 sv = t[slot_i];
            m_flags[k] = 0u;
            m_child_idx[k] = ~0u;
            if (!sv || is_block_desc(sv))
                continue;
            if (!is_table_desc(sv)) {
                pt_locks_release_all();
                mirror_locks_release_all();
                mon_read_unlock();
                return false;
            }
            u64 sva = pte_va(&t[slot_i], d);
            u32 vcpl = views[d->view].cpl;
            bool may_need_forget = views[d->view].sees_shared &&
                (((vcpl & 4) && sva < (1ULL << 32)) ||
                 (!(vcpl & 4) && (vcpl & 3) == 3 && sva >= SHARED_USER_BASE && sva < SHARED_USER_END));
            if (may_need_forget) {
                pt_locks_release_all();
                mirror_locks_release_all();
                mon_read_unlock();
                return false;
            }
            u32 cidx = pool_index((void *)IPA_TO_VA(sv & PTE_ADDR));
            ShadowDesc *cd = &desc[cidx];
            if (cd->level != 0u) {
                pt_locks_release_all();
                mirror_locks_release_all();
                mon_read_unlock();
                return false;
            }
            if (cd->guest_table != ~0ULL && cd->guest_table < c->ram_size) {
                u32 cb = mirror_lock_bucket((u32)(cd->guest_table >> 12));
                bool held = false;
                for (u32 bi = 0; bi < nm_locks; bi++)
                    if (m_buckets[bi] == cb) { held = true; break; }
                if (!held) {
                    pt_locks_release_all();
                    mirror_locks_release_all();
                    mon_read_unlock();
                    return false;
                }
            }
            bool has_xmark = false, has_rw = false;
            l0_scan_page(pool_page(cidx), &has_xmark, &has_rw);
            if (has_xmark) {
                pt_locks_release_all();
                mirror_locks_release_all();
                mon_read_unlock();
                return false;
            }
            m_child_idx[k] = cidx;
            if (has_rw)
                m_flags[k] |= 2u;
        }
    }

    // Execute the atomic 64-bit guest RAM update while holding mirror_locks + all mirrors' pt_locks.
    u64 old_val = 0, next_val = 0;
    bool run_zap = false;
    u32 rs = (word >> 16) & 31u, rt = word & 31u;
    if (kind == 1u) {
        u64 val = a.rt == 31 ? 0 : c->x[a.rt];
        old_val = __atomic_exchange_n(slot8, val, __ATOMIC_SEQ_CST);
        next_val = val;
        if (c->pte_same64) {
            c->stat_pte_same64_exchanges++;
            if (old_val == next_val)
                c->stat_pte_same64_equal++;
            else
                c->stat_pte_same64_changed++;
        }
        run_zap = true;
    } else if (kind == 2u) {
        u64 rs_v = rs == 31 ? 0 : c->x[rs], rt_v = rt == 31 ? 0 : c->x[rt];
        u64 expected = rs_v;
        bool changed = __atomic_compare_exchange_n(slot8, &expected, rt_v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        old_val = expected;
        next_val = changed ? rt_v : old_val;
        run_zap = next_val != old_val;
    } else if (kind == 3u) {
        u64 rs_v = rs == 31 ? 0 : c->x[rs];
        old_val = __atomic_exchange_n(slot8, rs_v, __ATOMIC_SEQ_CST);
        next_val = rs_v;
        run_zap = next_val != old_val;
    } else if (kind == 5u) {
        u32 shift = (wp->gpa & 4ULL) ? 32u : 0u;
        u64 mask = 0xFFFFFFFFULL << shift;
        u64 val = ((u64)(u32)(a.rt == 31 ? 0 : c->x[a.rt])) << shift;
        u64 cur = __atomic_load_n(slot8, __ATOMIC_RELAXED);
        for (;;) {
            u64 want = (cur & ~mask) | val;
            if (__atomic_compare_exchange_n(slot8, &cur, want, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                old_val = cur;
                next_val = want;
                break;
            }
        }
        run_zap = next_val != old_val;
    } else {
        u32 op = (word >> 12) & 3u;
        u64 v = rs == 31 ? 0 : c->x[rs];
        old_val = op == 0 ? __atomic_fetch_add(slot8, v, __ATOMIC_SEQ_CST) :
                  op == 1 ? __atomic_fetch_and(slot8, ~v, __ATOMIC_SEQ_CST) :
                  op == 2 ? __atomic_fetch_xor(slot8, v, __ATOMIC_SEQ_CST) :
                            __atomic_fetch_or(slot8, v, __ATOMIC_SEQ_CST);
        next_val = op == 0 ? old_val + v : op == 1 ? old_val & ~v : op == 2 ? old_val ^ v : old_val | v;
        run_zap = next_val != old_val;
    }

    u32 detached_idx[MAX_CONC_MIRRORS];
    u8 detached_rw[MAX_CONC_MIRRORS];
    u32 n_detached = 0;
    u64 tlbi_asid_mask[MAX_VIEWS / 64u] = {0};
    u64 tlbi_va_ops[MAX_CONC_MIRRORS];
    u32 n_tlbi_va = 0;
    u32 clear_pi_pt_frs[8];
    u32 n_clear_pi_pt = 0;

    bool same64 = c->pte_same64 && (old_val == next_val);
    bool dirty_cleared = (lvl == 0u || (next_val & X_PS)) && ((old_val & X_D) != 0) && ((next_val & X_D) == 0);
    bool arch_diff = !pte_arch_same(old_val, next_val, lvl) || dirty_cleared;
    if (run_zap && !same64 && arch_diff)
        __atomic_fetch_add(&pt_write_seq, 1, __ATOMIC_RELEASE);

    bool demand_fill = c->hybrid && c->cpl == 0 && !(old_val & X_P) && (next_val & X_P) &&
                       !(next_val & 0x000FFF0000000000ULL) &&
                       ((next_val & X_ADDR) >= 0x1000ULL) && ((next_val & X_ADDR) < c->ram_size);
    bool live_sw_only = c->hybrid && c->cpl == 0 && (old_val & X_P) && (next_val & X_P) && !arch_diff;
    if (run_zap && lvl == 1u && live_sw_only)
        c->stat_pt_high_class[0][0]++;
    if (run_zap && !demand_fill && !live_sw_only && (arch_diff || lvl == 0u)) {
        if (lvl == 0u) {
            bool unlinked_any = false;
            for (u32 k = 0; k < nm; k++) {
                ShadowDesc *d = &desc[m_idx[k]];
                bool nobody_home = (m_flags[k] & 1u) != 0;
                if (pt_flood_decision(d, nobody_home)) {
                    *d->parent = 0;
                    mirror_unlink_locked(fr, m_idx[k]);
                    unlinked_any = true;
                    d->parent = 0;
                    d->guest_table = ~0ULL;
                    c->stat_pt_unshadow++;
                    detached_idx[n_detached] = m_idx[k];
                    detached_rw[n_detached] = (m_flags[k] >> 1) & 1u;
                    n_detached++;
                    tlbi_asid_mask[d->view >> 6] |= 1ULL << (d->view & 63u);
                } else if (arch_diff) {
                    u64 *pte = &pool_page(m_idx[k])[slot_i];
                    u64 sv = *pte;
                    if (!sv)
                        continue;
                    if (same64) {
                        c->stat_pte_same64_leaf_skips++;
                        continue;
                    }
                    if ((sv & 1) && (sv & PTE_CONT)) {
                        break_cont_group(pte, d, true);
                    } else {
                        *pte = 0;
                        if (sv & 1) {
                            if ((sv & AP_RO) == AP_RW && (sv & PTE_ADDR) < c->ram_size)
                                rmap_remove(sv & PTE_ADDR, pte);
                            if (n_tlbi_va < MAX_CONC_MIRRORS)
                                tlbi_va_ops[n_tlbi_va++] = ((u64)view_asid(d->view) << 48) | ((pte_va(pte, d) >> 12) & ((1ULL << 44) - 1));
                            else
                                tlbi_va(view_asid(d->view), pte_va(pte, d));
                        }
                    }
                } else if (same64) {
                    u64 *pte = &pool_page(m_idx[k])[slot_i];
                    if (*pte)
                        c->stat_pte_same64_leaf_skips++;
                }
            }
            if (unlinked_any) {
                __atomic_fetch_add(&pt_write_seq, 1, __ATOMIC_RELEASE);
                if (!mirror_head[fr] && n_clear_pi_pt < 8u)
                    clear_pi_pt_frs[n_clear_pi_pt++] = fr;
            }
        } else if (arch_diff) {
            for (u32 k = 0; k < nm; k++) {
                ShadowDesc *d = &desc[m_idx[k]];
                d->writes++;
                u64 *pte = &pool_page(m_idx[k])[slot_i];
                u64 sv = *pte;
                if (!sv)
                    continue;
                if (is_block_desc(sv)) {
                    *pte = 0;
                    if ((sv & AP_RO) == AP_RW && (sv & PTE_ADDR) < c->ram_size)
                        rmap2m_remove(sv & PTE_ADDR, pte);
                    if (n_tlbi_va < MAX_CONC_MIRRORS)
                        tlbi_va_ops[n_tlbi_va++] = ((u64)view_asid(d->view) << 48) | ((pte_va(pte, d) >> 12) & ((1ULL << 44) - 1));
                    else
                        tlbi_va(view_asid(d->view), pte_va(pte, d));
                    c->stat_pt_writes_zap++;
                } else if (is_table_desc(sv)) {
                    u32 cidx = m_child_idx[k];
                    ShadowDesc *cd = &desc[cidx];
                    *pte = 0;
                    if (cd->guest_table != ~0ULL && cd->guest_table < c->ram_size) {
                        u32 cfr = (u32)(cd->guest_table >> 12);
                        mirror_unlink_locked(cfr, cidx);
                        if (!mirror_head[cfr] && n_clear_pi_pt < 8u) {
                            bool dup = false;
                            for (u32 ci = 0; ci < n_clear_pi_pt; ci++)
                                if (clear_pi_pt_frs[ci] == cfr) { dup = true; break; }
                            if (!dup)
                                clear_pi_pt_frs[n_clear_pi_pt++] = cfr;
                        }
                    }
                    cd->parent = 0;
                    cd->guest_table = ~0ULL;
                    c->stat_pt_writes_zap++;
                    detached_idx[n_detached] = cidx;
                    detached_rw[n_detached] = (m_flags[k] >> 1) & 1u;
                    n_detached++;
                    tlbi_asid_mask[d->view >> 6] |= 1ULL << (d->view & 63u);
                }
            }
        }
        // Strict ARMv8 BBM: invalidate TLB & intermediate walk caches BEFORE clearing PI_PT or releasing pt_locks.
        bool did_tlbi = false;
        if (n_tlbi_va) {
            __asm__ volatile("dsb ishst" : : : "memory");
            for (u32 ti = 0; ti < n_tlbi_va; ti++)
                __asm__ volatile("tlbi vae1is, %0" : : "r"(tlbi_va_ops[ti]) : "memory");
            did_tlbi = true;
        }
        for (u32 w = 0; w < MAX_VIEWS / 64u; w++) {
            u64 m = tlbi_asid_mask[w];
            while (m) {
                if (!did_tlbi) {
                    __asm__ volatile("dsb ishst" : : : "memory");
                    did_tlbi = true;
                }
                u32 bit = (u32)__builtin_ctzll(m);
                m &= m - 1ULL;
                u32 vi = (w << 6) | bit;
                __asm__ volatile("tlbi aside1is, %0" : : "r"((u64)view_asid(vi) << 48) : "memory");
            }
        }
        if (did_tlbi)
            __asm__ volatile("dsb ish\n isb" : : : "memory");
        for (u32 ci = 0; ci < n_clear_pi_pt; ci++) {
            u32 cfr = clear_pi_pt_frs[ci];
            if (!mirror_head[cfr]) {
                __atomic_and_fetch(&page_info[cfr], (u8)~PI_PT, __ATOMIC_RELEASE);
                __atomic_fetch_add(&pt_write_seq, 1, __ATOMIC_RELEASE);
            }
        }
    } else if (run_zap && !demand_fill && lvl == 1u) {
        for (u32 k = 0; k < nm; k++)
            desc[m_idx[k]].writes++;
    }

    pt_locks_release_all();
    mirror_locks_release_all();

    // Deferred 512-entry rmap_remove + pool_slab return runs in parallel under mon_read_lock().
    for (u32 k = 0; k < n_detached; k++)
        l0_deferred_cleanup(detached_idx[k], detached_rw[k] != 0);

    mon_read_unlock();

    c->stat_pt_writes++;
    if (kind == 1u || kind == 5u) {
        arm_finish(&a, 0);
    } else if (kind == 2u) {
        if (rs != 31)
            c->x[rs] = old_val;
        c->elr += 4;
    } else {
        if (rt != 31)
            c->x[rt] = old_val;
        c->elr += 4;
    }
    return true;
}

static void handle_data_abort(bool lower) {
    (void)lower;
    u64 far = c->far, esr = c->esr;
    u32 dfsc = esr & 0x3f;
    bool write = esr & (1 << 6);
    View *v = view_current();
    if ((dfsc & 0x3c) == 0x20 || dfsc == 0x21) {
        if (dfsc == 0x21 && (far & 0xfffULL) <= 0xff8ULL && (far & 7ULL) != 0) {
            u64 gva = is_legacy32() ? (u32)far : far;
            u32 arm_insn = *(u32 *)c->elr;
            if (canonical(gva) && (arm_insn & 0xFFE0FC00u) == 0xC8E0FC00u) {
                u32 rs = (arm_insn >> 16) & 31u;
                u32 rt = arm_insn & 31u;
                if (rs < 31u && rt < 31u && (!(c->mon_fp_mode & MON_FP_RES_X87) || (rs != 8u && rs != 9u && rt != 8u && rt != 9u))) {
                    u32 access = 2u | (c->cpl == 3 ? 4u : 0u);
                    Walk w = x86_walk(c->cr3, gva, access, true);
                    if (w.ok && is_ram(w.gpa) && !is_direct(w.gpa) &&
                        !(__atomic_load_n(&page_info[w.gpa >> 12], __ATOMIC_ACQUIRE) & (PI_PT | PI_CODE))) {
                        u64 expect = c->x[rs], desired = c->x[rt], cur = 0;
                        u8 *p = (u8 *)RAM(w.gpa);
                        while (__atomic_exchange_n(&split_cas_lock, 1u, __ATOMIC_ACQUIRE))
                            __asm__ volatile("yield");
                        memcpy(&cur, p, 8);
                        if (cur == expect) {
                            memcpy(p, &desired, 8);
                            __asm__ volatile("dmb ish" ::: "memory");
                        }
                        __atomic_store_n(&split_cas_lock, 0u, __ATOMIC_RELEASE);
                        c->x[rs] = cur;
                        c->elr += 4;
                        return;
                    }
                }
            }
        }
        stop(STOP_UNSUPPORTED, rip_here(c->elr), 3, far, esr); // an alignment fault: split locked access
    }
    // The return-stack guard: drop all the entries and retry the one ARM store.
    u64 rs_base = PRIV_VA + engine_off_rstacks(cpu_index());
    if (far >= rs_base && far < rs_base + MAX_VIEWS * RSTACK_SLOT) {
        c->x[R_RS] = c->rs_top;
        return;
    }
    if (c->compat && far >= (1ULL << 32)) {
        // Leaving this block for a single-step re-translation drops any block-scoped
        // deferred flags or MMX spill held in d28 unless materialized first.
        rflags_sync_deferred();
        u64 rip = rip_here(c->elr);
        c->elr = translate_here(rip, 0, 0, true);
        return;
    }
    if (is_legacy32())
        far = (u32)far;
    if (!canonical(far)) {
        if (!c->model_kernel)
            shim_fault(13, 0, rip_here(c->elr), far);
        raise_gp(0, rip_here(c->elr));
        return;
    }
    u32 access = (write ? 2 : 0) | (c->cpl == 3 ? 4 : 0);
    u64 walk_seq = smp ? __atomic_load_n(&pt_write_seq, __ATOMIC_ACQUIRE) : 0;
    MmuWalkSample walk_sample = mmu_walk_begin(false);
    Walk w = x86_walk(c->cr3, far, access, true);
    mmu_walk_end(false, walk_sample);
    if (!w.ok) {
        if (in_rep_stub(c->elr)) { // the fault is one element's, and the frame must show the registers there: on with the plain loop, which stops at it
            c->elr = c->x[R_LR];
            return;
        }
        raise_pf(far, w.fault_err, rip_here(c->elr));
        return;
    }
    if (!is_ram(w.gpa) && !is_direct(w.gpa)) { // device hole: emulate the ARM access itself, so all x86 forms of a move or RMW work
        if (in_rep_stub(c->elr)) { // string instruction on a device: back to the plain per-element loop
            c->elr = c->x[R_LR];
            return;
        }
        ArmAccess a;
        if (!arm_decode(*(u32 *)c->elr, &a))
            stop(STOP_UNSUPPORTED, rip_here(c->elr), 4, far, esr); // pair, atomic or SIMD access to a device
        if (arm_splits(arm_address(*(u32 *)c->elr, &a), &a))
            stop(STOP_UNSUPPORTED, rip_here(c->elr), 15, far, esr); // part of it is on another page
        u64 val = a.rt == 31 ? 0 : c->x[a.rt];
        u64 r = 0;
        u64 reg = (w.gpa & ~0xfffULL) == c->hybrid_apic_page && a.bytes == 4 ? w.gpa & 0xfff : 0;
        if (vapic_owns(w.gpa)) {
            u32 aoff = (u32)(w.gpa & 0xfff);
            if (a.load)
                r = vapic_read(aoff);
            else {
                vapic_write(aoff, (u32)val);
                // Keep QEMU's APIC routing registers coherent for IO-APIC logical-destination IRQs and NMIs
                // (written only once per vCPU at boot: ID=0x20, LDR=0xD0, DFR=0xE0, SVR=0xF0).
                u32 areg = aoff & 0xff0;
                if (c->hybrid && (areg == 0x20 || areg == 0xD0 || areg == 0xE0 || areg == 0xF0)) {
                    c->req_a[0] = w.gpa;
                    c->req_a[1] = a.bytes;
                    c->req_a[2] = 1;
                    c->req_a[3] = val;
                    c->req_a[4] = 0;
                    hostcall(HC_MMIO);
                }
            }
            c->stat_mmio_vm++;
        } else if (reg == 0x80 && !__atomic_load_n(&c->hybrid_apic_vapic, __ATOMIC_ACQUIRE)) { // TPR (legacy non-vapic mode): keep the monitor's copy current, and sync lazily; bypass to QEMU when KVM-VAPIC owns TPR in guest RAM
            if (a.load)
                r = __atomic_load_n(&c->apic_tpr, __ATOMIC_ACQUIRE);
            else
                hybrid_write_tpr((u32)val);
            c->stat_mmio_vm++;
        } else if (reg == 0xb0 && !a.load) { // hybrid LAPIC EOI fast path (legacy non-vapic mode)
            hybrid_apic_eoi_fast(0);
            c->stat_mmio_vm++;
        } else if (c->hybrid && a.load && reg >= 0x100 && reg <= 0x170 && !(reg & 15) &&
                   !__atomic_load_n(&c->hybrid_apic_vapic, __ATOMIC_ACQUIRE)) {
            // Hybrid LAPIC ISR MMIO fast read: c->apic_isr is authoritative across QEMU ack and deferred fast EOI.
            r = c->apic_isr[(reg - 0x100) >> 4];
            c->stat_mmio_vm++;
        } else if (reg == 0x300 || reg == 0x310) { // the kernel reads both and writes both for each IPI, and only the last write needs QEMU
            if (a.load)
                r = reg == 0x300 ? c->apic_icr_lo : c->apic_icr_hi;
            else if (reg == 0x310)
                c->apic_icr_hi = (u32)val;
            else {
                c->apic_icr_lo = (u32)val & ~0x1000u; // delivery status always idle
                c->req_a[0] = (u64)c->apic_icr_hi << 32 | (u32)val;
                hostcall(HC_APIC_ICR);
            }
            c->stat_mmio_vm++;
        } else if (c->hybrid && a.load &&
                   ((w.gpa == 0xfed000f0ULL && (a.bytes == 4 || a.bytes == 8)) ||
                    (w.gpa == 0xfed000f4ULL && a.bytes == 4))) {
            // HPET main counter read fast path: compute ticks directly from CNTVCT_EL0 using the
            // seqlock-published QEMU HPET calibration, avoiding an HC_MMIO + BQL exit on every query.
            u32 seq1 = __atomic_load_n(&c0->hpet_seq, __ATOMIC_ACQUIRE);
            u32 en = __atomic_load_n(&c0->hpet_enabled, __ATOMIC_ACQUIRE);
            u64 base_ns = __atomic_load_n(&c0->hpet_base_ns, __ATOMIC_ACQUIRE);
            u32 seq2 = __atomic_load_n(&c0->hpet_seq, __ATOMIC_ACQUIRE);
            if (!(seq1 & 1u) && seq1 == seq2 && en) {
                u64 host_ns = (RSR(cntvct_el0) + c->tsc_counter_offset) * 125 / 3;
                i64 hpet_ns = (i64)(host_ns + base_ns);
                u64 ticks = hpet_ns > 0 ? (u64)hpet_ns / 10 : 0;
                r = (w.gpa & 4) ? (ticks >> 32) : ticks;
                if (a.bytes == 4)
                    r = (u32)r;
                c->stat_mmio_vm++;
            } else {
                c->req_a[0] = w.gpa;
                c->req_a[1] = a.bytes;
                c->req_a[2] = 0;
                c->req_a[3] = 0;
                c->req_a[4] = (c->stat_mmio & 255) == 0 ? rip_here(c->elr) : 0;
                hostcall(HC_MMIO);
                r = c->req_r[0];
                c->stat_mmio++;
            }
        } else {
            c->req_a[0] = w.gpa;
            c->req_a[1] = a.bytes;
            c->req_a[2] = !a.load;
            c->req_a[3] = val;
            c->req_a[4] = (c->stat_mmio & 255) ? 0 : rip_here(c->elr); // a sample for the tally: finding the rip costs a search
            c->stat_mmio++;
            hostcall(HC_MMIO);
            r = c->req_r[0];
            // QEMU's IRR excludes fast IPIs posted to EL1. Observe both
            // pending sets without consuming or moving a posted interrupt.
            if (c->hybrid && a.load && reg >= 0x200 && reg <= 0x270 && !(reg & 15)) {
                u32 word = (reg - 0x200) >> 4;
                r |= c->apic_irr[word] | __atomic_load_n(&c->apic_host_irr[word], __ATOMIC_ACQUIRE);
            }
        }
        arm_finish(&a, r);
        return;
    }
    bool perm = (dfsc & 0x3c) == 0x0c;
    // Fine-grained concurrent shadow PT paths (disabled when LC_HVDBT_GLOBAL_MON_LOCK=1 or in non-PAE 32-bit paging).
    if (smp && !c->global_mon_lock && !is_nonpae32()) {
        u64 gpa_peek = w.gpa & ~0xfffULL;
        u8 pi_peek = gpa_peek < c->ram_size ? __atomic_load_n(&page_info[gpa_peek >> 12], __ATOMIC_ACQUIRE) : 0;
        if (!(write && (pi_peek & (PI_CODE | PI_PT)))) {
            if (handle_data_abort_fill_concurrent(v, far, &w, access, write, perm))
                return;
        } else if (write && (pi_peek & PI_PT) && !(pi_peek & PI_CODE) &&
                   !c->profile_mmu_observations && !in_rep_stub(c->elr)) {
            if (handle_data_abort_pt_write_concurrent(far, &w, access))
                return;
        }
    }
    mon_lock();
    me->lock_site = 4;
    if (smp && (!w.all_tracked || __atomic_load_n(&pt_write_seq, __ATOMIC_RELAXED) != walk_seq)) {
        // Fast-verify the 4 walked guest PTEs before paying for a full re-walk under mon_lock.
        // Even when !w.all_tracked, shadow_slot() below write-protects the tables and re-verifies
        // all 4 PTEs after write-protection is active, so an eager full re-walk here is only
        // needed if a PTE actually changed since the unlocked walk.
        bool stale = !walk_still_valid(&w);
        if (stale) {
            walk_sample = mmu_walk_begin(true);
            w = x86_walk(c->cr3, far, access, true);
            mmu_walk_end(true, walk_sample);
            if (!w.ok || (!is_ram(w.gpa) && !is_direct(w.gpa))) {
                mon_unlock();
                return; // retry the access, which sorts out which of the above it is now
            }
        }
    }
    u64 gpa = w.gpa & ~0xfffULL;
    u8 pi = gpa < c->ram_size ? page_info[gpa >> 12] : 0;
    if (write && (pi & PI_CODE)) {
        // Materialize any deferred flags or MMX spill (FDEOPT_MMX_SPILL in d28) before
        // invalidating the frame and leaving this block for a single-step re-translation.
        rflags_sync_deferred();
        pool_reclaim();
        // A store to a frame holding translated code. Kill those translations, run the store from a one-off block so that later
        // instructions in the same block see the new bytes, and leave the page writable until code runs from it again.
        c->req_a[0] = gpa;
        c->req_a[1] = KILL_STORE;
        c->stat_smc++;
        __atomic_store_n(&page_info[gpa >> 12], pi & ~PI_CODE, __ATOMIC_RELEASE); // before the kill: see frame_unprotected
        hostcall(HC_SMC);
        reset_all_return_stacks();
        u64 *smc_slot = shadow_install(v, far, &w, true);
        if (smc_slot)
            tlbi_va(view_asid(c->view), is_block_desc(*smc_slot) ? (far & ~0x1fffffULL) : far);
        if (smp)
            __atomic_store_n(&me->smc_held, gpa + 1, __ATOMIC_RELEASE);
        mon_unlock();
        c->elr = translate_here(rip_here(c->elr), 0, 0, true);
        return;
    }
    if (write && (pi & PI_PT) && !mirror_head[gpa >> 12]) { // no shadow mirrors it any more: an old table now holding data, which need not trap
        pi &= ~PI_PT;
        page_info[gpa >> 12] = pi;
        __atomic_fetch_add(&pt_write_seq, 1, __ATOMIC_RELEASE);
        c->stat_pt_stale++;
    }
    if (write && (pi & PI_PT)) {
        me->lock_site = 5;
        if (in_rep_stub(c->elr)) { // 32 bytes at a time is more slots than the one-step path below resyncs: on with the plain loop, one element per store
            c->elr = c->x[R_LR];
            mon_unlock();
            return;
        }
        c->stat_pt_writes++;
        ArmAccess a;
        if (arm_decode(*(u32 *)c->elr, &a) && !a.load) { // a stage-1 fault has no register syndrome here, so decode the word
            u64 val = a.rt == 31 ? 0 : c->x[a.rt];
            u32 n = a.bytes;
            u64 ea = arm_address(*(u32 *)c->elr, &a);
            if (arm_splits(ea, &a)) {
                pt_split_store(ea, &a, val);
                mon_unlock();
                return;
            }
            // Observation only: other walkers can CAS A/D bits outside this lock. Equality does NOT prove a future
            // skipped write/zap would be safe. Restrict the extra read to existing aligned 4/8-byte RAM store forms.
            bool observe_plain = c->profile_mmu_observations && ((n == 8 && !(w.gpa & 7)) || (n == 4 && !(w.gpa & 3)));
            u64 observed_old = 0;
            if (observe_plain && n != 8)
                observed_old = *(u32 *)RAM(w.gpa);
            if (n == 8 && !(w.gpa & 7) && is_ram(w.gpa)) {
                // Atomic exchange sees any intervening lock-free walker A/D CAS and reveals non-present -> present demand paging.
                u64 old = __atomic_exchange_n((u64 *)RAM(w.gpa), val, __ATOMIC_ACQ_REL);
                if (c->pte_same64) {
                    c->stat_pte_same64_exchanges++;
                    if (old == val)
                        c->stat_pte_same64_equal++;
                    else
                        c->stat_pte_same64_changed++;
                }
                if (observe_plain)
                    mmu_observe_store(1, old, val);
                if (!me->retain_n && !is_nonpae32() && c->hybrid && c->cpl == 0 && !(old & X_P) && (val & X_P) &&
                    !(val & 0x000FFF0000000000ULL) && (val & X_ADDR) >= 0x1000ULL && (val & X_ADDR) < c->ram_size) {
                    arm_finish(&a, 0);
                    mon_unlock();
                    return;
                }
                me->pt_old = old;
                me->pt_old_valid = !is_legacy32();
                bool same64 = !is_nonpae32() && c->pte_same64 && (old == val);
                u64 exec_mask = c->hybrid ? (X_P | X_US | X_NX | X_ADDR) : (X_P | X_US | X_NX | X_A | X_ADDR);
                bool exec_same64 = !is_nonpae32() && !same64 && ((old ^ val) & exec_mask) == 0 && (val & X_P) && !(val & X_NX) &&
                                   !((old & X_A) && !(val & X_A));
                pt_slot_changed_ex(w.gpa & ~7ULL, same64, exec_same64, !is_nonpae32(), old, val);
                arm_finish(&a, 0);
                mon_unlock();
                return;
            }
            if (n == 8)
                *(u64 *)RAM(w.gpa) = val;
            else if (n == 4 && !(w.gpa & 3)) { // one piece: another vCPU can read the table while this runs
                if (!is_nonpae32() && is_ram(w.gpa)) {
                    u64 *slot8 = (u64 *)RAM(w.gpa & ~7ULL);
                    u32 shift = (w.gpa & 4ULL) ? 32u : 0u;
                    u64 mask32 = 0xFFFFFFFFULL << shift;
                    u64 val_shifted = ((u64)(u32)val) << shift;
                    u64 old64 = __atomic_load_n(slot8, __ATOMIC_RELAXED), next64;
                    for (;;) {
                        next64 = (old64 & ~mask32) | val_shifted;
                        if (__atomic_compare_exchange_n(slot8, &old64, next64, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
                            break;
                    }
                    if (observe_plain)
                        mmu_observe_store(0, (u32)(old64 >> shift), (u32)val);
                    if (!me->retain_n && c->hybrid && c->cpl == 0 && !(old64 & X_P) && (next64 & X_P) &&
                        !(next64 & 0x000FFF0000000000ULL) && (next64 & X_ADDR) >= 0x1000ULL && (next64 & X_ADDR) < c->ram_size) {
                        arm_finish(&a, 0);
                        mon_unlock();
                        return;
                    }
                    me->pt_old = old64;
                    me->pt_old_valid = !is_legacy32();
                    bool same64 = c->pte_same64 && (old64 == next64);
                    u64 exec_mask = c->hybrid ? (X_P | X_US | X_NX | X_ADDR) : (X_P | X_US | X_NX | X_A | X_ADDR);
                    bool exec_same64 = !same64 && ((old64 ^ next64) & exec_mask) == 0 && (next64 & X_P) && !(next64 & X_NX) &&
                                       !((old64 & X_A) && !(next64 & X_A));
                    pt_slot_changed_ex(w.gpa & ~7ULL, same64, exec_same64, true, old64, next64);
                    arm_finish(&a, 0);
                    mon_unlock();
                    return;
                }
                __atomic_store_n((u32 *)RAM(w.gpa), (u32)val, __ATOMIC_SEQ_CST);
            } else
                memcpy(RAM(w.gpa), &val, n);
            if (observe_plain)
                mmu_observe_store(0, observed_old, val);
            pt_slot_changed_ex(w.gpa & ~7ULL, false, false, false, 0, 0);
            if (((w.gpa & 7) + n) > 8)
                pt_slot_changed((w.gpa & ~7ULL) + 8);
            arm_finish(&a, 0);
            mon_unlock();
            return;
        }
        // Compare-and-swap and swap are how kernels update live PTEs. Both
        // W and X forms can hit a tracked frame (including either PTE half).
        // Lock-free walkers update A/D outside mon_lock, so the memory operation
        // itself must be atomic; a locked load followed by a store can lose A/D.
        u32 word = *(u32 *)c->elr;
        bool is_cas = (word & 0xBFE0FC00u) == 0x88E0FC00u;
        bool is_swap = (word & 0xBFE0FC00u) == 0xB8E08000u;
        bool wide_atomic = (word >> 30) & 1;
        if (!(w.gpa & (wide_atomic ? 7 : 3)) && (is_cas || is_swap)) {
            u32 rs = (word >> 16) & 31, rt = word & 31;
            u64 rs_v = rs == 31 ? 0 : c->x[rs], rt_v = rt == 31 ? 0 : c->x[rt];
            u64 old, next, old64 = 0, next64 = 0;
            bool has64 = !is_nonpae32();
            if (wide_atomic) {
                u64 expected = rs_v;
                bool changed = is_cas && __atomic_compare_exchange_n((u64 *)RAM(w.gpa), &expected, rt_v,
                    false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                old = is_cas ? expected : __atomic_exchange_n((u64 *)RAM(w.gpa), rs_v, __ATOMIC_SEQ_CST);
                next = is_cas ? (changed ? rt_v : old) : rs_v;
                old64 = old;
                next64 = next;
            } else if (!is_nonpae32()) {
                u64 *slot8 = (u64 *)RAM(w.gpa & ~7ULL);
                u32 shift = (w.gpa & 4ULL) ? 32u : 0u;
                u64 mask32 = 0xFFFFFFFFULL << shift;
                u32 exp32 = (u32)rs_v, des32 = (u32)(is_cas ? rt_v : rs_v);
                u64 cur64 = __atomic_load_n(slot8, __ATOMIC_SEQ_CST);
                for (;;) {
                    u32 cur32 = (u32)(cur64 >> shift);
                    if (is_cas && cur32 != exp32) {
                        old = cur32;
                        next = cur32;
                        old64 = cur64;
                        next64 = cur64;
                        break;
                    }
                    u64 want64 = (cur64 & ~mask32) | ((u64)des32 << shift);
                    if (__atomic_compare_exchange_n(slot8, &cur64, want64, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
                        old = cur32;
                        next = des32;
                        old64 = cur64;
                        next64 = want64;
                        break;
                    }
                }
            } else {
                u32 expected = (u32)rs_v;
                bool changed = is_cas && __atomic_compare_exchange_n((u32 *)RAM(w.gpa), &expected, (u32)rt_v,
                    false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                old = is_cas ? expected : __atomic_exchange_n((u32 *)RAM(w.gpa), (u32)rs_v, __ATOMIC_SEQ_CST);
                next = is_cas ? (changed ? (u32)rt_v : old) : (u32)rs_v;
            }
            if (next != old) {
                bool demand_fill = !me->retain_n && has64 && c->hybrid && c->cpl == 0 && !(old64 & X_P) &&
                    (next64 & X_P) && !(next64 & 0x000FFF0000000000ULL) && (next64 & X_ADDR) >= 0x1000ULL && (next64 & X_ADDR) < c->ram_size;
                if (!demand_fill) {
                    bool exec_same = has64 && ((old64 ^ next64) & (X_P | X_US | X_NX | X_ADDR)) == 0 &&
                                     (next64 & X_P) && !(next64 & X_NX) && !((old64 & X_A) && !(next64 & X_A));
                    me->pt_old = old64;
                    me->pt_old_valid = has64 && !is_legacy32();
                    pt_slot_changed_ex(w.gpa & ~7ULL, false, exec_same, has64, old64, next64);
                }
            }
            if (is_cas) {
                if (rs != 31)
                    c->x[rs] = old;
            } else if (rt != 31)
                c->x[rt] = old;
            c->elr += 4;
            mon_unlock();
            return;
        }
        // LOCK AND/OR/XOR/ADD as LSE. Guest stores trap, but the independent
        // A/D walkers do not: use the corresponding atomic RMW on the RAM alias.
        if ((word & 0xBF20CC00u) == 0xB8200000u && !(far & ((word >> 30) & 1 ? 7 : 3))) {
            bool wide = (word >> 30) & 1;
            u32 rs = (word >> 16) & 31, rt = word & 31, op = (word >> 12) & 3;
            u64 *slot8 = (u64 *)RAM(w.gpa & ~7ULL);
            u32 *slot4 = (u32 *)RAM(w.gpa);
            u64 v = rs == 31 ? 0 : c->x[rs];
            if (!wide) v = (u32)v;
            u64 old, next, old64 = 0, next64 = 0;
            bool has64 = !is_nonpae32();
            if (wide) {
                old = op == 0 ? __atomic_fetch_add(slot8, v, __ATOMIC_SEQ_CST) :
                    op == 1 ? __atomic_fetch_and(slot8, ~v, __ATOMIC_SEQ_CST) :
                    op == 2 ? __atomic_fetch_xor(slot8, v, __ATOMIC_SEQ_CST) :
                              __atomic_fetch_or(slot8, v, __ATOMIC_SEQ_CST);
                next = op == 0 ? old + v : op == 1 ? old & ~v : op == 2 ? old ^ v : old | v;
                old64 = old;
                next64 = next;
            } else if (!is_nonpae32()) {
                u32 shift = (w.gpa & 4ULL) ? 32u : 0u;
                u64 mask32 = 0xFFFFFFFFULL << shift;
                u32 v32 = (u32)v;
                u64 cur64 = __atomic_load_n(slot8, __ATOMIC_RELAXED);
                for (;;) {
                    u32 cur32 = (u32)(cur64 >> shift);
                    u32 nxt32 = op == 0 ? cur32 + v32 : op == 1 ? cur32 & ~v32 : op == 2 ? cur32 ^ v32 : cur32 | v32;
                    u64 want64 = (cur64 & ~mask32) | ((u64)nxt32 << shift);
                    if (__atomic_compare_exchange_n(slot8, &cur64, want64, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                        old = cur32;
                        next = nxt32;
                        old64 = cur64;
                        next64 = want64;
                        break;
                    }
                }
            } else {
                old = op == 0 ? __atomic_fetch_add(slot4, (u32)v, __ATOMIC_SEQ_CST) :
                    op == 1 ? __atomic_fetch_and(slot4, ~(u32)v, __ATOMIC_SEQ_CST) :
                    op == 2 ? __atomic_fetch_xor(slot4, (u32)v, __ATOMIC_SEQ_CST) :
                              __atomic_fetch_or(slot4, (u32)v, __ATOMIC_SEQ_CST);
                next = (u32)(op == 0 ? old + v : op == 1 ? old & ~v : op == 2 ? old ^ v : old | v);
            }
            mmu_observe_store(wide ? 3 : 2, old, next);
            if (next != old) {
                bool demand_fill = !me->retain_n && has64 && c->hybrid && c->cpl == 0 && !(old64 & X_P) &&
                    (next64 & X_P) && !(next64 & 0x000FFF0000000000ULL) && (next64 & X_ADDR) >= 0x1000ULL && (next64 & X_ADDR) < c->ram_size;
                if (!demand_fill) {
                    bool exec_same = has64 && ((old64 ^ next64) & (X_P | X_US | X_NX | X_ADDR)) == 0 &&
                                     (next64 & X_P) && !(next64 & X_NX) && !((old64 & X_A) && !(next64 & X_A));
                    me->pt_old = old64;
                    me->pt_old_valid = has64 && !is_legacy32();
                    pt_slot_changed_ex(w.gpa & ~7ULL, false, exec_same, has64, old64, next64);
                }
            }
            if (rt != 31)
                c->x[rt] = old;
            c->elr += 4;
            mon_unlock();
            return;
        }
        // Other atomics and pairs: let the instruction itself run on a writable mapping for exactly one step, then resync.
        if (pt_step_slot) { // split across two tracked frames, and one step opens one: close it, or the first stays writable and its later writes go unseen
            shadow_write_finish();
            step_off();
            stop(STOP_UNSUPPORTED, rip_here(c->elr), 5, far, esr);
        }
        if ((*(u32 *)c->elr & 0x3F200C00u) == 0x38000800u) // sttr is fxsave's probe, before it writes its image from EL0: on a tracked frame that is TCG's, as when the monitor wrote it
            stop(c->hybrid ? STOP_FALLBACK : STOP_UNSUPPORTED, rip_here(c->elr), c->hybrid ? FB_FX : 12, far, 0);
        // Emulate wide GPR STP (8/16B), SIMD STR (1..16B), and SIMD STP (8/16/32B) onto tracked PI_PT frames.
        if (try_emulate_pt_wide_store(far))
            return;
        if (smp)
            stop(STOP_UNSUPPORTED, rip_here(c->elr), 5, far, esr); // shortcut: one step opens the page to every vCPU in this view; the monitor should emulate these atomics before a guest can reach it
        c->stat_pt_step++;
        pool_reclaim();
        Walk w2 = w;
        w2.write = true;
        u64 *slot = shadow_slot(v, far, &w, 0, 0);
        u64 old = *slot;
        if ((old & 1) && (old & PTE_CONT)) {
            break_cont_group(slot, &desc[pool_index(slot)], true);
            old = *slot;
        }
        u64 gpa = w.gpa & ~0xfffULL;
        if ((old & 1) && (old & PTE_ADDR) != gpa) {
            if ((old & AP_RO) == AP_RW)
                rmap_remove(old & PTE_ADDR, slot);
            *slot = old & PTE_X_MARK;
            tlbi_va(view_asid(c->view), far);
        }
        *slot = gpa | PTE_VALID | PTE_AF | PTE_SH | PTE_NG | PTE_PXN | PTE_UXN | (old & PTE_X_MARK) | AP_RW;
        tlbi_va(view_asid(c->view), far);
        pt_step_slot = w.gpa | 1;
        pt_step_pte = slot;
        pt_step_va = far;
        step_on();
        mon_unlock();
        return;
    }
    pool_reclaim();
    me->tracked_new = false;
    track_root(v, far, &w);
    if (w.leaf_level >= 1 && !(c->hugepages_disabled & 1u)) {
        u64 base_gpa = w.gpa & ~0x1fffffULL;
        if (chunk_2m_clean_ram(base_gpa)) {
            u64 *l1_slot = shadow_slot(v, far, &w, 1, 0);
            bool stale_2m = smp && me->tracked_new && !walk_still_valid(&w);
            if (stale_2m) {
                walk_sample = mmu_walk_begin(true);
                w = x86_walk(c->cr3, far, access, true);
                mmu_walk_end(true, walk_sample);
                if (!w.ok || (!is_ram(w.gpa) && !is_direct(w.gpa))) {
                    mon_unlock();
                    return;
                }
                u64 gpa2 = w.gpa & ~0xfffULL;
                if (write && gpa2 < c->ram_size && (page_info[gpa2 >> 12] & (PI_CODE | PI_PT))) {
                    mon_unlock();
                    return;
                }
                me->tracked_new = false;
                u64 *installed2 = shadow_install(v, far, &w, write);
                if (!installed2) {
                    mon_unlock();
                    return;
                }
                if (me->tracked_new) {
                    u64 old = *installed2;
                    if (is_block_desc(old)) {
                        if ((old & AP_RO) == AP_RW && (old & PTE_ADDR) < c->ram_size)
                            rmap2m_remove(old & PTE_ADDR, installed2);
                        *installed2 = 0;
                        tlbi_va(view_asid(c->view), far & ~0x1fffffULL);
                    } else if ((old & 1) && (old & PTE_CONT)) {
                        break_cont_group(installed2, &desc[pool_index(installed2)], true);
                    } else {
                        if ((old & 1) && (old & AP_RO) == AP_RW && (old & PTE_ADDR) < c->ram_size)
                            rmap_remove(old & PTE_ADDR, installed2);
                        *installed2 = old & PTE_X_MARK;
                        tlbi_va(view_asid(c->view), far);
                    }
                    mon_unlock();
                    return;
                }
                bool is_2m = is_block_desc(*installed2);
                bool is_cont = !is_2m && ((*installed2 & PTE_CONT) != 0);
                u32 asid = view_asid(c->view);
                if (perm) {
                    c->stat_dirty++;
                } else {
                    if (!is_2m && !is_cont)
                        shadow_prefill_neighbors(installed2, &w, write);
                    c->stat_fills++;
                    if (__builtin_expect(c->profile_el1 != 0, 0))
                        c->prof_fill_kind[(far >> 47) ? 2 : engine_shared_user_address(far) ? 1 : far < (1ULL << 32) ? 3 : 0]++;
                }
                mon_unlock();
                if (perm)
                    tlbi_va_local(asid, is_2m ? (far & ~0x1fffffULL) : far);
                else
                    __asm__ volatile("dsb ishst");
                return;
            }
            if (chunk_2m_clean_ram(base_gpa)) {
                u64 *installed2m = try_install_block_2m_slot(v, far, l1_slot, &w, write);
                if (installed2m) {
                    u32 asid = view_asid(c->view);
                    if (perm)
                        c->stat_dirty++;
                    else {
                        c->stat_fills++;
                        if (__builtin_expect(c->profile_el1 != 0, 0))
                            c->prof_fill_kind[(far >> 47) ? 2 : engine_shared_user_address(far) ? 1 : far < (1ULL << 32) ? 3 : 0]++;
                    }
                    mon_unlock();
                    if (perm)
                        tlbi_va_local(asid, far & ~0x1fffffULL);
                    else
                        __asm__ volatile("dsb ishst");
                    return;
                }
            }
        }
    }
    u64 *slot = shadow_slot(v, far, &w, 0, 0);
    u64 *installed;
    if (smp && me->tracked_new) {
        // Table frame(s) are now write-protected; fast-verify the walked guest PTEs before paying
        // for a second full x86_walk() + shadow_slot() under mon_lock.
        bool changed = !walk_still_valid(&w);
        if (!changed) {
            installed = shadow_install_slot(far, slot, &w, write);
        } else {
            walk_sample = mmu_walk_begin(true);
            w = x86_walk(c->cr3, far, access, true);
            mmu_walk_end(true, walk_sample);
            if (!w.ok || (!is_ram(w.gpa) && !is_direct(w.gpa))) {
                mon_unlock();
                return;
            }
            u64 gpa2 = w.gpa & ~0xfffULL;
            if (write && gpa2 < c->ram_size && (page_info[gpa2 >> 12] & (PI_CODE | PI_PT))) {
                mon_unlock();
                return;
            }
            me->tracked_new = false;
            installed = shadow_install(v, far, &w, write);
            if (!installed) {
                mon_unlock();
                return;
            }
            if (me->tracked_new) {
                u64 old = *installed;
                if (is_block_desc(old)) {
                    if ((old & AP_RO) == AP_RW && (old & PTE_ADDR) < c->ram_size)
                        rmap2m_remove(old & PTE_ADDR, installed);
                    *installed = 0;
                    tlbi_va(view_asid(c->view), far & ~0x1fffffULL);
                } else if ((old & 1) && (old & PTE_CONT)) {
                    break_cont_group(installed, &desc[pool_index(installed)], true);
                } else {
                    if ((old & 1) && (old & AP_RO) == AP_RW && (old & PTE_ADDR) < c->ram_size)
                        rmap_remove(old & PTE_ADDR, installed);
                    *installed = old & PTE_X_MARK;
                    tlbi_va(view_asid(c->view), far);
                }
                mon_unlock();
                return;
            }
        }
    } else {
        installed = shadow_install_slot(far, slot, &w, write);
    }
    if (!installed) {
        mon_unlock();
        return;
    }
    bool installed_is_2m = is_block_desc(*installed);
    bool installed_is_cont = !installed_is_2m && ((*installed & PTE_CONT) != 0);
    u32 asid = view_asid(c->view);
    if (perm) {
        c->stat_dirty++;
    } else {
        if (!installed_is_2m && !installed_is_cont)
            shadow_prefill_neighbors(installed, &w, write);
        c->stat_fills++;
        if (__builtin_expect(c->profile_el1 != 0, 0))
            c->prof_fill_kind[(far >> 47) ? 2 : engine_shared_user_address(far) ? 1 : far < (1ULL << 32) ? 3 : 0]++;
    }
    mon_unlock();
    // Both paths are permission upgrades / new fills: run the local MMU barrier
    // or local TLBI after mon_unlock() so other vCPUs do not stall on it.
    if (perm) {
        tlbi_va_local(asid, installed_is_2m ? (far & ~0x1fffffULL) : far);
    } else {
        __asm__ volatile("dsb ishst");
    }
}

static void shadow_write_finish(void) {
    u64 gpa = pt_step_slot & ~1ULL;
    pt_step_slot = 0;
    u64 e = *pt_step_pte;
    *pt_step_pte = (e & ~AP_RW) | AP_RO;
    tlbi_va(view_asid(c->view), pt_step_va);
    for (int i = 0; i < 3; i++) { // the slot, and any further slots a 16-byte store reached
        u64 g = (gpa & ~7ULL) + (u64)i * 8;
        if ((g >> 12) == (gpa >> 12))
            pt_slot_changed(g);
    }
}

// ---- Event delivery ----
typedef struct {
    u32 lo, hi;
} Desc32;

static bool guest_read_cached_sup(u64 va, void *out, u32 n, u64 *c_va, u64 *c_gpa, u64 *c_cr3, u32 *c_seq) {
    if ((va & 0xfff) + n <= 4096) {
        u32 seq = __atomic_load_n(&pt_write_seq, __ATOMIC_ACQUIRE);
        u64 page_va = va & ~0xfffULL;
        if (*c_gpa && *c_va == page_va && *c_cr3 == c->cr3 && *c_seq == seq) {
            memcpy(out, RAM((*c_gpa - 1) + (va & 0xfff)), n);
            return true;
        }
        Walk w = x86_walk(c->cr3, va, 0, true);
        if (!w.ok)
            return false;
        if (is_ram(w.gpa)) {
            if (w.all_tracked) {
                *c_va = page_va;
                *c_cr3 = c->cr3;
                *c_seq = seq;
                *c_gpa = (w.gpa & ~0xfffULL) + 1;
            }
            memcpy(out, RAM(w.gpa), n);
            return true;
        }
    }
    return guest_read(va, out, n, 0);
}

// XNU's 32-bit user selectors are in the LDT.
static bool desc_read(u32 sel, u64 *out) {
    u32 idx = sel & ~7u;
    if ((sel & 4) && !(c->ldtr & ~3u))
        return false;
    if (idx + 7 > ((sel & 4) ? c->ldt_limit : c->gdtr_limit))
        return false;
    if (!(sel & 4))
        return guest_read_cached_sup(c->gdtr_base + idx, out, 8, &me->gdt_base_va, &me->gdt_page_gpa, &me->gdt_cr3, &me->gdt_pt_seq);
    return guest_read(c->ldt_base + idx, out, 8, 0);
}

static inline u64 desc_base(u64 d) { return ((d >> 16) & 0xffffff) | ((d >> 32) & 0xff000000ULL); }
static inline u64 desc_limit(u64 d) {
    u64 limit = (d & 0xffff) | ((d >> 32) & 0xf0000);
    return (d >> 55) & 1 ? limit << 12 | 0xfff : limit;
}
static inline u32 desc_dpl(u64 d) { return (u32)(d >> 45) & 3; }
static inline bool desc_flat(u64 d) { return !desc_base(d) && desc_limit(d) == 0xffffffffULL; }
#define DESC_P (1ULL << 47)
#define DESC_S (1ULL << 44)
#define DESC_CODE (1ULL << 43)
#define DESC_CONFORMING (1ULL << 42) // expand-down in a data segment
#define DESC_RW (1ULL << 41) // readable code, writable data
#define DESC_L (1ULL << 53)
#define DESC_D (1ULL << 54)
#define SEG_ES 0
#define SEG_SS 2
#define SEG_DS 3
#define SEG_FS 4
#define SEG_GS 5

// Translated 32-bit code uses es, ds, cs and ss as flat, and fs and gs by base alone, with no limit check: XNU's cthread segment is 8 KB and its users stay inside.
// A register holding anything else sets its bit in seg_bad, and while one is set compatibility mode runs on TCG, which also does the nulling of ring-0 selectors on
// the way out to ring 3. Noted at the load, as a CPU caches a descriptor, and from CPUX86State at each hand-back: hvdbt_seg_bad in hvdbt.c has to agree.
static void seg_note(u32 sr, u64 d, u16 selector) {
    u32 mask=(1u<<sr)|(1u<<(sr+8));
    c->seg_bad=(c->seg_bad&~mask)|engine_compat_segment_bad(sr,selector,(u32)(d>>32),desc_base(d),desc_limit(d));
}

static void set_mode(u32 cpl, bool compat) {
    if (compat) // what every 32-bit emitter counts on. The SDM leaves these undefined across the switch.
        for (int i = 0; i < 8; i++)
            c->x[i] = (u32)c->x[i];
    if (c->cpl == cpl && c->compat == compat)
        return;
    c->cpl = cpl;
    c->compat = compat;
    view_switch(cr3_key(c->cr3), view_mode());
}

static inline void set_mode_ring_fast(u32 cpl, bool compat) {
    if (compat) // what every 32-bit emitter counts on. The SDM leaves these undefined across the switch.
        for (int i = 0; i < 8; i++)
            c->x[i] = (u32)c->x[i];
    if (c->cpl == cpl && c->compat == compat)
        return;
    c->cpl = cpl;
    c->compat = compat;
    u32 mode = view_mode();
    u32 old_idx = c->view;
    View *old = &views[old_idx];
    u32 peer_1 = __atomic_load_n(&old->ring_peer, __ATOMIC_ACQUIRE);
    bool user = (mode & 3u) == 3u;
    u32 *pins = user ? me->upin : me->kpin;
    u32 *ages = user ? me->upin_age : me->kpin_age;
    u32 *hintp = user ? &me->upin_hint : &me->kpin_hint;
    u32 n = user ? active_upins() : active_kpins();
    u32 h = *hintp;
    if (__builtin_expect(peer_1 != 0 && h < n && pins[h] == peer_1, 1)) {
        View *v = &views[peer_1 - 1u];
        if (__builtin_expect(v->valid == 1 && v->cr3 == old->cr3 && v->cpl == mode, 1)) {
            ages[h] = ++me->pin_clock;
            view_activate(v, false);
            return;
        }
    }
    view_switch(cr3_key(c->cr3), mode);
    u32 new_idx = c->view;
    View *nv = &views[new_idx];
    bool old_user = (old->cpl & 3u) == 3u;
    u32 nh = *hintp;
    if (new_idx != old_idx && old_user != user &&
        nv->cr3 == old->cr3 && (nv->cpl & ~3u) == (old->cpl & ~3u) &&
        nh < n && pins[nh] == new_idx + 1u) {
        u32 *opins = old_user ? me->upin : me->kpin;
        u32 on = old_user ? active_upins() : active_kpins();
        bool old_still_pinned = false;
        for (u32 j = 0; j < on; j++) {
            if (opins[j] == old_idx + 1u) {
                old_still_pinned = true;
                break;
            }
        }
        if (old_still_pinned) {
            __atomic_store_n(&old->ring_peer, new_idx + 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&nv->ring_peer, old_idx + 1u, __ATOMIC_RELEASE);
        }
    }
}

// Whether entering compatibility mode with this CS and SS can stay here. False: it raised #GP or #SS, or it never returns because TCG takes the instruction at `here`.
static bool compat_entry_ok_with(u64 cd, u32 ss, u32 cpl, u32 seg_bad, u64 here) {
    if ((cpl != 0 && cpl != 3) || !(cd & DESC_D) || !desc_flat(cd) || engine_compat_segments_bad(seg_bad, cpl))
        stop(STOP_UNSUPPORTED, here, 8, ss, cd);
    u64 sd;
    if (!(ss & ~3u)) {
        raise_gp(0, here);
        return false;
    }
    if (!desc_read(ss, &sd) || (ss & 3) != cpl || desc_dpl(sd) != cpl || !(sd & DESC_S) || (sd & DESC_CODE) || !(sd & DESC_RW)) {
        raise_gp(ss & ~3u, here);
        return false;
    }
    if (!(sd & DESC_P)) {
        deliver(12, ss & ~3u, true, here, false);
        return false;
    }
    if (!desc_flat(sd) || !(sd & DESC_D) || (sd & DESC_CONFORMING))
        stop(STOP_UNSUPPORTED, here, 8, ss, sd);
    return true;
}

static bool compat_entry_ok(u64 cd, u32 ss, u32 cpl, u64 here) {
    return compat_entry_ok_with(cd, ss, cpl, c->seg_bad, here);
}

static void deliver(u32 vector, u32 err, bool has_err, u64 ret_rip, bool sw_int) {
    if (!c->model_kernel) {
        shim_fault(vector, err, ret_rip, c->far);
        return;
    }
    c->irq_shadow_rip = ~0ULL;
    me->shadow_stepping = false;
    event_delivered = true;
    c->stat_vector[vector & 255]++;
    c->vector_last_rip[vector & 255] = ret_rip;
    c->vector_last_err[vector & 255] = err;
    c->vector_last_cr3[vector & 255] = c->cr3;
    note_event('E', ret_rip, err, vector);
    if (c->hybrid && c->cpl == 3 && vector < 32 && vector != 7) {
        if (vector == 14) {
            EngineEvent *e = &c->user_pf[c->user_pf_next++ % 32];
            e->rip = ret_rip;
            e->a = c->cr2;
            e->vector = err;
            e->cr3 = c->cr3;
        } else {
            c->req_a[0] = 3;
            c->req_a[1] = ret_rip;
            c->req_a[2] = vector;
            c->req_a[3] = err;
            hostcall(HC_NOTE);
        }
    }
    if (deliver_depth >= 3)
        stop(STOP_TRIPLE_FAULT, ret_rip, vector, err, c->cr2);
    deliver_depth++;
    if (is_legacy32()) {
        ret_rip = (u32)ret_rip;
        u64 fault_rip = (sw_int && deliver_depth == 1) ? (u32)rip_here(c->elr - 4) : ret_rip;
        u32 ext = sw_int ? 0u : 1u;
        u64 gate;
        if ((vector * 8u + 7u) > c->idtr_limit) {
            if (vector == 8)
                stop(STOP_TRIPLE_FAULT, fault_rip, vector, err, c->cr2);
            deliver(vector == 13 ? 8 : 13, vector == 13 ? 0 : (vector * 8u + 2u + ext), true, fault_rip, false);
            deliver_depth--;
            return;
        }
        if (!guest_read(c->idtr_base + (u64)vector * 8u, &gate, 8, 0)) {
            if (vector == 8)
                stop(STOP_TRIPLE_FAULT, fault_rip, vector, err, c->cr2);
            deliver(8, 0, true, fault_rip, false);
            deliver_depth--;
            return;
        }
        u32 attr = (u32)(gate >> 32);
        u32 type = (attr >> 8) & 15u, sbit = (attr >> 12) & 1u, dpl = (attr >> 13) & 3u;
        bool present = (attr & 0x8000u) != 0;
        if (sbit || (type != 5u && type != 6u && type != 7u && type != 14u && type != 15u)) {
            deliver(13, vector * 8u + 2u + ext, true, fault_rip, false);
            deliver_depth--;
            return;
        }
        if (sw_int && dpl < c->cpl) {
            deliver(13, vector * 8u + 2u, true, fault_rip, false);
            deliver_depth--;
            return;
        }
        if (!present) {
            deliver(11, vector * 8u + 2u + ext, true, fault_rip, false);
            deliver_depth--;
            return;
        }
        if (type == 5u || type == 6u || type == 7u) {
            // Task gates (e.g. #DF/NMI/#MC) and 16-bit gates hand cleanly to TCG.
            deliver_depth--;
            stop(STOP_UNSUPPORTED, fault_rip, 20, vector, 0);
        }
        u64 target = (gate & 0xffffULL) | ((gate >> 32) & 0xffff0000ULL);
        u32 sel = (u32)((gate >> 16) & 0xffffu);
        u64 cdesc;
        if (!(sel & ~3u) || !desc_read(sel, &cdesc) || !(cdesc & DESC_S) || !(cdesc & DESC_CODE) || desc_dpl(cdesc) > c->cpl) {
            deliver(13, (sel & ~3u) + ext, true, fault_rip, false);
            deliver_depth--;
            return;
        }
        if (!(cdesc & DESC_P)) {
            deliver(11, (sel & ~3u) + ext, true, fault_rip, false);
            deliver_depth--;
            return;
        }
        u32 new_cpl = (cdesc & DESC_CONFORMING) ? c->cpl : desc_dpl(cdesc);
        if ((new_cpl != 0 && new_cpl != 3) || (cdesc & DESC_L) || !(cdesc & DESC_D) || !desc_flat(cdesc)) {
            deliver_depth--;
            stop(STOP_UNSUPPORTED, fault_rip, 20, sel, cdesc);
        }
        u32 esp = (u32)c->x[4], old_esp = esp;
        u32 eflags = (u32)rflags_get();
        u32 old_cs = c->seg_sel[1], old_ss = c->seg_sel[2];
        u32 new_ss = old_ss;
        bool switched = new_cpl < c->cpl;
        if (switched) {
            u32 off = 4u + 8u * new_cpl;
            u32 tss_esp = 0;
            u16 tss_ss = 0;
            if (off + 5u > c->tss_limit ||
                !guest_read(c->tss_base + off, &tss_esp, 4, 0) ||
                !guest_read(c->tss_base + off + 4u, &tss_ss, 2, 0)) {
                deliver(10, (c->tr & ~3u) + ext, true, fault_rip, false);
                deliver_depth--;
                return;
            }
            u64 sd;
            if (!(tss_ss & ~3u) || (tss_ss & 3u) != new_cpl || !desc_read(tss_ss, &sd) || desc_dpl(sd) != new_cpl ||
                !(sd & DESC_S) || (sd & DESC_CODE) || !(sd & DESC_RW)) {
                deliver(10, (tss_ss & ~3u) + ext, true, fault_rip, false);
                deliver_depth--;
                return;
            }
            if (!(sd & DESC_P)) {
                deliver(12, (tss_ss & ~3u) + ext, true, fault_rip, false);
                deliver_depth--;
                return;
            }
            if (!desc_flat(sd) || !(sd & DESC_D) || (sd & DESC_CONFORMING)) {
                deliver_depth--;
                stop(STOP_UNSUPPORTED, fault_rip, 20, tss_ss, sd);
            }
            esp = tss_esp;
            new_ss = (u32)((tss_ss & ~3u) | new_cpl);
        }
        u32 frame[6];
        int n = 0;
        if (has_err)
            frame[n++] = err;
        frame[n++] = (u32)ret_rip;
        frame[n++] = old_cs & 0xffffu;
        frame[n++] = eflags;
        if (switched) {
            frame[n++] = old_esp;
            frame[n++] = old_ss & 0xffffu;
        }
        esp -= (u32)n * 4u;
        if (!guest_write(esp, frame, (u32)n * 4u, new_cpl == 3 ? 4u : 0u)) {
            if (vector == 8)
                stop(STOP_TRIPLE_FAULT, ret_rip, vector, err, esp);
            c->cr2 = esp;
            deliver(8, 0, true, ret_rip, false);
            deliver_depth--;
            return;
        }
        c->seg_sel[1] = (u16)((sel & ~3u) | new_cpl);
        if (switched)
            c->seg_sel[2] = (u16)new_ss;
        c->x[4] = (u64)esp;
        u64 keep = (u64)eflags & ~(RF_TF | RF_NT | RF_RF | RF_VM);
        if (type == 14u)
            keep &= ~RF_IF;
        rflags_set(keep);
        set_mode(new_cpl, true);
        c->halted = 0;
        deliver_depth--;
        c->elr = translate_here(target, 0, 0, false);
        return;
    }
    u64 gate[2];
    if ((vector * 16 + 15) > c->idtr_limit ||
        !guest_read_cached_sup(c->idtr_base + vector * 16, gate, 16, &me->idt_base_va, &me->idt_page_gpa, &me->idt_cr3, &me->idt_pt_seq)) {
        deliver(vector == 8 ? 8 : 8, 0, true, ret_rip, false); // an unreadable or short IDT goes to #DF, then triple
        deliver_depth--;
        return;
    }
    u32 attr = (u32)(gate[0] >> 32);
    u32 type = (attr >> 8) & 15, dpl = (attr >> 13) & 3, ist = attr & 7;
    if (!(attr & 0x8000) || (type != 14 && type != 15)) {
        deliver(13, vector * 8 + 2, true, ret_rip, false);
        deliver_depth--;
        return;
    }
    if (sw_int && dpl < c->cpl) {
        deliver(13, vector * 8 + 2, true, ret_rip, false);
        deliver_depth--;
        return;
    }
    u64 target = (gate[0] & 0xffff) | ((gate[0] >> 32) & 0xffff0000ULL) | (gate[1] << 32);
    u32 sel = (u32)(gate[0] >> 16) & 0xffff;
    u64 cdesc;
    if (!desc_read(sel, &cdesc) || !(cdesc & (1ULL << 47)) || !(cdesc & (1ULL << 53))) {
        deliver(13, sel & ~3u, true, ret_rip, false);
        deliver_depth--;
        return;
    }
    u32 new_cpl = (u32)(cdesc >> 45) & 3;
    u64 rsp = c->x[4], old_rsp = rsp;
    u64 rflags = rflags_get();
    u32 old_cs = c->seg_sel[1], old_ss = c->seg_sel[2];
    bool switched = new_cpl < c->cpl;
    if (new_cpl > c->cpl) {
        deliver(13, sel & ~3u, true, ret_rip, false);
        deliver_depth--;
        return;
    }
    if (switched || ist) {
        u32 off = ist ? 36 + 8 * (ist - 1) : 4 + 8 * new_cpl;
        if (off + 7 > c->tss_limit ||
            !guest_read_cached_sup(c->tss_base + off, &rsp, 8, &me->tss_base_va, &me->tss_page_gpa, &me->tss_cr3, &me->tss_pt_seq)) {
            deliver(10, c->tr & ~3u, true, ret_rip, false);
            deliver_depth--;
            return;
        }
    }
    rsp &= ~0xFULL;
    u64 frame[6];
    int n = 0;
    if (has_err)
        frame[n++] = err;
    frame[n++] = ret_rip;
    frame[n++] = old_cs;
    frame[n++] = rflags;
    frame[n++] = old_rsp;
    frame[n++] = old_ss;
    rsp -= (u64)n * 8;
    // Frames are written with supervisor rights on the handler's stack. If that faults, the event becomes a double fault.
    if (!guest_write(rsp, frame, (u32)n * 8, 0)) {
        if (vector == 8)
            stop(STOP_TRIPLE_FAULT, ret_rip, vector, err, rsp);
        c->cr2 = rsp;
        deliver(8, 0, true, ret_rip, false);
        deliver_depth--;
        return;
    }
    c->seg_sel[1] = (u16)((sel & ~3u) | new_cpl);
    if (switched)
        c->seg_sel[2] = (u16)new_cpl;
    c->x[4] = rsp;
    u64 keep = rflags & ~(RF_TF | RF_NT | RF_RF | RF_VM);
    if (type == 14)
        keep &= ~RF_IF;
    rflags_set(keep);
    set_mode(new_cpl, false);
    c->halted = 0;
    deliver_depth--;
    if (vector == 14) {
        u32 rgen = __atomic_load_n(&views[c->view].rs_gen, __ATOMIC_ACQUIRE);
        if (!c->tr_flushed && me->pf_arm && me->pf_view == c->view && me->pf_rgen == rgen &&
            me->pf_rip == target && me->pf_cr3 == views[c->view].cr3 && *(u32 *)me->pf_arm != 0 &&
            *(u32 *)me->pf_arm != (0xD4000001u | SVC_DEAD << 5)) {
            c->elr = me->pf_arm;
            return;
        }
        u64 arm = translate_here(target, 0, 0, false);
        if (!c->tr_flushed && arm && *(u32 *)arm != 0 && *(u32 *)arm != (0xD4000001u | SVC_DEAD << 5)) {
            me->pf_view = c->view;
            me->pf_rgen = __atomic_load_n(&views[c->view].rs_gen, __ATOMIC_ACQUIRE);
            me->pf_rip = target;
            me->pf_cr3 = views[c->view].cr3;
            me->pf_arm = arm;
        }
        c->elr = arm;
        return;
    }
    if (vector >= 32) {
        u32 rgen = __atomic_load_n(&views[c->view].rs_gen, __ATOMIC_ACQUIRE);
        if (!c->tr_flushed && me->irq_arm && me->irq_view == c->view && me->irq_rgen == rgen &&
            me->irq_rip == target && me->irq_cr3 == views[c->view].cr3 && *(u32 *)me->irq_arm != 0 &&
            *(u32 *)me->irq_arm != (0xD4000001u | SVC_DEAD << 5)) {
            c->elr = me->irq_arm;
            return;
        }
        u64 arm = translate_here(target, 0, 0, false);
        if (!c->tr_flushed && arm && *(u32 *)arm != 0 && *(u32 *)arm != (0xD4000001u | SVC_DEAD << 5)) {
            me->irq_view = c->view;
            me->irq_rgen = __atomic_load_n(&views[c->view].rs_gen, __ATOMIC_ACQUIRE);
            me->irq_rip = target;
            me->irq_cr3 = views[c->view].cr3;
            me->irq_arm = arm;
        }
        c->elr = arm;
        return;
    }
    c->elr = translate_here(target, 0, 0, false);
}

static void irq_deliver_now(u64 rip, u32 apic_vector) {
    u32 vector;
    if (apic_vector) {
        vector = apic_vector;
        u32 word = vector / 32;
        u32 bit = 1u << (vector & 31);
        c->apic_irr[word] &= ~bit;
        if (c->apic_auto_eoi[word] & bit)
            c->apic_auto_eoi[word] &= ~bit;
        else
            c->apic_isr[word] |= bit;
        apic_update_pending_flag();
    } else {
        vector = c->irq_pending - 1;
        c->irq_pending = 0;
    }
    c->stat_irq++;
    deliver(vector, 0, false, rip, false);
}

// Frames written behind the monitor's back. Same treatment as a store that traps, except that nothing has to be re-run.
static void note_apply(u32 fr) {
    u8 pi = page_info[fr];
    if (pi & PI_CODE) {
        c->req_a[0] = (u64)fr << 12;
        c->req_a[1] = KILL_NOTE;
        c->stat_note_code++;
        __atomic_store_n(&page_info[fr], pi & ~PI_CODE, __ATOMIC_RELEASE); // before the kill: see frame_unprotected
        hostcall(HC_SMC);
        reset_all_return_stacks();
    }
    if (pi & PI_PT) {
        c->stat_note_pt++;
        for (u32 i = 0; i < 512; i++)
            pt_slot_changed(((u64)fr << 12) + i * 8);
    }
}

static void notes_drain_ring_locked(void) {
    u32 head = __atomic_load_n(&c0->note_head, __ATOMIC_ACQUIRE);
    u32 tail = __atomic_load_n(&c0->note_tail, __ATOMIC_RELAXED);
    while (tail != head) {
        u32 v = __atomic_load_n(&c0->note_ring_ext[tail % NOTE_RING_EXT_LEN], __ATOMIC_ACQUIRE);
        if (!v)
            break; // reserved, not stored yet: never advance tail past an unwritten slot
        __atomic_store_n(&c0->note_ring_ext[tail % NOTE_RING_EXT_LEN], 0, __ATOMIC_RELEASE);
        tail++;
        __atomic_store_n(&c0->note_tail, tail, __ATOMIC_RELEASE);
        note_apply(v - 1u);
    }
}

// One ring for the VM, in the first context, and any vCPU may drain it. A note is only looked at on the way out of the monitor, and what reaches the monitor first is not
// a guest that has acted on the write: that takes an interrupt or a serialising instruction, which come through here.
static void notes_drain(void) {
    if (__atomic_load_n(&c0->note_head, __ATOMIC_ACQUIRE) == __atomic_load_n(&c0->note_tail, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&c0->note_overflow, __ATOMIC_ACQUIRE))
        return;
    u64 observed_at = c->profile_mmu_observations ? RSR(cntvct_el0) : 0;
    mon_lock();
    notes_drain_ring_locked();
    // Overflow: drain exact recorded frames from the 2-level overflow bitmap (looping while note_overflow
    // re-asserts) instead of rescanning all of guest RAM or jumping note_tail past in-flight ring slots.
    if (__atomic_load_n(&c0->note_overflow, __ATOMIC_ACQUIRE)) {
        u64 before_code = c->stat_note_code, before_tables = c->stat_note_pt;
        if (observed_at)
            c->note_rescans.active_start_ticks = observed_at + c->tsc_counter_offset;
        u64 *note_l0 = (u64 *)PRIV(OFF_NOTE_BITMAP);
        u64 *note_l1 = (u64 *)PRIV(OFF_NOTE_L1);
        u32 max_fr = (u32)(c->ram_size >> 12);
        u32 l1_words = ((max_fr + 4095u) >> 12);
        do {
            __atomic_store_n(&c0->note_overflow, 0, __ATOMIC_SEQ_CST);
            for (u32 w1 = 0; w1 < l1_words; w1++) {
                if (!__atomic_load_n(&note_l1[w1], __ATOMIC_SEQ_CST))
                    continue;
                u64 b1 = __atomic_exchange_n(&note_l1[w1], 0ULL, __ATOMIC_SEQ_CST);
                while (b1) {
                    u32 idx1 = (u32)__builtin_ctzll(b1);
                    b1 &= b1 - 1ULL;
                    u32 w0 = (w1 << 6) | idx1;
                    u64 b0 = __atomic_exchange_n(&note_l0[w0], 0ULL, __ATOMIC_SEQ_CST);
                    while (b0) {
                        u32 idx0 = (u32)__builtin_ctzll(b0);
                        b0 &= b0 - 1ULL;
                        u32 fr = (w0 << 6) | idx0;
                        if (fr < max_fr && (page_info[fr] & (PI_CODE | PI_PT)))
                            note_apply(fr);
                    }
                }
            }
            notes_drain_ring_locked();
        } while (__atomic_load_n(&c0->note_overflow, __ATOMIC_ACQUIRE));
        mon_unlock();
        if (observed_at)
            engine_note_rescan_record(&c->note_rescans,
                observed_at + c->tsc_counter_offset, RSR(cntvct_el0) - observed_at,
                c->stat_note_code - before_code, c->stat_note_pt - before_tables);
        return;
    }
    mon_unlock();
}

static void fp_trap_sync(void);
static void mxcsr_apply(u32 v);

// The host may have run instructions: anything the monitor derives from x86 state is stale.
static u64 next_boundary_pc(u64 pc) {
    if (in_x87_stub(pc))
        return c->x[R_LR];
    if (in_rep_stub(pc))
        return 0;
    BlockEntry *b = find_block(pc);
    if (!b || !b->map_count)
        return 0;
    PcMap *m = (PcMap *)PRIV(OFF_PCMAP) + b->map_off;
    u32 word = (u32)((pc - (PRIV_VA + OFF_CC)) >> 2) - b->arm_off;
    u32 next_idx;
    if (word < m[0].arm_word) {
        // Block entry SMP nop (word == 0, m[0].arm_word == 1): stop at the first x86 instruction, not the second.
        next_idx = 0;
    } else {
        u32 best = 0;
        for (u32 i = 0; i < b->map_count; i++) {
            if (m[i].arm_word <= word)
                best = i;
            else
                break;
        }
        if (m[best].arm_word == word || best + 1 >= b->map_count)
            return 0;
        next_idx = best + 1;
    }
    u64 target = (PRIV_VA + OFF_CC) + ((u64)b->arm_off + m[next_idx].arm_word) * 4;
    if (target <= pc || target - pc > 256)
        return 0;
    for (u64 a = pc; a < target; a += 4) {
        u32 w = *(u32 *)a;
        if ((w & 0xFFE0001Fu) == 0xD4000001u || (w & 0xFE000000u) == 0xD6000000u || (w & 0xFC000000u) == 0x94000000u)
            return 0;
        u64 dst = 0;
        if ((w & 0xFC000000u) == 0x14000000u)
            dst = (u64)((i64)a + ((i64)((int32_t)(w << 6) >> 6)) * 4);
        else if ((w & 0xFF000010u) == 0x54000000u || (w & 0x7E000000u) == 0x34000000u)
            dst = (u64)((i64)a + ((i64)((int32_t)(w << 8) >> 13)) * 4);
        else if ((w & 0x7E000000u) == 0x36000000u)
            dst = (u64)((i64)a + ((i64)((int32_t)(w << 13) >> 18)) * 4);
        else
            continue;
        if (dst <= a || dst > target)
            return 0;
    }
    return target;
}

static void host_resync(void) {
    u64 resume_rip = c->req_r[0];
    me->wow64_xmm_saved = false;
    me->deopt_synced = false;
    c->mon_fp_mode = 0;
    c->x87_fast &= ~0xFFu;
    c->seg_fast_mask = 0;
    me->xsave_gpa_page = 0;
    memset(me->cpuid_cache, 0, sizeof(me->cpuid_cache));
    mxcsr_apply(c->resume_mxcsr);
    fp_trap_sync();
    x87_fast_sync();
    if (c->compat) // TCG leaves the top halves as it found them
        for (int i = 0; i < 8; i++)
            c->x[i] = (u32)c->x[i];
    view_switch(cr3_key(c->cr3), view_mode());
    if (c->irq_shadow_rip != resume_rip)
        c->irq_shadow_rip = ~0ULL;
    me->shadow_stepping = false;
    deliver_depth = 0;
    if (c->tr_flushed) { // the code cache was reset while this vCPU was out: its return stacks hold old addresses
        c->tr_flushed = 0;
        code_cache_reset = true;
        reset_all_return_stacks();
    }
    hv_drain_host_sync();
    hv_stimer_adopt_from_host();
    hv_stimer_check();
    c->elr = translate_here(resume_rip, 0, 0, false);
}

static void sync_host_irq(bool can_acknowledge) {
    c->req_a[0] = can_acknowledge;
    hostcall(HC_IRQ);
    if (c->req_r[0] != ~0ULL)
        c->irq_pending = (u32)c->req_r[0] + 1;
}

static void exit_check(bool after_sync_progress, bool refresh_host_irq);

// Reached through mon_restart with the monitor's stack reset: a stop abandons whatever called it.
static void mon_after_stop_body(void) {
    if (mon_resync) {
        mon_resync = false;
        host_resync();
    }
    deliver_depth = 0;
    exit_check(false, false);
}
void mon_after_stop(void) {
    mon_after_stop_body();
    mon_x87_prepare_enter();
}

// Called on every way out of the monitor. If an interrupt is due and the pc is at an x86 boundary, take it. Otherwise step ARM
// instructions until it is: one trap per ARM word, only while an interrupt waits. Costs nothing when none does.
static void exit_check(bool after_sync_progress, bool refresh_host_irq) {
    stack_check();
again:
    if (__atomic_load_n(&rs_epoch_shared, __ATOMIC_RELAXED) != me->rs_epoch) { // shortcut: one load, and at one vCPU it never differs
        me->rs_epoch = __atomic_load_n(&rs_epoch_shared, __ATOMIC_RELAXED);
        reset_my_return_stacks();
    } else {
        u32 vgen = __atomic_load_n(&views[c->view].rs_gen, __ATOMIC_ACQUIRE);
        if (vgen != me->rs_gen_seen[c->view]) {
            c->x[R_RS] = c->rs_top;
            me->rs_saved[c->view] = c->rs_top;
            me->rs_gen_seen[c->view] = vgen;
        }
    }
    step_off();
    if (__atomic_load_n(&c->direct_flush, __ATOMIC_ACQUIRE)) {
        mon_lock();
        if (pt_step_slot)
            shadow_write_finish();
        u32 flush_flags = __atomic_exchange_n(&c->direct_flush, 0u, __ATOMIC_ACQ_REL);
        u64 req_gen = __atomic_load_n(&c0->hostmem_flush_req_gen, __ATOMIC_ACQUIRE);
        zap_why = KILL_DEVICE_MOVED;
        if (flush_flags & DIRECT_FLUSH_ALL)
            shadow_drop_all();
        else if (flush_flags & DIRECT_FLUSH_HOSTMEM)
            shadow_drop_hostmem();
        if (req_gen) {
            u64 done_gen = __atomic_load_n(&c0->hostmem_flush_done_gen, __ATOMIC_RELAXED);
            if (req_gen > done_gen)
                __atomic_store_n(&c0->hostmem_flush_done_gen, req_gen, __ATOMIC_RELEASE);
        }
        mon_unlock();
    }
    if (pt_step_slot) {
        if (refresh_host_irq && !(c->hybrid && __atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE)))
            sync_host_irq(false);
        step_on();
        return;
    }
    if (c->hybrid &&
        (__atomic_load_n(&c0->note_head, __ATOMIC_RELAXED) != __atomic_load_n(&c0->note_tail, __ATOMIC_RELAXED) ||
         __atomic_load_n(&c0->note_overflow, __ATOMIC_RELAXED)))
        notes_drain();
    bool stop_now = __atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE) != 0;
    u32 apic_vector = 0;
    bool if_open = c->rflags_sys & RF_IF;
    if (if_open && c->apic_enabled) {
        if (c->apic_deadline_cnt)
            apic_timer_check();
        if (c->hv_stimer_deadline_cnt)
            hv_stimer_check();
        if (__atomic_load_n(&c->apic_irr_pending, __ATOMIC_ACQUIRE) || apic_host_any_relaxed()) {
            apic_merge_host();
            apic_vector = apic_ready_vector();
        }
    }
    bool waiting = if_open && (apic_vector || c->irq_pending || (c->hybrid && c->irq_line));
    if (!stop_now && !waiting && !me->shadow_stepping && !(if_open && refresh_host_irq)) {
        if (refresh_host_irq)
            sync_host_irq(false);
        return; // none waiting, or masked: sti, popf and iret come back through here
    }
    bool exact, found;
    u64 rip = rip_of_pc(c->elr, &exact, &found);
    if (me->shadow_stepping) {
        if (me->shadow_step_rip != c->irq_shadow_rip) {
            me->shadow_stepping = false; // the protected instruction established a new shadow
        } else if (after_sync_progress && found && exact) {
            c->irq_shadow_rip = ~0ULL;
            me->shadow_stepping = false;
        }
    }
    // Do not dequeue an interrupt before a complete x86 boundary. In the
    // shadowed fallback case the pending vector must stay visible to TCG.
    bool can_acknowledge = !stop_now && if_open && found && exact && rip != c->irq_shadow_rip;
    if (!stop_now && (refresh_host_irq || (c->hybrid && can_acknowledge && !c->irq_pending && c->irq_line))) {
        sync_host_irq(can_acknowledge);
        refresh_host_irq = false;
        stop_now = __atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE) != 0;
    } else if (refresh_host_irq && !c->hybrid) {
        sync_host_irq(false);
        refresh_host_irq = false;
    }
    waiting = if_open && (apic_vector || c->irq_pending || (c->hybrid && c->irq_line));
    if (!stop_now && !waiting)
        return;
    if (found && exact) {
        if (stop_now && rip != c->irq_shadow_rip) { // the host wants the vCPU at an x86 boundary, with all state in place. Not inside sti's shadow, which resuming would lose: the next boundary will do
            c->stop_requested = 0;
            x87_flush_d();
            rflags_sync_deferred();
            c->hlt_boundary_next_rip = 0;
            if (c->hybrid)
                hv_stimer_stage_handoff();
            c->req_a[0] = rip;
            c->req_r[0] = rip;
            hostcall(HC_BOUNDARY);
            if (c->hybrid)
                host_resync();
            else if (c->req_r[0] != rip || c->tr_flushed) { // the host moved the x86 pc, or reset the code cache this pc is in
                event_delivered = false;
                c->elr = translate_here(c->req_r[0], 0, 0, false);
            }
            after_sync_progress = false;
            goto again;
        }
        if (rip != c->irq_shadow_rip) {
            if (!waiting || (!apic_vector && !c->irq_pending))
                return;
            irq_deliver_now(rip, apic_vector);
            after_sync_progress = false;
            goto again;
        }
        me->shadow_stepping = true; // the instruction after sti runs first
        me->shadow_step_rip = rip;
    }
    c->stat_steps++;
    if (me->hw_bp_ok && !pt_step_slot && !me->shadow_stepping) {
        u64 bp = next_boundary_pc(c->elr);
        if (bp) {
            WSR(dbgbvr0_el1, bp);
            WSR(dbgbcr0_el1, (0xFu << 5) | (2u << 1) | 1u);
            WSR(mdscr_el1, (1u << 15));
            me->hw_bp_active = true;
            c->spsr = (c->spsr & ~(SPSR_SS | (1ULL << 9))) | SPSR_I;
            return;
        }
    }
    step_on();
}

// ---- SVC dispatch ----
static inline u64 *lit(u64 elr) { return (u64 *)elr; }

static inline u64 next_rip_lit(void) { return *lit(c->elr + 4); } // the fall-through stub's literal after the svc

static void x86_ud(void) {
    u64 rip = rip_here(c->elr - 4);
    deliver(6, 0, false, rip, false);
}
static void x86_gp0(void) { raise_gp(0, rip_here(c->elr - 4)); }


static void do_syscall(void) {
    u64 next = next_rip_lit();
    if (!c->model_kernel) {
        // User-mode shim: the host plays the kernel. rcx and r11 are clobbered as the instruction defines.
        c->x[1] = next;
        c->x[11] = rflags_get();
        c->req_a[0] = next;
        hostcall(HC_SYSCALL);
        return;
    }
    if (!(c->efer & 1) || is_legacy32()) {
        x86_ud();
        return;
    }
    c->stat_syscall++;
    note_event('S', next, c->x[0], 0);
    note_process_syscall(next);
    c->x[1] = next;
    u64 fl = rflags_get();
    c->x[11] = fl;
    rflags_set((fl & ~c->sfmask) & ~RF_RF);
    u16 cs = (u16)((c->star >> 32) & 0xfffc);
    c->seg_sel[1] = cs;
    c->seg_sel[2] = (u16)(cs + 8);
    set_mode_ring_fast(0, false);
    u64 lstar = c->lstar;
    u64 arm = 0;
    u32 rgen = __atomic_load_n(&views[c->view].rs_gen, __ATOMIC_ACQUIRE);
    if (!c->tr_flushed && me->lstar_arm && me->lstar_view == c->view && me->lstar_rgen == rgen &&
        me->lstar_rip == lstar && me->lstar_cr3 == views[c->view].cr3 &&
        *(u32 *)me->lstar_arm != 0 && *(u32 *)me->lstar_arm != (0xD4000001u | SVC_DEAD << 5)) {
        arm = me->lstar_arm;
    } else {
        bool prev_ev = event_delivered;
        event_delivered = false;
        arm = translate_here(lstar, 0, 0, false);
        if (!event_delivered && !c->tr_flushed && arm) {
            me->lstar_view = c->view;
            me->lstar_rgen = __atomic_load_n(&views[c->view].rs_gen, __ATOMIC_ACQUIRE);
            me->lstar_cr3 = views[c->view].cr3;
            me->lstar_rip = lstar;
            me->lstar_arm = arm;
        }
        event_delivered |= prev_ev;
    }
    c->elr = arm;
}

// The 32-bit fast path XNU's libsystem and 32-bit OS kernels take. The hidden parts of CS and SS come from the instruction, not a table: hvdbt.c forces CS's size bits to match.
static void do_sysenter(void) {
    u16 cs = (u16)(c->sysenter_cs & 0xfffc);
    if (!cs) {
        raise_gp(0, rip_here(c->elr - 4));
        return;
    }
    bool leg32 = is_legacy32();
    note_event('S', 0, c->x[0], 1);
    c->rflags_sys &= ~(RF_IF | RF_RF | RF_VM);
    c->seg_sel[1] = cs;
    c->seg_sel[2] = (u16)(cs + 8);
    c->x[4] = leg32 ? (u32)c->sysenter_esp : c->sysenter_esp;
    set_mode_ring_fast(0, leg32);
    u64 eip = leg32 ? (u32)c->sysenter_eip : c->sysenter_eip;
    u64 arm = 0;
    u32 rgen = __atomic_load_n(&views[c->view].rs_gen, __ATOMIC_ACQUIRE);
    if (!c->tr_flushed && me->sysenter_arm && me->sysenter_view == c->view && me->sysenter_rgen == rgen &&
        me->sysenter_rip == eip && me->sysenter_cr3 == views[c->view].cr3 &&
        *(u32 *)me->sysenter_arm != 0 && *(u32 *)me->sysenter_arm != (0xD4000001u | SVC_DEAD << 5)) {
        arm = me->sysenter_arm;
    } else {
        bool prev_ev = event_delivered;
        event_delivered = false;
        arm = translate_here(eip, 0, 0, false);
        if (!event_delivered && !c->tr_flushed && arm) {
            me->sysenter_view = c->view;
            me->sysenter_rgen = __atomic_load_n(&views[c->view].rs_gen, __ATOMIC_ACQUIRE);
            me->sysenter_cr3 = views[c->view].cr3;
            me->sysenter_rip = eip;
            me->sysenter_arm = arm;
        }
        event_delivered |= prev_ev;
    }
    c->elr = arm;
}

static u64 translate_cached(u64 rip) {
    u32 vi = c->view;
    u64 cr3 = views[vi].cr3;
    u32 rgen = __atomic_load_n(&views[vi].rs_gen, __ATOMIC_ACQUIRE);
    u64 pt_seq = __atomic_load_n(&pt_write_seq, __ATOMIC_ACQUIRE);
    u32 repoch = __atomic_load_n(&rs_epoch_shared, __ATOMIC_ACQUIRE);
    JumpCacheEntry *e = &me->jcache[(u32)((rip ^ (rip >> 4)) & 15u)];
    if (!c->tr_flushed && e->arm && e->view == vi && e->rgen == rgen &&
        e->pt_seq == pt_seq && e->rs_epoch == repoch &&
        e->rip == rip && e->cr3 == cr3 && *(u32 *)e->arm != 0 &&
        *(u32 *)e->arm != (0xD4000001u | SVC_DEAD << 5))
        return e->arm;
    bool prev_ev = event_delivered;
    bool prev_reset = code_cache_reset;
    event_delivered = false;
    code_cache_reset = false;
    u64 arm = translate_here(rip, 0, 0, false);
    if (!event_delivered && !code_cache_reset && !c->tr_flushed && !me->last_tr_single &&
        c->view == vi && views[vi].cr3 == cr3 && arm &&
        *(u32 *)arm != 0 && *(u32 *)arm != (0xD4000001u | SVC_DEAD << 5)) {
        e->view = vi;
        e->rgen = __atomic_load_n(&views[vi].rs_gen, __ATOMIC_ACQUIRE);
        e->pt_seq = __atomic_load_n(&pt_write_seq, __ATOMIC_ACQUIRE);
        e->rs_epoch = __atomic_load_n(&rs_epoch_shared, __ATOMIC_ACQUIRE);
        e->rip = rip;
        e->cr3 = cr3;
        e->arm = arm;
    }
    event_delivered |= prev_ev;
    code_cache_reset |= prev_reset;
    return arm;
}

// From a 64-bit or legacy 32-bit kernel to 32-bit (or 64-bit) user code. The selectors follow from IA32_SYSENTER_CS, and no table is read.
static void do_sysexit(void) {
    bool leg32 = is_legacy32();
    bool op64 = !leg32 && c->x[R_S0];
    u16 cs = (u16)c->sysenter_cs;
    if (c->cpl != 0 || !(cs & 0xfffc)) {
        raise_gp(0, rip_here(c->elr - 4));
        return;
    }
    if (!op64 && (c->seg_bad & (1u << SEG_ES | 1u << SEG_DS | 1u << SEG_FS | 1u << SEG_GS)))
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 8, cs, 0);
    u64 rip = op64 ? c->x[2] : (u32)c->x[2], rsp = op64 ? c->x[1] : (u32)c->x[1];
    if (!canonical(rip)) {
        raise_gp(0, rip_here(c->elr - 4));
        return;
    }
    note_event('R', rip, c->x[0], 1);
    note_wait_returned(rip, rflags_get());
    c->seg_sel[1] = (u16)(((cs + (op64 ? 32 : 16)) & 0xfffc) | 3);
    c->seg_sel[2] = (u16)(((cs + (op64 ? 40 : 24)) & 0xfffc) | 3);
    c->x[4] = rsp;
    set_mode_ring_fast(3, !op64);
    c->elr = translate_cached(rip);
}

static void do_sysret(void) {
    u64 rip = c->x[1];
    u64 op64 = c->x[R_S0];
    if (!(c->efer & 1) || is_legacy32()) {
        x86_ud();
        return;
    }
    if (!op64 && (c->seg_bad & (1u << SEG_ES | 1u << SEG_DS | 1u << SEG_FS | 1u << SEG_GS)))
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 8, 0, 0);
    if (!op64)
        rip = (u32)rip;
    if (!canonical(rip)) {
        x86_gp0();
        return;
    }
    note_event('R', rip, c->x[0], 0);
    note_wait_returned(rip, c->x[11]);
    u64 fl = (c->x[11] & 0x3C7FD7ULL) | RFLAGS_FIXED;
    rflags_set(fl);
    u16 base = (u16)((c->star >> 48) & 0xffff);
    c->seg_sel[1] = (u16)((op64 ? base + 16 : base) | 3);
    c->seg_sel[2] = (u16)((base + 8) | 3);
    set_mode_ring_fast(3, !op64);
    c->elr = translate_cached(rip);
}

static void raise_range_fault(u64 va, u32 n, u32 access, u64 here);

static void do_iret(void) {
    u64 here = rip_here(c->elr - 4);
    if (is_legacy32() && c->x[R_S0] == 4) {
        u64 cur = rflags_get();
        // Nested-task hardware task switch or non-0/3 rings stay on TCG.
        if ((cur & RF_NT) || (c->cpl != 0 && c->cpl != 3))
            stop(STOP_UNSUPPORTED, here, 7, 4, cur);
        c->stat_iret++;
        u32 access = c->cpl == 3 ? 4u : 0u;
        u32 esp = (u32)c->x[4];
        u32 f[3];
        if (!guest_read(esp, f, 12, access)) {
            raise_range_fault(esp, 12, access, here);
            return;
        }
        u32 eip = f[0], cs = f[1] & 0xffffu, efl = f[2];
        note_event('I', here, eip, cs);
        if (efl & RF_VM)
            stop(STOP_UNSUPPORTED, here, 7, cs, efl);
        if (!(cs & ~3u)) {
            raise_gp(0, here);
            return;
        }
        u32 new_cpl = cs & 3u;
        if (new_cpl < c->cpl) {
            raise_gp(cs & ~3u, here);
            return;
        }
        u64 cd;
        if (!desc_read(cs, &cd) || !(cd & DESC_S) || !(cd & DESC_CODE)) {
            raise_gp(cs & ~3u, here);
            return;
        }
        u32 dpl_cs = desc_dpl(cd);
        bool conforming = (cd & DESC_CONFORMING) != 0;
        if (conforming ? (dpl_cs > new_cpl) : (dpl_cs != new_cpl)) {
            raise_gp(cs & ~3u, here);
            return;
        }
        if (!(cd & DESC_P)) {
            deliver(11, cs & ~3u, true, here, false);
            return;
        }
        if ((new_cpl != 0 && new_cpl != 3) || (cd & DESC_L) || !(cd & DESC_D) || !desc_flat(cd))
            stop(STOP_UNSUPPORTED, here, 7, cs, cd);
        u32 new_esp = esp + 12u;
        u32 new_ss = c->seg_sel[SEG_SS];
        bool outer_return = new_cpl > c->cpl;
        u16 cleared_mask = 0;
        static const u8 dsregs[4] = {SEG_ES, SEG_DS, SEG_FS, SEG_GS};
        if (outer_return) {
            u32 outer[2];
            if (!guest_read(esp + 12u, outer, 8, access)) {
                raise_range_fault(esp + 12u, 8, access, here);
                return;
            }
            new_esp = outer[0];
            new_ss = outer[1] & 0xffffu;
            // Compute post-nulling seg_bad before mutating any state so a nulled DS/ES bails cleanly to TCG,
            // while a nulled Ring-0 FS/GS (e.g. 0x30 -> 0) stays in EL1 cleanly.
            u32 post_seg_bad = c->seg_bad;
            for (int i = 0; i < 4; i++) {
                u32 sr = dsregs[i];
                u16 s = c->seg_sel[sr];
                if (!(s & ~3u))
                    continue;
                u64 d = 0;
                bool ok = desc_read(s, &d);
                bool conf_code = ok && (d & DESC_S) && (d & DESC_CODE) && (d & DESC_CONFORMING);
                if (!ok || !(d & DESC_S) || (!conf_code && desc_dpl(d) < new_cpl)) {
                    cleared_mask |= (u16)(1u << i);
                    u32 m = (1u << sr) | (1u << (sr + 8));
                    post_seg_bad = (post_seg_bad & ~m) | engine_compat_segment_bad(sr, 0, 0, 0, 0);
                }
            }
            if (!compat_entry_ok_with(cd, new_ss, new_cpl, post_seg_bad, here))
                return;
        }
        u32 iopl = (u32)(cur >> 12) & 3u;
        u64 mask = RF_ARITH | RF_DF | RF_TF | RF_NT | RF_RF | RF_AC | (1ULL << 21);
        if (c->cpl == 0)
            mask |= RF_IOPL | RF_IF | RF_VM;
        else if (c->cpl <= iopl)
            mask |= RF_IF;
        u64 fl = (cur & ~mask) | ((u64)efl & mask) | RFLAGS_FIXED;
        if (fl & (RF_TF | RF_VM))
            stop(STOP_UNSUPPORTED, here, 9, fl, 0);
        if (new_cpl == 3)
            note_wait_returned(eip, efl);
        rflags_set(fl);
        c->x[4] = (u64)new_esp;
        c->seg_sel[1] = (u16)cs;
        if (outer_return) {
            c->seg_sel[SEG_SS] = (u16)new_ss;
            for (int i = 0; i < 4; i++) {
                if (cleared_mask & (1u << i)) {
                    u32 sr = dsregs[i];
                    c->seg_sel[sr] = 0;
                    c->seg_fast_mask &= ~(1u << sr);
                    seg_note(sr, 0, 0);
                    if (sr == SEG_FS)
                        c->x[R_FS] = 0;
                    else if (sr == SEG_GS)
                        c->x[R_GS] = 0;
                }
            }
        }
        set_mode(new_cpl, true);
        c->elr = translate_here(eip, 0, 0, false);
        return;
    }
    if (c->compat && c->x[R_S0] == 4) { // 32-bit code's own: no change of ring or mode here, or TCG has it
        u64 here = rip_here(c->elr - 4);
        // XNU normally returns through its 64-bit interrupt trampoline.
        // Leave supervisor IRETD's privilege-changing forms to TCG rather
        // than interpreting their stack as the ring3-only frame below.
        if(c->cpl!=3)stop(STOP_UNSUPPORTED,here,7,4,0);
        u32 f[3];
        if (!guest_read(c->x[4], f, 12, 4)) {
            Walk w = x86_walk(c->cr3, c->x[4], 4, false);
            if (w.ok) // the second page of the frame
                w = x86_walk(c->cr3, (c->x[4] | 0xfff) + 1, 4, false), raise_pf((c->x[4] | 0xfff) + 1, w.fault_err, here);
            else
                raise_pf(c->x[4], w.fault_err, here);
            return;
        }
        u32 cs = f[1] & 0xffff;
        u64 cd;
        if (!(cs & ~3u) || !desc_read(cs, &cd) || !(cd & DESC_S) || !(cd & DESC_CODE) || (cs & 3) != 3 || desc_dpl(cd) != 3 || !(cd & DESC_P)) {
            raise_gp(cs & ~3u, here);
            return;
        }
        if ((cd & DESC_L) || !(cd & DESC_D) || !desc_flat(cd) || (f[2] & RF_VM))
            stop(STOP_UNSUPPORTED, here, 7, cs, cd);
        u64 cur = rflags_get(), mask = RF_ARITH | RF_DF | RF_TF | RF_NT | RF_RF | RF_AC | (1ULL << 21);
        if (((cur >> 12) & 3) == 3)
            mask |= RF_IF;
        u64 fl = (cur & ~mask) | (f[2] & mask) | RFLAGS_FIXED;
        if (fl & RF_TF)
            stop(STOP_UNSUPPORTED, here, 9, fl, 0);
        rflags_set(fl);
        c->x[4] = (u32)(c->x[4] + 12);
        c->seg_sel[1] = (u16)cs;
        c->elr = translate_cached(f[0]);
        return;
    }
    if (c->x[R_S0] != 8)
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 7, c->x[R_S0], 0); // 16 or 32-bit iret
    c->stat_iret++;
    u64 f[5];
    if (!guest_read(c->x[4], f, 40, c->cpl == 3 ? 4 : 0)) {
        Walk w = x86_walk(c->cr3, c->x[4], c->cpl == 3 ? 4 : 0, false);
        raise_pf(c->x[4], w.fault_err, rip_here(c->elr - 4));
        return;
    }
    u64 rip = f[0], rfl = f[2], rsp = f[3];
    note_event('I', 0, rip, (u32)f[1] & 0xffff);
    u32 cs = (u32)f[1] & 0xffff, ss = (u32)f[4] & 0xffff;
    u32 new_cpl = cs & 3;
    if (new_cpl == 3)
        note_wait_returned(rip, rfl);
    if (new_cpl < c->cpl) {
        raise_gp(cs & ~3u, rip_here(c->elr - 4));
        return;
    }
    u64 cd;
    if (!desc_read(cs, &cd) || !(cd & (1ULL << 47)) || !(cd & (1ULL << 44)) || !(cd & (1ULL << 43))) {
        raise_gp(cs & ~3u, rip_here(c->elr - 4));
        return;
    }
    bool to_compat = !(cd & DESC_L);
    if (to_compat) {
        if (!compat_entry_ok(cd, ss, new_cpl, rip_here(c->elr - 4)))
            return;
        rip = (u32)rip;
    }
    if (!canonical(rip)) {
        raise_gp(0, rip_here(c->elr - 4));
        return;
    }
    u64 mask = RF_ARITH | RF_DF | RF_TF | RF_NT | RF_RF | RF_AC | (1ULL << 21);
    u64 cur = rflags_get();
    u32 iopl = (u32)(cur >> 12) & 3;
    if (c->cpl == 0)
        mask |= RF_IOPL | RF_IF;
    else if (c->cpl <= iopl)
        mask |= RF_IF;
    u64 fl = (cur & ~mask) | (rfl & mask) | RFLAGS_FIXED;
    if (fl & RF_TF)
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 9, fl, 0); // single-step trap flag
    rflags_set(fl);
    c->x[4] = rsp;
    c->seg_sel[1] = (u16)cs;
    c->seg_sel[2] = (u16)ss;
    set_mode_ring_fast(new_cpl, to_compat);
    c->elr = translate_cached(rip);
}

// The page of [va, va + n) that refused the access, as the fault it is.
static void raise_range_fault(u64 va, u32 n, u32 access, u64 here) {
    if (is_legacy32())
        va = (u32)va;
    Walk w = x86_walk(c->cr3, va, access, false);
    if (w.ok) {
        va = (va | 0xfff) + 1;
        if (is_legacy32())
            va = (u32)va;
        w = x86_walk(c->cr3, va, access, false);
    }
    if (w.ok)
        stop(STOP_UNSUPPORTED, here, 19, va, n);
    if (w.fault_err == ~0u)
        raise_gp(0, here);
    else
        raise_pf(va, w.fault_err, here);
}

// Ring-0 far jumps from 64-bit IDT handlers into 32-bit compatibility mode often
// arrive with a null SS (cleared by 64-bit interrupt delivery) or a temporary
// non-flat data selector (e.g. an interrupt during copyin/copyout) and immediately
// restore flat kernel selectors via mov r, imm + mov sreg, r. Stepping that
// pure-register selector-restore prefix directly inside EL1 avoids a TCG fallback
// and full soft-TLB flush on every single interrupt/syscall/fault in 32-bit XNU.
static bool try_compat_far_landing(u64 cd, u32 cs_sel, u64 off) {
    if (!(cd & DESC_D) || !desc_flat(cd))
        return false;
    u32 target = (u32)off;
    bool ss_ok = false;
    if (c->seg_sel[SEG_SS] & ~3u) {
        u64 sd;
        u32 cur_ss = c->seg_sel[SEG_SS];
        if (!desc_read(cur_ss, &sd) || (cur_ss & 3) != 0 || desc_dpl(sd) != 0 ||
            !(sd & DESC_S) || (sd & DESC_CODE) || !(sd & DESC_RW) || !(sd & DESC_P) ||
            !desc_flat(sd) || !(sd & DESC_D) || (sd & DESC_CONFORMING))
            return false;
        ss_ok = true;
    }
    Walk w = x86_walk(c->cr3, target, 16, false);
    if (!w.ok)
        return false;
    u32 avail = 4096 - (target & 0xfff);
    u32 nbytes = avail < 32 ? avail : 32;
    u8 code[32];
    if (!guest_read(target, code, nbytes, 0))
        return false;

    u32 gpr[8], commit_gpr[8];
    for (int i = 0; i < 8; i++)
        gpr[i] = (u32)c->x[i];
    u16 seg_sel[6], commit_sel[6];
    for (int i = 0; i < 6; i++)
        seg_sel[i] = c->seg_sel[i];
    seg_sel[1] = (u16)(cs_sel & ~3u);
    u32 seg_bad = c->seg_bad, commit_seg_bad = c->seg_bad;
    u64 fs_base = c->x[R_FS], gs_base = c->x[R_GS];
    u64 commit_fs = fs_base, commit_gs = gs_base;
    bool ss_shadow = false, commit_ss_shadow = false;
    bool has_commit = false;
    u32 pos = 0, commit_pos = 0;

    for (int step = 0; step < 12 && pos < nbytes; step++) {
        u8 b0 = code[pos];
        if (b0 >= 0xB8 && b0 <= 0xBF) { // mov r32, imm32
            if (pos + 5 > nbytes)
                break;
            u32 imm;
            memcpy(&imm, code + pos + 1, 4);
            gpr[b0 - 0xB8] = imm;
            pos += 5;
            ss_shadow = false;
        } else if (b0 == 0x66 && pos + 4 <= nbytes && code[pos + 1] >= 0xB8 && code[pos + 1] <= 0xBF) { // mov r16, imm16
            u16 imm;
            memcpy(&imm, code + pos + 2, 2);
            u32 r = code[pos + 1] - 0xB8;
            gpr[r] = (gpr[r] & 0xFFFF0000u) | imm;
            pos += 4;
            ss_shadow = false;
        } else if (b0 == 0x8E && pos + 2 <= nbytes && (code[pos + 1] >> 6) == 3) { // mov sreg, r16/r32
            u8 modrm = code[pos + 1];
            u32 sr = (modrm >> 3) & 7, rm = modrm & 7;
            if (sr == 1 || sr >= 6)
                break;
            u16 sel = (u16)gpr[rm];
            bool null = !(sel & ~3u);
            u64 d = 0;
            if (sr == SEG_SS) {
                if (null || (sel & 3) != 0 || !desc_read(sel, &d) || desc_dpl(d) != 0 ||
                    !(d & DESC_S) || (d & DESC_CODE) || !(d & DESC_RW) || !(d & DESC_P) ||
                    !desc_flat(d) || !(d & DESC_D) || (d & DESC_CONFORMING))
                    break;
                seg_sel[SEG_SS] = sel;
                ss_ok = true;
                ss_shadow = true;
            } else {
                if (!null) {
                    if (!desc_read(sel, &d))
                        break;
                    bool is_code = d & DESC_CODE, conforming = is_code && (d & DESC_CONFORMING);
                    if (!(d & DESC_S) || (is_code && !(d & DESC_RW)) || (!conforming && desc_dpl(d) < (sel & 3)) || !(d & DESC_P))
                        break;
                }
                u32 mask = (1u << sr) | (1u << (sr + 8));
                u32 new_bad = (seg_bad & ~mask) |
                    engine_compat_segment_bad(sr, sel, (u32)(d >> 32), desc_base(d), desc_limit(d));
                if (has_commit && (engine_compat_segments_bad(new_bad, 0) & (1u << sr)))
                    break;
                seg_bad = new_bad;
                seg_sel[sr] = sel;
                if (sr == SEG_FS)
                    fs_base = null ? 0 : desc_base(d);
                else if (sr == SEG_GS)
                    gs_base = null ? 0 : desc_base(d);
                ss_shadow = false;
            }
            pos += 2;
            if (ss_ok && !engine_compat_segments_bad(seg_bad, 0) && pos < avail) {
                has_commit = true;
                commit_pos = pos;
                for (int i = 0; i < 8; i++)
                    commit_gpr[i] = gpr[i];
                for (int i = 0; i < 6; i++)
                    commit_sel[i] = seg_sel[i];
                commit_seg_bad = seg_bad;
                commit_fs = fs_base;
                commit_gs = gs_base;
                commit_ss_shadow = ss_shadow;
            }
        } else {
            break;
        }
    }
    if (!has_commit)
        return false;

    for (int i = 0; i < 8; i++)
        c->x[i] = commit_gpr[i];
    for (int i = 0; i < 6; i++)
        c->seg_sel[i] = commit_sel[i];
    c->seg_bad = commit_seg_bad;
    c->x[R_FS] = commit_fs;
    c->x[R_GS] = commit_gs;
    u64 next_rip = (u32)(target + commit_pos);
    if (commit_ss_shadow)
        c->irq_shadow_rip = next_rip;
    set_mode(0, true);
    c->elr = translate_here(next_rip, 0, 0, false);
    return true;
}

// Same-privilege ring 3 transfers and flat ring 0 jumps into/out of compatibility
// mode. Ring 0 calls/returns, gates, other rings and 16-bit forms remain on TCG.
static void do_far(void) {
    u64 off = c->x[R_S0], arg = c->x[R_S2], sp = c->x[4];
    u32 kind = arg & 3, opsz = (arg >> 8) & 15, imm = (u32)(arg >> 16) & 0xffff, sel = (u32)c->x[R_S1] & 0xffff, access = c->cpl == 3 ? 4 : 0;
    u64 cd;
    u8 mem[16];
    u32 privilege = c->cpl;
    if (opsz == 2 || (privilege != 3 && !(privilege == 0 && kind == 2)))
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 18, sel, opsz);
    if (kind == 0) { // retf: selector and offset from the stack, which moves last
        if (!guest_read(sp, mem, opsz * 2, access)) {
            raise_range_fault(sp, opsz * 2, access, rip_here(c->elr - 4));
            return;
        }
        off = 0;
        memcpy(&off, mem, opsz);
        sel = *(u16 *)(mem + opsz);
    }
    if (!(sel & ~3u)) {
        raise_gp(0, rip_here(c->elr - 4));
        return;
    }
    if (!desc_read(sel, &cd)) {
        raise_gp(sel & ~3u, rip_here(c->elr - 4));
        return;
    }
    if (!(cd & DESC_S))
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 18, sel, cd); // a call gate
    u32 rpl = sel & 3, dpl = desc_dpl(cd);
    bool conforming = cd & DESC_CONFORMING;
    if (privilege == 0 && conforming)
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 18, sel, cd);
    bool allowed = privilege == 0 ? rpl == 0 && dpl == 0 :
        kind == 0 ? rpl == 3 && (conforming ? dpl <= 3 : dpl == 3) : (conforming ? dpl <= 3 : dpl == 3);
    if (!(cd & DESC_CODE) || !allowed) {
        raise_gp(sel & ~3u, rip_here(c->elr - 4));
        return;
    }
    if (!(cd & DESC_P)) {
        deliver(11, sel & ~3u, true, rip_here(c->elr - 4), false);
        return;
    }
    bool to_compat = is_legacy32() ? true : !(cd & DESC_L);
    if (is_legacy32() && (cd & DESC_L))
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 18, sel, cd);
    if (to_compat && !(cd & DESC_D))
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 18, sel, cd);
    if (to_compat) {
        // A long-mode kernel may jump with a null SS or temporary non-flat data
        // selector and immediately restore flat kernel selectors at the landing
        // pad. Handle that pure-register restore prefix inside EL1 when valid;
        // otherwise fall back to TCG rather than manufacturing #GP in compat_entry_ok.
        if (privilege == 0 && kind == 2 &&
            (!(c->seg_sel[SEG_SS] & ~3u) || engine_compat_segments_bad(c->seg_bad, 0))) {
            if (try_compat_far_landing(cd, sel, off))
                return;
        }
        if (privilege == 0 && !(c->seg_sel[SEG_SS] & ~3u))
            stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 18, sel, cd);
        if (!compat_entry_ok(cd, c->seg_sel[SEG_SS], privilege, rip_here(c->elr - 4)))
            return;
        off = (u32)off;
    } else if (!canonical(off)) {
        raise_gp(0, rip_here(c->elr - 4));
        return;
    }
    if (kind == 1) { // call: the old CS above the old rip, at the old width
        u64 at = sp - opsz * 2, ret = next_rip_lit(), old_cs = c->seg_sel[1];
        if (c->compat)
            at = (u32)at;
        memcpy(mem, &ret, opsz);
        memset(mem + opsz, 0, opsz);
        memcpy(mem + opsz, &old_cs, 2);
        if (!guest_write(at, mem, opsz * 2, access)) {
            raise_range_fault(at, opsz * 2, access | 2, rip_here(c->elr - 4));
            return;
        }
        sp = at;
    } else if (kind == 0)
        sp += opsz * 2 + imm;
    c->x[4] = c->compat ? (u32)sp : sp;
    c->seg_sel[1] = (u16)((sel & ~3u) | privilege);
    set_mode(privilege, to_compat);
    c->elr = translate_cached(off);
}

// 32-bit XNU (Mac OS X 10.4-10.6) copies across its 4GB/4GB user/kernel split
// by loading a non-zero-base window selector (USER_WINDOW_SEL / PHYS_WINDOW_SEL)
// into DS or ES, executing a short rep movsl/movsb sequence, and immediately
// restoring DS and ES to flat kernel data. Stepping that short bounded sequence
// atomically in EL1 avoids hundreds of thousands of TCG fallbacks and TLB flushes.
static bool read_guest_no_ad(u64 va, void *out, u32 n, u32 access) {
    u8 *o = out;
    while (n) {
        Walk w = x86_walk(c->cr3, va, access, false);
        if (!w.ok || !is_ram(w.gpa) || is_direct(w.gpa))
            return false;
        u32 chunk = 4096 - (u32)(va & 0xfff);
        if (chunk > n)
            chunk = n;
        memcpy(o, RAM(w.gpa), chunk);
        o += chunk;
        va += chunk;
        n -= chunk;
    }
    return true;
}

static bool try_compat_copy_window(u32 init_sr, u16 init_sel, u64 init_d, u32 old_seg_bad) {
    if (!(init_d & DESC_S) || (init_d & DESC_CODE) || (init_d & DESC_CONFORMING) || !(init_d & DESC_P))
        return false;
    // All other segments must already be valid flat compat segments (true while running in compat mode).
    if (engine_compat_segments_bad(old_seg_bad, 0))
        return false;

    u32 gpr[8];
    for (int i = 0; i < 8; i++)
        gpr[i] = (u32)c->x[i];
    u16 seg_sel[6];
    u64 seg_base[6];
    u32 seg_limit[6];
    bool seg_wr[6];
    for (int i = 0; i < 6; i++) {
        seg_sel[i] = c->seg_sel[i];
        seg_base[i] = 0;
        seg_limit[i] = 0xffffffffu;
        seg_wr[i] = true;
    }
    seg_sel[init_sr] = init_sel;
    seg_base[init_sr] = desc_base(init_d);
    seg_limit[init_sr] = (u32)desc_limit(init_d);
    seg_wr[init_sr] = (init_d & DESC_RW) != 0;
    u32 seg_bad = c->seg_bad; // already updated by seg_note(init_sr, init_d, init_sel)

    struct { u32 addr, val; } pushes[4];
    u32 npushes = 0;
    struct { u32 src, dst, len; } copies[4];
    u32 ncopies = 0;
    u32 total_copy = 0;
    u32 arg_reads[4];
    u32 narg_reads = 0;

    bool df = c->df < 0;
    bool flags_unknown = false;
    bool flags_xor_zero = false;
    u32 ip = (u32)next_rip_lit();
    bool done = false;

    for (int step = 0; step < 48; step++) {
        u8 ins[8];
        u32 avail = 4096 - (ip & 0xfff);
        u32 nfetch = avail < 8 ? avail : 8;
        if (!read_guest_no_ad(ip, ins, nfetch, 16))
            return false;
        u8 b0 = ins[0];
        if (b0 == 0x90) { // nop
            ip += 1;
        } else if (b0 == 0xEB) { // jmp rel8
            if (nfetch < 2) return false;
            ip = (u32)(ip + 2 + (int32_t)(int8_t)ins[1]);
        } else if (b0 == 0xE9) { // jmp rel32
            if (nfetch < 5) return false;
            int32_t rel;
            memcpy(&rel, ins + 1, 4);
            ip = (u32)(ip + 5 + rel);
        } else if (b0 >= 0x50 && b0 <= 0x57) { // push r32
            if (npushes >= 4 || gpr[4] < 4) return false;
            u32 val = gpr[b0 - 0x50];
            gpr[4] -= 4;
            pushes[npushes].addr = gpr[4];
            pushes[npushes].val = val;
            npushes++;
            ip += 1;
        } else if (b0 == 0x8B && nfetch >= 3 && (ins[1] & 7) == 4 && ins[2] == 0x24) {
            // mov r32, [esp] or mov r32, [esp + disp8]
            u32 mod = ins[1] >> 6, reg = (ins[1] >> 3) & 7;
            u32 ilen;
            int32_t disp = 0;
            if (mod == 0) {
                ilen = 3;
            } else if (mod == 1) {
                if (nfetch < 4) return false;
                disp = (int8_t)ins[3];
                ilen = 4;
            } else {
                return false;
            }
            u64 addr64 = (u64)gpr[4] + (int64_t)disp;
            if (addr64 > 0xfffffffcULL) return false;
            u32 addr = (u32)addr64;
            for (u32 i = 0; i < npushes; i++) {
                if (addr + 4 > pushes[i].addr && pushes[i].addr + 4 > addr)
                    return false;
            }
            u32 val;
            if (!read_guest_no_ad(addr, &val, 4, 0))
                return false;
            if (narg_reads < 4)
                arg_reads[narg_reads++] = addr;
            gpr[reg] = val;
            ip += ilen;
        } else if (b0 == 0xFC) { // cld
            df = false;
            ip += 1;
        } else if (b0 == 0x89 && nfetch >= 2 && (ins[1] >> 6) == 3) { // mov r32, r32
            u32 reg = (ins[1] >> 3) & 7, rm = ins[1] & 7;
            gpr[rm] = gpr[reg];
            ip += 2;
        } else if (b0 == 0xC1 && nfetch >= 3 && (ins[1] & 0xF8) == 0xE8) { // shr r32, imm8
            u32 rm = ins[1] & 7, sh = ins[2] & 31;
            if (sh) {
                gpr[rm] >>= sh;
                flags_unknown = true;
                flags_xor_zero = false;
            }
            ip += 3;
        } else if (b0 == 0x83 && nfetch >= 3 && (ins[1] & 0xF8) == 0xE0) { // and r32, imm8
            u32 rm = ins[1] & 7;
            gpr[rm] &= (u32)(int32_t)(int8_t)ins[2];
            flags_unknown = true;
            flags_xor_zero = false;
            ip += 3;
        } else if (b0 == 0x31 && nfetch >= 2 && (ins[1] >> 6) == 3 && ((ins[1] >> 3) & 7) == (ins[1] & 7)) {
            // xor r32, r32 (zeroing idiom)
            gpr[ins[1] & 7] = 0;
            flags_unknown = false;
            flags_xor_zero = true;
            ip += 2;
        } else if (b0 == 0xF3 && nfetch >= 2 && (ins[1] == 0xA4 || ins[1] == 0xA5)) {
            // rep movsb / rep movsl
            if (df) return false;
            u32 esz = ins[1] == 0xA5 ? 4 : 1;
            u32 cnt = gpr[1];
            if (cnt) {
                u64 bytes = (u64)cnt * esz;
                if (bytes > 65536 || total_copy + bytes > 65536)
                    return false;
                if (!seg_wr[SEG_ES])
                    return false;
                if ((u64)gpr[6] + bytes > 0x100000000ULL || (u64)gpr[6] + bytes - 1 > seg_limit[SEG_DS])
                    return false;
                if ((u64)gpr[7] + bytes > 0x100000000ULL || (u64)gpr[7] + bytes - 1 > seg_limit[SEG_ES])
                    return false;
                u64 src_lin = (u32)(seg_base[SEG_DS] + gpr[6]);
                u64 dst_lin = (u32)(seg_base[SEG_ES] + gpr[7]);
                if (src_lin + bytes > 0x100000000ULL || dst_lin + bytes > 0x100000000ULL)
                    return false;
                if (ncopies > 0 &&
                    copies[ncopies - 1].src + copies[ncopies - 1].len == (u32)src_lin &&
                    copies[ncopies - 1].dst + copies[ncopies - 1].len == (u32)dst_lin) {
                    copies[ncopies - 1].len += (u32)bytes;
                } else {
                    if (ncopies >= 4) return false;
                    copies[ncopies].src = (u32)src_lin;
                    copies[ncopies].dst = (u32)dst_lin;
                    copies[ncopies].len = (u32)bytes;
                    ncopies++;
                }
                total_copy += (u32)bytes;
                gpr[6] += (u32)bytes;
                gpr[7] += (u32)bytes;
                gpr[1] = 0;
            }
            ip += 2;
        } else if ((b0 == 0x66 && nfetch >= 3 && ins[1] == 0x8C && (ins[2] >> 6) == 3) ||
                   (b0 == 0x8C && nfetch >= 2 && (ins[1] >> 6) == 3)) {
            // mov r16/r32, sreg
            bool op16 = b0 == 0x66;
            u8 modrm = op16 ? ins[2] : ins[1];
            u32 sr = (modrm >> 3) & 7, rm = modrm & 7;
            if (sr >= 6) return false;
            gpr[rm] = op16 ? ((gpr[rm] & 0xFFFF0000u) | seg_sel[sr]) : seg_sel[sr];
            ip += op16 ? 3 : 2;
        } else if (b0 == 0x8E && nfetch >= 2 && (ins[1] >> 6) == 3) {
            // mov sreg, r16/r32
            u32 sr = (ins[1] >> 3) & 7, rm = ins[1] & 7;
            if (sr != SEG_DS && sr != SEG_ES)
                return false;
            u16 sel = (u16)gpr[rm];
            if (!(sel & ~3u))
                return false;
            u64 d = 0;
            if (!desc_read(sel, &d))
                return false;
            u32 rpl = sel & 3, dpl = desc_dpl(d);
            bool code = d & DESC_CODE, conforming = code && (d & DESC_CONFORMING);
            if (!(d & DESC_S) || (code && !(d & DESC_RW)) || (!conforming && dpl < rpl) || !(d & DESC_P))
                return false;
            if (code || (d & DESC_CONFORMING))
                return false;
            u32 mask = (1u << sr) | (1u << (sr + 8));
            seg_bad = (seg_bad & ~mask) |
                engine_compat_segment_bad(sr, sel, (u32)(d >> 32), desc_base(d), desc_limit(d));
            seg_sel[sr] = sel;
            seg_base[sr] = desc_base(d);
            seg_limit[sr] = (u32)desc_limit(d);
            seg_wr[sr] = (d & DESC_RW) != 0;
            ip += 2;
            if (!engine_compat_segments_bad(seg_bad, 0)) {
                done = true;
                break;
            }
        } else {
            return false;
        }
    }
    if (!done || flags_unknown)
        return false;

    // Verify no virtual overlap between copies and stack pushes, or between copy src and dst.
    for (u32 i = 0; i < ncopies; i++) {
        u64 s0 = copies[i].src, s1 = s0 + copies[i].len;
        u64 d0 = copies[i].dst, d1 = d0 + copies[i].len;
        if (s1 > d0 && d1 > s0)
            return false;
        for (u32 j = 0; j < ncopies; j++) {
            if (i != j) {
                u64 os0 = copies[j].src, os1 = os0 + copies[j].len;
                u64 od0 = copies[j].dst, od1 = od0 + copies[j].len;
                if ((d1 > os0 && os1 > d0) || (d1 > od0 && od1 > d0))
                    return false;
            }
        }
        for (u32 j = 0; j < npushes; j++) {
            u64 p0 = pushes[j].addr, p1 = p0 + 4;
            if ((s1 > p0 && p1 > s0) || (d1 > p0 && p1 > d0))
                return false;
        }
    }

    mon_lock();
    // Pass 1: read-only pre-flight (no A/D bits touched on failure).
    for (u32 i = 0; i < npushes; i++) {
        u32 a = pushes[i].addr, left = 4;
        while (left) {
            Walk w = x86_walk(c->cr3, a, 2, false);
            if (!w.ok || !is_ram(w.gpa) || is_direct(w.gpa) || (page_info[w.gpa >> 12] & (PI_CODE | PI_PT))) {
                mon_unlock();
                return false;
            }
            u32 chunk = 4096 - (a & 0xfff);
            if (chunk > left) chunk = left;
            a += chunk;
            left -= chunk;
        }
    }
    for (u32 i = 0; i < ncopies; i++) {
        u32 s = copies[i].src, d = copies[i].dst, left = copies[i].len;
        while (left) {
            Walk ws = x86_walk(c->cr3, s, 0, false);
            Walk wd = x86_walk(c->cr3, d, 2, false);
            if (!ws.ok || !is_ram(ws.gpa) || is_direct(ws.gpa) ||
                !wd.ok || !is_ram(wd.gpa) || is_direct(wd.gpa) ||
                (page_info[wd.gpa >> 12] & (PI_CODE | PI_PT)) ||
                (ws.gpa >> 12) == (wd.gpa >> 12)) {
                mon_unlock();
                return false;
            }
            u32 cs = 4096 - (s & 0xfff), cd = 4096 - (d & 0xfff);
            u32 chunk = cs < cd ? cs : cd;
            if (chunk > left) chunk = left;
            s += chunk;
            d += chunk;
            left -= chunk;
        }
    }
    // Verify the final landing IP is also executable before committing.
    Walk wip = x86_walk(c->cr3, ip, 16, false);
    if (!wip.ok || !is_ram(wip.gpa) || is_direct(wip.gpa)) {
        mon_unlock();
        return false;
    }

    // Pass 2: commit A/D bits, stack pushes, and copies.
    for (u32 i = 0; i < narg_reads; i++)
        (void)x86_walk(c->cr3, arg_reads[i], 0, true);
    for (u32 i = 0; i < npushes; i++) {
        u32 a = pushes[i].addr, left = 4;
        const u8 *srcp = (const u8 *)&pushes[i].val;
        while (left) {
            Walk w = x86_walk(c->cr3, a, 2, true);
            u32 chunk = 4096 - (a & 0xfff);
            if (chunk > left) chunk = left;
            memcpy(RAM(w.gpa), srcp, chunk);
            srcp += chunk;
            a += chunk;
            left -= chunk;
        }
    }
    for (u32 i = 0; i < ncopies; i++) {
        u32 s = copies[i].src, d = copies[i].dst, left = copies[i].len;
        while (left) {
            Walk ws = x86_walk(c->cr3, s, 0, true);
            Walk wd = x86_walk(c->cr3, d, 2, true);
            u32 cs = 4096 - (s & 0xfff), cd = 4096 - (d & 0xfff);
            u32 chunk = cs < cd ? cs : cd;
            if (chunk > left) chunk = left;
            memcpy(RAM(wd.gpa), RAM(ws.gpa), chunk);
            s += chunk;
            d += chunk;
            left -= chunk;
        }
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (int i = 0; i < 8; i++)
        c->x[i] = gpr[i];
    for (int i = 0; i < 6; i++)
        c->seg_sel[i] = seg_sel[i];
    c->seg_bad = seg_bad;
    u64 fl = rflags_get();
    if (df) fl |= RF_DF;
    else fl &= ~RF_DF;
    if (flags_xor_zero)
        fl = (fl & ~RF_ARITH) | RF_ZF | RF_PF;
    rflags_set(fl);
    mon_unlock();

    c->elr = translate_here(ip, 0, 0, false);
    return true;
}

// mov to a segment register, or pop. Validates descriptors in both compatibility and 64-bit kernel mode
// per Intel SDM / QEMU seg_helper.c; fs and gs update their hidden base from the GDT/LDT (0 on null).
static void do_mov_seg(void) {
    u32 sr = (u32)c->x[R_S0] & 7, pop = (u32)(c->x[R_S0] >> 8) & 15, sel = (u32)c->x[R_S1] & 0xffff;
    u64 d = 0;
    bool null = !(sel & ~3u);
    if (sr == 1) {
        x86_ud();
        return;
    }
    bool validate = c->compat || (c->model_kernel && c->gdtr_limit != 0);
    bool got = !null && desc_read(sel, &d);
    if (!null && !got && (validate || sr >= SEG_FS)) {
        raise_gp(sel & ~3u, rip_here(c->elr - 4));
        return;
    }
    if (validate) {
        u32 rpl = sel & 3, dpl = desc_dpl(d), err = sel & ~3u;
        if (sr == SEG_SS) {
            if (null) {
                if (c->compat || c->cpl == 3 || rpl != c->cpl) {
                    raise_gp(0, rip_here(c->elr - 4));
                    return;
                }
            } else {
                if (rpl != c->cpl || dpl != c->cpl || !(d & DESC_S) || (d & DESC_CODE) || !(d & DESC_RW)) {
                    raise_gp(err, rip_here(c->elr - 4));
                    return;
                }
                if (!(d & DESC_P)) {
                    deliver(12, err, true, rip_here(c->elr - 4), false);
                    return;
                }
                if (c->compat && (!desc_flat(d) || !(d & DESC_D) || (d & DESC_CONFORMING)))
                    stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 13, sel, d);
            }
        } else if (!null) {
            bool code = d & DESC_CODE, conforming = code && (d & DESC_CONFORMING);
            if (!(d & DESC_S) || (code && !(d & DESC_RW)) || (!conforming && (dpl < c->cpl || dpl < rpl))) {
                raise_gp(err, rip_here(c->elr - 4));
                return;
            }
            if (!(d & DESC_P)) {
                deliver(11, err, true, rip_here(c->elr - 4), false);
                return;
            }
        }
        if (sr != SEG_SS) {
            u32 old_seg_bad = c->seg_bad;
            seg_note(sr, null ? 0 : d, (u16)sel);
            if (c->compat && (engine_compat_segments_bad(c->seg_bad, c->cpl) & (1u << sr))) {
                if (c->cpl == 0 && !pop && !null && (sr == SEG_DS || sr == SEG_ES) &&
                    try_compat_copy_window(sr, (u16)sel, d, old_seg_bad))
                    return;
                stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 13, sel, d); // TCG makes the load, and keeps the vCPU until the register changes
            }
        }
    } else if (sr != SEG_SS) {
        seg_note(sr, got ? d : 0, (u16)sel);
    }
    c->seg_sel[sr] = (u16)sel;
    if (sr == SEG_ES || sr == SEG_DS || sr == SEG_FS || sr == SEG_GS) {
        u32 bit = 1u << sr;
        c->seg_fast_mask &= ~bit;
        if (!null && got && !(sel & 4u) && !(c->gdtr_base & 7ULL) &&
            (d & DESC_S) && (d & DESC_P) && (!(d & DESC_CODE) || (d & DESC_RW)) &&
            desc_dpl(d) == 3 &&
            !(engine_compat_segments_bad(c->seg_bad, 3) & bit) &&
            !(engine_compat_segments_bad(c->seg_bad, 0) & bit) &&
            (sr != SEG_GS || desc_base(d) == 0)) {
            c->seg_fast_desc[sr] = (sr == SEG_FS) ? (d & 0x00FFFF000000FFFFULL) : d;
            c->seg_fast_mask |= bit;
        }
    }
    // The exposed CPU is Intel: a null FS/GS load clears the hidden base
    // even in 64-bit code. Tiger expects this in its return trampoline.
    if (sr >= SEG_FS)
        c->x[sr == SEG_FS ? R_FS : R_GS] = null ? 0 : desc_base(d);
    if (pop)
        c->x[4] = c->compat ? (u32)(c->x[4] + pop) : c->x[4] + pop;
    if (sr == SEG_SS && c->compat)
        c->irq_shadow_rip = next_rip_lit(); // interrupts wait for the instruction after a load of ss
}

static void do_popf(void) {
    u64 v = c->x[R_S0], next_rsp = c->x[R_S1];
    u64 sz = c->x[R_S2];
    u64 cur = rflags_get();
    u32 iopl = (u32)(cur >> 12) & 3;
    u64 mask = RF_ARITH | RF_DF | RF_TF | RF_NT | RF_AC | (1ULL << 21);
    if (c->cpl == 0)
        mask |= RF_IOPL | RF_IF;
    else if (c->cpl <= iopl)
        mask |= RF_IF;
    if (sz == 2)
        mask &= 0xffff;
    u64 fl = (cur & ~mask) | (v & mask) | RFLAGS_FIXED;
    if (fl & RF_TF)
        stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 9, fl, 0);
    rflags_set(fl);
    c->x[4] = next_rsp;
}

// Unsupported CR4 bits stop rather than half work. VME (bit 0) only affects VM86 mode (which is refused to TCG). MCE, PCE, FSGSBASE and OSXSAVE ask nothing of this monitor: it raises no machine checks, and rdpmc,
// {rd,wr}{fs,gs}base and the xsave family stop anyway, where CR4 is checked by whoever runs them. UMIP (bit 11) is enforced natively in EL1/EL0.
#define CR4_OK ((1ULL << 0) | (1ULL << 5) | (1ULL << 7) | (1ULL << 9) | (1ULL << 10) | (1ULL << 11) | (1ULL << 16) | (1ULL << 17) | (1ULL << 20) | (1ULL << 3) | (1ULL << 4) | (1ULL << 2) | (1ULL << 6) | (1ULL << 8) | (1ULL << 18))

#define DR6_BD      (1ULL << 13)
#define DR6_FIXED_1 0xffff0ff0ULL
#define DR7_GD      (1ULL << 13)
#define DR7_FIXED_1 0x00000400ULL

static bool dr_state_needs_tcg(const u64 dr[8]) {
    u64 dr7 = dr[7];
    if (!(dr7 & 0xffULL))
        return false;
    for (u32 i = 0; i < 4; i++) {
        if (!((dr7 >> (i * 2)) & 3ULL))
            continue;
        if (((dr7 >> (16 + i * 4)) & 3ULL) != 0)
            return true; // data watchpoint or I/O breakpoint -> TCG
        u64 addr = c->compat ? (u32)dr[i] : dr[i];
        Walk w = x86_walk(c->cr3, addr, 0, false);
        if (w.ok)
            return true; // execution breakpoint on a mapped page -> TCG
    }
    return false;
}

static void do_mov_dr_read(void) {
    u64 here = rip_here(c->elr - 4);
    if (c->cpl != 0) {
        raise_gp(0, here);
        return;
    }
    u32 reg = (u32)c->x[R_S0];
    if (reg >= 8) {
        deliver(6, 0, false, here, false);
        return;
    }
    if (reg == 4 || reg == 5) {
        if (c->cr4 & (1ULL << 3)) { // CR4.DE
            deliver(6, 0, false, here, false);
            return;
        }
        reg += 2;
    }
    if (c->dr[7] & DR7_GD) {
        c->dr[7] &= ~DR7_GD;
        c->dr[6] |= DR6_BD;
        deliver(1, 0, false, here, false);
        return;
    }
    u64 val = c->dr[reg];
    if (reg == 6)
        val = (u32)val | DR6_FIXED_1;
    else if (reg == 7)
        val = (u32)val | DR7_FIXED_1;
    c->x[R_S0] = c->compat ? (u32)val : val;
}

static void do_mov_dr_write(void) {
    u64 here = rip_here(c->elr - 4);
    if (c->cpl != 0) {
        raise_gp(0, here);
        return;
    }
    u32 reg = (u32)c->x[R_S0];
    u64 val = c->x[R_S1];
    if (reg >= 8) {
        deliver(6, 0, false, here, false);
        return;
    }
    if (reg == 4 || reg == 5) {
        if (c->cr4 & (1ULL << 3)) { // CR4.DE
            deliver(6, 0, false, here, false);
            return;
        }
        reg += 2;
    }
    if (c->dr[7] & DR7_GD) {
        c->dr[7] &= ~DR7_GD;
        c->dr[6] |= DR6_BD;
        deliver(1, 0, false, here, false);
        return;
    }
    if (c->compat)
        val = (u32)val;
    if (reg >= 6 && (val >> 32)) {
        raise_gp(0, here);
        return;
    }
    u64 next_dr = val;
    if (reg == 6)
        next_dr = (u32)val | DR6_FIXED_1;
    else if (reg == 7)
        next_dr = (u32)val | DR7_FIXED_1;
    if (c->hybrid && (reg < 4 || reg == 7)) {
        u64 saved = c->dr[reg];
        c->dr[reg] = next_dr;
        if (dr_state_needs_tcg(c->dr)) {
            c->dr[reg] = saved;
            stop(STOP_FALLBACK, here, FB_DR, reg, next_dr);
        }
        return;
    }
    c->dr[reg] = next_dr;
}

static void do_mov_cr_write(void) {
    u64 cr = c->x[R_S0], v = c->x[R_S1];
    u64 here = rip_here(c->elr - 4);
    bool leg32 = is_legacy32();
    switch (cr) {
        case 0: {
            if (leg32)
                v = (u32)v;
            if ((v & 0x80000001ULL) != 0x80000001ULL)
                stop(STOP_UNSUPPORTED, here, 10, v, 0); // paging or protection off
            pt_retain_release();
            u64 old = c->cr0;
            c->cr0 = v;
            fp_trap_sync();
            x87_fast_sync();
            if ((old ^ v) & (1ULL << 16)) {
                view_switch(cr3_key(c->cr3), view_mode());
                u64 next = next_rip_lit();
                c->elr = translate_here(next, 0, 0, false);
            }
            break;
        }
        case 2:
            c->cr2 = leg32 ? (u32)v : v;
            break;
        case 3: {
            c->stat_cr3++;
            pt_retain_release();
            u64 next = next_rip_lit();
            note_event('C', next, v, 0);
            c->cr3 = leg32 ? (u32)v : (v & ~(1ULL << 63));
            // The shadow stays in step with x86 tables through write protection, so a flush needs no work: the x86 TLB
            // may always be emptier than software assumed, and here it simply never holds a stale entry.
            view_switch(cr3_key(c->cr3), view_mode());
            if (c->hybrid && dr_state_needs_tcg(c->dr))
                stop(STOP_FALLBACK, next, FB_DR, 3, c->cr3);
            c->elr = translate_cached(next);
            break;
        }
        case 4: {
            if (leg32)
                v = (u32)v;
            if (v & ~CR4_OK)
                stop(STOP_UNSUPPORTED, here, 11, v, 0);
            pt_retain_release();
            u64 changed = c->cr4 ^ v;
            bool was_avx_dis = view_avx_disabled();
            c->cr4 = v;
            if (changed & ((1ULL << 5) | (1ULL << 4) | (1ULL << 20))) {
                mon_lock();
                shadow_drop_all();
                mon_unlock();
                view_switch(cr3_key(c->cr3), view_mode());
                u64 next = next_rip_lit();
                if (c->hybrid && dr_state_needs_tcg(c->dr))
                    stop(STOP_FALLBACK, next, FB_DR, 4, c->cr4);
                c->elr = translate_here(next, 0, 0, false);
            } else if (view_avx_disabled() != was_avx_dis) {
                u64 next = next_rip_lit();
                view_switch(cr3_key(c->cr3), view_mode());
                c->elr = translate_here(next, 0, 0, false);
            }
            break;
        }
        case 8:
            if (c->hybrid && !c->apic_enabled)
                stop(STOP_FALLBACK, here, FB_CR8, 0, 0);
            c->apic_tpr = (u32)(v & 15) << 4;
            break;
    }
}

#define MSR_EFER 0xC0000080u
#define MSR_STAR 0xC0000081u
#define MSR_LSTAR 0xC0000082u
#define MSR_CSTAR 0xC0000083u
#define MSR_SFMASK 0xC0000084u
#define MSR_FS 0xC0000100u
#define MSR_GS 0xC0000101u
#define MSR_KGS 0xC0000102u
#define MSR_TSC_AUX 0xC0000103u
#define MSR_TSC 0x10u
#define MSR_APIC_BASE 0x1Bu
#define MSR_TSC_DEADLINE 0x6E0u
#define MSR_SYSENTER_CS 0x174u
#define MSR_SYSENTER_ESP 0x175u
#define MSR_SYSENTER_EIP 0x176u

// ---- Hyper-V Enlightenments (Microsoft TLFS, EL1 zero-VM-exit fast paths) ----
// Shared layout (HvSharedBlock / HvCpuShared / HV_SHARED_* / HV_FEAT_*) lives in engine_abi.h.

#define HV_STIMER_CFG_ENABLE (1ULL << 0)
#define HV_STIMER_CFG_PERIODIC (1ULL << 1)
#define HV_STIMER_CFG_LAZY (1ULL << 2)
#define HV_STIMER_CFG_AUTOENABLE (1ULL << 3)
#define HV_STIMER_CFG_DIRECT_MODE (1ULL << 12)
#define HV_STIMER_CFG_VALID_MASK 0x000FFFFFULL

#define HV_SIMP_ENABLE (1ULL << 0)
#define HV_SINT_VECTOR_MASK 0xFFULL
#define HV_SINT_MASKED (1ULL << 16)
#define HV_SINT_AUTO_EOI (1ULL << 17)
#define HV_MESSAGE_NONE 0u
#define HV_MESSAGE_TIMER_EXPIRED 0x80000001u
#define HV_MESSAGE_FLAG_PENDING 1u

#define HV_MSR_GUEST_OS_ID 0x40000000u
#define HV_MSR_HYPERCALL 0x40000001u
#define HV_MSR_VP_INDEX 0x40000002u
#define HV_MSR_VP_RUNTIME 0x40000010u
#define HV_MSR_TIME_REF_COUNT 0x40000020u
#define HV_MSR_REFERENCE_TSC 0x40000021u
#define HV_MSR_TSC_FREQUENCY 0x40000022u
#define HV_MSR_APIC_FREQUENCY 0x40000023u
#define HV_MSR_EOI 0x40000070u
#define HV_MSR_ICR 0x40000071u
#define HV_MSR_TPR 0x40000072u
#define HV_MSR_APIC_ASSIST_PAGE 0x40000073u
#define HV_MSR_SCONTROL 0x40000080u
#define HV_MSR_SVERSION 0x40000081u
#define HV_MSR_SIEFP 0x40000082u
#define HV_MSR_SIMP 0x40000083u
#define HV_MSR_EOM 0x40000084u
#define HV_MSR_SINT0 0x40000090u
#define HV_MSR_SINT15 0x4000009Fu
#define HV_MSR_STIMER0_CONFIG 0x400000B0u
#define HV_MSR_STIMER0_COUNT 0x400000B1u
#define HV_MSR_STIMER3_COUNT 0x400000B7u

#define HV_STATUS_SUCCESS 0ULL
#define HV_STATUS_INVALID_HYPERCALL_CODE 2ULL
#define HV_STATUS_INVALID_HYPERCALL_INPUT 3ULL
#define HV_STATUS_INVALID_ALIGNMENT 4ULL
#define HV_STATUS_INVALID_PARAMETER 5ULL

#define HVCALL_FLUSH_VIRTUAL_ADDRESS_SPACE 0x0002u
#define HVCALL_FLUSH_VIRTUAL_ADDRESS_LIST 0x0003u
#define HVCALL_NOTIFY_LONG_SPIN_WAIT 0x0008u
#define HVCALL_FLUSH_VIRTUAL_ADDRESS_SPACE_EX 0x0013u
#define HVCALL_FLUSH_VIRTUAL_ADDRESS_LIST_EX 0x0014u

typedef struct {
    u32 tsc_sequence;
    u32 reserved1;
    u64 tsc_scale;
    i64 tsc_offset;
} HvReferenceTscPage;

#define hv_blk ((HvSharedBlock *)PRIV(HV_SHARED_OFF))
static inline bool hv_active(void) {
    return __atomic_load_n(&hv_blk->magic, __ATOMIC_ACQUIRE) == HV_SHARED_MAGIC &&
           __atomic_load_n(&hv_blk->enabled, __ATOMIC_RELAXED) != 0;
}

static bool udiv128(u64 hi, u64 lo, u64 d, u64 *q, u64 *r);

// The 24 MHz counter in nanoseconds, then at the guest's TSC rate, in the same steps as QEMU's cpu_get_tsc so TCG and the engine agree.
static inline u64 hv_vm_ns_now(void) {
    return (RSR(cntvct_el0) + c->tsc_counter_offset) * 125 / 3 + c->tsc_ns_offset;
}
static inline u64 tsc_scale_add(u64 ns, u64 num, u64 den) {
    if (num == 0)
        return 0;
    if (den == 0)
        den = 1;
    u64 q = ns / den, r = ns % den;
    return q * num + (r * num) / den;
}
static inline u64 tsc_now(void) {
    u64 ns = hv_vm_ns_now();
    return ns + tsc_scale_add(ns, c->tsc_num, c->tsc_den) + c->tsc_offset;
}
static inline u64 hv_tsc_freq_hz(void) {
    return 1000000000ULL + tsc_scale_add(1000000000ULL, c->tsc_num, c->tsc_den);
}

// ---- EL1 Hyper-V STIMER0..3 (direct mode + classic SynIC message mode; ZERO BQL, ZERO qemu_main wakeup) ----
static void hv_prepare_guest_page_write(u64 gpa);

static inline bool hv_fast_stimer_base_ready(void) {
    return c->hybrid && hv_active() &&
           (__atomic_load_n(&hv_blk->fast_stimer_ctl, __ATOMIC_ACQUIRE) & 1u) != 0 &&
           (hv_blk->feat_eax & HV_FEAT_SYNTIMERS) != 0 &&
           __atomic_load_n(&c->apic_enabled, __ATOMIC_ACQUIRE) != 0;
}

static inline bool hv_fast_stimer_direct_ready(void) {
    return hv_fast_stimer_base_ready() &&
           (hv_blk->feat_edx & HV_FEAT_STIMER_DIRECT_EDX) != 0;
}

static inline bool hv_fast_stimer_msg_ready(void) {
    return hv_fast_stimer_base_ready() &&
           (hv_blk->feat_eax & HV_FEAT_SYNIC) != 0;
}

static inline bool hv_fast_stimer_cfg_ready(u64 cfg) {
    return (cfg & HV_STIMER_CFG_DIRECT_MODE)
        ? hv_fast_stimer_direct_ready()
        : hv_fast_stimer_msg_ready();
}

static void hv_stimer_sync_reset(void) {
    if (!c->hybrid || !hv_active())
        return;
    u32 gen = __atomic_load_n(&hv_blk->fast_stimer_ctl, __ATOMIC_ACQUIRE) >> 1;
    if (__builtin_expect(gen != me->hv_stimer_reset_gen, 0)) {
        me->hv_stimer_reset_gen = gen;
        me->hv_hc_va_cached = 0;
        me->hv_hc_gpa_cached = 0;
        me->hlt_sleep_ticks = 0;
        me->vp_runtime_last = 0;
        me->hv_synic_simp = 0;
        me->hv_synic_simp_valid = false;
        me->hv_synic_sint_valid_mask = 0;
        for (int s = 0; s < 16; s++)
            me->hv_synic_sint[s] = HV_SINT_MASKED;
        for (int i = 0; i < 4; i++) {
            me->stimer[i].config = 0;
            me->stimer[i].count = 0;
            me->stimer[i].exp_ns = 0;
            me->stimer[i].deadline_cnt = 0;
            me->stimer[i].saved_exp_ns = 0;
            me->stimer[i].saved_cfg = 0;
            me->stimer[i].saved_cnt = 0;
            me->stimer[i].pending_exp_time = 0;
            me->stimer[i].fast_owned = false;
            me->stimer[i].checked_host_cfg = false;
            me->stimer[i].msg_pending = false;
        }
        c->hv_stimer_handoff_mask = 0;
        c->hv_stimer_handoff_pending_mask = 0;
        vtimer_arm_earliest();
    }
}

static void hv_synic_ensure_cached(u32 sint) {
    if (!me->hv_synic_simp_valid) {
        c->req_a[0] = HV_MSR_SIMP;
        hostcall(HC_RDMSR);
        me->hv_synic_simp = c->req_r[1] ? 0ULL : c->req_r[0];
        me->hv_synic_simp_valid = true;
    }
    if (sint < 16u && !(me->hv_synic_sint_valid_mask & (1u << sint))) {
        c->req_a[0] = HV_MSR_SINT0 + sint;
        hostcall(HC_RDMSR);
        me->hv_synic_sint[sint] = c->req_r[1] ? HV_SINT_MASKED : c->req_r[0];
        me->hv_synic_sint_valid_mask |= (1u << sint);
    }
}

static bool hv_stimer_try_post_sint(int idx, u64 now_ns, u64 exp_time) {
    HvFastStimer *st = &me->stimer[idx];
    u64 cfg = st->config;
    if (cfg & HV_STIMER_CFG_DIRECT_MODE)
        return false;
    u32 sint = (u32)((cfg >> 16) & 0xFu);
    hv_synic_ensure_cached(sint);
    // Match QEMU x86_hv_stimer_try_post_sint_bql and Linux KVM: Windows 8/8.1/10/11
    // hal.dll leaves HV_MSR_SCONTROL == 0 and only enables SIMP + unmasks SINTx.
    if (!(me->hv_synic_simp & HV_SIMP_ENABLE))
        return false;
    u64 sint_val = me->hv_synic_sint[sint];
    if (sint_val & HV_SINT_MASKED)
        return false;
    u32 vec = (u32)(sint_val & HV_SINT_VECTOR_MASK);
    bool auto_eoi = (sint_val & HV_SINT_AUTO_EOI) != 0;
    u64 simp_page = me->hv_synic_simp & ~0xFFFULL;
    u64 slot_gpa = simp_page + (u64)sint * 256ULL;
    if (!is_ram(simp_page))
        return false;
    u32 fr = (u32)(simp_page >> 12);
    if (__builtin_expect((__atomic_load_n(&page_info[fr], __ATOMIC_ACQUIRE) & (PI_CODE | PI_PT)) != 0, 0)) {
        mon_lock();
        hv_prepare_guest_page_write(simp_page);
        mon_unlock();
    }

    bool other_pending = false;
    for (int j = 0; j < 4; j++) {
        if (j != idx && me->stimer[j].fast_owned && me->stimer[j].msg_pending &&
            !(me->stimer[j].config & HV_STIMER_CFG_DIRECT_MODE) &&
            ((me->stimer[j].config >> 16) & 0xFu) == sint) {
            other_pending = true;
            break;
        }
    }

    u8 *slot = (u8 *)RAM(slot_gpa);
    u64 *hdr64 = (u64 *)slot;
    const u64 pending_bit = (u64)HV_MESSAGE_FLAG_PENDING << 40;
    bool posted = false;
    for (;;) {
        u64 cur = __atomic_load_n(hdr64, __ATOMIC_SEQ_CST);
        if ((u32)cur != HV_MESSAGE_NONE) {
            if (cur & pending_bit)
                break;
            u64 want = cur | pending_bit;
            if (__atomic_compare_exchange_n(hdr64, &cur, want, false,
                                            __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                break;
            continue;
        }
        // Free slot: write sender + timer payload (bytes 8..39) first, then publish
        // message_type | payload_size | message_flags via 64-bit SEQ_CST CAS.
        *(u64 *)(slot + 8) = 0ULL;
        *(u32 *)(slot + 16) = (u32)idx;
        *(u32 *)(slot + 20) = 0u;
        *(u64 *)(slot + 24) = exp_time;
        *(u64 *)(slot + 32) = now_ns / 100ULL;
        u64 new_hdr = (u64)HV_MESSAGE_TIMER_EXPIRED |
                      (24ULL << 32) |
                      (other_pending ? pending_bit : 0ULL);
        if (__atomic_compare_exchange_n(hdr64, &cur, new_hdr, false,
                                        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            posted = true;
            break;
        }
    }
    if (!posted)
        return false;
    if (vec >= 16u)
        apic_set_irr_ex(vec, auto_eoi);
    return true;
}

static void hv_stimer_drain_pending(void) {
    if (!c->hybrid || !hv_active())
        return;
    hv_stimer_sync_reset();
    bool any_pending = false;
    for (int i = 0; i < 4; i++) {
        if (me->stimer[i].fast_owned && me->stimer[i].msg_pending) {
            any_pending = true;
            break;
        }
    }
    if (!any_pending)
        return;
    u64 now_ns = hv_vm_ns_now();
    for (int i = 0; i < 4; i++) {
        HvFastStimer *st = &me->stimer[i];
        if (!st->fast_owned || !st->msg_pending)
            continue;
        u64 exp_time = st->pending_exp_time ? st->pending_exp_time : st->count;
        if (hv_stimer_try_post_sint(i, now_ns, exp_time)) {
            st->msg_pending = false;
            st->pending_exp_time = 0;
        }
    }
}

static inline u64 hv_ns_to_deadline_cnt(u64 exp_ns, u64 now_ns, u64 now_cnt) {
    if (exp_ns <= now_ns)
        return now_cnt ? now_cnt : 1ULL;
    u64 delta_ns = exp_ns - now_ns;
    // Cap per-arm hardware timer delta to 1 hour (prevents overflow on UINT64_MAX park values);
    // hv_stimer_check() re-checks exp_ns against hv_vm_ns_now() and never fires early.
    if (delta_ns > 3600ULL * 1000000000ULL)
        delta_ns = 3600ULL * 1000000000ULL;
    // Ceiling conversion + 1 tick guarantees hv_vm_ns_now() >= exp_ns upon wakeup.
    u64 delta_ticks = (delta_ns * 3ULL + 124ULL) / 125ULL + 1ULL;
    u64 dl = now_cnt + delta_ticks;
    return dl ? dl : 1ULL;
}

static inline u64 hv_stimer_earliest_deadline(void) {
    u64 best = 0;
    for (int i = 0; i < 4; i++) {
        u64 d = me->stimer[i].deadline_cnt;
        if (d != 0 && (best == 0 || d < best))
            best = d;
    }
    return best;
}

static void hv_stimer_deliver_local(int idx, u64 now_ns, u64 now_cnt) {
    HvFastStimer *st = &me->stimer[idx];
    u64 cfg = st->config;
    u64 count_snapshot = st->count;
    if (!(cfg & HV_STIMER_CFG_ENABLE))
        return;
    if (cfg & HV_STIMER_CFG_PERIODIC) {
        u64 period_ticks = count_snapshot > 500ULL ? count_snapshot : 500ULL;
        __uint128_t p128 = (__uint128_t)period_ticks * 100ULL;
        u64 max_p = 0x7FFFFFFFFFFFFFFFULL / 4ULL;
        u64 period_ns = p128 > max_p ? max_p : (u64)p128;
        u64 next_ns = st->exp_ns + period_ns;
        if (next_ns <= now_ns) {
            u64 behind = now_ns - st->exp_ns;
            u64 skips = (behind / period_ns) + 1ULL;
            next_ns = st->exp_ns + skips * period_ns;
        }
        u64 cap = 0x7FFFFFFFFFFFFFFFULL - 1000ULL;
        if (next_ns > cap)
            next_ns = cap;
        st->exp_ns = next_ns;
        st->deadline_cnt = hv_ns_to_deadline_cnt(next_ns, now_ns, now_cnt);
    } else {
        st->config &= ~HV_STIMER_CFG_ENABLE;
        st->exp_ns = 0;
        st->deadline_cnt = 0;
    }
    if (cfg & HV_STIMER_CFG_DIRECT_MODE) {
        u32 vec = (u32)((cfg >> 4) & 0xFFu);
        if (vec >= 16u)
            apic_set_irr(vec);
    } else {
        u64 exp_time = (cfg & HV_STIMER_CFG_PERIODIC)
            ? (now_ns / 100ULL) : count_snapshot;
        if (!hv_stimer_try_post_sint(idx, now_ns, exp_time)) {
            st->msg_pending = true;
            st->pending_exp_time = exp_time;
        } else {
            st->msg_pending = false;
            st->pending_exp_time = 0;
        }
    }
}

static void hv_stimer_arm_local(int idx) {
    HvFastStimer *st = &me->stimer[idx];
    u64 cfg = st->config;
    u64 count = st->count;
    if (!(cfg & HV_STIMER_CFG_ENABLE) || count == 0) {
        if (count == 0)
            st->config &= ~HV_STIMER_CFG_ENABLE;
        st->exp_ns = 0;
        st->deadline_cnt = 0;
        vtimer_arm_earliest();
        return;
    }
    u64 now_cnt = RSR(cntvct_el0);
    u64 now_ns = (now_cnt + c->tsc_counter_offset) * 125ULL / 3ULL + c->tsc_ns_offset;
    u64 cap = 0x7FFFFFFFFFFFFFFFULL - 1000ULL;
    if (cfg & HV_STIMER_CFG_PERIODIC) {
        u64 period_ticks = count > 500ULL ? count : 500ULL;
        __uint128_t p128 = (__uint128_t)period_ticks * 100ULL;
        u64 max_p = 0x7FFFFFFFFFFFFFFFULL / 4ULL;
        u64 period_ns = p128 > max_p ? max_p : (u64)p128;
        u64 exp_ns = now_ns + period_ns;
        if (exp_ns > cap)
            exp_ns = cap;
        st->exp_ns = exp_ns;
        st->deadline_cnt = hv_ns_to_deadline_cnt(exp_ns, now_ns, now_cnt);
    } else {
        __uint128_t t128 = (__uint128_t)count * 100ULL;
        u64 exp_ns = t128 > cap ? cap : (u64)t128;
        if (exp_ns <= now_ns) {
            hv_stimer_deliver_local(idx, now_ns, now_cnt);
        } else {
            st->exp_ns = exp_ns;
            st->deadline_cnt = hv_ns_to_deadline_cnt(exp_ns, now_ns, now_cnt);
        }
    }
    vtimer_arm_earliest();
}

static void hv_stimer_check(void) {
    if (!c->hybrid || !hv_active())
        return;
    hv_stimer_sync_reset();
    bool any_active = false;
    for (int i = 0; i < 4; i++) {
        if (me->stimer[i].fast_owned && me->stimer[i].exp_ns != 0) {
            any_active = true;
            break;
        }
    }
    if (!any_active) {
        if (__atomic_load_n(&c->hv_stimer_deadline_cnt, __ATOMIC_RELAXED) != 0)
            vtimer_arm_earliest();
        return;
    }
    u64 now_cnt = RSR(cntvct_el0);
    u64 now_ns = (now_cnt + c->tsc_counter_offset) * 125ULL / 3ULL + c->tsc_ns_offset;
    for (int i = 0; i < 4; i++) {
        HvFastStimer *st = &me->stimer[i];
        if (!st->fast_owned || st->exp_ns == 0)
            continue;
        if (now_ns >= st->exp_ns) {
            hv_stimer_deliver_local(i, now_ns, now_cnt);
        } else {
            st->deadline_cnt = hv_ns_to_deadline_cnt(st->exp_ns, now_ns, now_cnt);
        }
    }
    vtimer_arm_earliest();
}

static void hv_stimer_flush_one_to_host(int idx) {
    HvFastStimer *st = &me->stimer[idx];
    if (!st->fast_owned)
        return;
    if (st->msg_pending)
        hv_stimer_drain_pending();
    u64 cfg = st->config;
    u64 cnt = st->count;
    st->fast_owned = false;
    st->checked_host_cfg = false;
    st->exp_ns = 0;
    st->deadline_cnt = 0;
    st->msg_pending = false;
    st->pending_exp_time = 0;
    vtimer_arm_earliest();
    c->req_a[0] = HV_MSR_STIMER0_CONFIG + (u32)idx * 2u;
    c->req_a[1] = cfg & ~(HV_STIMER_CFG_ENABLE | HV_STIMER_CFG_AUTOENABLE);
    hostcall(HC_WRMSR);
    c->req_a[0] = HV_MSR_STIMER0_COUNT + (u32)idx * 2u;
    c->req_a[1] = cnt;
    hostcall(HC_WRMSR);
    c->req_a[0] = HV_MSR_STIMER0_CONFIG + (u32)idx * 2u;
    c->req_a[1] = cfg;
    hostcall(HC_WRMSR);
}

static void hv_stimer_stage_handoff(void) {
    c->hv_stimer_handoff_pending_mask = 0;
    if (!c->hybrid || !hv_active()) {
        me->hv_synic_simp_valid = false;
        me->hv_synic_sint_valid_mask = 0;
        c->hv_stimer_handoff_mask = 0;
        return;
    }
    hv_stimer_sync_reset();
    bool any = false;
    for (int i = 0; i < 4; i++) {
        if (me->stimer[i].fast_owned) {
            any = true;
            break;
        }
    }
    if (!any) {
        me->hv_synic_simp_valid = false;
        me->hv_synic_sint_valid_mask = 0;
        c->hv_stimer_handoff_mask = 0;
        return;
    }
    hv_stimer_check();
    hv_stimer_drain_pending();
    u32 mask = 0;
    u32 pmask = 0;
    for (int i = 0; i < 4; i++) {
        HvFastStimer *st = &me->stimer[i];
        if (!st->fast_owned)
            continue;
        c->hv_stimer_handoff_cfg[i] = st->config;
        c->hv_stimer_handoff_cnt[i] = st->count;
        mask |= 1u << i;
        if (st->msg_pending) {
            pmask |= 1u << i;
            c->hv_stimer_handoff_pending_exp[i] = st->pending_exp_time;
        }
        st->saved_exp_ns = st->exp_ns;
        st->saved_cfg = st->config;
        st->saved_cnt = st->count;
        st->fast_owned = false;
        st->checked_host_cfg = false;
        st->exp_ns = 0;
        st->deadline_cnt = 0;
        st->msg_pending = false;
        st->pending_exp_time = 0;
    }
    me->hv_synic_simp_valid = false;
    me->hv_synic_sint_valid_mask = 0;
    c->hv_stimer_handoff_mask = mask;
    c->hv_stimer_handoff_pending_mask = pmask;
    vtimer_arm_earliest();
}

static void hv_stimer_adopt_from_host(void) {
    hv_stimer_sync_reset();
    if (c->hv_synic_valid) {
        me->hv_synic_simp = c->hv_synic_simp;
        for (int s = 0; s < 16; s++)
            me->hv_synic_sint[s] = c->hv_synic_sint[s];
        me->hv_synic_simp_valid = true;
        me->hv_synic_sint_valid_mask = 0xFFFFu;
        c->hv_synic_valid = 0;
    }
    u32 mask = c->hv_stimer_adopt_mask & 0xFu;
    u32 pmask = c->hv_stimer_adopt_pending_mask & mask;
    if (!mask)
        return;
    c->hv_stimer_adopt_mask = 0;
    c->hv_stimer_adopt_pending_mask = 0;
    u32 adopted = 0;
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i)))
            continue;
        u64 cfg = c->hv_stimer_adopt_cfg[i] & HV_STIMER_CFG_VALID_MASK;
        u64 cnt = c->hv_stimer_adopt_cnt[i];
        if (!hv_fast_stimer_cfg_ready(cfg)) {
            me->stimer[i].saved_exp_ns = 0;
            me->stimer[i].saved_cfg = 0;
            me->stimer[i].saved_cnt = 0;
            c->req_a[0] = HV_MSR_STIMER0_CONFIG + (u32)i * 2u;
            c->req_a[1] = cfg & ~(HV_STIMER_CFG_ENABLE | HV_STIMER_CFG_AUTOENABLE);
            hostcall(HC_WRMSR);
            c->req_a[0] = HV_MSR_STIMER0_COUNT + (u32)i * 2u;
            c->req_a[1] = cnt;
            hostcall(HC_WRMSR);
            c->req_a[0] = HV_MSR_STIMER0_CONFIG + (u32)i * 2u;
            c->req_a[1] = cfg;
            hostcall(HC_WRMSR);
            continue;
        }
        HvFastStimer *st = &me->stimer[i];
        st->config = cfg;
        st->count = cnt;
        st->fast_owned = true;
        st->checked_host_cfg = true;
        if (pmask & (1u << i)) {
            st->msg_pending = true;
            st->pending_exp_time = c->hv_stimer_adopt_pending_exp[i];
        } else {
            st->msg_pending = false;
            st->pending_exp_time = 0;
        }
        adopted |= 1u << i;
    }
    if (!adopted)
        return;
    u64 now_cnt = RSR(cntvct_el0);
    u64 now_ns = (now_cnt + c->tsc_counter_offset) * 125ULL / 3ULL + c->tsc_ns_offset;
    for (int i = 0; i < 4; i++) {
        if (!(adopted & (1u << i)))
            continue;
        HvFastStimer *st = &me->stimer[i];
        u64 cfg = st->config;
        u64 cnt = st->count;
        u64 prev_exp = st->saved_exp_ns;
        u64 prev_cfg = st->saved_cfg;
        u64 prev_cnt = st->saved_cnt;
        st->saved_exp_ns = 0;
        st->saved_cfg = 0;
        st->saved_cnt = 0;
        if ((cfg & HV_STIMER_CFG_ENABLE) && cnt != 0) {
            if ((cfg & HV_STIMER_CFG_PERIODIC) && prev_exp != 0 && prev_cfg == cfg && prev_cnt == cnt) {
                u64 period_ticks = cnt > 500ULL ? cnt : 500ULL;
                __uint128_t p128 = (__uint128_t)period_ticks * 100ULL;
                u64 max_p = 0x7FFFFFFFFFFFFFFFULL / 4ULL;
                u64 period_ns = p128 > max_p ? max_p : (u64)p128;
                if (prev_exp <= now_ns) {
                    st->exp_ns = prev_exp;
                    hv_stimer_deliver_local(i, now_ns, now_cnt);
                } else if (prev_exp - now_ns <= period_ns) {
                    st->exp_ns = prev_exp;
                    st->deadline_cnt = hv_ns_to_deadline_cnt(prev_exp, now_ns, now_cnt);
                } else {
                    hv_stimer_arm_local(i);
                }
            } else {
                hv_stimer_arm_local(i);
            }
        } else {
            st->exp_ns = 0;
            st->deadline_cnt = 0;
        }
    }
    if (pmask & adopted)
        hv_stimer_drain_pending();
    vtimer_arm_earliest();
}

static void hv_prepare_guest_page_write(u64 gpa) {
    LOCK_REQUIRED();
    u32 fr = (u32)(gpa >> 12);
    u8 pi = page_info[fr];
    if (pi & PI_CODE) {
        c->req_a[0] = gpa;
        c->req_a[1] = KILL_STORE;
        __atomic_store_n(&page_info[fr], (u8)(pi & ~PI_CODE), __ATOMIC_RELEASE);
        hostcall(HC_SMC);
        reset_all_return_stacks();
        pi = page_info[fr];
    }
    if (pi & PI_PT) {
        if (!mirror_head[fr]) {
            page_info[fr] = (u8)(pi & ~PI_PT);
        } else {
            for (u32 i = 0; i < 512; i++)
                pt_slot_changed(gpa + (u64)i * 8);
        }
    }
}

static bool hv_setup_hypercall_page_locked(u64 val) {
    LOCK_REQUIRED();
    u64 os_id = __atomic_load_n(&hv_blk->guest_os_id, __ATOMIC_ACQUIRE);
    if (!(val & 1ULL) || !os_id) {
        __atomic_store_n(&hv_blk->hypercall_msr, val & ~1ULL, __ATOMIC_RELEASE);
        return true;
    }
    u64 gpa = val & ~0xFFFULL;
    if (!is_ram(gpa))
        return false;
    hv_prepare_guest_page_write(gpa);
    u8 *pg = (u8 *)RAM(gpa);
    memset(pg, 0, 4096);
    // Standard Intel x86-64 Hyper-V hypercall stub: vmcall; ret
    pg[0] = 0x0F;
    pg[1] = 0x01;
    pg[2] = 0xC1;
    pg[3] = 0xC3;
    __asm__ volatile("dsb ishst" : : : "memory");
    __atomic_store_n(&hv_blk->hypercall_msr, gpa | 1ULL, __ATOMIC_RELEASE);
    return true;
}

static bool hv_setup_hypercall_page(u64 val) {
    mon_lock();
    bool ok = hv_setup_hypercall_page_locked(val);
    mon_unlock();
    return ok;
}

static bool hv_setup_ref_tsc_page_locked(u64 val) {
    LOCK_REQUIRED();
    if (!(val & 1ULL)) {
        u64 old = __atomic_load_n(&hv_blk->ref_tsc_msr, __ATOMIC_ACQUIRE);
        if (old & 1ULL) {
            u64 old_gpa = old & ~0xFFFULL;
            if (is_ram(old_gpa)) {
                HvReferenceTscPage *opg = (HvReferenceTscPage *)RAM(old_gpa);
                __atomic_store_n(&opg->tsc_sequence, 0u, __ATOMIC_RELEASE);
            }
        }
        __atomic_store_n(&hv_blk->ref_tsc_msr, val, __ATOMIC_RELEASE);
        return true;
    }
    u64 gpa = val & ~0xFFFULL;
    if (!is_ram(gpa))
        return false;
    u64 tsc_freq = hv_tsc_freq_hz();
    u64 scale = 0, rem = 0;
    if (!udiv128(10000000ULL, 0, tsc_freq, &scale, &rem))
        return false;
    if (rem * 2 >= tsc_freq)
        scale++;
    i64 off = 0;
    if (c->tsc_offset != 0 || c->tsc_num != 0) {
        u64 now_ns = hv_vm_ns_now();
        u64 cur_ref = now_ns / 100ULL;
        u64 cur_tsc = now_ns + tsc_scale_add(now_ns, c->tsc_num, c->tsc_den) + c->tsc_offset;
        u64 scaled = (u64)(((__uint128_t)cur_tsc * scale) >> 64);
        off = (i64)(cur_ref - scaled);
    }
    hv_prepare_guest_page_write(gpa);
    u8 *raw = (u8 *)RAM(gpa);
    HvReferenceTscPage *pg = (HvReferenceTscPage *)raw;
    __atomic_store_n(&pg->tsc_sequence, 0u, __ATOMIC_RELEASE);
    __asm__ volatile("dsb ishst" : : : "memory");
    memset(raw + 4, 0, 4096 - 4);
    pg->tsc_scale = scale;
    pg->tsc_offset = off;
    u32 seq = hv_blk->tsc_seq + 1;
    if (seq == 0 || seq == 0xFFFFFFFFu)
        seq = 1;
    hv_blk->tsc_seq = seq;
    __asm__ volatile("dsb ishst" : : : "memory");
    __atomic_store_n(&pg->tsc_sequence, seq, __ATOMIC_RELEASE);
    __atomic_store_n(&hv_blk->ref_tsc_msr, val, __ATOMIC_RELEASE);
    return true;
}

static bool hv_setup_ref_tsc_page(u64 val) {
    mon_lock();
    bool ok = hv_setup_ref_tsc_page_locked(val);
    mon_unlock();
    return ok;
}

static bool hv_setup_apic_assist_page(u64 val) {
    if (val & 1ULL) {
        u64 gpa = val & ~0xFFFULL;
        if (!is_ram(gpa))
            return false;
        mon_lock();
        hv_prepare_guest_page_write(gpa);
        *(u32 *)RAM(gpa) = 0; // NO_EOI_REQUIRED = 0; EOI takes the EL1 HV_MSR_EOI fast path
        __asm__ volatile("dsb ishst" : : : "memory");
        mon_unlock();
    }
    __atomic_store_n(&hv_blk->cpu[cpu_index()].apic_assist_msr, val, __ATOMIC_RELEASE);
    return true;
}

static void hv_drain_host_sync_slow(void) {
    u64 seq = __atomic_load_n(&hv_blk->part_sync_seq, __ATOMIC_ACQUIRE);
    u64 done = __atomic_load_n(&hv_blk->part_sync_done_gen, __ATOMIC_ACQUIRE);
    if (seq != done) {
        mon_lock();
        for (;;) {
            u64 s1 = __atomic_load_n(&hv_blk->part_sync_seq, __ATOMIC_ACQUIRE);
            u64 cur_done = __atomic_load_n(&hv_blk->part_sync_done_gen, __ATOMIC_RELAXED);
            if (s1 == cur_done)
                break;
            if (s1 & 1ULL) {
                __asm__ volatile("yield");
                continue;
            }
            u64 g_os = hv_blk->part_sync_gen_os_id;
            u64 g_hc = hv_blk->part_sync_gen_hypercall;
            u64 g_tsc = hv_blk->part_sync_gen_ref_tsc;
            u64 v_os = hv_blk->pending_guest_os_id;
            u64 v_hc = hv_blk->pending_hypercall_msr;
            u64 v_tsc = hv_blk->pending_ref_tsc_msr;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&hv_blk->part_sync_seq, __ATOMIC_ACQUIRE) != s1)
                continue;
            if (g_os > cur_done && g_os <= s1) {
                __atomic_store_n(&hv_blk->guest_os_id, v_os, __ATOMIC_RELEASE);
                if (!v_os) {
                    __atomic_store_n(&hv_blk->hypercall_msr,
                                     __atomic_load_n(&hv_blk->hypercall_msr, __ATOMIC_RELAXED) & ~1ULL,
                                     __ATOMIC_RELEASE);
                }
            }
            if (g_hc > cur_done && g_hc <= s1) {
                me->hv_hc_va_cached = 0;
                me->hv_hc_gpa_cached = 0;
                (void)hv_setup_hypercall_page_locked(v_hc);
            }
            if (g_tsc > cur_done && g_tsc <= s1) {
                if (hv_blk->feat_eax & HV_FEAT_REFERENCE_TSC)
                    (void)hv_setup_ref_tsc_page_locked(v_tsc);
            }
            __atomic_store_n(&hv_blk->part_sync_done_gen, s1, __ATOMIC_RELEASE);
        }
        mon_unlock();
    }
    HvCpuShared *hvc = &hv_blk->cpu[cpu_index()];
    if (__atomic_load_n(&hvc->pending_apic_assist, __ATOMIC_ACQUIRE) != 0) {
        u64 v_aa = hvc->pending_apic_assist_val;
        if (hv_blk->feat_eax & HV_FEAT_APIC_ACCESS)
            (void)hv_setup_apic_assist_page(v_aa);
        __atomic_store_n(&hvc->pending_apic_assist, 0u, __ATOMIC_RELEASE);
    }
}

static void hv_drain_host_sync(void) {
    if (!hv_active())
        return;
    u64 seq = __atomic_load_n(&hv_blk->part_sync_seq, __ATOMIC_ACQUIRE);
    u64 done = __atomic_load_n(&hv_blk->part_sync_done_gen, __ATOMIC_ACQUIRE);
    HvCpuShared *hvc = &hv_blk->cpu[cpu_index()];
    if (__builtin_expect(seq == done && !__atomic_load_n(&hvc->pending_apic_assist, __ATOMIC_ACQUIRE), 1))
        return;
    hv_drain_host_sync_slow();
}

static bool hv_rdmsr(u32 m, u64 *v) {
    hv_drain_host_sync();
    u32 feat = hv_blk->feat_eax;
    HvCpuShared *hvc = &hv_blk->cpu[cpu_index()];
    switch (m) {
        case HV_MSR_GUEST_OS_ID:
            *v = __atomic_load_n(&hv_blk->guest_os_id, __ATOMIC_ACQUIRE);
            return true;
        case HV_MSR_HYPERCALL:
            *v = __atomic_load_n(&hv_blk->hypercall_msr, __ATOMIC_ACQUIRE);
            return true;
        case HV_MSR_VP_INDEX:
            if (!(feat & HV_FEAT_VP_INDEX))
                return false;
            hvc->stat_msr_vp_index++;
            *v = cpu_index();
            return true;
        case HV_MSR_VP_RUNTIME: {
            if (!(feat & HV_FEAT_VP_RUNTIME))
                return false;
            hv_stimer_sync_reset();
            u64 now_ns = hv_vm_ns_now();
            u64 sleep_ns = (me->hlt_sleep_ticks * 125ULL) / 3ULL;
            u64 active_100ns = now_ns > sleep_ns ? ((now_ns - sleep_ns) / 100ULL) : 0ULL;
            if (active_100ns < me->vp_runtime_last)
                active_100ns = me->vp_runtime_last;
            else
                me->vp_runtime_last = active_100ns;
            *v = active_100ns;
            return true;
        }
        case HV_MSR_TIME_REF_COUNT:
            if (!(feat & HV_FEAT_TIME_REF_COUNT))
                return false;
            hvc->stat_msr_time_ref++;
            *v = hv_vm_ns_now() / 100ULL;
            return true;
        case HV_MSR_REFERENCE_TSC:
            if (!(feat & HV_FEAT_REFERENCE_TSC))
                return false;
            *v = __atomic_load_n(&hv_blk->ref_tsc_msr, __ATOMIC_ACQUIRE);
            return true;
        case HV_MSR_TSC_FREQUENCY:
            if (!(feat & HV_FEAT_ACCESS_FREQ_MSRS))
                return false;
            *v = hv_tsc_freq_hz();
            return true;
        case HV_MSR_APIC_FREQUENCY:
            if (!(feat & HV_FEAT_ACCESS_FREQ_MSRS))
                return false;
            *v = 1000000000ULL;
            return true;
        case HV_MSR_EOI:
            return false; // Write-only per TLFS
        case HV_MSR_ICR:
            if (!(feat & HV_FEAT_APIC_ACCESS))
                return false;
            hvc->stat_msr_icr_r++;
            *v = ((u64)c->apic_icr_hi << 32) | c->apic_icr_lo;
            return true;
        case HV_MSR_TPR:
            if (!(feat & HV_FEAT_APIC_ACCESS))
                return false;
            hvc->stat_msr_tpr_r++;
            *v = c->apic_tpr;
            return true;
        case HV_MSR_APIC_ASSIST_PAGE:
            if (!(feat & HV_FEAT_APIC_ACCESS))
                return false;
            *v = __atomic_load_n(&hvc->apic_assist_msr, __ATOMIC_ACQUIRE);
            return true;
        default:
            if (c->hybrid) {
                if (((m >= HV_MSR_SCONTROL && m <= HV_MSR_EOM) ||
                     (m >= HV_MSR_SINT0 && m <= HV_MSR_SINT15)) &&
                    (feat & HV_FEAT_SYNIC)) {
                    c->req_a[0] = m;
                    hostcall(HC_RDMSR);
                    *v = c->req_r[0];
                    return !c->req_r[1];
                }
                if (m >= HV_MSR_STIMER0_CONFIG && m <= HV_MSR_STIMER3_COUNT &&
                    (feat & HV_FEAT_SYNTIMERS)) {
                    hv_stimer_sync_reset();
                    int idx = (int)((m - HV_MSR_STIMER0_CONFIG) / 2u);
                    bool is_count = ((m - HV_MSR_STIMER0_CONFIG) & 1u) != 0;
                    if (me->stimer[idx].fast_owned) {
                        hv_stimer_check();
                        *v = is_count ? me->stimer[idx].count : me->stimer[idx].config;
                        return true;
                    }
                    c->req_a[0] = m;
                    hostcall(HC_RDMSR);
                    *v = c->req_r[0];
                    return !c->req_r[1];
                }
            }
            return false;
    }
}

static bool hv_wrmsr(u32 m, u64 v) {
    hv_drain_host_sync();
    u32 feat = hv_blk->feat_eax;
    HvCpuShared *hvc = &hv_blk->cpu[cpu_index()];
    switch (m) {
        case HV_MSR_GUEST_OS_ID:
            hvc->stat_msr_guest_os_id_w++;
            mon_lock();
            __atomic_store_n(&hv_blk->guest_os_id, v, __ATOMIC_RELEASE);
            if (!v)
                __atomic_store_n(&hv_blk->hypercall_msr,
                                 __atomic_load_n(&hv_blk->hypercall_msr, __ATOMIC_RELAXED) & ~1ULL,
                                 __ATOMIC_RELEASE);
            mon_unlock();
            return true;
        case HV_MSR_HYPERCALL:
            hvc->stat_msr_hypercall_w++;
            return hv_setup_hypercall_page(v);
        case HV_MSR_REFERENCE_TSC:
            if (!(feat & HV_FEAT_REFERENCE_TSC))
                return false;
            hvc->stat_msr_ref_tsc_w++;
            return hv_setup_ref_tsc_page(v);
        case HV_MSR_EOI: {
            if (!(feat & HV_FEAT_APIC_ACCESS))
                return false;
            hvc->stat_msr_eoi++;
            if (c->apic_enabled || !c->hybrid) {
                vapic_write_reg(0xB0, (u32)v, false);
                hvc->stat_msr_eoi_fast++;
            } else {
                bool fast = false;
                hybrid_apic_eoi_fast(&fast);
                if (fast)
                    hvc->stat_msr_eoi_fast++;
            }
            return true;
        }
        case HV_MSR_ICR: {
            if (!(feat & HV_FEAT_APIC_ACCESS))
                return false;
            hvc->stat_msr_icr_w++;
            u32 lo = (u32)v;
            u32 hi = (u32)(v >> 32);
            c->apic_icr_hi = hi;
            c->apic_icr_lo = lo & ~0x1000u; // delivery status always idle
            if (c->apic_enabled || !c->hybrid) {
                vapic_write_reg(0x310, hi, false);
                vapic_write_reg(0x300, lo, false);
            } else {
                c->req_a[0] = ((u64)hi << 32) | lo;
                hostcall(HC_APIC_ICR);
            }
            return true;
        }
        case HV_MSR_TPR:
            if (!(feat & HV_FEAT_APIC_ACCESS))
                return false;
            hvc->stat_msr_tpr_w++;
            if (c->apic_enabled || !c->hybrid)
                vapic_write_reg(0x80, (u32)v, false);
            else
                hybrid_write_tpr((u32)v);
            return true;
        case HV_MSR_APIC_ASSIST_PAGE:
            if (!(feat & HV_FEAT_APIC_ACCESS))
                return false;
            hvc->stat_msr_apic_assist_w++;
            return hv_setup_apic_assist_page(v);
        default:
            if (c->hybrid) {
                if ((m == HV_MSR_SCONTROL || m == HV_MSR_SIEFP ||
                     m == HV_MSR_SIMP || m == HV_MSR_EOM ||
                     (m >= HV_MSR_SINT0 && m <= HV_MSR_SINT15)) &&
                    (feat & HV_FEAT_SYNIC)) {
                    if (m == HV_MSR_EOM)
                        hv_stimer_drain_pending();
                    c->req_a[0] = m;
                    c->req_a[1] = v;
                    hostcall(HC_WRMSR);
                    if (!c->req_r[1]) {
                        if (m == HV_MSR_SIMP) {
                            me->hv_synic_simp = v;
                            me->hv_synic_simp_valid = true;
                            if (v & HV_SIMP_ENABLE)
                                hv_stimer_drain_pending();
                        } else if (m >= HV_MSR_SINT0 && m <= HV_MSR_SINT15) {
                            u32 s = m - HV_MSR_SINT0;
                            me->hv_synic_sint[s] = v;
                            me->hv_synic_sint_valid_mask |= (1u << s);
                            if (!(v & HV_SINT_MASKED))
                                hv_stimer_drain_pending();
                        } else if (m == HV_MSR_SCONTROL && (v & 1ULL)) {
                            hv_stimer_drain_pending();
                        }
                    }
                    return !c->req_r[1];
                }
                if (m >= HV_MSR_STIMER0_CONFIG && m <= HV_MSR_STIMER3_COUNT &&
                    (feat & HV_FEAT_SYNTIMERS)) {
                    hv_stimer_sync_reset();
                    int idx = (int)((m - HV_MSR_STIMER0_CONFIG) / 2u);
                    bool is_count = ((m - HV_MSR_STIMER0_CONFIG) & 1u) != 0;
                    HvFastStimer *st = &me->stimer[idx];
                    if (!is_count) {
                        if ((v & HV_STIMER_CFG_DIRECT_MODE) &&
                            !(hv_blk->feat_edx & HV_FEAT_STIMER_DIRECT_EDX)) {
                            return false;
                        }
                        u64 v_masked = v & HV_STIMER_CFG_VALID_MASK;
                        if (st->fast_owned) {
                            if (v_masked == 0) {
                                st->config = 0;
                                st->exp_ns = 0;
                                st->deadline_cnt = 0;
                                st->msg_pending = false;
                                st->pending_exp_time = 0;
                                vtimer_arm_earliest();
                                return true;
                            }
                            if (hv_fast_stimer_cfg_ready(v_masked)) {
                                st->msg_pending = false;
                                st->pending_exp_time = 0;
                                st->config = v_masked;
                                if (!(st->config & HV_STIMER_CFG_DIRECT_MODE))
                                    hv_synic_ensure_cached((u32)((st->config >> 16) & 0xFu));
                                if (st->config & HV_STIMER_CFG_ENABLE) {
                                    hv_stimer_arm_local(idx);
                                } else {
                                    st->exp_ns = 0;
                                    st->deadline_cnt = 0;
                                    vtimer_arm_earliest();
                                }
                                return true;
                            }
                            hv_stimer_flush_one_to_host(idx);
                            st->checked_host_cfg = (c->apic_enabled != 0);
                        } else if (v_masked != 0 && hv_fast_stimer_cfg_ready(v_masked)) {
                            if (!(v_masked & HV_STIMER_CFG_DIRECT_MODE))
                                hv_synic_ensure_cached((u32)((v_masked >> 16) & 0xFu));
                            // One-time handoff from QEMU: read any pre-written COUNT and disarm QEMU QEMUTimer.
                            c->req_a[0] = HV_MSR_STIMER0_COUNT + (u32)idx * 2u;
                            hostcall(HC_RDMSR);
                            st->count = c->req_r[1] ? 0ULL : c->req_r[0];
                            c->req_a[0] = m;
                            c->req_a[1] = 0;
                            hostcall(HC_WRMSR);
                            st->fast_owned = true;
                            st->checked_host_cfg = true;
                            st->config = v_masked;
                            if (st->config & HV_STIMER_CFG_ENABLE) {
                                hv_stimer_arm_local(idx);
                            } else {
                                st->exp_ns = 0;
                                st->deadline_cnt = 0;
                                vtimer_arm_earliest();
                            }
                            return true;
                        } else {
                            // Host config is known not fast-claimable (or disabled); avoid
                            // per-COUNT HC_RDMSR(CONFIG) probes while APIC is already active.
                            st->checked_host_cfg = (v_masked == 0 || c->apic_enabled != 0);
                        }
                    } else {
                        if (!st->fast_owned && !st->checked_host_cfg && hv_fast_stimer_base_ready()) {
                            // Reclaim STIMER initialized in TCG/early boot or after a host flush.
                            u32 cfg_msr = HV_MSR_STIMER0_CONFIG + (u32)idx * 2u;
                            c->req_a[0] = cfg_msr;
                            hostcall(HC_RDMSR);
                            st->checked_host_cfg = true;
                            if (!c->req_r[1]) {
                                u64 hcfg = c->req_r[0] & HV_STIMER_CFG_VALID_MASK;
                                if (hcfg != 0 && hv_fast_stimer_cfg_ready(hcfg)) {
                                    if (!(hcfg & HV_STIMER_CFG_DIRECT_MODE))
                                        hv_synic_ensure_cached((u32)((hcfg >> 16) & 0xFu));
                                    c->req_a[0] = cfg_msr;
                                    c->req_a[1] = 0;
                                    hostcall(HC_WRMSR);
                                    st->config = hcfg;
                                    st->fast_owned = true;
                                }
                            }
                        }
                        if (st->fast_owned) {
                            if (!hv_fast_stimer_cfg_ready(st->config)) {
                                hv_stimer_flush_one_to_host(idx);
                            } else {
                                st->count = v;
                                if (v == 0) {
                                    st->config &= ~HV_STIMER_CFG_ENABLE;
                                    st->exp_ns = 0;
                                    st->deadline_cnt = 0;
                                    st->msg_pending = false;
                                    st->pending_exp_time = 0;
                                    vtimer_arm_earliest();
                                } else {
                                    if (st->config & HV_STIMER_CFG_AUTOENABLE)
                                        st->config |= HV_STIMER_CFG_ENABLE;
                                    if (st->config & HV_STIMER_CFG_ENABLE) {
                                        st->msg_pending = false;
                                        st->pending_exp_time = 0;
                                        hv_stimer_arm_local(idx);
                                    }
                                }
                                return true;
                            }
                        }
                    }
                    c->req_a[0] = m;
                    c->req_a[1] = v;
                    hostcall(HC_WRMSR);
                    return !c->req_r[1];
                }
            }
            return false; // Read-only or unadvertised Hyper-V MSR -> #GP(0)
    }
}

static bool try_hv_vmcall(u64 rip) {
    if (!hv_active() || c->cpl != 0)
        return false;
    hv_drain_host_sync();
    u64 hc_msr = __atomic_load_n(&hv_blk->hypercall_msr, __ATOMIC_ACQUIRE);
    if (!(hc_msr & 1ULL))
        return false;
    u64 hc_gpa = hc_msr & ~0xFFFULL;
    bool is_vmcall = false;
    if (me->hv_hc_va_cached == rip && me->hv_hc_gpa_cached == hc_gpa && (rip & 0xFFFULL) <= 0xFFCu) {
        u32 insn = *(const u32 *)RAM(hc_gpa + (rip & 0xFFFULL));
        if ((insn & 0x00FFFFFFu) == 0x00C1010Fu)
            is_vmcall = true;
    }
    if (!is_vmcall) {
        Walk w = x86_walk(c->cr3, rip, 16, false);
        if (!w.ok || !is_ram(w.gpa))
            return false;
        u8 b[3];
        if ((w.gpa & 0xFFFULL) <= 0xFFDu) {
            const u8 *p = (const u8 *)RAM(w.gpa);
            b[0] = p[0];
            b[1] = p[1];
            b[2] = p[2];
        } else if (!guest_read(rip, b, 3, 0)) {
            return false;
        }
        if (b[0] != 0x0F || b[1] != 0x01 || b[2] != 0xC1)
            return false;
        if ((w.gpa & ~0xFFFULL) == hc_gpa && (w.gpa & 0xFFFULL) <= 0xFFCu) {
            me->hv_hc_va_cached = rip;
            me->hv_hc_gpa_cached = hc_gpa;
        }
    }

    bool leg32 = is_legacy32();
    // Hyper-V TLFS 3.3: 64-bit uses RCX (ctrl), RDX (input GPA), RAX (result);
    // 32-bit uses EDX:EAX (ctrl), EBX:ECX (input GPA), EDX:EAX (result).
    u64 in_ctrl = leg32 ? (((u64)(u32)c->x[2] << 32) | (u32)c->x[0]) : c->x[1];
    u64 in_param = leg32 ? (((u64)(u32)c->x[3] << 32) | (u32)c->x[1]) : c->x[2];
    u32 code = (u32)(in_ctrl & 0xFFFFu);
    bool fast = ((in_ctrl >> 16) & 1u) != 0;
    u32 var_head = (u32)((in_ctrl >> 17) & 0x3FFu);
    u32 rep_count = (u32)((in_ctrl >> 32) & 0xFFFu);
    u32 rep_start = (u32)((in_ctrl >> 48) & 0xFFFu);
    HvCpuShared *hvc = &hv_blk->cpu[cpu_index()];
    u64 result = HV_STATUS_INVALID_HYPERCALL_CODE;

    if (in_ctrl & 0xF000F000F8000000ULL) {
        result = HV_STATUS_INVALID_HYPERCALL_INPUT;
    } else {
        switch (code) {
            case HVCALL_NOTIFY_LONG_SPIN_WAIT:
                if (rep_count != 0 || rep_start != 0 || var_head != 0) {
                    result = HV_STATUS_INVALID_HYPERCALL_INPUT;
                    break;
                }
                if (!fast) {
                    if (in_param & 7ULL) {
                        result = HV_STATUS_INVALID_ALIGNMENT;
                        break;
                    }
                    if (!is_ram(in_param)) {
                        result = HV_STATUS_INVALID_PARAMETER;
                        break;
                    }
                }
                hvc->stat_hc_spinwait++;
                __asm__ volatile("yield");
                if (smp) {
                    c->req_a[0] = 0;
                    c->req_a[1] = 0;
                    c->req_a[2] = 0;
                    hostcall(HC_YIELD);
                }
                result = HV_STATUS_SUCCESS;
                break;
            case HVCALL_FLUSH_VIRTUAL_ADDRESS_SPACE:
            case HVCALL_FLUSH_VIRTUAL_ADDRESS_SPACE_EX:
                if (rep_count != 0 || rep_start != 0 ||
                    (code == HVCALL_FLUSH_VIRTUAL_ADDRESS_SPACE && var_head != 0)) {
                    result = HV_STATUS_INVALID_HYPERCALL_INPUT;
                    break;
                }
                if (!fast) {
                    if (in_param & 7ULL) {
                        result = HV_STATUS_INVALID_ALIGNMENT;
                        break;
                    }
                    if (!is_ram(in_param)) {
                        result = HV_STATUS_INVALID_PARAMETER;
                        break;
                    }
                }
                // Shadow page tables stay synchronously coherent via PI_PT write-protection + tlbi vae1is/aside1is;
                // drain any pending DMA/TCG page-table notes and ensure inner-shareable TLBI visibility.
                if (c->hybrid)
                    notes_drain();
                __asm__ volatile("dsb ish" : : : "memory");
                if (code == HVCALL_FLUSH_VIRTUAL_ADDRESS_SPACE)
                    hvc->stat_hc_flush_space++;
                else
                    hvc->stat_hc_flush_space_ex++;
                result = HV_STATUS_SUCCESS;
                break;
            case HVCALL_FLUSH_VIRTUAL_ADDRESS_LIST:
            case HVCALL_FLUSH_VIRTUAL_ADDRESS_LIST_EX:
                if (rep_count == 0 || rep_start >= rep_count ||
                    (code == HVCALL_FLUSH_VIRTUAL_ADDRESS_LIST && var_head != 0)) {
                    result = HV_STATUS_INVALID_HYPERCALL_INPUT;
                    break;
                }
                if (!fast) {
                    if (in_param & 7ULL) {
                        result = HV_STATUS_INVALID_ALIGNMENT;
                        break;
                    }
                    if (!is_ram(in_param)) {
                        result = HV_STATUS_INVALID_PARAMETER;
                        break;
                    }
                }
                if (c->hybrid)
                    notes_drain();
                __asm__ volatile("dsb ish" : : : "memory");
                if (code == HVCALL_FLUSH_VIRTUAL_ADDRESS_LIST)
                    hvc->stat_hc_flush_list++;
                else
                    hvc->stat_hc_flush_list_ex++;
                hvc->stat_hc_flush_gva_reps += (u64)(rep_count - rep_start);
                // TLFS 3.6.2: RepsCompleted (bits 43:32) equals total rep_count on full completion.
                result = ((u64)rep_count << 32) | HV_STATUS_SUCCESS;
                break;
            default:
                hvc->stat_hc_unknown++;
                hvc->last_unknown_code = in_ctrl;
                result = HV_STATUS_INVALID_HYPERCALL_CODE;
                break;
        }
    }
    if (leg32) {
        c->x[0] = (u32)result;
        c->x[2] = (u32)(result >> 32);
    } else {
        c->x[0] = result;
    }
    c->elr = translate_here(rip + 3, 0, 0, false);
    return true;
}

// The MSRs that live here in hybrid mode. Everything else, including the APIC's and the TSC's, is QEMU's.
static bool msr_is_monitors(u32 m) {
    return m == MSR_EFER || m == MSR_STAR || m == MSR_LSTAR || m == MSR_CSTAR || m == MSR_SFMASK || m == MSR_FS || m == MSR_GS || m == MSR_KGS || m == MSR_TSC_AUX || m == MSR_SYSENTER_CS || m == MSR_SYSENTER_ESP || m == MSR_SYSENTER_EIP;
}

static bool msr_is_hv_range(u32 m) {
    return hv_active() && m >= 0x40000000u && m <= 0x400001FFu;
}

static bool msr_is_spec_read(u32 m) {
    return (m == 0x10au || m == 0x48u || m == 0x49u) && c->msr_arch_capabilities != 0;
}

static bool msr_is_spec_write(u32 m) {
    return (m == 0x48u || m == 0x49u || m == 0x10au) && c->msr_arch_capabilities != 0;
}

// Read-only thermal, RAPL, C-state residency, and perf-limit MSRs that return 0 in QEMU TCG.
// Handled directly in EL1 (with CPL==0 enforced) to avoid HC_RDMSR exits from monitoring tools.
static bool msr_is_zero_read(u32 m) {
    switch (m) {
        case 0x17u:  // IA32_PLATFORM_ID
        case 0x199u: // IA32_PERF_CTL
        case 0x19Cu: // IA32_THERM_STATUS
        case 0x1A2u: // MSR_TEMPERATURE_TARGET
        case 0x1B1u: // IA32_PACKAGE_THERM_STATUS
        case 0x1B2u: // IA32_PACKAGE_THERM_INTERRUPT
        case 0x1D9u: // IA32_DEBUGCTL
        case 0x3F8u: // PKG_C3_RESIDENCY
        case 0x3F9u: // PKG_C6_RESIDENCY
        case 0x3FAu: // PKG_C7_RESIDENCY
        case 0x3FCu: // CORE_C3_RESIDENCY
        case 0x3FDu: // CORE_C6_RESIDENCY
        case 0x3FEu: // CORE_C7_RESIDENCY
        case 0x606u: // MSR_RAPL_POWER_UNIT
        case 0x60Du: // PKG_C2_RESIDENCY
        case 0x610u: // MSR_PKG_POWER_LIMIT
        case 0x611u: // MSR_PKG_ENERGY_STATUS
        case 0x614u: // MSR_PKG_POWER_INFO
        case 0x615u: // MSR_PKG_PERF_STATUS
        case 0x619u: // MSR_DRAM_ENERGY_STATUS
        case 0x61Du: // MSR_DRAM_POWER_INFO
        case 0x621u: // MSR_PKG_CST_CONFIG_CONTROL
        case 0x630u: // PKG_C8_RESIDENCY
        case 0x631u: // PKG_C9_RESIDENCY
        case 0x632u: // PKG_C10_RESIDENCY
        case 0x638u: // MSR_PP0_POWER_LIMIT
        case 0x639u: // MSR_PP0_ENERGY_STATUS
        case 0x641u: // MSR_PP1_ENERGY_STATUS
        case 0x690u: // MSR_CORE_PERF_LIMIT_REASONS
        case 0x6B0u: // MSR_RING_PERF_LIMIT_REASONS
        case 0x770u: // IA32_PM_ENABLE
            return true;
        default:
            return false;
    }
}

// Returns true when CPUID(leaf, ECX) may depend on ECX (subleaf) under Intel SDM, AMD APM,
// or QEMU cpu_x86_cpuid() (including out-of-range leaves that clamp to env->cpuid_level).
// Returns false only for architectural leaves guaranteed independent of ECX so EL1
// cpuid_cache normalizes their cache key to subleaf=0 across varying guest ECX.
static bool cpuid_leaf_uses_subleaf(uint32_t leaf) {
    switch (leaf) {
        case 0x00u: // Max basic leaf & vendor ID
        case 0x01u: // Version info & feature flags
        case 0x02u: // TLB/cache/prefetch descriptors
        case 0x03u: // Processor serial number
        case 0x05u: // MONITOR/MWAIT
        case 0x06u: // Thermal & power management
        case 0x08u: // Reserved
        case 0x09u: // Direct cache access
        case 0x0Cu: // Reserved
        case 0x0Eu: // Reserved
        case 0x11u: // Reserved
        case 0x13u: // Reserved
        case 0x15u: // TSC & nominal core crystal clock
        case 0x16u: // Processor frequency info
        case 0x80000000u: // Max extended leaf & vendor ID
        case 0x80000001u: // Extended feature flags
        case 0x80000002u: // Processor brand string 0
        case 0x80000003u: // Processor brand string 1
        case 0x80000004u: // Processor brand string 2
        case 0x80000005u: // L1 cache & TLB info
        case 0x80000006u: // L2/L3 cache & TLB info
        case 0x80000007u: // APM / invariant TSC
        case 0x80000008u: // Physical/virtual address sizes
            return false;
        default:
            // Conservative: all subleaf leaves (0x4, 0x7, 0xA, 0xB, 0xD, 0xF, 0x10, 0x12,
            // 0x14, 0x17, 0x18, 0x1B, 0x1D, 0x1E, 0x1F, 0x20, 0x23, 0x24, 0x29, 0x8000001D,
            // 0x80000020, 0x80000022, 0x80000026), hypervisor 0x4xxxxxxx, and out-of-range
            // leaves (which QEMU clamps to env->cpuid_level) preserve raw ECX.
            return true;
    }
}

static bool rdmsr(u32 m, u64 *v) {
    if (msr_is_hv_range(m))
        return hv_rdmsr(m, v);
    switch (m) {
        case MSR_EFER:
            *v = c->efer;
            return true;
        case MSR_STAR:
            *v = c->star;
            return true;
        case MSR_LSTAR:
            *v = c->lstar;
            return true;
        case MSR_CSTAR:
            *v = c->cstar;
            return true;
        case MSR_SFMASK:
            *v = c->sfmask;
            return true;
        case MSR_FS:
            *v = c->x[R_FS];
            return true;
        case MSR_GS:
            *v = c->x[R_GS];
            return true;
        case MSR_KGS:
            *v = c->kernel_gs_base;
            return true;
        case MSR_TSC_AUX:
            *v = c->tsc_aux;
            return true;
        case MSR_SYSENTER_CS:
            *v = c->sysenter_cs;
            return true;
        case MSR_SYSENTER_ESP:
            *v = c->sysenter_esp;
            return true;
        case MSR_SYSENTER_EIP:
            *v = c->sysenter_eip;
            return true;
        case MSR_TSC:
            *v = tsc_now();
            return true;
        case MSR_APIC_BASE:
            *v = c->apic_base | (c->apic_enabled ? 1ULL << 11 : 0) | 1ULL << 8;
            return true;
        case MSR_TSC_DEADLINE:
            *v = c->apic_tsc_deadline;
            return true;
        case 0x10au: // MSR_IA32_ARCH_CAPABILITIES
            if (c->msr_arch_capabilities != 0) {
                *v = c->msr_arch_capabilities;
                return true;
            }
            break;
        case 0x48u: // MSR_IA32_SPEC_CTRL
            if (c->msr_arch_capabilities != 0) {
                *v = c->msr_spec_ctrl;
                return true;
            }
            break;
        case 0x49u: // MSR_IA32_PRED_CMD: write-only
            if (c->msr_arch_capabilities != 0)
                return false;
            break;
    }
    c->req_a[0] = m;
    hostcall(HC_RDMSR);
    *v = c->req_r[0];
    return !c->req_r[1];
}

static bool wrmsr(u32 m, u64 v) {
    if (msr_is_hv_range(m))
        return hv_wrmsr(m, v);
    switch (m) {
        case MSR_EFER: {
            u64 changed = c->efer ^ v;
            // LMA (bit 10) is hardware-maintained read-only; LME (bit 8) changes while CR0.PG=1 are rejected before wrmsr.
            c->efer = (v & ~(1ULL << 10)) | (c->efer & (1ULL << 10));
            if (changed & (1ULL << 11)) {
                mon_lock();
                shadow_drop_all();
                mon_unlock();
            }
            return true;
        }
        case MSR_STAR:
            c->star = v;
            return true;
        case MSR_LSTAR:
            c->lstar = v;
            return true;
        case MSR_CSTAR:
            c->cstar = v;
            return true;
        case MSR_SFMASK:
            c->sfmask = v;
            return true;
        case MSR_FS:
            c->x[R_FS] = v;
            return true;
        case MSR_GS:
            c->x[R_GS] = v;
            return true;
        case MSR_KGS:
            c->kernel_gs_base = v;
            return true;
        case MSR_TSC_AUX:
            if (v >> 32)
                return false; // bits 63:32 are reserved: #GP(0), SDM volume 4 table 2-2. QEMU's TCG takes them, so one written there can still come back
            c->tsc_aux = v;
            return true;
        case MSR_SYSENTER_CS:
            c->sysenter_cs = v;
            return true;
        case MSR_SYSENTER_ESP:
            c->sysenter_esp = v;
            return true;
        case MSR_SYSENTER_EIP:
            c->sysenter_eip = v;
            return true;
        case MSR_APIC_BASE:
            c->apic_base = v & 0xFFFFF000ULL;
            c->apic_enabled = (v >> 11) & 1;
            return true;
        case 0x48u: // MSR_IA32_SPEC_CTRL (IBRS | STIBP | SSBD | BHI_DIS_S)
            if (c->msr_arch_capabilities != 0) {
                if (v & ~0x407ULL)
                    return false;
                c->msr_spec_ctrl = v;
                return true;
            }
            break;
        case 0x49u: // MSR_IA32_PRED_CMD (IBPB): write-only fast NOP in EL1
            if (c->msr_arch_capabilities != 0) {
                if (v & ~1ULL)
                    return false;
                return true;
            }
            break;
        case 0x10au: // MSR_IA32_ARCH_CAPABILITIES: read-only
            if (c->msr_arch_capabilities != 0)
                return false;
            break;
        case MSR_TSC_DEADLINE: {
            c->apic_tsc_deadline = v;
            if (((c->apic_lvt_timer >> 17) & 3) == 2) {
                u64 now = tsc_now();
                c->apic_deadline_cnt = !v ? 0 : apic_cnt() + (v > now ? (v - now) * 3 / 125 : 0) + 1;
                apic_timer_arm();
            }
            return true;
        }
    }
    c->req_a[0] = m;
    c->req_a[1] = v;
    hostcall(HC_WRMSR);
    return !c->req_r[1];
}

// FPCR: RMode from MXCSR.RC, FZ, FIZ from DAZ, and always AH and NEP.
static void mxcsr_apply(u32 v) {
    static const u8 rc_map[4] = {0, 2, 1, 3};
    u64 fpcr = 2 | 4;
    if (v & 0x40)
        fpcr |= 1;
    if (v & 0x8000)
        fpcr |= 1ULL << 24;
    fpcr |= (u64)rc_map[(v >> 13) & 3] << 22;
    WSR(S3_3_C4_C4_0, fpcr);
    u64 fpsr = 0;
    if (v & 1)
        fpsr |= 1;
    if (v & 4)
        fpsr |= 2;
    if (v & 8)
        fpsr |= 4;
    if (v & 16)
        fpsr |= 8;
    if (v & 32)
        fpsr |= 16;
    if (v & 2)
        fpsr |= 128;
    WSR(S3_3_C4_C4_1, fpsr);
    c->mxcsr = v & 0xFFC0;
    x87_fast_sync();
}

static u32 mxcsr_read(void) {
    u64 s = RSR(S3_3_C4_C4_1);
    u32 v = c->mxcsr;
    if (s & 1)
        v |= 1;
    if (s & 2)
        v |= 4;
    if (s & 4)
        v |= 8;
    if (s & 8)
        v |= 16;
    if (s & 16)
        v |= 32;
    if (s & 128)
        v |= 2;
    return v;
}

// CR0.TS: lazy FP switching in a real kernel relies on #NM. FPEN traps EL0's SIMD to EL1, whichever x86 instruction it belongs to.
static void fp_trap_sync(void) {
    WSR(cpacr_el1, (c->cr0 & 8) ? 1ULL << 20 : 3ULL << 20);
    __asm__ volatile("isb");
}

// Reads the flags as data for a helper; PF and AF stay in their lazy form.
static inline u64 cur_nzcv(void) { return c->spsr & (0xFULL << 28); }
#define NZCV_N (1ULL << 31)
#define NZCV_Z (1ULL << 30)
#define NZCV_C (1ULL << 29)
#define NZCV_V (1ULL << 28)

// Result flags from a value at a width: N, Z, PF. CF and OF supplied, AF as given.
static void helper_flags(u64 r, u32 size, bool cf, bool of) {
    u64 nz = 0;
    u32 bits = size * 8;
    u64 mask = bits == 64 ? ~0ULL : (1ULL << bits) - 1;
    r &= mask;
    if (r >> (bits - 1))
        nz |= NZCV_N;
    if (!r)
        nz |= NZCV_Z;
    if (!cf)
        nz |= NZCV_C;
    if (of)
        nz |= NZCV_V;
    c->x[R_S2] = nz;
    c->x[R_S3] = r;
    c->x[R_S4] = r; // AF is undefined for these operations; report 0
}

static void helper_keep_flags(void) {
    c->x[R_S2] = cur_nzcv();
    c->x[R_S3] = c->x[R_PF];
    c->x[R_S4] = c->x[R_AF];
}

// pcmpistri, for any imm8. Arguments as an element of a, of b, are bytes or words, signed or not; the strings end at their first zero.
static void h_pcmpistri(void) {
    u64 a[2] = {c->x[R_S0], c->x[R_S1]}, b[2] = {c->x[R_S2], c->x[R_S3]};
    u64 ctrl = c->x[R_S4];
    u32 imm = (u32)(ctrl & 0xffu);
    bool explicit_len = (ctrl & 0x100u) != 0;
    bool return_mask = (ctrl & 0x200u) != 0;
    bool len64 = (ctrl & 0x400u) != 0;
    u32 words = imm & 1, n = words ? 8 : 16, agg = (imm >> 2) & 3, la = n, lb = n, res = 0;
    u32 bits = words ? 16 : 8, sign = imm & 2;
    int ea[16], eb[16];
    for (u32 i = n; i-- > 0;) {
        u32 x = (u32)(a[i * bits / 64] >> (i * bits % 64)) & ((1u << bits) - 1), y = (u32)(b[i * bits / 64] >> (i * bits % 64)) & ((1u << bits) - 1);
        if (!explicit_len) {
            if (!x)
                la = i;
            if (!y)
                lb = i;
        }
        ea[i] = sign ? (int)(x << (32 - bits)) >> (32 - bits) : (int)x;
        eb[i] = sign ? (int)(y << (32 - bits)) >> (32 - bits) : (int)y;
    }
    if (explicit_len) {
        i64 ra = len64 ? (i64)c->x[0] : (i64)(int32_t)c->x[0];
        i64 rb = len64 ? (i64)c->x[2] : (i64)(int32_t)c->x[2];
        u64 ua = ra < 0 ? (u64)0 - (u64)ra : (u64)ra;
        u64 ub = rb < 0 ? (u64)0 - (u64)rb : (u64)rb;
        la = ua < n ? (u32)ua : n;
        lb = ub < n ? (u32)ub : n;
    }
    for (u32 j = 0; j < n; j++) {
        bool hit = false;
        if (agg == 0) {
            for (u32 i = 0; i < la && j < lb; i++)
                hit = hit || ea[i] == eb[j];
        } else if (agg == 1) {
            for (u32 i = 0; i + 1 < la && j < lb; i += 2)
                hit = hit || (ea[i] <= eb[j] && eb[j] <= ea[i + 1]);
        } else if (agg == 2) {
            hit = j >= la || j >= lb ? j >= la && j >= lb : ea[j] == eb[j];
        } else {
            hit = true;
            for (u32 i = 0, k = j; i < n - j && i < la && hit; i++, k++)
                hit = k < lb && ea[i] == eb[k];
        }
        if (hit)
            res |= 1u << j;
    }
    u32 all = (1u << n) - 1, valid = (1u << lb) - 1;
    u32 polarity = (imm >> 4) & 3;
    if (polarity == 1)
        res ^= all;
    else if (polarity == 3)
        res ^= valid;
    if (return_mask) {
        if (imm & 0x40) {
            u64 lo = 0, hi = 0;
            u64 fill = words ? 0xffffULL : 0xffULL;
            for (u32 j = 0; j < n; j++) {
                if ((res >> j) & 1u) {
                    u32 bitpos = j * bits;
                    if (bitpos < 64)
                        lo |= fill << bitpos;
                    else
                        hi |= fill << (bitpos - 64);
                }
            }
            c->x[R_S0] = lo;
            c->x[R_S1] = hi;
        } else {
            c->x[R_S0] = res;
            c->x[R_S1] = 0;
        }
    } else {
        c->x[R_S0] = res ? ((imm & 0x40) ? 31 - (u32)__builtin_clz(res) : (u32)__builtin_ctz(res)) : n;
    }
    c->x[R_S2] = (lb < n ? NZCV_Z : 0) | (la < n ? NZCV_N : 0) | (res ? 0 : NZCV_C) | ((res & 1) ? NZCV_V : 0); // C holds CF inverted
    c->x[R_S3] = 1; // PF and AF clear
    c->x[R_S4] = 1;
}

static void count_shift_helper(u64 descriptor, u64 count) {
    if (!c->profile_shift_helpers)
        return;
    u32 size = (u32)(descriptor >> 8) & 0xff, width;
    switch (size) {
        case 1: width = 0; break;
        case 2: width = 1; break;
        case 4: width = 2; break;
        case 8: width = 3; break;
        default: c->stat_shift_helpers_unclassified++; return;
    }
    u64 allowed = 7 | (0xffULL << 8) | SHIFT_HELPER_PROFILE_MARK | SHIFT_HELPER_PROFILE_MEM | SHIFT_HELPER_PROFILE_CL;
    if (!(descriptor & SHIFT_HELPER_PROFILE_MARK) || (descriptor & ~allowed)) {
        c->stat_shift_helpers_unclassified++;
        return;
    }
    u32 memory = (descriptor & SHIFT_HELPER_PROFILE_MEM) != 0;
    u32 by_cl = (descriptor & SHIFT_HELPER_PROFILE_CL) != 0;
    u32 zero = (count & (size == 8 ? 63 : 31)) == 0;
    u32 bucket = (((((u32)descriptor & 7) * 4 + width) * 2 + memory) * 2 + by_cl) * 2 + zero;
    c->stat_shift_helpers[bucket]++;
}

static void h_shift(void) {
    u64 v = c->x[R_S0], cnt = c->x[R_S1], desc_ = c->x[R_S2];
    u32 kind = desc_ & 7, size = (u32)(desc_ >> 8) & 0xff;
    count_shift_helper(desc_, cnt);
    u32 bits = size * 8;
    u64 mask = bits == 64 ? ~0ULL : (1ULL << bits) - 1;
    cnt &= size == 8 ? 63 : 31;
    v &= mask;
    if (!cnt) {
        helper_keep_flags();
        c->x[R_S0] = v;
        return;
    }
    u64 nz = cur_nzcv();
    bool cf = !(nz & NZCV_C), of = nz & NZCV_V;
    u64 r = v;
    bool msb, setall = true;
    switch (kind) {
        case 4: // shl
            r = cnt >= 64 ? 0 : (v << cnt) & mask;
            cf = cnt <= bits ? (v >> (bits - cnt)) & 1 : 0;
            of = ((r >> (bits - 1)) & 1) ^ cf;
            break;
        case 5: // shr
            r = cnt >= bits ? 0 : v >> cnt;
            cf = cnt <= bits ? (v >> (cnt - 1)) & 1 : 0;
            of = (v >> (bits - 1)) & 1;
            break;
        case 7: { // sar
            i64 s = (i64)(v << (64 - bits)) >> (64 - bits);
            r = (u64)(cnt >= 64 ? s >> 63 : s >> cnt) & mask;
            cf = cnt >= bits ? (u64)s >> 63 : (u64)(s >> (cnt - 1)) & 1;
            of = 0;
            break;
        }
        default: {
            setall = false;
            if (kind < 2) { // rol, ror
                u32 k = cnt % bits;
                r = k ? ((kind == 0 ? (v << k) | (v >> (bits - k)) : (v >> k) | (v << (bits - k))) & mask) : v;
                msb = (r >> (bits - 1)) & 1;
                cf = kind == 0 ? r & 1 : msb;
                of = kind == 0 ? msb ^ cf : msb ^ ((r >> (bits - 2)) & 1);
            } else { // rcl, rcr, modulo width + 1
                u32 k = cnt % (bits + 1);
                for (u32 i = 0; i < k; i++) {
                    if (kind == 2) {
                        bool out = (r >> (bits - 1)) & 1;
                        r = ((r << 1) | cf) & mask;
                        cf = out;
                    } else {
                        bool out = r & 1;
                        r = (r >> 1) | ((u64)cf << (bits - 1));
                        cf = out;
                    }
                }
                msb = (r >> (bits - 1)) & 1;
                of = kind == 2 ? msb ^ cf : msb ^ ((r >> (bits - 2)) & 1);
            }
        }
    }
    c->x[R_S0] = r;
    if (setall)
        helper_flags(r, size, cf, of);
    else {
        c->x[R_S2] = (nz & (NZCV_N | NZCV_Z)) | (cf ? 0 : NZCV_C) | (of ? NZCV_V : 0);
        c->x[R_S3] = c->x[R_PF];
        c->x[R_S4] = c->x[R_AF];
    }
}

static void h_shd(void) {
    u64 d = c->x[R_S0], s = c->x[R_S1], cnt = c->x[R_S2];
    u32 size = (u32)c->x[R_S3] & 0xff;
    bool right = c->x[R_S3] >> 8;
    u32 bits = size * 8;
    u64 mask = bits == 64 ? ~0ULL : (1ULL << bits) - 1;
    cnt &= size == 8 ? 63 : 31;
    d &= mask;
    s &= mask;
    if (!cnt) {
        helper_keep_flags();
        c->x[R_S0] = d;
        return;
    }
    u64 r = 0;
    bool cf = false;
    if (size == 2 && cnt > 16) {
        // Undefined in the manual. As hardware does: the rotation goes through a 48-bit composite.
        u64 w = right ? (d | s << 16 | d << 32) : (d << 32 | s << 16 | d);
        r = right ? (w >> cnt) & 0xffff : (w >> (32 - cnt)) & 0xffff;
        cf = right ? (w >> (cnt - 1)) & 1 : (w >> (48 - cnt)) & 1;
    } else if (right) {
        r = ((d >> cnt) | (s << (bits - cnt))) & mask;
        cf = (d >> (cnt - 1)) & 1;
    } else {
        r = ((d << cnt) | (s >> (bits - cnt))) & mask;
        cf = (d >> (bits - cnt)) & 1;
    }
    c->x[R_S0] = r;
    helper_flags(r, size, cf, ((r ^ d) >> (bits - 1)) & 1);
}

// 128 by 64 unsigned division via normalized 2-digit base-2^32 hardware udiv (Knuth Algorithm D).
// False on quotient overflow or zero divisor.
static bool udiv128(u64 hi, u64 lo, u64 d, u64 *q, u64 *r) {
    if (!d || hi >= d)
        return false;
    if (!hi) {
        *q = lo / d;
        *r = lo % d;
        return true;
    }
    u32 s = (u32)__builtin_clzll(d);
    u64 v = d << s;
    u64 vn1 = v >> 32, vn0 = (u32)v;
    u64 un64 = s ? ((hi << s) | (lo >> (64 - s))) : hi;
    u64 un10 = lo << s;
    u64 un1 = un10 >> 32, un0 = (u32)un10;

    u64 q1 = un64 / vn1, rhat = un64 - q1 * vn1;
    while (q1 >= (1ULL << 32) || q1 * vn0 > ((rhat << 32) | un1)) {
        q1--;
        rhat += vn1;
        if (rhat >= (1ULL << 32))
            break;
    }
    u64 un21 = (un64 << 32) + un1 - q1 * v;

    u64 q0 = un21 / vn1;
    rhat = un21 - q0 * vn1;
    while (q0 >= (1ULL << 32) || q0 * vn0 > ((rhat << 32) | un0)) {
        q0--;
        rhat += vn1;
        if (rhat >= (1ULL << 32))
            break;
    }
    *q = (q1 << 32) | q0;
    *r = ((un21 << 32) + un0 - q0 * v) >> s;
    return true;
}

static void h_div(void) {
    u64 lo = c->x[R_S0], hi = c->x[R_S1], d = c->x[R_S2];
    u32 size = (u32)c->x[R_S3] & 0xff;
    bool sign = c->x[R_S3] >> 8;
    u64 here = rip_here(c->elr - 4);
    u64 q = 0, r = 0;
    bool ok;
    if (size == 8) {
        if (!sign)
            ok = udiv128(hi, lo, d, &q, &r);
        else {
            bool nn = hi >> 63, nd = d >> 63;
            u64 alo = lo, ahi = hi;
            if (nn) {
                alo = -lo;
                ahi = ~hi + !lo;
            }
            u64 ad = nd ? -d : d;
            ok = udiv128(ahi, alo, ad, &q, &r);
            if (ok) {
                if (nn != nd) {
                    if (q > (1ULL << 63))
                        ok = false;
                    q = -q;
                } else if (q >> 63)
                    ok = false;
                if (nn)
                    r = -r;
            }
        }
    } else {
        // 8 and 16 bits: x16 holds ax or ax with x17 holding dx.
        u64 n = size == 2 ? ((hi & 0xffff) << 16 | (lo & 0xffff)) : (lo & 0xffff);
        u32 bits = size * 8;
        u64 mask = (1ULL << bits) - 1;
        d &= mask;
        if (!d)
            ok = false;
        else if (!sign) {
            q = n / d;
            r = n % d;
            ok = q <= mask;
        } else {
            i64 sn = size == 2 ? (i64)(int32_t)n : (i64)(int16_t)n;
            i64 sd = (i64)(d << (64 - bits)) >> (64 - bits);
            i64 sq = sn / sd, sr = sn % sd;
            i64 lim = 1LL << (bits - 1);
            ok = sq >= -lim && sq < lim;
            q = (u64)sq & mask;
            r = (u64)sr & mask;
        }
    }
    if (!ok) {
        deliver(0, 0, false, here, false);
        return;
    }
    c->x[R_S0] = q;
    c->x[R_S1] = r;
}

#include "x87.c"

static void do_cli_sti(bool sti) {
    u32 iopl = (u32)(c->rflags_sys >> 12) & 3;
    if (c->cpl > iopl) {
        x86_gp0();
        return;
    }
    if (sti) {
        if (!(c->rflags_sys & RF_IF)) {
            c->rflags_sys |= RF_IF;
            c->irq_shadow_rip = next_rip_lit();
        }
    } else
        c->rflags_sys &= ~RF_IF;
}

// ---- Experimental page REP service ----
// The final walks latch ordinary-RAM GPAs for one bounded prefix, like cached
// translations. They do not freeze page-table RAM: TCG/DMA may change it, and
// ordinary data writes may race. No hostcall, guest callback, IRQ or shootdown/
// HC_BOUNDARY acknowledgement occurs between that latch and the progress commit.
// Guest RAM backing is fixed while vCPUs run; direct/remappable/device mappings
// are excluded. mon_lock serializes PI_CODE/PT transitions and monitored writes.
// Rewalk the next prefix after exit_check has drained notes and handled stops.
// Physical aliases cannot become guest #PFs halfway through the committed copy.
_Static_assert(SVC_REP_PAGE == 71, "vectors.s embeds this internal SVC number");

static u64 rep_page_load(const void *p, u32 size) {
    u64 value;
    switch (size) {
        case 1: __asm__ volatile("ldarb %w0, [%1]" : "=r"(value) : "r"(p) : "memory"); break;
        case 2: __asm__ volatile("ldarh %w0, [%1]" : "=r"(value) : "r"(p) : "memory"); break;
        case 4: __asm__ volatile("ldar %w0, [%1]" : "=r"(value) : "r"(p) : "memory"); break;
        default: __asm__ volatile("ldar %0, [%1]" : "=r"(value) : "r"(p) : "memory"); break;
    }
    return value;
}

static void rep_page_store(void *p, u64 value, u32 size) {
    switch (size) {
        case 1: __asm__ volatile("stlrb %w0, [%1]" : : "r"(value), "r"(p) : "memory"); break;
        case 2: __asm__ volatile("stlrh %w0, [%1]" : : "r"(value), "r"(p) : "memory"); break;
        case 4: __asm__ volatile("stlr %w0, [%1]" : : "r"(value), "r"(p) : "memory"); break;
        default: __asm__ volatile("stlr %0, [%1]" : : "r"(value), "r"(p) : "memory"); break;
    }
}

static void rep_page_copy(u8 *dst, const u8 *src, u32 bytes, u32 size, bool movs, u64 pattern) {
    // Aligned integer units only: no pair-store abort/atomicity or EL1 TSO assumption.
    while (bytes >= 32 && !(((u64)dst | (movs ? (u64)src : 0)) & 7)) {
        for (u32 i = 0; i < 32; i += 8) {
            u64 value = movs ? rep_page_load(src + i, 8) : pattern;
            rep_page_store(dst + i, value, 8);
        }
        dst += 32;
        if (movs) src += 32;
        bytes -= 32;
    }
    while (bytes) {
        u64 value = movs ? rep_page_load(src, size) : pattern;
        rep_page_store(dst, value, size);
        dst += size;
        if (movs) src += size;
        bytes -= size;
    }
}

static bool rep_page_tracked(const Walk *w) {
    LOCK_REQUIRED();
    if (w->walk_mode != 0)
        return false;
    for (int level = 3; level >= w->leaf_level; level--) {
        u64 address = (u64)w->chain[level];
        if (address < RAM_ALIAS_VA)
            return false;
        u64 gpa = address - RAM_ALIAS_VA;
        if (!is_ram(gpa) || !(page_info[gpa >> 12] & PI_PT))
            return false;
        // Other walkers may set A/D without mon_lock; those changes preserve the mapping and permissions.
        if ((*w->chain[level] & ~(X_A | X_D)) != (w->read[level] & ~(X_A | X_D)))
            return false;
    }
    return true;
}

static void rep_page_fault(u64 va, u32 error, u64 rip) {
    // Every caller has released mon_lock, and no copied prefix remains uncommitted.
    if (error == ~0u)
        raise_gp(0, rip);
    else
        raise_pf(va, error, rip);
}

static void rep_page_service(bool movs) {
    bool site_movs;
    u64 head = c->elr - 4, elements = c->x[R_S1];
    if (!rep_page_site(head, &site_movs) || site_movs != movs ||
        (elements != 4 && elements != 8 && elements != 16 && elements != 32))
        stop(STOP_MONITOR_FAULT, 0, SVC_REP_PAGE, head, elements);
    u64 here = rip_here(head);
    c->elr = c->x[R_LR]; // Every zero-progress/completion/decline path runs the existing scalar fallthrough.
    u32 size = 32 / (u32)elements;
    u64 count = c->x[1], src = c->x[6], dst = c->x[7];
    if (!count || !c->model_kernel || (c->cpl != 0 && c->cpl != 3) || c->compat > 1 ||
        c->df != 1 || (c->rflags_sys & RF_TF) || me->smc_held || me->shadow_stepping ||
        c->irq_shadow_rip != ~0ULL || c->stepping || pt_step_slot || c->stop_requested)
        return;
    if (((dst | (movs ? src : 0)) & (size - 1)) ||
        (movs && ((dst - src) < 32 || (src - dst) < 32)))
        return;
    // Preserve the emitter's conservative whole-run compatibility-wrap exclusion.
    if (c->compat && (((count | dst | (movs ? src : 0)) >> 32) ||
        ((dst + count * size) >> 32) || (movs && ((src + count * size) >> 32))))
        return;

    mon_lock();
    Walk source = {0};
    u32 access = c->cpl == 3 ? 4 : 0;
    if (movs) {
        source = x86_walk(c->cr3, src, access, true); // source first, including its architectural A bit
        if (!source.ok) {
            mon_unlock();
            rep_page_fault(src, source.fault_err, here);
            return;
        }
        if (!is_ram(source.gpa) || is_direct(source.gpa) || !rep_page_tracked(&source)) {
            mon_unlock();
            return;
        }
    }
    Walk dest = x86_walk(c->cr3, dst, access | 2, true);
    if (!dest.ok) {
        mon_unlock();
        rep_page_fault(dst, dest.fault_err, here);
        return;
    }
    if (!is_ram(dest.gpa) || is_direct(dest.gpa) || !rep_page_tracked(&dest) ||
        (page_info[dest.gpa >> 12] & (PI_CODE | PI_PT)) ||
        (movs && (source.gpa >> 12) == (dest.gpa >> 12))) {
        mon_unlock();
        return;
    }
    // Complete any path preparation before the final walks/latch. No hostcall or
    // guest-visible acknowledgement is permitted after these and before commit.
    if (movs) {
        source = x86_walk(c->cr3, src, access, true);
        if (!source.ok) {
            mon_unlock();
            rep_page_fault(src, source.fault_err, here);
            return;
        }
        if (!is_ram(source.gpa) || is_direct(source.gpa) || !rep_page_tracked(&source)) {
            mon_unlock();
            return;
        }
    }
    dest = x86_walk(c->cr3, dst, access | 2, true);
    if (!dest.ok) {
        mon_unlock();
        rep_page_fault(dst, dest.fault_err, here);
        return;
    }
    if (!is_ram(dest.gpa) || is_direct(dest.gpa) || !rep_page_tracked(&dest) ||
        (page_info[dest.gpa >> 12] & (PI_CODE | PI_PT)) ||
        (movs && (source.gpa >> 12) == (dest.gpa >> 12))) {
        mon_unlock();
        return;
    }
    u64 prefix = (4096 - (dst & 0xfff)) / size;
    if (movs && prefix > (4096 - (src & 0xfff)) / size)
        prefix = (4096 - (src & 0xfff)) / size;
    if (prefix > count) prefix = count;
    if (!prefix || dest.gpa >= c->ram_size || prefix * size > c->ram_size - dest.gpa ||
        (movs && (source.gpa >= c->ram_size || prefix * size > c->ram_size - source.gpa))) {
        mon_unlock();
        return;
    }
    u32 bytes = (u32)(prefix * size);
    rep_page_copy(RAM(dest.gpa), movs ? RAM(source.gpa) : NULL, bytes, size, movs, c->x[R_S2]);
    __atomic_thread_fence(__ATOMIC_SEQ_CST); // All copy stores precede architectural progress publication, including at one vCPU.
    c->x[7] = c->compat ? (u32)(dst + bytes) : dst + bytes;
    if (movs) c->x[6] = c->compat ? (u32)(src + bytes) : src + bytes;
    c->x[1] = c->compat ? (u32)(count - prefix) : count - prefix;
    c->stat_rep_page_prefixes++;
    c->stat_rep_page_bytes += bytes;
    mon_unlock();
    if (c->x[1])
        c->elr = head; // Positive progress only: exit_check can now stop/deliver IRQ before another bounded prefix.
}
// ---- End experimental page REP service ----

static void do_lsl_lar(bool is_lsl) {
    c->spsr &= ~NZCV_Z;
    c->x[R_S1] = 0;
    u32 sel = (u32)c->x[R_S0] & 0xffffu;
    if (!(sel & ~3u))
        return;
    u64 d;
    if (!desc_read(sel, &d))
        return;
    u32 rpl = sel & 3u, dpl = desc_dpl(d);
    if (d & DESC_S) {
        bool conforming = (d & DESC_CODE) && (d & DESC_CONFORMING);
        if (!conforming && (dpl < c->cpl || dpl < rpl))
            return;
    } else {
        u32 type = (u32)((d >> 40) & 0xfu);
        bool valid_type = (type == 2u || type == 9u || type == 11u || (!is_lsl && type == 12u));
        u32 lim = (sel & 4u) ? c->ldt_limit : c->gdtr_limit;
        if (!valid_type || ((sel & 4u) && type != 12u) || (sel & ~7u) + 15u > lim || dpl < c->cpl || dpl < rpl)
            return;
    }
    c->x[R_S0] = is_lsl ? desc_limit(d) : ((d >> 32) & 0x00F0FF00ULL);
    c->x[R_S1] = 1;
    c->spsr |= NZCV_Z;
}

#define HLT_POLL_STEP_TICKS 240u  // 10 us initial step on rapid (<100 us) wakeups
#define HLT_POLL_MAX_TICKS  2400u // 100 us max adaptive poll window of the 24 MHz counter
#define HLT_FAST_WAKE_TICKS 2400u // < 100 us sleep grows poll; >= 100 us decays poll gradually (>>= 1)
static bool retry_unknown_code_fetch(void) {
    // See engine_code_fetch_can_retry: a stale fetch of translated code that
    // another vCPU has just written. Re-synchronize this executing alias and
    // run the same ARM PC again; repeating at that PC is a real fault.
    u64 pc = c->elr;
    u64 word = capture_code_word(pc);
    if (!engine_code_fetch_can_retry(c->esr, word, pc, me->code_retry_pc))
        return false;
    me->code_retry_pc = pc;
    if (++me->code_retry_count <= ENGINE_CODE_FETCH_RETRY_LOGGED) {
        BlockEntry *block = find_block(pc);
        c->req_a[0] = pc;
        c->req_a[1] = block ? block->rip : 0;
        c->req_a[2] = me->code_retry_count;
        hostcall(HC_CODE_FETCH_RETRY);
    }
    code_changed((u32 *)pc);
    return true;
}

static void mon_sync_body(void) {
    u32 ec = (u32)(c->esr >> 26);
    u32 n = (u32)c->esr & 0xffff;
    bool prof = c->profile_el1 != 0;
    u64 prof_t0 = 0, prof_pt = 0, prof_fill = 0, prof_dev = 0;
    if (__builtin_expect(prof, 0)) {
        prof_t0 = RSR(cntvct_el0);
        prof_pt = c->stat_pt_writes;
        prof_fill = c->stat_fills;
        prof_dev = c->stat_mmio + c->stat_mmio_vm;
    }
    if (ec == 0 && retry_unknown_code_fetch())
        return;
    me->code_retry_pc = 0; // anything else between two faults at one PC means the first retry got past it
    bool page_movs = false;
    bool page_rep = ec == 0x15 && n == SVC_REP_PAGE;
    if (page_rep && !rep_page_site(c->elr - 4, &page_movs))
        stop(STOP_MONITOR_FAULT, 0, SVC_REP_PAGE, c->elr, 0);
    if (!page_rep && me->smc_held)
        __atomic_store_n(&me->smc_held, 0, __ATOMIC_RELEASE);
    if (ec == 0x24) {
        handle_data_abort(true);
    } else if (ec == 0x15) {
        c->stat_svc[n & 127]++;
        switch (n) {
            case SVC_REP_PAGE:
                rep_page_service(page_movs);
                break;
            case SVC_DIRECT:
            case SVC_JCC:
            case SVC_CALL:
            case SVC_SINGLE_DONE: {
                // The literal target sits right after the svc. The stub word (elr-4) is what gets patched.
                u64 stub = c->elr - 4;
                u64 target = *lit(c->elr);
                u64 site = stub;
                if (n == SVC_CALL)
                    site = c->x[R_LR] - 4;
                u64 arm = translate_here(target, site, n, false);
                c->elr = arm;
                break;
            }
            case SVC_LOOKUP_MISS: {
                u64 target = c->x[R_S0];
                event_delivered = false;
                code_cache_reset = false;
                u64 arm = translate_here(target, 0, SVC_LOOKUP_MISS, false);
                // The target did not fetch and a fault handler runs instead; or the cache was reset, and the code at x30 is gone.
                if (event_delivered || code_cache_reset) {
                    c->elr = arm;
                    break;
                }
                c->x[R_S2] = arm;
                c->elr = c->x[R_LR];
                break;
            }
            case SVC_STOP_CHECK:
                c->elr = c->x[16];
                break;
            case SVC_DEAD: {
                // Entry of an invalidated block: find it and go to a fresh translation.
                u64 entry = c->elr - 4;
                u64 rip = rip_here(entry);
                u64 arm = translate_here(rip, entry, SVC_DIRECT, false);
                c->elr = arm;
                break;
            }
            case SVC_STOP: {
                u64 rip = rip_here(c->elr - 4);
                if (try_hv_vmcall(rip))
                    break;
                stop(STOP_UNTRANSLATED, rip, *(u32 *)c->elr, 0, 0);
            }
            case SVC_SYSCALL:
                do_syscall();
                break;
            case SVC_SYSRET:
                do_sysret();
                break;
            case SVC_SYSENTER:
                do_sysenter();
                break;
            case SVC_SYSEXIT:
                do_sysexit();
                break;
            case SVC_FAR:
                do_far();
                break;
            case SVC_IRET:
                do_iret();
                break;
            case SVC_INT:
                deliver((u32)c->x[R_S1], 0, false, next_rip_lit(), true);
                break;
            case SVC_INT3:
                deliver(3, 0, false, next_rip_lit(), true);
                break;
            case SVC_UD2:
                x86_ud();
                break;
            case SVC_UD:
                if (c->hybrid)
                    stop(STOP_FALLBACK, rip_here(c->elr - 4), FB_UD, 0, 0);
                x86_ud();
                break;
            case SVC_DE:
                deliver(0, 0, false, rip_here(c->elr - 4), false);
                break;
            case SVC_GP0:
                x86_gp0();
                break;
            case SVC_HLT: {
                u64 hlt_rip = rip_here(c->elr - 4);
                if (!c->model_kernel) {
                    stop(STOP_GUEST_HALT, hlt_rip, c->x[0], 0, 0);
                }
                u64 next = next_rip_lit();
                if (c->hybrid) {
                    if (!(c->rflags_sys & RF_IF))
                        stop(STOP_FALLBACK, hlt_rip, FB_HLT, 0, 0);
                    view_drain_stale_pins();
                    if (c->apic_enabled) {
                        apic_merge_host();
                        apic_timer_check();
                        hv_stimer_check();
                        if (!apic_ready_vector() && !c->irq_pending) {
                            u32 poll = me->hlt_poll_ticks;
                            if (poll > HLT_POLL_MAX_TICKS)
                                poll = HLT_POLL_MAX_TICKS;
                            if (poll > 0) {
                                u64 until = RSR(cntvct_el0) + poll;
                                u64 apic_dl = (c->apic_lvt_timer & 0x10000) ? 0 : c->apic_deadline_cnt;
                                u64 st_dl = hv_stimer_earliest_deadline();
                                u64 timer_dl = min_nonzero_u64(apic_dl, st_dl);
                                if (timer_dl != 0 && timer_dl < until)
                                    until = timer_dl;
                                bool polled = false;
                                for (;;) {
                                    while (!apic_host_any_relaxed() &&
                                           !__atomic_load_n(&c->irq_line, __ATOMIC_RELAXED) &&
                                           !__atomic_load_n(&c->stop_requested, __ATOMIC_RELAXED) &&
                                           RSR(cntvct_el0) < until)
                                        __asm__ volatile("yield");
                                    __atomic_thread_fence(__ATOMIC_ACQUIRE);
                                    apic_merge_host();
                                    apic_timer_check();
                                    hv_stimer_check();
                                    if (apic_ready_vector()) {
                                        c->stat_hlt_polled++;
                                        polled = true;
                                        break;
                                    }
                                    if (__atomic_load_n(&c->irq_line, __ATOMIC_ACQUIRE) ||
                                        __atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE) ||
                                        RSR(cntvct_el0) >= until)
                                        break;
                                    apic_dl = (c->apic_lvt_timer & 0x10000) ? 0 : c->apic_deadline_cnt;
                                    st_dl = hv_stimer_earliest_deadline();
                                    timer_dl = min_nonzero_u64(apic_dl, st_dl);
                                    if (timer_dl != 0 && timer_dl < until)
                                        until = timer_dl;
                                }
                                if (polled || __atomic_load_n(&c->irq_line, __ATOMIC_ACQUIRE)) {
                                    u32 grown = poll ? poll * 2u : HLT_POLL_STEP_TICKS;
                                    me->hlt_poll_ticks = grown > HLT_POLL_MAX_TICKS ? HLT_POLL_MAX_TICKS : grown;
                                } else if (!__atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE)) {
                                    me->hlt_poll_ticks = poll >> 1;
                                }
                            }
                        }
                        for (;;) {
                            apic_merge_host();
                            apic_timer_check();
                            hv_stimer_check();
                            if (__atomic_load_n(&c->irq_line, __ATOMIC_ACQUIRE))
                                sync_host_irq(true);
                            if (apic_ready_vector() || c->irq_pending)
                                break;
                            if (__atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE)) {
                                c->stop_requested = 0;
                                x87_flush_d();
                                rflags_sync_deferred();
                                hv_stimer_stage_handoff();
                                c->hlt_boundary_next_rip = next;
                                c->req_a[0] = hlt_rip;
                                c->req_r[0] = hlt_rip;
                                hostcall(HC_BOUNDARY);
                                host_resync();
                                goto hlt_done;
                            }
                            u64 apic_dl = (c->apic_lvt_timer & 0x10000) ? 0 : c->apic_deadline_cnt;
                            u64 st_dl = hv_stimer_earliest_deadline();
                            c->req_a[0] = next;
                            c->req_a[1] = min_nonzero_u64(apic_dl, st_dl);
                            // Mask hardware vtimer while sleeping in HC_HLT: Engine.swift hltCond.wait(until:)
                            // owns the wakeup deadline, preventing a redundant VTIMER_ACTIVATED right on wake.
                            WSR(cntv_ctl_el0, 2);
                            u64 sleep_start = RSR(cntvct_el0);
                            hostcall(HC_HLT);
                            u64 slept = RSR(cntvct_el0) - sleep_start;
                            me->hlt_sleep_ticks += slept;
                            view_drain_stale_pins();
                            apic_merge_host();
                            apic_timer_check();
                            hv_stimer_check();
                            // If OS timedwait woke <= 50 us early before an imminent APIC/STIMER deadline and no
                            // other IRQ arrived, finish the final microseconds in EL1 without a second HC_HLT.
                            if (!apic_ready_vector() && !c->irq_pending &&
                                !__atomic_load_n(&c->irq_line, __ATOMIC_ACQUIRE) &&
                                !__atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE)) {
                                u64 rem_apic_dl = (c->apic_lvt_timer & 0x10000) ? 0 : c->apic_deadline_cnt;
                                u64 rem_st_dl = hv_stimer_earliest_deadline();
                                u64 rem_dl = min_nonzero_u64(rem_apic_dl, rem_st_dl);
                                u64 now_c = RSR(cntvct_el0);
                                if (rem_dl != 0 && rem_dl > now_c && (rem_dl - now_c) <= 1200ULL) {
                                    for (;;) {
                                        while (RSR(cntvct_el0) < rem_dl &&
                                               !apic_host_any_relaxed() &&
                                               !__atomic_load_n(&c->irq_line, __ATOMIC_RELAXED) &&
                                               !__atomic_load_n(&c->stop_requested, __ATOMIC_RELAXED))
                                            __asm__ volatile("yield");
                                        __atomic_thread_fence(__ATOMIC_ACQUIRE);
                                        apic_merge_host();
                                        apic_timer_check();
                                        hv_stimer_check();
                                        if (apic_ready_vector() ||
                                            __atomic_load_n(&c->irq_line, __ATOMIC_ACQUIRE) ||
                                            __atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE) ||
                                            RSR(cntvct_el0) >= rem_dl)
                                            break;
                                    }
                                }
                            }
                            vtimer_arm_earliest();
                            if (!__atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE)) {
                                if (slept < HLT_FAST_WAKE_TICKS) {
                                    u32 grown = me->hlt_poll_ticks ? me->hlt_poll_ticks * 2u : HLT_POLL_STEP_TICKS;
                                    me->hlt_poll_ticks = grown > HLT_POLL_MAX_TICKS ? HLT_POLL_MAX_TICKS : grown;
                                } else {
                                    me->hlt_poll_ticks >>= 1;
                                }
                            }
                        }
                        if (c->tr_flushed) {
                            c->tr_flushed = 0;
                            code_cache_reset = true;
                            reset_all_return_stacks();
                        }
                        c->elr = translate_here(next, 0, 0, false);
                    hlt_done:
                        break;
                    }
                    // Legacy hybrid fallback when in-VM APIC is disabled.
                    if (!c->irq_pending) {
                        u64 until = RSR(cntvct_el0) + HLT_POLL_MAX_TICKS;
                        while (!__atomic_load_n(&c->irq_line, __ATOMIC_RELAXED) &&
                               !__atomic_load_n(&c->stop_requested, __ATOMIC_RELAXED) &&
                               RSR(cntvct_el0) < until)
                            __asm__ volatile("yield");
                        __atomic_thread_fence(__ATOMIC_ACQUIRE);
                        if (__atomic_load_n(&c->irq_line, __ATOMIC_ACQUIRE)) {
                            sync_host_irq(true); // HLT retires before accepting the wake interrupt
                            if (c->irq_pending)
                                c->stat_hlt_polled++;
                        }
                    }
                    if (c->irq_pending) { // sti; hlt with a vector already in hand: the hlt is over before it starts
                        c->elr = translate_here(next, 0, 0, false);
                        break;
                    }
                    while ((c->rflags_sys & RF_IF) && !c->irq_pending &&
                           !__atomic_load_n(&c->stop_requested, __ATOMIC_ACQUIRE)) {
                        c->req_a[0] = next;
                        c->req_a[1] = 0;
                        u64 sleep_start = RSR(cntvct_el0);
                        hostcall(HC_HLT);
                        me->hlt_sleep_ticks += RSR(cntvct_el0) - sleep_start;
                        if (c->req_r[0] != ~0ULL) {
                            c->irq_pending = (u32)c->req_r[0] + 1;
                            break;
                        }
                        if (c->req_r[1])
                            break;
                    }
                    if (c->irq_pending && (c->rflags_sys & RF_IF)) {
                        c->elr = translate_here(next, 0, 0, false);
                        break;
                    }
                    stop(STOP_FALLBACK, hlt_rip, FB_HLT, 0, 0);
                }
                for (;;) {
                    apic_merge_host();
                    apic_timer_check();
                    bool ready = apic_ready_vector() || c->irq_pending;
                    if (ready && (c->rflags_sys & RF_IF))
                        break;
                    c->req_a[0] = next;
                    // How long the host may sleep: until the APIC timer, in counter ticks. 0 means no deadline.
                    c->req_a[1] = (c->apic_lvt_timer & 0x10000) ? 0 : c->apic_deadline_cnt;
                    hostcall(HC_HLT); // returns when an interrupt may be pending
                    if (c->req_r[0] != ~0ULL)
                        c->irq_pending = (u32)c->req_r[0] + 1;
                    else if (c->req_r[1])
                        stop(STOP_GUEST_HALT, next, c->x[0], 0, 0);
                }
                c->elr = translate_here(next, 0, 0, false);
                break;
            }
            case SVC_CPUID: {
                // The host answers from state of its own for this vCPU, which only a call into it can change, and hostcall drops what is kept
                // here at every call but this one. So a leaf asked again with no call between has the answer the host would give. Leaves
                // 4xxxxxxx are calls with effects, VIMV among them: never kept, and they drop the rest.
                u32 leaf = (u32)c->x[0], raw_subleaf = (u32)c->x[1];
                u32 subleaf = cpuid_leaf_uses_subleaf(leaf) ? raw_subleaf : 0u;
                u64 lma = (c->efer >> 10) & 1ULL;
                if (c->cr4 != me->cpuid_cr4 || c->xcr0 != me->cpuid_xcr0 || lma != me->cpuid_lma) {
                    me->cpuid_stamp++;
                    me->cpuid_cr4 = c->cr4;
                    me->cpuid_xcr0 = c->xcr0;
                    me->cpuid_lma = lma;
                }
                u8 osx = (u8)((c->cr4 >> 18) & 1);
                u32 slot = (leaf ^ (leaf >> 4) ^ (leaf >> 28) ^ (subleaf * 31u)) & 15u;
                CpuidCacheEntry *ce = &me->cpuid_cache[slot];
                bool keep = leaf >> 28 != 4;
                if (!keep)
                    me->cpuid_stamp++;
                if (keep && ce->stamp == me->cpuid_stamp + 1 && ce->leaf == leaf && ce->subleaf == subleaf &&
                    ce->cr4_osxsave == osx && ce->xcr0 == c->xcr0) {
                    c->x[0] = ce->eax;
                    c->x[3] = ce->ebx;
                    c->x[1] = ce->ecx;
                    c->x[2] = ce->edx;
                    break;
                }
                c->req_a[0] = leaf;
                c->req_a[1] = raw_subleaf;
                c->req_a[2] = ((u64)(u32)c->x[2] << 32) | (u32)c->x[3];
                hostcall(HC_CPUID);
                c->x[0] = c->req_r[0];
                c->x[3] = c->req_r[1];
                c->x[1] = c->req_r[2];
                c->x[2] = c->req_r[3];
                ce->stamp = keep ? me->cpuid_stamp + 1 : 0;
                if (keep) {
                    ce->leaf = leaf;
                    ce->subleaf = subleaf;
                    ce->eax = (u32)c->req_r[0];
                    ce->ebx = (u32)c->req_r[1];
                    ce->ecx = (u32)c->req_r[2];
                    ce->edx = (u32)c->req_r[3];
                    ce->xcr0 = c->xcr0;
                    ce->cr4_osxsave = osx;
                }
                break;
            }
            case SVC_RDTSC:
            case SVC_RDTSCP: {
                u64 t = tsc_now();
                c->x[0] = (u32)t;
                c->x[2] = t >> 32;
                if (n == SVC_RDTSCP)
                    c->x[1] = (u32)c->tsc_aux;
                break;
            }
            case SVC_RDMSR: {
                if (c->cpl != 0) {
                    x86_gp0();
                    break;
                }
                u64 v;
                u32 msr = (u32)c->x[1];
                if (c->hybrid && msr_is_zero_read(msr)) {
                    c->x[0] = 0;
                    c->x[2] = 0;
                    break;
                }
                if (c->hybrid && !msr_is_monitors(msr) && !msr_is_hv_range(msr) && !msr_is_spec_read(msr)) {
                    if (msr >= 0x800 && msr <= 0x83F && c->apic_enabled && c->apic_x2apic) {
                        if (vapic_read_reg((msr - 0x800) << 4, &v, true)) {
                            c->x[0] = (u32)v;
                            c->x[2] = v >> 32;
                            break;
                        }
                        x86_gp0();
                        break;
                    }
                    c->req_a[0] = msr;
                    hostcall(HC_RDMSR);
                    if (!c->req_r[1]) {
                        c->x[0] = (u32)c->req_r[0];
                        c->x[2] = c->req_r[0] >> 32;
                        break;
                    }
                    stop(STOP_FALLBACK, rip_here(c->elr - 4), FB_RDMSR, msr, 0);
                }
                if (!rdmsr(msr, &v)) {
                    x86_gp0();
                    break;
                }
                c->x[0] = (u32)v;
                c->x[2] = v >> 32;
                break;
            }
            case SVC_WRMSR: {
                u32 msr = (u32)c->x[1];
                u64 val = (u64)(u32)c->x[2] << 32 | (u32)c->x[0];
                if (msr == MSR_EFER && ((c->efer ^ val) & (1ULL << 8))) {
                    // Toggling EFER.LME while CR0.PG=1 raises #GP(0) (let TCG decide in hybrid mode).
                    if (c->hybrid)
                        stop(STOP_FALLBACK, rip_here(c->elr - 4), FB_WRMSR, msr, 0);
                    x86_gp0();
                    break;
                }
                if (c->hybrid && !msr_is_monitors(msr) && !msr_is_hv_range(msr) && !msr_is_spec_write(msr)) {
                    if (msr >= 0x800 && msr <= 0x83F && c->apic_enabled && c->apic_x2apic) {
                        if (!vapic_write_reg((msr - 0x800) << 4, val, true))
                            x86_gp0();
                        break;
                    }
                    c->req_a[0] = msr;
                    c->req_a[1] = val;
                    hostcall(HC_WRMSR);
                    if (!c->req_r[1])
                        break;
                    stop(STOP_FALLBACK, rip_here(c->elr - 4), FB_WRMSR, msr, 0);
                }
                if (!wrmsr(msr, val))
                    x86_gp0();
                break;
            }
            case SVC_CLI:
                do_cli_sti(false);
                break;
            case SVC_STI:
                do_cli_sti(true);
                break;
            case SVC_POPF:
                do_popf();
                break;
            case SVC_MOV_CR_READ:
                switch (c->x[R_S0]) {
                    case 0:
                        c->x[R_S0] = c->cr0;
                        break;
                    case 2:
                        c->x[R_S0] = c->cr2;
                        break;
                    case 3:
                        c->x[R_S0] = c->cr3;
                        break;
                    case 4:
                        c->x[R_S0] = c->cr4;
                        break;
                    case 8:
                        if (c->hybrid && !c->apic_enabled)
                            stop(STOP_FALLBACK, rip_here(c->elr - 4), FB_CR8, 0, 0);
                        c->x[R_S0] = c->apic_tpr >> 4;
                        break;
                    default:
                        c->x[R_S0] = 0;
                }
                break;
            case SVC_MOV_CR_WRITE:
                do_mov_cr_write();
                break;
            case SVC_MOV_DR_READ:
                do_mov_dr_read();
                break;
            case SVC_MOV_DR_WRITE:
                do_mov_dr_write();
                break;
            case SVC_INVLPG:
            case SVC_INVPCID:
                pt_retain_release(); // ends what pt_retain_begin kept, as it would end a TLB entry
                break; // otherwise the shadow is always in step: see the CR3 note
            case SVC_WBINVD:
                break;
            case SVC_CLTS:
                if (c->clts_on_host)
                    stop(STOP_FALLBACK, rip_here(c->elr - 4), FB_CLTS, 0, 0);
                c->cr0 &= ~8ULL;
                fp_trap_sync();
                x87_fast_sync();
                break;
            case SVC_LGDT:
                c->gdtr_base = is_legacy32() ? (u32)c->x[R_S0] : c->x[R_S0];
                c->gdtr_limit = (u32)c->x[R_S1];
                c->seg_fast_mask = 0;
                break;
            case SVC_LIDT:
                c->idtr_base = is_legacy32() ? (u32)c->x[R_S0] : c->x[R_S0];
                c->idtr_limit = (u32)c->x[R_S1];
                break;
            case SVC_SGDT:
                if (c->cpl > 0 && (c->cr4 & (1ULL << 11))) {
                    x86_gp0();
                    break;
                }
                c->x[R_S0] = c->gdtr_base;
                c->x[R_S1] = c->gdtr_limit;
                break;
            case SVC_SIDT:
                if (c->cpl > 0 && (c->cr4 & (1ULL << 11))) {
                    x86_gp0();
                    break;
                }
                c->x[R_S0] = c->idtr_base;
                c->x[R_S1] = c->idtr_limit;
                break;
            case SVC_LTR: {
                u64 d[2] = {0, 0};
                u32 sel = (u32)c->x[R_S0] & 0xffff;
                u32 idx = sel & ~7u;
                if (is_legacy32()) {
                    if (!(sel & ~3u) || (sel & 4) || idx + 7 > c->gdtr_limit || !guest_read(c->gdtr_base + idx, &d[0], 8, 0)) {
                        raise_gp(sel & ~3u, rip_here(c->elr - 4));
                        break;
                    }
                    u32 type = (u32)((d[0] >> 40) & 0x1fu);
                    if (type != 9u && type != 11u) {
                        raise_gp(sel & ~3u, rip_here(c->elr - 4));
                        break;
                    }
                    if (!(d[0] & DESC_P)) {
                        deliver(11, sel & ~3u, true, rip_here(c->elr - 4), false);
                        break;
                    }
                    c->tr = (u16)sel;
                    c->tss_base = desc_base(d[0]);
                    c->tss_limit = (u32)desc_limit(d[0]);
                    break;
                }
                if (idx + 15 > c->gdtr_limit || !guest_read(c->gdtr_base + idx, d, 16, 0)) {
                    raise_gp(sel & ~3u, rip_here(c->elr - 4));
                    break;
                }
                c->tr = (u16)sel;
                c->tss_base = ((d[0] >> 16) & 0xffffff) | ((d[0] >> 32) & 0xff000000ULL) | (d[1] << 32);
                c->tss_limit = (u32)((d[0] & 0xffff) | ((d[0] >> 32) & 0xf0000));
                break;
            }
            case SVC_STR:
                if (c->cpl > 0 && (c->cr4 & (1ULL << 11))) {
                    x86_gp0();
                    break;
                }
                c->x[R_S0] = c->tr;
                break;
            case SVC_LLDT: {
                u64 d[2] = {0, 0};
                u32 sel = (u32)c->x[R_S0] & 0xffff, idx = sel & ~7u;
                if (is_legacy32()) {
                    if (sel & ~3u) {
                        if ((sel & 4) || idx + 7 > c->gdtr_limit || !guest_read(c->gdtr_base + idx, &d[0], 8, 0) || ((d[0] >> 40) & 0x1fu) != 2u) {
                            raise_gp(sel & ~3u, rip_here(c->elr - 4));
                            break;
                        }
                        if (!(d[0] & DESC_P)) {
                            deliver(11, sel & ~3u, true, rip_here(c->elr - 4), false);
                            break;
                        }
                    }
                    c->ldtr = (u16)sel;
                    c->ldt_base = (sel & ~3u) ? desc_base(d[0]) : 0;
                    c->ldt_limit = (sel & ~3u) ? (u32)desc_limit(d[0]) : 0;
                    c->seg_fast_mask = 0;
                    break;
                }
                if ((sel & ~3u) && ((sel & 4) || idx + 15 > c->gdtr_limit || !guest_read(c->gdtr_base + idx, d, 16, 0) || ((d[0] >> 40) & 0x1f) != 2)) {
                    raise_gp(sel & ~3u, rip_here(c->elr - 4));
                    break;
                }
                c->ldtr = (u16)sel;
                c->ldt_base = desc_base(d[0]) | d[1] << 32;
                c->ldt_limit = (u32)desc_limit(d[0]);
                c->seg_fast_mask = 0;
                break;
            }
            case SVC_SLDT:
                if (c->cpl > 0 && (c->cr4 & (1ULL << 11))) {
                    x86_gp0();
                    break;
                }
                c->x[R_S0] = c->ldtr;
                break;
            case SVC_MOV_SEG_READ:
                c->x[R_S0] = c->seg_sel[c->x[R_S0] & 7];
                break;
            case SVC_MOV_SEG_WRITE:
                do_mov_seg();
                break;
            case SVC_IN:
            case SVC_OUT: {
                if (c->hybrid && (c->x[R_S0] & 0xffff) == 0x5658)
                    stop(STOP_FALLBACK, rip_here(c->elr - 4), FB_VMPORT, 0, 0);
                u32 iopl = (u32)(c->rflags_sys >> 12) & 3;
                if (c->cpl > iopl) {
                    x86_gp0();
                    break;
                }
                if (n == SVC_IN && c->hybrid && (c->x[R_S0] & 0xffff) == 0x608 && c->x[R_S1] == 4) {
                    u32 seq1 = __atomic_load_n(&c0->pm_tmr_seq, __ATOMIC_ACQUIRE);
                    u32 en = __atomic_load_n(&c0->pm_tmr_enabled, __ATOMIC_ACQUIRE);
                    u64 base_ns = __atomic_load_n(&c0->pm_tmr_base_ns, __ATOMIC_ACQUIRE);
                    u64 floor_tick = __atomic_load_n(&c0->pm_tmr_floor_tick, __ATOMIC_ACQUIRE);
                    u32 seq2 = __atomic_load_n(&c0->pm_tmr_seq, __ATOMIC_ACQUIRE);
                    if (!(seq1 & 1u) && seq1 == seq2 && en) {
                        u64 host_ns = (RSR(cntvct_el0) + c->tsc_counter_offset) * 125 / 3;
                        i64 virt_ns = (i64)(host_ns + base_ns);
                        u64 ticks = 0;
                        if (virt_ns > 0) {
                            u64 ns = (u64)virt_ns;
                            u64 sec = ns / 1000000000ULL;
                            u64 rem = ns - sec * 1000000000ULL;
                            ticks = sec * 3579545ULL + (rem * 3579545ULL) / 1000000000ULL;
                        }
                        if (ticks < floor_tick)
                            ticks = floor_tick;
                        c->x[R_S0] = (u32)(ticks & 0xffffffu);
                        break;
                    }
                }
                c->req_a[0] = c->x[R_S0];
                c->req_a[1] = c->x[R_S1];
                c->req_a[2] = n == SVC_OUT;
                c->req_a[3] = c->x[R_S2];
                if (c->hybrid) // who wrote a port, for the host to report
                    c->req_a[4] = rip_here(c->elr - 4);
                hostcall(HC_PORT);
                if (n == SVC_IN)
                    c->x[R_S0] = c->req_r[0];
                break;
            }
            case SVC_LDMXCSR: {
                u32 v = (u32)c->x[R_S0];
                if (c->cr0 & 8) {
                    c->stat_nm++;
                    deliver(7, 0, false, rip_here(c->elr - 4), false);
                    break;
                }
                if (v & 0xFFFF0000u) {
                    x86_gp0();
                    break;
                }
                if (!c->hybrid && (v & 0x1F80) != 0x1F80)
                    stop(STOP_UNSUPPORTED, rip_here(c->elr - 4), 14, v, 0); // unmasked FP exceptions cannot trap here
                mxcsr_apply(v);
                break;
            }
            case SVC_STMXCSR:
                if (c->cr0 & 8) {
                    c->stat_nm++;
                    deliver(7, 0, false, rip_here(c->elr - 4), false);
                    break;
                }
                c->x[R_S0] = mxcsr_read();
                break;
            case SVC_FXSAVE:
                do_fx(true);
                break;
            case SVC_FXRSTOR:
                do_fx(false);
                break;
            case SVC_XSAVE:
                do_xsave(true);
                break;
            case SVC_XRSTOR:
                do_xsave(false);
                break;
            case SVC_RDRAND:
                if (!c->rdrand_left)
                    hostcall(HC_RDRAND);
                c->x[R_S0] = c->rdrand_buf[--c->rdrand_left];
                break;
            case SVC_XSETBV: {
                u64 val = (u64)(u32)c->x[2] << 32 | (u32)c->x[0];
                if (!(c->cr4 & (1ULL << 18))) {
                    x86_ud();
                    break;
                }
                if (c->cpl != 0 || (u32)c->x[1] != 0 || !(val & 1ULL) || (val & ~7ULL) || ((val & 4ULL) && !(val & 2ULL))) {
                    x86_gp0();
                    break;
                }
                bool was_avx_dis = view_avx_disabled();
                c->xcr0 = val;
                if (view_avx_disabled() != was_avx_dis) {
                    u64 next = next_rip_lit();
                    view_switch(cr3_key(c->cr3), view_mode());
                    c->elr = translate_here(next, 0, 0, false);
                }
                break;
            }
            case SVC_LSL:
                do_lsl_lar(true);
                break;
            case SVC_LAR:
                do_lsl_lar(false);
                break;
            case SVC_X87:
                x87_op();
                break;
            case SVC_H_SHIFT:
                h_shift();
                break;
            case SVC_H_PCMPISTRI:
                h_pcmpistri();
                break;
            case SVC_H_SHD:
                h_shd();
                break;
            case SVC_H_DIV:
                h_div();
                break;
            case SVC_X87_FLUSH_D:
                x87_flush_d();
                break;
            default:
                stop(STOP_UNSUPPORTED, 0, 15, n, c->elr);
        }
    } else if (ec == 0x07) { // SIMD with CR0.TS set
        if (in_rep_stub(c->elr)) { // no x86 FP here, only rep stos's stub, which hybrid mode does not use: on with the plain loop at the call site
            c->elr = c->x[R_LR];
        } else {
            c->stat_nm++;
            deliver(7, 0, false, rip_here(c->elr), false);
        }
    } else if (ec == 0x30) { // hardware breakpoint at target x86 boundary
        bp_off();
    } else if (ec == 0x32) { // software step
        if (pt_step_slot)
            shadow_write_finish();
    } else if (ec == 0x20 || ec == 0x22 || ec == 0x26) {
        stop(STOP_MONITOR_FAULT, 0, c->esr, c->far, c->elr); // translated code cannot fetch or align wrong: an engine bug
    } else {
        stop(STOP_MONITOR_FAULT, 0, c->esr, c->far, c->elr);
    }
    // An invalidated block's entry trap relinks the same x86 instruction;
    // it has not executed even if the new ARM PC is an exact x86 boundary.
    // A retryable data abort or internal REP service can also make no progress.
    exit_check(ec == 0x30 || ec == 0x32 || (ec == 0x15 && !page_rep && n != SVC_DEAD && n != SVC_X87_FLUSH_D), false);
    if (__builtin_expect(prof, 0)) {
        u64 prof_dt = RSR(cntvct_el0) - prof_t0; // paths that leave through mon_restart go uncounted
        if (ec == 0x15) {
            c->prof_svc_ticks[n & 127] += prof_dt;
        } else if (ec == 0x24) {
            u32 k = c->stat_pt_writes != prof_pt ? 0 : c->stat_fills != prof_fill ? 1 : c->stat_mmio + c->stat_mmio_vm != prof_dev ? 2 : 3;
            c->prof_abort_ticks[k] += prof_dt;
            c->prof_abort_n[k]++;
        }
    }
}

void mon_sync(void) {
    me->deopt_synced = false;
    mon_sync_body();
    mon_x87_prepare_enter();
}

static void mon_irq_body(void) {
    me->deopt_synced = false;
    c->irq_ack_gen++;
    view_drain_stale_pins();
    if (me->smc_held)
        __atomic_store_n(&me->smc_held, 0, __ATOMIC_RELEASE);
    // The host raised the virtual IRQ line: a timer expiry, new vectors in the host IRR, an ExtINT, or a request to stop.
    // The timer rearms first, because the host unmasks the virtual timer in this call and an expired compare would fire again.
    apic_timer_check();
    hv_stimer_check();
    if (!c->hybrid)
        sync_host_irq(true);
    bool prof = c->profile_el1 != 0;
    u64 prof_t0 = __builtin_expect(prof, 0) ? RSR(cntvct_el0) : 0;
    apic_merge_host();
    exit_check(false, c->hybrid);
    if (__builtin_expect(prof, 0)) {
        c->prof_irq_ticks += RSR(cntvct_el0) - prof_t0;
        c->prof_irq_n++;
    }
}

void mon_irq(void) {
    mon_irq_body();
    mon_x87_prepare_enter();
}

void mon_fiq(void) { stop(STOP_MONITOR_FAULT, 0, 0, 0, c->elr); }

// Set by the host once: runs first, on the initial entry.
void mon_init(void) {
    u64 entry = c->req_a[0];
    zap_why = KILL_RECLAIM;
    me->wow64_xmm_saved = false;
    me->deopt_synced = false;
    c->mon_fp_mode = 0;
    me->l1_gen = 0;
    c->vcpu_count = c0->vcpu_count ? c0->vcpu_count : 1;
    c->l1_cache_va = PRIV_VA + OFF_L1_CACHE + (u64)cpu_index() * L1_CACHE_BYTES;
    c->irq_shadow_rip = ~0ULL;
    c->seg_fast_mask = 0;
    me->xsave_gpa_page = 0;
    hv_stimer_sync_reset();
    memset(me->cpuid_cache, 0, sizeof(me->cpuid_cache));
    me->hw_bp_active = false;
    me->hw_bp_ok = false;
    u64 dfr0 = RSR(id_aa64dfr0_el1);
    if (((dfr0 >> 12) & 0xf) >= 1) {
        WSR(dbgbcr0_el1, 0);
        WSR(dbgbvr0_el1, 0);
        (void)RSR(dbgbvr0_el1);
        me->hw_bp_ok = true;
    }
    WSR(cntkctl_el1, 2); // EL0VCTEN: rdtsc in translated code reads the virtual counter
    u64 *desc_hole = (u64 *)PRIV(OFF_MON_DATA + (1ULL << 20));
    hole_entry_priv = desc_hole[0];
    hole_entry_ram = desc_hole[1];
    if (desc_hole[2])
        priv_ipa = desc_hole[2];
    if (!((RSR(id_aa64mmfr0_el1) >> 4) & 0xf)) // ASIDBits 0: 8-bit ASIDs (M1..M3)
        asid8 = true;
    View *v = view_find(cr3_key(c->cr3), view_mode());
    c->view = (u32)(v - views);
    if (!me->rs_saved[c->view]) // built by another vCPU
        view_rs_prepare(c->view);
    c->x[R_RS] = me->rs_saved[c->view];
    c->rs_top = view_rs_top(c->view);
    c->x[R_HASH] = v->hash_va;
    c->x[R_CTX] = (u64)c;
    WSR(ttbr0_el1, view_ttbr0(v, asid_switch(v)));
    WSR(ttbr1_el1, v->ttbr1);
    __asm__ volatile("isb");
    mxcsr_apply(c->hybrid ? c->resume_mxcsr : 0x1F80);
    if (!cpu_index()) {
        // Measure the FPCR Hypervisor actually exposes, not the host model.
        // All vCPUs in this VM use that feature set and mxcsr_apply's policy.
        c->fpcr_merges_scalar = (RSR(S3_3_C4_C4_0) & 4) != 0;
    }
    if (!c->hybrid && !c->fcw)
        c->fcw = 0x37F;
    fp_trap_sync();
    x87_fast_sync();
    hv_drain_host_sync();
    hv_stimer_adopt_from_host();
    if (c->compat)
        for (int i = 0; i < 8; i++)
            c->x[i] = (u32)c->x[i];
    c->elr = translate_here(entry, 0, 0, false);
    exit_check(false, false);
    mon_x87_prepare_enter();
    mon_enter_guest();
}

