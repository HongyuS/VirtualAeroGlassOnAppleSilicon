// Host-side atomics on state shared with the monitor. Swift has no atomics on imported C fields.
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "engine_abi.h"
#include "engine_api.h"

void engine_spin_hint(void) { __asm__ volatile("yield"); }

bool engine_ctx_post_vector_ex(void *ctx, uint8_t vector, bool level, bool auto_eoi) {
    EngineCtx *c = ctx;
    uint32_t idx = vector / 32;
    uint32_t bit = 1u << (vector & 31);
    uint32_t prev_host;
    // SEQ_CST pairs with apic_update_pending_flag()'s Dekker store-then-scan so
    // apic_irr_pending can never be cleared to 0 while a newly posted host vector sits unseen.
    if (auto_eoi)
        prev_host = __atomic_fetch_or(&c->apic_host_auto_eoi[idx], bit, __ATOMIC_SEQ_CST);
    else if (level)
        prev_host = __atomic_fetch_or(&c->apic_host_level[idx], bit, __ATOMIC_SEQ_CST);
    else
        prev_host = __atomic_fetch_or(&c->apic_host_irr[idx], bit, __ATOMIC_SEQ_CST);
    uint32_t prev_irr = __atomic_load_n(&c->apic_irr[idx], __ATOMIC_ACQUIRE);
    __atomic_store_n(&c->apic_irr_pending, 1, __ATOMIC_SEQ_CST);
    return ((prev_host | prev_irr) & bit) == 0;
}

bool engine_ctx_post_vector(void *ctx, uint8_t vector, bool level) {
    return engine_ctx_post_vector_ex(ctx, vector, level, false);
}

void engine_ctx_apic_sync_from_host(void *ctx, const EngineApicState *s, uint64_t guest_cnt) {
    EngineCtx *c = ctx;
    c->apic_base = s->apic_base;
    c->apic_enabled = s->enabled;
    c->apic_x2apic = s->x2apic;
    c->apic_id = s->id;
    c->apic_id_x2 = s->id_x2;
    c->apic_tpr = s->tpr;
    c->apic_ldr = s->ldr;
    c->apic_dfr = s->dfr;
    c->apic_svr = s->svr;
    c->apic_icr_lo = s->icr_lo;
    c->apic_icr_hi = s->icr_hi;
    c->apic_lvt_timer = s->lvt_timer;
    c->apic_tmict = s->tmict;
    c->apic_tdcr = s->tdcr;
    uint32_t div = s->tdcr & 0xb;
    uint32_t shift = (div & 3) | ((div >> 1) & 4);
    c->apic_timer_shift = shift == 7 ? 0 : shift + 1;
    for (int i = 0; i < 5; i++)
        c->apic_lvt[i] = s->lvt[i];
    uint32_t any_irr = 0;
    for (int i = 0; i < 8; i++) {
        c->apic_isr[i] = s->isr[i];
        c->apic_tmr[i] = s->tmr[i];
        c->apic_irr[i] = s->irr[i];
        c->apic_auto_eoi[i] = s->auto_eoi[i];
        any_irr |= s->irr[i];
        __atomic_store_n(&c->apic_host_irr[i], 0, __ATOMIC_RELEASE);
        __atomic_store_n(&c->apic_host_level[i], 0, __ATOMIC_RELEASE);
        __atomic_store_n(&c->apic_host_auto_eoi[i], 0, __ATOMIC_RELEASE);
    }
    c->hv_synic_valid = s->hv_synic_valid ? 1u : 0u;
    if (c->hv_synic_valid) {
        c->hv_synic_simp = s->hv_synic_simp;
        for (int i = 0; i < 16; i++)
            c->hv_synic_sint[i] = s->hv_synic_sint[i];
    }
    c->hv_stimer_handoff_mask = 0;
    c->hv_stimer_handoff_pending_mask = 0;
    c->hv_stimer_adopt_mask = s->hv_stimer_mask & 0xFu;
    c->hv_stimer_adopt_pending_mask = s->hv_stimer_pending_mask & c->hv_stimer_adopt_mask;
    if (c->hv_stimer_adopt_mask) {
        for (int i = 0; i < 4; i++) {
            c->hv_stimer_adopt_cfg[i] = s->hv_stimer_cfg[i];
            c->hv_stimer_adopt_cnt[i] = s->hv_stimer_cnt[i];
            c->hv_stimer_adopt_pending_exp[i] = s->hv_stimer_pending_exp[i];
        }
    }
    c->hlt_boundary_next_rip = 0;
    __atomic_store_n(&c->apic_irr_pending, any_irr ? 1 : 0, __ATOMIC_RELEASE);
    if (s->enabled && s->remaining_ns && s->tmict) {
        uint64_t delta_cnt = (s->remaining_ns * 3) / 125;
        c->apic_timer_start_cnt = guest_cnt;
        __atomic_store_n(&c->apic_deadline_cnt, guest_cnt + (delta_cnt ? delta_cnt : 1), __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&c->apic_deadline_cnt, 0, __ATOMIC_RELEASE);
    }
}

