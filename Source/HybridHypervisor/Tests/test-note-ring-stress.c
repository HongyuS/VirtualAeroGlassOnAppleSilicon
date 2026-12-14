// Multi-threaded lock-free stress test for B4: note_ring_ext bounded CAS reservation +
// unconditional SEQ_CST 2-level bitmap (OFF_NOTE_BITMAP / OFF_NOTE_L1) + linearizable notes_drain.
// Adapted from AotianNeo/VirtualIntelMacOnAppleSilicon@452265eda8 for VirtualAeroGlass's
// OFF_NOTE_BITMAP / OFF_NOTE_L1 + NOTE_RING_EXT_LEN ABI.
//
// Compile & run:
//   clang -O2 -Wall -Wextra -Werror -pthread -I Sources/CEngine/include \
//     Tests/test-note-ring-stress.c Sources/CEngine/api_atomics.c -o /tmp/test-note-ring-stress && \
//     /tmp/test-note-ring-stress
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "engine_abi.h"
#include "engine_api.h"

#define NUM_FRAMES 65536u // 256 MiB simulated RAM
#define NUM_PRODUCERS 6
#define ROUNDS_PER_PRODUCER 2000

static uint8_t *g_priv;
static EngineCtx *g_ctx;
static uint64_t *g_note_l0;
static uint64_t *g_note_l1;
static unsigned char g_page_info[NUM_FRAMES];
static _Atomic uint64_t g_applied[NUM_FRAMES];
static _Atomic uint64_t g_total_notes_enqueued;
static _Atomic uint64_t g_total_applied;
static _Atomic uint64_t g_overflow_drains;

static void note_apply_sim(uint32_t fr) {
    unsigned char pi = __atomic_fetch_and(&g_page_info[fr], (unsigned char)~PI_CODE, __ATOMIC_SEQ_CST);
    if (!(pi & PI_CODE))
        return;
    atomic_fetch_add_explicit(&g_applied[fr], 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_total_applied, 1, memory_order_relaxed);
}

static void drain_ring_locked(void) {
    uint32_t head = __atomic_load_n(&g_ctx->note_head, __ATOMIC_ACQUIRE);
    uint32_t tail = __atomic_load_n(&g_ctx->note_tail, __ATOMIC_RELAXED);
    while (tail != head) {
        uint32_t v = __atomic_load_n(&g_ctx->note_ring_ext[tail % NOTE_RING_EXT_LEN], __ATOMIC_ACQUIRE);
        if (!v)
            break;
        __atomic_store_n(&g_ctx->note_ring_ext[tail % NOTE_RING_EXT_LEN], 0, __ATOMIC_RELEASE);
        tail++;
        __atomic_store_n(&g_ctx->note_tail, tail, __ATOMIC_RELEASE);
        note_apply_sim(v - 1u);
    }
}

static void notes_drain_sim(void) {
    if (__atomic_load_n(&g_ctx->note_head, __ATOMIC_ACQUIRE) == __atomic_load_n(&g_ctx->note_tail, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&g_ctx->note_overflow, __ATOMIC_ACQUIRE))
        return;
    drain_ring_locked();
    if (__atomic_load_n(&g_ctx->note_overflow, __ATOMIC_ACQUIRE)) {
        uint32_t max_fr = (uint32_t)(g_ctx->ram_size >> 12);
        uint32_t l1_words = (max_fr + 4095u) >> 12;
        atomic_fetch_add_explicit(&g_overflow_drains, 1, memory_order_relaxed);
        do {
            __atomic_store_n(&g_ctx->note_overflow, 0, __ATOMIC_SEQ_CST);
            for (uint32_t w1 = 0; w1 < l1_words; w1++) {
                if (!__atomic_load_n(&g_note_l1[w1], __ATOMIC_SEQ_CST))
                    continue;
                uint64_t b1 = __atomic_exchange_n(&g_note_l1[w1], 0ULL, __ATOMIC_SEQ_CST);
                while (b1) {
                    uint32_t idx1 = (uint32_t)__builtin_ctzll(b1);
                    b1 &= b1 - 1ULL;
                    uint32_t w0 = (w1 << 6) | idx1;
                    uint64_t b0 = __atomic_exchange_n(&g_note_l0[w0], 0ULL, __ATOMIC_SEQ_CST);
                    while (b0) {
                        uint32_t idx0 = (uint32_t)__builtin_ctzll(b0);
                        b0 &= b0 - 1ULL;
                        uint32_t fr = (w0 << 6) | idx0;
                        if (fr < max_fr && (__atomic_load_n(&g_page_info[fr], __ATOMIC_ACQUIRE) & PI_CODE))
                            note_apply_sim(fr);
                    }
                }
            }
            drain_ring_locked();
        } while (__atomic_load_n(&g_ctx->note_overflow, __ATOMIC_ACQUIRE));
    }
}

