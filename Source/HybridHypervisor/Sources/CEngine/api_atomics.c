// Host-side atomics on state shared with the monitor. Swift has no atomics on imported C fields.
#include <fcntl.h>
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
    c->hv_stimer_handoff_mask = 0;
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
    s->hv_stimer_mask = c->hv_stimer_handoff_mask;
    if (s->hv_stimer_mask) {
        for (int i = 0; i < 4; i++) {
            s->hv_stimer_cfg[i] = c->hv_stimer_handoff_cfg[i];
            s->hv_stimer_cnt[i] = c->hv_stimer_handoff_cnt[i];
        }
        c->hv_stimer_handoff_mask = 0;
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