void engine_ctx_apic_sync_to_host(void *ctx, EngineApicState *s, uint64_t guest_cnt) {
    EngineCtx *c = ctx;
    s->apic_base = c->apic_base;
    s->enabled = c->apic_enabled;
    s->x2apic = c->apic_x2apic;
    s->id = c->apic_id;
    s->id_x2 = c->apic_id_x2;
    s->tpr = c->apic_tpr;
    s->ldr = c->apic_ldr;
    s->dfr = c->apic_dfr;
    s->svr = c->apic_svr;
    s->icr_lo = c->apic_icr_lo;
    s->icr_hi = c->apic_icr_hi;
    s->lvt_timer = c->apic_lvt_timer;
    s->tmict = c->apic_tmict;
    s->tdcr = c->apic_tdcr;
    for (int i = 0; i < 5; i++)
        s->lvt[i] = c->apic_lvt[i];
    for (int i = 0; i < 8; i++) {
        uint32_t host_edge = __atomic_exchange_n(&c->apic_host_irr[i], 0, __ATOMIC_ACQ_REL);
        uint32_t host_lvl = __atomic_exchange_n(&c->apic_host_level[i], 0, __ATOMIC_ACQ_REL);
        uint32_t host_aeoi = __atomic_exchange_n(&c->apic_host_auto_eoi[i], 0, __ATOMIC_ACQ_REL);
        if (host_edge | host_lvl | host_aeoi) {
            c->apic_irr[i] |= (host_edge | host_lvl | host_aeoi);
            c->apic_tmr[i] = (c->apic_tmr[i] & ~(host_edge | host_aeoi)) | host_lvl;
            c->apic_auto_eoi[i] = (c->apic_auto_eoi[i] & ~(host_edge | host_lvl)) | host_aeoi;
        }
        s->isr[i] = c->apic_isr[i];
        s->tmr[i] = c->apic_tmr[i];
        s->irr[i] = c->apic_irr[i];
        s->auto_eoi[i] = c->apic_auto_eoi[i];
    }
    s->hv_synic_valid = 0;
    s->hv_synic_simp = 0;
    memset(s->hv_synic_sint, 0, sizeof(s->hv_synic_sint));
    s->hv_stimer_mask = c->hv_stimer_handoff_mask;
    s->hv_stimer_pending_mask = 0;
    memset(s->hv_stimer_pending_exp, 0, sizeof(s->hv_stimer_pending_exp));
    if (s->hv_stimer_mask) {
        s->hv_stimer_pending_mask = c->hv_stimer_handoff_pending_mask & s->hv_stimer_mask;
        for (int i = 0; i < 4; i++) {
            s->hv_stimer_cfg[i] = c->hv_stimer_handoff_cfg[i];
            s->hv_stimer_cnt[i] = c->hv_stimer_handoff_cnt[i];
            if (s->hv_stimer_pending_mask & (1u << i))
                s->hv_stimer_pending_exp[i] = c->hv_stimer_handoff_pending_exp[i];
        }
        c->hv_stimer_handoff_mask = 0;
        c->hv_stimer_handoff_pending_mask = 0;
    } else if (c->hv_stimer_adopt_mask) {
        // Defensive fallback if engine_run() stopped before EL1 consumed adopted STIMERs.
        s->hv_stimer_mask = c->hv_stimer_adopt_mask;
        s->hv_stimer_pending_mask = c->hv_stimer_adopt_pending_mask & s->hv_stimer_mask;
        for (int i = 0; i < 4; i++) {
            s->hv_stimer_cfg[i] = c->hv_stimer_adopt_cfg[i];
            s->hv_stimer_cnt[i] = c->hv_stimer_adopt_cnt[i];
            if (s->hv_stimer_pending_mask & (1u << i))
                s->hv_stimer_pending_exp[i] = c->hv_stimer_adopt_pending_exp[i];
        }
        c->hv_stimer_adopt_mask = 0;
        c->hv_stimer_adopt_pending_mask = 0;
    }
    s->hlt_boundary_next_rip = c->hlt_boundary_next_rip;
    c->hlt_boundary_next_rip = 0;
    __atomic_store_n(&c->apic_irr_pending, 0, __ATOMIC_RELEASE);
    uint64_t dl = __atomic_load_n(&c->apic_deadline_cnt, __ATOMIC_ACQUIRE);
    if (dl)
        s->remaining_ns = dl > guest_cnt ? ((dl - guest_cnt) * 125) / 3 : 1;
    else
        s->remaining_ns = 0;
}