static void *producer_fn(void *arg) {
    uint32_t tid = (uint32_t)(uintptr_t)arg;
    uint32_t rng = 0x9E3779B9u ^ (tid * 0x85EBCA6Bu);
    for (int r = 0; r < ROUNDS_PER_PRODUCER; r++) {
        if ((r & 63) == 0) {
            // Massive burst > NOTE_RING_EXT_LEN (6144 frames) to force overflow!
            uint32_t start = (tid * 2048u) % (NUM_FRAMES - 6144u);
            for (uint32_t fr = start; fr < start + 6144u; fr++)
                __atomic_fetch_or(&g_page_info[fr], PI_CODE, __ATOMIC_SEQ_CST);
            if (engine_ctx_note_write(g_ctx, g_page_info, (uint64_t)start << 12, 6144ULL << 12))
                atomic_fetch_add_explicit(&g_total_notes_enqueued, 1, memory_order_relaxed);
        } else {
            // Low-frame concurrent writes (Race A target: fr < consumer scan cursor).
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            uint32_t fr = (r & 1) ? (rng & 511u) : (rng % NUM_FRAMES);
            uint32_t cnt = 1u + (rng & 15u);
            if (fr + cnt > NUM_FRAMES) cnt = NUM_FRAMES - fr;
            for (uint32_t i = 0; i < cnt; i++)
                __atomic_fetch_or(&g_page_info[fr + i], PI_CODE, __ATOMIC_SEQ_CST);
            if (engine_ctx_note_write(g_ctx, g_page_info, (uint64_t)fr << 12, (uint64_t)cnt << 12))
                atomic_fetch_add_explicit(&g_total_notes_enqueued, 1, memory_order_relaxed);
        }
    }
    return NULL;
}

int main(void) {
    size_t priv_len = (size_t)(OFF_NOTE_L1 + (1ULL << 20));
    g_priv = mmap(NULL, priv_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (g_priv == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    g_ctx = (EngineCtx *)(g_priv + OFF_CTX);
    g_note_l0 = (uint64_t *)(g_priv + OFF_NOTE_BITMAP);
    g_note_l1 = (uint64_t *)(g_priv + OFF_NOTE_L1);
    g_ctx->ram_size = (uint64_t)NUM_FRAMES << 12;

    for (uint32_t fr = 0; fr < NUM_FRAMES; fr++)
        g_page_info[fr] = PI_CODE;

    // Phase 1: Deterministic forced overflow (> NOTE_RING_EXT_LEN without draining) ->
    // verify note_head never exceeds note_tail + NOTE_RING_EXT_LEN and zero ring holes exist.
    bool any = engine_ctx_note_write(g_ctx, g_page_info, 0, (uint64_t)(NOTE_RING_EXT_LEN + 1000u) << 12);
    if (!any) {
        fprintf(stderr, "FAIL: deterministic burst returned false\n");
        return 1;
    }
    uint32_t diff = g_ctx->note_head - g_ctx->note_tail;
    if (diff != NOTE_RING_EXT_LEN) {
        fprintf(stderr, "FAIL: Race B regression! head-tail=%u expected %u\n", diff, NOTE_RING_EXT_LEN);
        return 1;
    }
    if (g_ctx->note_overflow != 1) {
        fprintf(stderr, "FAIL: expected note_overflow==1 on full ring\n");
        return 1;
    }
    for (uint32_t i = 0; i < NOTE_RING_EXT_LEN; i++) {
        if (g_ctx->note_ring_ext[i] == 0) {
            fprintf(stderr, "FAIL: zero hole in ring at slot %u\n", i);
            return 1;
        }
    }
    notes_drain_sim();
    if (g_ctx->note_head != g_ctx->note_tail || g_ctx->note_overflow != 0) {
        fprintf(stderr, "FAIL: post-drain head=%u tail=%u overflow=%u\n",
                g_ctx->note_head, g_ctx->note_tail, g_ctx->note_overflow);
        return 1;
    }
    for (uint32_t fr = 0; fr < NOTE_RING_EXT_LEN + 1000u; fr++) {
        if (g_page_info[fr] & PI_CODE) {
            fprintf(stderr, "FAIL: frame %u stuck with PI_CODE=1 after deterministic overflow drain\n", fr);
            return 1;
        }
        if (atomic_load(&g_applied[fr]) != 1) {
            fprintf(stderr, "FAIL: frame %u applied %llu times (expected 1)\n",
                    fr, (unsigned long long)atomic_load(&g_applied[fr]));
            return 1;
        }
    }

    // Phase 2: Multi-threaded concurrent producers without active consumer -> drain after join.
    memset(g_page_info, 0, sizeof g_page_info);
    pthread_t th[NUM_PRODUCERS];
    for (int i = 0; i < NUM_PRODUCERS; i++) {
        if (pthread_create(&th[i], NULL, producer_fn, (void *)(uintptr_t)i) != 0) {
            perror("pthread_create");
            return 1;
        }
    }
    for (int i = 0; i < NUM_PRODUCERS; i++)
        pthread_join(th[i], NULL);
    notes_drain_sim();
    if (g_ctx->note_head != g_ctx->note_tail || g_ctx->note_overflow != 0) {
        fprintf(stderr, "FAIL: Phase 2 stalled! head=%u tail=%u overflow=%u\n",
                g_ctx->note_head, g_ctx->note_tail, g_ctx->note_overflow);
        return 1;
    }
    uint32_t stuck = 0;
    for (uint32_t fr = 0; fr < NUM_FRAMES; fr++) {
        if (g_page_info[fr] & PI_CODE)
            stuck++;
    }
    if (stuck != 0) {
        fprintf(stderr, "FAIL: Phase 2 left %u frames stuck with PI_CODE=1\n", stuck);
        return 1;
    }

    // Phase 3: True simultaneous consumer + 6 producer threads hammering Race A & Race B.
    for (int i = 0; i < NUM_PRODUCERS; i++)
        pthread_create(&th[i], NULL, producer_fn, (void *)(uintptr_t)(i + 10));
    for (int p = 0; p < 50000; p++)
        notes_drain_sim();
    for (int i = 0; i < NUM_PRODUCERS; i++)
        pthread_join(th[i], NULL);
    notes_drain_sim();
    notes_drain_sim();

    if (g_ctx->note_head != g_ctx->note_tail || g_ctx->note_overflow != 0) {
        fprintf(stderr, "FAIL: Phase 3 stalled! head=%u tail=%u overflow=%u\n",
                g_ctx->note_head, g_ctx->note_tail, g_ctx->note_overflow);
        return 1;
    }
    for (uint32_t fr = 0; fr < NUM_FRAMES; fr++) {
        if (g_page_info[fr] & PI_CODE)
            stuck++;
    }
    if (stuck != 0) {
        fprintf(stderr, "FAIL: Phase 3 left %u frames stuck with PI_CODE=1 (Race A!)\n", stuck);
        return 1;
    }
    for (uint32_t i = 0; i < NOTE_RING_EXT_LEN; i++) {
        if (g_ctx->note_ring_ext[i] != 0) {
            fprintf(stderr, "FAIL: Phase 3 non-zero residual slot %u=%u\n", i, g_ctx->note_ring_ext[i]);
            return 1;
        }
    }

    printf("PASS [note-ring-stress]: ring_len=%u total_applied=%llu overflow_drains=%llu stuck=0\n",
           NOTE_RING_EXT_LEN,
           (unsigned long long)atomic_load(&g_total_applied),
           (unsigned long long)atomic_load(&g_overflow_drains));
    munmap(g_priv, priv_len);
    return 0;
}