void engine_ctx_set_stop(void *ctx) { __atomic_store_n(&((EngineCtx *)ctx)->stop_requested, 1, __ATOMIC_RELEASE); }

bool engine_ctx_stop_requested(void *ctx) { return __atomic_load_n(&((EngineCtx *)ctx)->stop_requested, __ATOMIC_ACQUIRE) != 0; }

void engine_ctx_set_irq_line(void *ctx, bool level) { __atomic_store_n(&((EngineCtx *)ctx)->irq_line, level, __ATOMIC_RELEASE); }

uint32_t engine_ctx_get_tpr(void *ctx) { return __atomic_load_n(&((EngineCtx *)ctx)->apic_tpr, __ATOMIC_ACQUIRE); }

void engine_ctx_set_irr_prio(void *ctx, uint32_t prio) { __atomic_store_n(&((EngineCtx *)ctx)->apic_irr_prio, prio, __ATOMIC_RELEASE); }

void engine_ctx_set_hpet(void *ctx, bool enabled, uint64_t base_ns) {
    EngineCtx *c = ctx;
    uint32_t seq = __atomic_load_n(&c->hpet_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&c->hpet_seq, seq + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&c->hpet_enabled, enabled ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&c->hpet_base_ns, base_ns, __ATOMIC_RELEASE);
    __atomic_store_n(&c->hpet_seq, seq + 2, __ATOMIC_RELEASE);
}

void engine_ctx_set_pm_tmr(void *ctx, bool enabled, uint64_t base_ns, uint64_t floor_tick) {
    EngineCtx *c = ctx;
    uint32_t seq = __atomic_load_n(&c->pm_tmr_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&c->pm_tmr_seq, seq + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&c->pm_tmr_enabled, enabled ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&c->pm_tmr_base_ns, base_ns, __ATOMIC_RELEASE);
    __atomic_store_n(&c->pm_tmr_floor_tick, floor_tick, __ATOMIC_RELEASE);
    __atomic_store_n(&c->pm_tmr_seq, seq + 2, __ATOMIC_RELEASE);
}

void engine_ctx_apic_eoi_ptrs(void *ctx, uint32_t **isr, uint32_t **tmr, uint32_t **vapic, uint32_t **pending) {
    EngineCtx *c = ctx;
    if (isr) *isr = c->apic_isr;
    if (tmr) *tmr = c->apic_tmr;
    if (vapic) *vapic = &c->hybrid_apic_vapic;
    if (pending) *pending = &c->hybrid_eoi_pending;
}

void engine_hv_init_block(void *priv, bool enabled, uint32_t feat_eax, uint32_t feat_edx,
                          uint32_t enlighten_eax, uint32_t spinlock_attempts, bool fast_stimer) {
    if (!priv)
        return;
    HvSharedBlock *hv = (HvSharedBlock *)((uint8_t *)priv + HV_SHARED_OFF);
    if (__atomic_load_n(&hv->magic, __ATOMIC_ACQUIRE) == HV_SHARED_MAGIC)
        return;
    memset(hv, 0, HV_SHARED_SIZE);
    hv->version = HV_SHARED_VERSION;
    if (enabled) {
        hv->feat_eax = feat_eax;
        hv->feat_edx = feat_edx;
        hv->enlighten_eax = enlighten_eax;
        hv->spinlock_attempts = spinlock_attempts;
        hv->fast_stimer_ctl = fast_stimer ? 1u : 0u;
        hv->enabled = 1u;
    } else {
        hv->enabled = 0u;
    }
    __atomic_store_n(&hv->magic, HV_SHARED_MAGIC, __ATOMIC_RELEASE);
}

void engine_hv_reset_state(void *priv) {
    if (!priv)
        return;
    HvSharedBlock *hv = (HvSharedBlock *)((uint8_t *)priv + HV_SHARED_OFF);
    if (__atomic_load_n(&hv->magic, __ATOMIC_ACQUIRE) != HV_SHARED_MAGIC)
        return;
    __atomic_store_n(&hv->guest_os_id, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&hv->hypercall_msr, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&hv->ref_tsc_msr, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&hv->tsc_seq, 0u, __ATOMIC_RELEASE);
    uint32_t prev_ctl = __atomic_load_n(&hv->fast_stimer_ctl, __ATOMIC_RELAXED);
    uint32_t next_ctl = (((prev_ctl >> 1) + 1u) << 1) | (prev_ctl & 1u);
    __atomic_store_n(&hv->fast_stimer_ctl, next_ctl, __ATOMIC_RELEASE);
    for (int i = 0; i < MAX_VCPUS; i++) {
        __atomic_store_n(&hv->cpu[i].apic_assist_msr, 0ULL, __ATOMIC_RELEASE);
        hv->cpu[i].pending_apic_assist_val = 0ULL;
        __atomic_store_n(&hv->cpu[i].pending_apic_assist, 0u, __ATOMIC_RELEASE);
    }
    hv->part_sync_gen_os_id = 0ULL;
    hv->part_sync_gen_hypercall = 0ULL;
    hv->part_sync_gen_ref_tsc = 0ULL;
    hv->pending_guest_os_id = 0ULL;
    hv->pending_hypercall_msr = 0ULL;
    hv->pending_ref_tsc_msr = 0ULL;
    __atomic_store_n(&hv->part_sync_done_gen, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&hv->part_sync_seq, 0ULL, __ATOMIC_RELEASE);
}

bool engine_hv_fast_stimer_enabled_priv(void *priv) {
    if (!priv)
        return false;
    HvSharedBlock *hv = (HvSharedBlock *)((uint8_t *)priv + HV_SHARED_OFF);
    return __atomic_load_n(&hv->magic, __ATOMIC_ACQUIRE) == HV_SHARED_MAGIC &&
           hv->enabled != 0 &&
           (__atomic_load_n(&hv->fast_stimer_ctl, __ATOMIC_ACQUIRE) & 1u) != 0 &&
           (hv->feat_eax & HV_FEAT_SYNTIMERS) != 0 &&
           ((hv->feat_eax & HV_FEAT_SYNIC) != 0 ||
            (hv->feat_edx & HV_FEAT_STIMER_DIRECT_EDX) != 0);
}

void engine_hv_get_state(void *priv, uint32_t cpu_index, EngineHyperVState *out) {
    if (!out)
        return;
    out->guest_os_id = 0;
    out->hypercall_msr = 0;
    out->ref_tsc_msr = 0;
    out->apic_assist_msr = 0;
    if (!priv || cpu_index >= MAX_VCPUS)
        return;
    HvSharedBlock *hv = (HvSharedBlock *)((uint8_t *)priv + HV_SHARED_OFF);
    if (__atomic_load_n(&hv->magic, __ATOMIC_ACQUIRE) != HV_SHARED_MAGIC ||
        __atomic_load_n(&hv->enabled, __ATOMIC_ACQUIRE) == 0)
        return;
    uint32_t feat = __atomic_load_n(&hv->feat_eax, __ATOMIC_RELAXED);
    uint64_t s1, done, g_os, g_hc, g_tsc, v_os, v_hc, v_tsc;
    for (;;) {
        s1 = __atomic_load_n(&hv->part_sync_seq, __ATOMIC_ACQUIRE);
        if (s1 & 1ULL) {
            __asm__ volatile("yield");
            continue;
        }
        done = __atomic_load_n(&hv->part_sync_done_gen, __ATOMIC_ACQUIRE);
        g_os = hv->part_sync_gen_os_id;
        g_hc = hv->part_sync_gen_hypercall;
        g_tsc = hv->part_sync_gen_ref_tsc;
        v_os = hv->pending_guest_os_id;
        v_hc = hv->pending_hypercall_msr;
        v_tsc = hv->pending_ref_tsc_msr;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&hv->part_sync_seq, __ATOMIC_ACQUIRE) == s1)
            break;
    }
    bool os_pending = g_os > done && g_os <= s1;
    bool hc_pending = g_hc > done && g_hc <= s1;
    bool tsc_pending = g_tsc > done && g_tsc <= s1;

    uint64_t os_id = os_pending ? v_os : __atomic_load_n(&hv->guest_os_id, __ATOMIC_ACQUIRE);
    uint64_t hc_msr;
    if (hc_pending) {
        hc_msr = (os_id != 0 && (v_hc & 1ULL)) ? ((v_hc & ~0xFFFULL) | 1ULL) : (v_hc & ~1ULL);
    } else {
        hc_msr = __atomic_load_n(&hv->hypercall_msr, __ATOMIC_ACQUIRE);
        if (os_pending && !os_id)
            hc_msr &= ~1ULL;
    }
    uint64_t tsc_msr = (tsc_pending && (feat & HV_FEAT_REFERENCE_TSC))
        ? v_tsc : __atomic_load_n(&hv->ref_tsc_msr, __ATOMIC_ACQUIRE);

    HvCpuShared *hvc = &hv->cpu[cpu_index];
    uint64_t aa_msr;
    if (__atomic_load_n(&hvc->pending_apic_assist, __ATOMIC_ACQUIRE) != 0 &&
        (feat & HV_FEAT_APIC_ACCESS)) {
        aa_msr = hvc->pending_apic_assist_val;
    } else {
        aa_msr = __atomic_load_n(&hvc->apic_assist_msr, __ATOMIC_ACQUIRE);
    }

    out->guest_os_id = os_id;
    out->hypercall_msr = hc_msr;
    out->ref_tsc_msr = tsc_msr;
    out->apic_assist_msr = aa_msr;
}

void engine_hv_sync_from_host(void *priv, uint32_t cpu_index, const EngineHyperVState *state, uint32_t mask) {
    if (!priv || !state || !mask || cpu_index >= MAX_VCPUS)
        return;
    HvSharedBlock *hv = (HvSharedBlock *)((uint8_t *)priv + HV_SHARED_OFF);
    if (__atomic_load_n(&hv->magic, __ATOMIC_ACQUIRE) != HV_SHARED_MAGIC ||
        __atomic_load_n(&hv->enabled, __ATOMIC_ACQUIRE) == 0)
        return;
    uint32_t part_mask = mask & (ENGINE_HV_SYNC_GUEST_OS_ID | ENGINE_HV_SYNC_HYPERCALL | ENGINE_HV_SYNC_REF_TSC);
    if (part_mask) {
        uint64_t s = __atomic_load_n(&hv->part_sync_seq, __ATOMIC_RELAXED);
        uint64_t next = s + 2ULL;
        __atomic_store_n(&hv->part_sync_seq, s + 1ULL, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (part_mask & ENGINE_HV_SYNC_GUEST_OS_ID) {
            hv->pending_guest_os_id = state->guest_os_id;
            hv->part_sync_gen_os_id = next;
        }
        if (part_mask & ENGINE_HV_SYNC_HYPERCALL) {
            hv->pending_hypercall_msr = state->hypercall_msr;
            hv->part_sync_gen_hypercall = next;
        }
        if (part_mask & ENGINE_HV_SYNC_REF_TSC) {
            hv->pending_ref_tsc_msr = state->ref_tsc_msr;
            hv->part_sync_gen_ref_tsc = next;
        }
        __atomic_store_n(&hv->part_sync_seq, next, __ATOMIC_RELEASE);
    }
    if (mask & ENGINE_HV_SYNC_APIC_ASSIST) {
        HvCpuShared *hvc = &hv->cpu[cpu_index];
        hvc->pending_apic_assist_val = state->apic_assist_msr;
        __atomic_store_n(&hvc->pending_apic_assist, 1u, __ATOMIC_RELEASE);
    }
}

// Puts each frame of a written range that holds code or page tables on the monitor's list. True if there were any: the vCPU then needs a kick.
// Uses unconditional SEQ_CST 2-level bitmap publication + bounded CAS reservation on note_head so full-ring
// overflow neither leaves permanent zero holes nor misses concurrent lower-frame writes.
bool engine_ctx_note_write(void *ctx, const unsigned char *page_info, uint64_t gpa, uint64_t bytes) {
    EngineCtx *c = ctx;
    bool any = false;
    if (!bytes || gpa >= c->ram_size)
        return false;
    uint64_t top = (bytes < c->ram_size - gpa) ? (gpa + bytes) : c->ram_size;
    uint8_t *priv = (uint8_t *)ctx - OFF_CTX;
    uint64_t *note_l0 = (uint64_t *)(priv + OFF_NOTE_BITMAP);
    uint64_t *note_l1 = (uint64_t *)(priv + OFF_NOTE_L1);
    for (uint64_t at = gpa & ~0xFFFULL; at < top; at += 4096) {
        uint32_t fr = (uint32_t)(at >> 12);
        if (!(__atomic_load_n(&page_info[fr], __ATOMIC_ACQUIRE) & (PI_CODE | PI_PT)))
            continue;
        any = true;
        // Publish 2-level bitmap bits with SEQ_CST before ring reservation or overflow flag
        // so concurrent overflow drains can never miss fr.
        __atomic_fetch_or(&note_l0[fr >> 6], 1ULL << (fr & 63u), __ATOMIC_SEQ_CST);
        __atomic_fetch_or(&note_l1[fr >> 12], 1ULL << ((fr >> 6) & 63u), __ATOMIC_SEQ_CST);
        uint32_t head = __atomic_load_n(&c->note_head, __ATOMIC_ACQUIRE);
        for (;;) {
            uint32_t tail = __atomic_load_n(&c->note_tail, __ATOMIC_ACQUIRE);
            if ((uint32_t)(head - tail) >= NOTE_RING_EXT_LEN) {
                __atomic_store_n(&c->note_overflow, 1, __ATOMIC_SEQ_CST);
                break;
            }
            if (__atomic_compare_exchange_n(&c->note_head, &head, head + 1u, true,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&c->note_ring_ext[head % NOTE_RING_EXT_LEN], fr + 1u, __ATOMIC_RELEASE);
                break;
            }
        }
    }
    return any;
}

bool engine_ctx_irq_due(void *ctx, uint64_t guest_cnt) {
    EngineCtx *c = ctx;
    if (__atomic_load_n(&c->irq_line, __ATOMIC_ACQUIRE))
        return true;
    for (int i = 0; i < 8; i++)
        if (__atomic_load_n(&c->apic_host_irr[i], __ATOMIC_ACQUIRE) |
            __atomic_load_n(&c->apic_host_level[i], __ATOMIC_ACQUIRE) |
            __atomic_load_n(&c->apic_host_auto_eoi[i], __ATOMIC_ACQUIRE))
            return true;
    uint64_t stimer_dl = __atomic_load_n(&c->hv_stimer_deadline_cnt, __ATOMIC_ACQUIRE);
    if (stimer_dl && guest_cnt >= stimer_dl)
        return true;
    if (c->apic_lvt_timer & 0x10000)
        return false;
    uint64_t deadline = __atomic_load_n(&c->apic_deadline_cnt, __ATOMIC_ACQUIRE);
    return deadline && guest_cnt >= deadline;
}

bool engine_ctx_has_host_kick(void *ctx) {
    EngineCtx *c = ctx;
    for (int i = 0; i < 8; i++)
        if (__atomic_load_n(&c->apic_host_irr[i], __ATOMIC_ACQUIRE) |
            __atomic_load_n(&c->apic_host_level[i], __ATOMIC_ACQUIRE) |
            __atomic_load_n(&c->apic_host_auto_eoi[i], __ATOMIC_ACQUIRE))
            return true;
    return false;
}

void engine_ctx_set_host_kick(void *ctx) {
    __atomic_store_n(&((EngineCtx *)ctx)->host_kick_pending, 1, __ATOMIC_RELEASE);
}

bool engine_ctx_take_host_kick(void *ctx) {
    EngineCtx *c = ctx;
    if (__atomic_exchange_n(&c->host_kick_pending, 0, __ATOMIC_ACQ_REL))
        return true;
    for (int i = 0; i < 8; i++)
        if (__atomic_load_n(&c->apic_host_irr[i], __ATOMIC_ACQUIRE) |
            __atomic_load_n(&c->apic_host_level[i], __ATOMIC_ACQUIRE) |
            __atomic_load_n(&c->apic_host_auto_eoi[i], __ATOMIC_ACQUIRE))
            return true;
    return false;
}

void engine_ctx_set_hostmem_window(void *ctx, uint64_t base, uint64_t end) {
    EngineCtx *c = ctx;
    if (end == 0) {
        __atomic_store_n(&c->hostmem_remap_end, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&c->hostmem_remap_base, 0ULL, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&c->hostmem_remap_base, base, __ATOMIC_RELEASE);
        __atomic_store_n(&c->hostmem_remap_end, end, __ATOMIC_RELEASE);
    }
}

void engine_ctx_set_hostmem_bg_mapped(void *ctx0, bool mapped) {
    EngineCtx *c0 = ctx0;
    __atomic_store_n(&c0->hostmem_bg_mapped, mapped ? 1u : 0u, __ATOMIC_SEQ_CST);
}

bool engine_ctx_take_hostmem_bg_installed(void *ctx0) {
    EngineCtx *c0 = ctx0;
    return __atomic_exchange_n(&c0->hostmem_bg_installed, 0u, __ATOMIC_SEQ_CST) != 0u;
}

void engine_ctx_set_hostmem_arena(void *ctx0, uint64_t base, uint64_t end) {
    EngineCtx *c0 = ctx0;
    if (end == 0) {
        __atomic_store_n(&c0->hostmem_arena_end, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&c0->hostmem_arena_base, 0ULL, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&c0->hostmem_arena_base, base, __ATOMIC_RELEASE);
        __atomic_store_n(&c0->hostmem_arena_end, end, __ATOMIC_RELEASE);
    }
}

bool engine_ctx_ipa_in_hostmem_window(void *ctx0, uint64_t ipa) {
    EngineCtx *c0 = ctx0;
    uint64_t end = __atomic_load_n(&c0->hostmem_remap_end, __ATOMIC_ACQUIRE);
    if (!end)
        return false;
    uint64_t base = __atomic_load_n(&c0->hostmem_remap_base, __ATOMIC_ACQUIRE);
    return ipa >= base && ipa < end;
}

uint64_t engine_ctx_bump_hostmem_flush_req(void *ctx0) {
    EngineCtx *c0 = ctx0;
    return __atomic_add_fetch(&c0->hostmem_flush_req_gen, 1ULL, __ATOMIC_ACQ_REL);
}

uint64_t engine_ctx_load_hostmem_flush_done(void *ctx0) {
    EngineCtx *c0 = ctx0;
    return __atomic_load_n(&c0->hostmem_flush_done_gen, __ATOMIC_ACQUIRE);
}

void engine_ctx_set_direct_flush(void *ctx) {
    EngineCtx *c = ctx;
    __atomic_fetch_or(&c->direct_flush, DIRECT_FLUSH_ALL, __ATOMIC_RELEASE);
}

void engine_ctx_set_direct_flush_flags(void *ctx, uint32_t flags) {
    EngineCtx *c = ctx;
    __atomic_fetch_or(&c->direct_flush, flags, __ATOMIC_RELEASE);
}

uint32_t engine_ctx_load_direct_flush(void *ctx) {
    EngineCtx *c = ctx;
    return __atomic_load_n(&c->direct_flush, __ATOMIC_ACQUIRE);
}

void engine_ctx_set_in_vcpu_run(void *ctx, bool running) {
    EngineCtx *c = ctx;
    __atomic_store_n(&c->host_in_vcpu_run, running ? 1u : 0u, __ATOMIC_RELEASE);
}

bool engine_ctx_is_in_vcpu_run(void *ctx) {
    EngineCtx *c = ctx;
    return __atomic_load_n(&c->host_in_vcpu_run, __ATOMIC_ACQUIRE) != 0u;
}

uint64_t engine_ctx_bump_vcpu_exit_epoch(void *ctx) {
    EngineCtx *c = ctx;
    return __atomic_add_fetch(&c->host_vcpu_exit_epoch, 1ULL, __ATOMIC_ACQ_REL);
}

uint64_t engine_ctx_load_vcpu_exit_epoch(void *ctx) {
    EngineCtx *c = ctx;
    return __atomic_load_n(&c->host_vcpu_exit_epoch, __ATOMIC_ACQUIRE);
}

void engine_hostmem_remap_write(void *priv, uint64_t offset_4k, uint64_t pages_4k, uint32_t first_ipa_pfn) {
    if (!priv || offset_4k >= HOSTMEM_REMAP_ENTRIES)
        return;
    uint32_t *tbl = (uint32_t *)((uint8_t *)priv + OFF_HOSTMEM_REMAP);
    uint64_t limit = HOSTMEM_REMAP_ENTRIES - offset_4k;
    if (pages_4k > limit)
        pages_4k = limit;
    for (uint64_t k = 0; k < pages_4k; k++) {
        __atomic_store_n(&tbl[offset_4k + k], first_ipa_pfn + (uint32_t)k, __ATOMIC_RELEASE);
    }
    // Pair SEQ_CST with monitor resolve_direct_ipa() Dekker re-read so a concurrent
    // background PTE install either observes the new remap entry or triggers a flush.
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

void engine_hostmem_remap_clear(void *priv, uint64_t offset_4k, uint64_t pages_4k) {
    if (!priv || offset_4k >= HOSTMEM_REMAP_ENTRIES)
        return;
    uint32_t *tbl = (uint32_t *)((uint8_t *)priv + OFF_HOSTMEM_REMAP);
    uint64_t limit = HOSTMEM_REMAP_ENTRIES - offset_4k;
    if (pages_4k > limit)
        pages_4k = limit;
    for (uint64_t k = 0; k < pages_4k; k++) {
        __atomic_store_n(&tbl[offset_4k + k], 0u, __ATOMIC_RELEASE);
    }
}

// RAM mapped as QEMU's memory-backend-shm does it, for the hybrid test. shm_open is variadic, so Swift can't call it.
void *engine_test_shared_ram(uint64_t bytes) {
    char name[] = "/lc-engine-test-ram";
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    shm_unlink(name);
    if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0)
        return NULL;
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}
