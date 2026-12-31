// Layout and calling conventions shared by the translator, the EL1 monitor (Monitor/) and the Swift control plane.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "note-rescan-profile.h"

// Register pinning for translated code (EL0). x86 rax,rcx,rdx,rbx,rsp,rbp,rsi,rdi,r8-r15 are x0-x15, xmm0-15 are v0-15.
// The upper halves of ymm0-7 are v16-v23, at all times: no emitter or stub may use those as scratch (x87 Turbo uses d26..d31).
// The host reads and writes them with the rest of the vCPU's registers. The upper halves of ymm8-15 are EngineCtx.ymm_hi[8..15];
// ymm_hi[0..7] only carries the eight through the monitor's xsave and xrstor, which fill it from the registers (mon_ymm_save) and load
// them from it (mon_ymm_restore).
#define YMM_PINNED 8
#define V_YMM_HI 16
#define R_S0 16 // scratch
#define R_S1 17 // scratch
#define R_CTX 18 // EngineCtx, in private memory
#define R_HASH 19 // indirect-branch table of the current view
#define R_AD 20 // scratch, usually an address
#define R_PF 21 // lazy PF: low byte of the last flag-setting result
#define R_S2 22 // scratch
#define R_S3 23 // scratch
#define R_S4 24 // scratch
#define R_AF 25 // lazy AF: bit 4 of (R_AF ^ R_PF)
#define R_RS 26 // shadow return stack pointer of the current view
#define R_GS 27 // x86 GS base
#define R_FS 28 // x86 FS base
#define R_S5 29 // scratch
#define R_LR 30 // scratch, bl/ret pairing

// Private memory. Mapped from PRIV_IPA (or PRIV_IPA_LARGE when RAM > 56 GB on 40-bit IPA hosts)
// and in every shadow root at PRIV_VA (non-canonical for x86: bit 47 set, top bits clear).
#define PRIV_IPA 0xE00000000ULL // 56 GB; 56 GB + 8 GB = 64 GB (fits in 36-bit IPA; RAM > 56 GB uses PRIV_IPA_LARGE)
#define PRIV_IPA_LARGE 0xF000000000ULL // 960 GB; used on 40-bit IPA hosts when RAM reaches past 56 GB
#define PRIV_VA 0xF00000000000ULL
#define PRIV_SIZE (8ULL << 30) // reserved, touched lazily (8 GB virtual; unused pages cost 0 physical RAM)

#define OFF_MON_TEXT 0ULL // EL1 rx: vectors, monitor text and rodata
#define OFF_MON_DATA (2ULL << 20) // EL1 rw: monitor data, handoff
#define OFF_STUBS_IMG (4ULL << 20) // Mach-O __EL0 load address (4 KB), copied to OFF_STUBS and OFF_STUBS2
#define STUBS_BYTES (4ULL << 20) // 4 KB stubs + ~4 MB far-branch islands at the midpoint of each code cache bank
// HC_TRANSLATE's reply when another vCPU holds the translator and an interrupt is due here: nothing translated.
#define TR_BUSY 0xB05B05ULL
#define OFF_CTX (6ULL << 20) // EL0 rw: one EngineCtx per vCPU, CTX_SLOT apart. x18 holds this vCPU's
#define MAX_VCPUS 64
#define CTX_SLOT (64ULL << 10)
#define OFF_CTX_END (10ULL << 20) // 4 MB = 64 * 64 KB
#define OFF_MON_CPU (10ULL << 20) // EL1 rw: per vCPU, CTX_SLOT apart too (10..14 MB), the monitor's own state and stack
#define OFF_CONST (14ULL << 20) // EL0 ro: tables translated code reads, as it cannot read its own code cache (14..16 MB). recip.h's come first
#define OFF_CONST_GF2P8_INV (OFF_CONST + 0x4000ULL) // 256-byte GF(2^8) multiplicative inverse LUT mod 0x11B (inv(0) = 0)
#define OFF_PT (16ULL << 20) // EL1 rw: static hole tables (16..20 MB)
#define PT_STATIC_BYTES (4ULL << 20)
// Exact per-frame DMA/TCG write overflow bitmaps (128..146 MB, lazily paged; 16 MB L0 = 1 bit/frame up to 512 GB, 256 KB L1 = 1 bit/64 L0 words).
#define OFF_NOTE_BITMAP (128ULL << 20)
#define OFF_NOTE_L1 (144ULL << 20)
#define HASH_ENTRIES (1ULL << 17)
#define HASH_BYTES (HASH_ENTRIES * 16)
// The region where XNU nests its shared libraries (dyld shared cache), whatever process maps it.
// Snow Leopard..Sierra slide up into 0x7FFFC0000000..0x7FFFFEFFFFFF (2 MB L1 page tables);
// Mojave starts at 0x7FFF00000000, Monterey..Tahoe at 0x7FF800000000 (1 GB L2 directories).
// Stop at 0x7FFFFF000000 so the 64-bit commpage (0x7FFFFFE00000) stays excluded.
#define SHARED_USER_BASE 0x7FF800000000ULL
#define SHARED_USER_END 0x7FFFFF000000ULL
static inline bool engine_shared_user_address(uint64_t rip) {
    return rip >= SHARED_USER_BASE && rip < SHARED_USER_END && (rip & ((1ULL << 30) - 1)) < (1ULL << 30) - 4096;
}
#define SHARED_USER_DIRS 512
// 32-bit shared regions reuse 2MB page tables, not necessarily entire 1GB
// directories. Keep the virtual slot in the identity too: a keeper must map
// this same table at this same address. Put the 11-bit virtual slot in bits
// 51..61 so physical addresses up to 512 GB+ never collide with it.
#define SHARED_COMPAT_TAG (1ULL << 63)
#define SHARED_COMPAT_KERNEL (1ULL << 62)
// 64-bit macOS 10.6-10.12 (Snow Leopard through Sierra) nests the dyld shared
// cache at level 1 (2 MB page tables) rather than level 2 (1 GB directories).
// Tag with bit 61 and carry the 14-bit 2 MB slot offset from SHARED_USER_BASE in bits 44..57.
#define SHARED_USER_PT_TAG (1ULL << 61)
static inline bool engine_shared_user_pt_address(uint64_t rip) {
    return rip >= SHARED_USER_BASE && rip < SHARED_USER_END && (rip & ((1ULL << 21) - 1)) < (1ULL << 21) - 4096;
}
// A 32-bit (compat) domain carries rip bits 21..31 in bits 51..61, so one for code at or above 2 GB (Lion's
// and Snow Leopard's 32-bit system libraries) also has bit 61 set: test the 64-bit 2 MB PT kind with this, never the bit alone.
static inline bool engine_shared_is_user_pt_domain(uint64_t domain) {
    return (domain & (SHARED_COMPAT_TAG | SHARED_USER_PT_TAG)) == SHARED_USER_PT_TAG;
}
static inline uint64_t engine_shared_user_pt_domain(uint64_t rip, uint64_t table) {
    return SHARED_USER_PT_TAG | (((rip - SHARED_USER_BASE) >> 21) << 44) | table;
}
static inline bool engine_shared_compat_address(uint64_t rip) {
    return rip < (1ULL << 32) && (rip & ((1ULL << 21) - 1)) < (1ULL << 21) - 4096;
}
static inline uint64_t engine_shared_compat_domain(uint64_t rip, uint64_t table) {
    return SHARED_COMPAT_TAG | ((rip >> 21) << 51) | table;
}
#define MAX_VIEWS 512 // two per x86 address space; keeps mirror_head chains and shadow DRAM working set cache-hot
#define OFF_MIRROR_HEAD (1280ULL << 20) // EL1 rw, u32 per guest frame (512 MB = 512 GB RAM max, lazily paged)
#define OFF_RMAP_HEAD (1792ULL << 20) // EL1 rw, u32 per guest frame (512 MB = 512 GB RAM max, lazily paged)
#define OFF_PAGEINFO (2304ULL << 20) // EL1 rw, one byte per guest page frame (128 MB = 512 GB RAM max, lazily paged)
#define MAX_RAM_BYTES (512ULL << 30)
// Lock-free global shared-domain lookup table (EL0/EL1 ro, host rw): (key, rip) -> arm in Part 0.
#define OFF_SHARED_HASH (2432ULL << 20) // 2432..2560 MB (128 MB, lazily paged)
#define SHARED_HASH_BITS 22
#define SHARED_HASH_ENTRIES (1ULL << SHARED_HASH_BITS)
#define SHARED_HASH_BYTES (SHARED_HASH_ENTRIES * 32ULL)
// Part 0 (shared kernel + dyld shared cache): 500 MB span (two 250 MB banks, each with 4 MB stubs+islands at its midpoint)
// so every word in [0..250 MB) is within ARM64 +-128 MB b/bl reach of OFF_STUBS and every word in [250..500 MB) is within reach of OFF_STUBS_0B.
#define OFF_CC (2560ULL << 20) // 2560..3060 MB (two 250 MB banks, compact for host RAM/SLC)
#define OFF_STUBS (OFF_CC + (124ULL << 20)) // 2684..2688 MB (serves 2560..2810 MB)
#define OFF_STUBS_0B (OFF_CC + (374ULL << 20)) // 2934..2938 MB (serves 2810..3060 MB)
#define CC_SIZE (250ULL << 20) // single bank size (Part 1 size and Part 0 half-bank size)
#define CC0_SIZE (500ULL << 20) // Part 0 total size (two 250 MB banks)
#define CC0_HALF_WORD (CC_SIZE / 4)
// Part 1 (per-view private code): 250 MB span + midpoint stubs at +512 MB from Part 0.
#define OFF_CC2 (3072ULL << 20) // 3072..3322 MB
#define OFF_STUBS2 (OFF_CC2 + (124ULL << 20)) // 3196..3200 MB
#define CC_PART2_WORD ((OFF_CC2 - OFF_CC) / 4)
// Block tables and PC maps: Part 0 has 2M blocks / 192 MB PcMap (50M insns), Part 1 has 1M blocks / 96 MB PcMap (25M insns).
#define BLOCKS_MAX (2ULL << 20) // 64 MB for Part 0 block table
#define BLOCKS_MAX_1 (1ULL << 20) // 32 MB for Part 1 block table
#define PCMAP_BYTES (192ULL << 20) // 50M PcMap entries for Part 0
#define PCMAP_BYTES_1 (96ULL << 20) // 25M PcMap entries for Part 1
#define OFF_BLOCKS (3328ULL << 20) // 3328..3392 MB
#define OFF_PCMAP (3392ULL << 20) // 3392..3584 MB
#define OFF_BLOCKS2 (3584ULL << 20) // 3584..3616 MB
#define OFF_PCMAP2 (3616ULL << 20) // 3616..3712 MB
// Shadow page table metadata, PTE->rmap map, and 1 GB shadow pool (3712..5504 MB, lazily paged).
#define OFF_SHADOW_META (3712ULL << 20) // EL1 rw: shadow page descriptors (32 MB), rmap nodes (224 MB) (3712..3968 MB)
#define OFF_PTE_RMAP (3968ULL << 20) // EL1 rw: u32 rmap node index per shadow pool PTE slot (3968..4480 MB, 512 MB)
#define OFF_SHADOW_POOL (4480ULL << 20) // EL1 rw: 1024 MB = 262,144 4 KB shadow pages (4480..5504 MB)
#define SHADOW_POOL_BYTES (1024ULL << 20)
// Per-view indirect-branch tables (1024 MB) and per-vCPU return stacks (512 MB) (5504..7040 MB < 8192 MB PRIV_SIZE, lazily paged).
#define OFF_HASH (5504ULL << 20) // EL0 ro, per view: 512 * 2 MB = 1024 MB (5504..6528 MB)
#define OFF_RSTACKS (OFF_HASH + MAX_VIEWS * HASH_BYTES) // EL0 rw, per vCPU and view: 64 * 512 * 16 KB = 512 MB (6528..7040 MB)
// Stage-1 2 MiB L2 Block + 64 KiB PTE_CONT rmap tables (7072..7089 MB, lazily paged).
#define OFF_RMAP2M_HEAD (7072ULL << 20) // EL1 rw: u32 per 2 MiB chunk (512 GB / 2 MiB = 262,144 = 1 MB)
#define OFF_RMAP2M_NODES (7073ULL << 20) // EL1 rw: 16 MB = 2M 8-byte RmapNodes
#define RMAP2M_NODES ((16ULL << 20) / 8)
// Striped 5-level shadow PT lock arrays (7092..7093 MB, EL1 rw, lazily paged).
#define OFF_STRIPED_LOCKS (7092ULL << 20)
// Per-vCPU L1 indirect/ret lookup cache (20..24 MB, EL0/EL1 rw, 2 MiB aligned, lazily paged; 14 MiB above OFF_CTX).
#define OFF_L1_CACHE (20ULL << 20)
#define L1_CACHE_ENTRIES 4096ULL
#define L1_CACHE_BYTES (L1_CACHE_ENTRIES * 16ULL)
#define L1_CACHE_TOTAL_BYTES (MAX_VCPUS * L1_CACHE_BYTES)
// Cold-path deferred flag reconstruction metadata (7104..7152 MB, host/EL1 rw, lazily paged).
#define OFF_FLAG_DEOPT (7104ULL << 20)
#define FLAG_DEOPT_BYTES (32ULL << 20)
#define OFF_FLAG_DEOPT2 (7136ULL << 20)
#define FLAG_DEOPT_BYTES_1 (16ULL << 20)
// 4 KiB-granule BAR4 Stage-1 GPA->IPA remap table (7152..7168 MB, host/EL1 rw, lazily paged):
// u32 IPA frame number (ipa >> 12) per 4 KiB BAR4 page up to 16 GiB (0 = unmapped).
#define OFF_HOSTMEM_REMAP (7152ULL << 20)
#define HOSTMEM_REMAP_MAX_BYTES (16ULL << 30)
#define HOSTMEM_REMAP_ENTRIES (HOSTMEM_REMAP_MAX_BYTES >> 12)
#define HOSTMEM_REMAP_TABLE_BYTES (HOSTMEM_REMAP_ENTRIES * 4ULL)
// 1-bit-per-shadow-pool-page bitmap tracking L0 leaves that contain hostmem PTEs (32 KiB at 7168 MB).
#define OFF_HOSTMEM_LEAF_BITS (7168ULL << 20)
#define HOSTMEM_LEAF_BITS_BYTES ((SHADOW_POOL_BYTES / 4096ULL) / 8ULL)

typedef struct {
    uint64_t rip; // 0 empty, 1 tombstone, else guest rip (atomic release/acquire)
    uint64_t arm; // target ARM VA in Part 0 code cache
    uint64_t key; // shared domain key
    uint64_t seq; // 64-bit seqlock: even = quiescent, odd = writer mutating slot
} SharedHashEntry;

// RAM alias, EL1 only: x86 GPA + RAM_ALIAS_VA reaches guest RAM for the monitor's walker.
#define RAM_ALIAS_VA 0xF10000000000ULL

// Stubs at fixed offsets from OFF_STUBS, as laid out in Monitor/vectors.s.
#define STUB_OFF_REP_MOVS 0x200ULL
#define STUB_OFF_REP_MOVS_HEAD 0x240ULL
#define STUB_OFF_REP_STOS 0x280ULL
#define STUB_OFF_REP_STOS_HEAD 0x2C0ULL
#define STUB_OFF_REP_END 0x300ULL
// Experimental page service entries; the original bulk entries above remain the control.
#define STUB_OFF_REP_PAGE_MOVS 0x300ULL
#define STUB_OFF_REP_PAGE_MOVS_HEAD 0x340ULL
#define STUB_OFF_REP_PAGE_STOS 0x380ULL
#define STUB_OFF_REP_PAGE_STOS_HEAD 0x3C0ULL
#define STUB_OFF_REP_PAGE_END 0x400ULL
// Per-vCPU L1 lookup stubs (placed after _stub_lookup_shared 0x400..~0x5B0, before X87 stubs at 0x1000).
#define STUB_OFF_LOOKUP_L1      0x700ULL
#define STUB_OFF_LOOKUP_L1_FAST 0x800ULL
#define STUB_OFF_RET_MISS_L1    0x840ULL
// Hybrid EL0 x87/MXCSR fast-path stubs (vectors.s). Placed after _stub_lookup_shared (0x400..~0x600).
#define STUB_OFF_X87_START      0x1000ULL
#define STUB_OFF_X87_LOAD_M32   0x1000ULL
#define STUB_OFF_X87_LOAD_M64   0x1100ULL
#define STUB_OFF_X87_STORE      0x1200ULL
#define STUB_OFF_X87_FADD_M32   0x1400ULL
#define STUB_OFF_X87_FMUL_M32   0x15C0ULL
#define STUB_OFF_X87_FSUB_M32   0x1780ULL
#define STUB_OFF_X87_FSUBR_M32  0x1940ULL
#define STUB_OFF_X87_FDIV_M32   0x1B00ULL
#define STUB_OFF_X87_FDIVR_M32  0x1CC0ULL
#define STUB_OFF_X87_FADD_M64   0x1E80ULL
#define STUB_OFF_X87_FMUL_M64   0x2040ULL
#define STUB_OFF_X87_FSUB_M64   0x2200ULL
#define STUB_OFF_X87_FSUBR_M64  0x23C0ULL
#define STUB_OFF_X87_FDIV_M64   0x2580ULL
#define STUB_OFF_X87_FDIVR_M64  0x2740ULL
#define STUB_OFF_X87_FADD_REG   0x2900ULL
#define STUB_OFF_X87_FMUL_REG   0x2B80ULL
#define STUB_OFF_X87_FSUB_REG   0x2E00ULL
#define STUB_OFF_X87_FSUBR_REG  0x3080ULL
#define STUB_OFF_X87_FDIV_REG   0x3300ULL
#define STUB_OFF_X87_FDIVR_REG  0x3580ULL
#define STUB_OFF_X87_CMP_MEM    0x3800ULL
#define STUB_OFF_X87_CMP_REG    0x3A00ULL
#define STUB_OFF_X87_REG_SIMPLE 0x3C80ULL
#define STUB_OFF_X87_FSQRT      0x4000ULL
#define STUB_OFF_X87_FILD32     0x41C0ULL
#define STUB_OFF_X87_FNSTSW     0x4240ULL
#define STUB_OFF_X87_FIST32     0x4280ULL
#define STUB_OFF_X87_FRNDINT    0x4480ULL
#define STUB_OFF_X87_FLDCW      0x4640ULL
#define STUB_OFF_X87_FNSTCW     0x4740ULL
#define STUB_OFF_X87_FWAIT      0x4780ULL
#define STUB_OFF_X87_LDMXCSR    0x47C0ULL
#define STUB_OFF_X87_STMXCSR    0x4900ULL
#define STUB_OFF_X87_FIST64     0x4940ULL
#define STUB_OFF_X87_FCOMI      0x4B40ULL
#define STUB_OFF_X87_FILD_EX    0x4DC0ULL
#define STUB_OFF_X87_MISC       0x4E80ULL
#define STUB_OFF_X87_TRANS_CONSTS 0x5100ULL
#define STUB_OFF_X87_FSIN       0x5400ULL
#define STUB_OFF_X87_FCOS       0x5780ULL
#define STUB_OFF_X87_FSINCOS    0x5B00ULL
#define STUB_OFF_X87_FPTAN      0x5E80ULL
#define STUB_OFF_X87_FPATAN     0x6280ULL
#define STUB_OFF_X87_F2XM1      0x6700ULL
#define STUB_OFF_X87_FYL2X      0x6980ULL
#define STUB_OFF_X87_FYL2XP1    0x6D80ULL
#define STUB_OFF_X87_FSCALE     0x7100ULL
#define STUB_OFF_X87_END        0x7a00ULL
#define STUBS_RESERVED_BYTES    0x8000ULL

#define RSTACK_BYTES (8ULL << 10)
#define RSTACK_SLOT (16ULL << 10)
static inline uint64_t engine_off_rstacks(uint32_t cpu) { return OFF_RSTACKS + (uint64_t)cpu * MAX_VIEWS * RSTACK_SLOT; }

// Page info bits, one byte per GPA frame, owned by the monitor.
#define PI_CODE 1 // blocks were translated from this frame
#define PI_PT 2 // a shadow page tracks this frame as a guest page table
#define PI_RAM 4 // RAM, as opposed to a device hole
#define PI_DIRECT 8 // device memory mapped straight into the VM: shadows may point at it, and nothing else about RAM holds

// svc immediates from translated code and stubs. Translator requests come first, then x86 events and helpers.
enum {
    SVC_DIRECT = 1, // literal target follows: fall through or jump stub. ELR points at the literal.
    SVC_JCC, // as above, a third word holds the distance back to the b.cond
    SVC_CALL, // as SVC_DIRECT, x30-4 is the bl site
    SVC_LOOKUP_MISS, // x16 target, x30 return
    SVC_DEAD, // this block was invalidated; ELR-4 finds it
    SVC_STOP, // literal: u32 stop reason index
    SVC_SINGLE_DONE, // end of a one-off single-instruction block, literal target follows
    SVC_STOP_CHECK = 15, // internal only: backward-branch stop poll; x16 = branch start
    // x86 events
    SVC_SYSCALL = 16, // x16 next rip
    SVC_SYSRET,
    SVC_IRET,
    SVC_INT, // x16 next rip, x17 vector
    SVC_INT3,
    SVC_UD2, // architectural UD2 (0F 0B): unconditional #UD delivered directly in EL1
    SVC_UD, // #UD at this instruction, literal rip (hybrid mode delegates oracle to TCG)
    SVC_DE, // #DE
    SVC_GP0, // #GP(0)
    SVC_HLT,
    SVC_CPUID,
    SVC_RDTSC,
    SVC_RDTSCP,
    SVC_RDMSR,
    SVC_WRMSR,
    SVC_CLI,
    SVC_STI,
    SVC_POPF, // x16 value, x17 next rsp
    SVC_MOV_CR_READ, // x16 cr number, result in x16
    SVC_MOV_CR_WRITE, // x16 cr number, x17 value
    SVC_INVLPG, // x16 va
    SVC_INVPCID,
    SVC_WBINVD,
    SVC_LGDT, // x16 base, x17 limit
    SVC_LIDT,
    SVC_SGDT, // result x16 base, x17 limit
    SVC_SIDT,
    SVC_LTR, // x16 selector
    SVC_STR, // result x16
    SVC_LLDT,
    SVC_SLDT,
    SVC_MOV_SEG_WRITE, // x16 segment index, x17 selector
    SVC_MOV_SEG_READ, // x16 segment index, result x16
    SVC_IN, // x16 port, x17 size, result x16
    SVC_OUT, // x16 port, x17 size, x22 value
    SVC_SWAPGS,
    SVC_LDMXCSR, // x16 value
    SVC_STMXCSR, // result x16
    SVC_FXSAVE, // x16 address of 512-byte buffer, already probed writable
    SVC_FXRSTOR,
    SVC_MFENCE_UNUSED,
    SVC_CLTS,
    SVC_SYSENTER,
    SVC_SYSEXIT, // x16 1 with REX.W
    SVC_FAR, // x16 offset, x17 selector, x22 kind (0 retf, 1 call, 2 jmp) | operand size << 8 | retf's immediate << 16
    SVC_X87, // literal: u32 op, u64 rip. x20 the effective address, x16 and x17 a value loaded. Stores: x16 and x17 the value, x23 the state word to commit after it
    // Helpers: operands in x16, x17, x22, x23. Results as documented in monitor.c. Flags come back in x22 (nzcv), x23 (pf), x24 (aux).
    SVC_H_SHIFT = 64, // narrow and rotate-through-carry shifts: x16 value, x17 count, x22 kind|size<<8. x16 result
    SVC_H_SHD, // shld/shrd: x16 dst, x17 src, x22 count, x23 size|isright<<8. x16 result
    SVC_H_MUL, // mul/imul narrow: x16 a, x17 b, x22 size|signed<<8. x16 low, x17 high
    SVC_H_DIV, // x16 low, x17 high, x22 divisor, x23 size|signed<<8. x16 quotient, x17 remainder
    SVC_H_BITSCAN_UNUSED,
    SVC_H_PCMPISTRI, // x16, x17 the first operand, x22, x23 the second, x24 imm8. x16 the index, x22 to x24 flags as data
    SVC_H_RMWFLAGS_UNUSED,
    SVC_REP_PAGE = 71, // internal only: exact page-REP stub head; x17=32/element bytes
    SVC_XSAVE = 72, // x16 address of 64-byte-aligned XSAVE buffer, x22 REX.W
    SVC_XRSTOR = 73,
    SVC_RDRAND = 74, // returns 64-bit random in x16
    SVC_XSETBV = 75, // ecx=x1, edx:eax=x2:x0 -> sets XCR0
    SVC_X87_FLUSH_D = 76, // internal only: flush lazy EL0 fp_d[8] shadows to mm[]/fp_exp[]
    SVC_LSL = 77, // x16 selector -> x16 limit, x17 valid(ZF)
    SVC_LAR = 78, // x16 selector -> x16 access rights, x17 valid(ZF)
    SVC_MOV_DR_READ = 79, // x16 dr number (0..7), result in x16
    SVC_MOV_DR_WRITE = 80, // x16 dr number (0..7), x17 value
};

// Opt-in metadata for SVC_H_SHIFT only. The semantic kind is bits 0..2 and
// operand bytes are bits 8..15; profiling must never become part of the width.
#define SHIFT_HELPER_PROFILE_MEM (1ULL << 16)
#define SHIFT_HELPER_PROFILE_CL (1ULL << 17)
#define SHIFT_HELPER_PROFILE_MARK (1ULL << 18)
#define SHIFT_HELPER_PROFILE_BUCKETS 256

// Hypervisor calls from monitor to host: hvc #code, arguments and results in EngineCtx.req.
enum {
    HC_NONE = 0,
    HC_TRANSLATE, // req.a[0] view, a[1] rip, a[2] site VA or 0, a[3] link kind (svc number) or 0, a[4] 1 for single instruction, | 2 if an interrupt may be taken at rip instead (reply r[3] TR_BUSY)
                  // result r[0] arm, r[1] nonzero if fetch fault at VA r[1]-1. Host reports frames used in r[2], r[3] (GPA|1 or 0)
    HC_SMC, // a[0] gpa: invalidate frame
    HC_VIEW_INVALIDATE_VA, // a[0] view, a[1] va: invalidate blocks at this page in the view
    HC_STOP, // a[0] reason code, a[1] x86 rip, a[2..4] detail
    HC_SYSCALL, // user-mode shim (no IDT model): regs in ctx
    HC_MMIO, // a[0] gpa, a[1] size, a[2] is write, a[3] value. r[0] read value
    HC_PORT, // a[0] port, a[1] size, a[2] is write, a[3] value. r[0] read value
    HC_RDMSR, // a[0] msr. r[0] value, r[1] 1 if unhandled (#GP)
    HC_WRMSR, // a[0] msr, a[1] value. r[1] 1 if unhandled
    HC_CPUID, // a[0] leaf, a[1] subleaf. r[0..3] eax,ebx,ecx,edx
    HC_HLT, // guest halted with interrupts possibly enabled. Host returns when an interrupt may be pending.
    HC_IRQ, // refresh the host IRQ line; a[0] allows acknowledging a Hybrid vector. r[0] vector or -1
    HC_APIC_EOI, // a[0] vector: EOI of a level-triggered vector, for the host's IO-APIC
    HC_APIC_ICR, // a[0] icr: an IPI the monitor cannot finish itself
    HC_BOUNDARY, // a[0] x86 rip: the vCPU stopped at an instruction boundary on request. r[0] rip to continue at
    HC_VIEW_DROP, // a[0] view, being reused for another address space
    HC_DEBUG, // a[0] a[1] printable
    HC_NOTE, // hybrid, for the tally. a[0] 1 process syscall (a[1] next rip), 2 wait4 returning (a[1] rip, a[2] status pointer), 3 user fault (a[1] rip, a[2] vector, a[3] error)
    HC_FALLBACK, // layout as HC_STOP. The host runs this x86 instruction elsewhere and sets the state; r[0] is the rip to continue at
    HC_YIELD, // a lock has been held a long time: let the host run something else
    HC_PARK, // out of the code cache for a moment, in case another vCPU is resetting it
    HC_VIEW_FORGET, // a[0] view: empty its lookup table, as a slot above a shared directory changed
    HC_CALL_TAIL, // a[0] a cross-key call/jump site, a[1] its x86 target: use a view lookup without repeatedly entering the monitor
    HC_CODE_FETCH_RETRY, // a[0] ARM pc, a[1] x86 block entry or 0, a[2] this vCPU's retry count (only the first few are reported)
    HC_RDRAND, // r[0] 64-bit cryptographic random value
    HC_APIC_KICK, // a[0] bitmask of target vCPUs to wake lock-free after monitor posted apic_host_irr
    HC_VIEW_INVALIDATE_BATCH, // invalidate inv_count entries in ctx->inv_va / ctx->inv_meta under one translatorLock acquire
};

// Stop reasons for HC_STOP.
enum {
    STOP_GUEST_HALT = 0,
    STOP_UNTRANSLATED, // a[2]: index into the translator's reason list
    STOP_MONITOR_FAULT, // exception taken while in the monitor. a[2] esr, a[3] far, a[4] elr
    STOP_UNSUPPORTED, // a[2]: pointer-free reason code, see monitor.c
    STOP_TRIPLE_FAULT,
    STOP_GUEST_FAULT_NO_IDT, // user-mode shim: x86 exception with no IDT model. a[2] vector, a[3] error code, a[4] cr2
    STOP_SHADOW_FULL,
    STOP_FALLBACK, // hybrid only, a[2]: why, FB_*
};

// Why a hybrid engine hands an instruction to the host although it could have decoded it. The state these belong to lives in QEMU's CPU.
enum {
    FB_UD, // the decoder knows no such instruction; only the host's CPU model can say whether it exists
    FB_HLT,
    FB_FX, // fxsave or fxrstor on a device or tracked frame, with an unmasked MXCSR, or under CR4 and EFER settings the monitor leaves to QEMU
    FB_CR8, // the TPR is in QEMU's APIC
    FB_RDMSR, // a[3] msr
    FB_WRMSR, // a[3] msr
    FB_FETCH_NOT_RAM, // a[3] gpa
    FB_CLTS, // only with LC_HVDBT_CLTS_TCG=1, to compare
    FB_VMPORT, // the VMware backdoor port: its device model reads and writes the CPU's registers, which only TCG's CPU can show it
    FB_X87, // an x87 operation with an exception unmasked or pending (only TCG raises #MF), or fsin/fcos of an argument the monitor leaves to TCG; a[3] its opcode
    FB_DR, // debug register write or mapping activating a watchpoint or mapped execution breakpoint
};

// What the kernel model just did, for a person reading the tally: delivery, iret, syscall, sysret, CR3 writes, oldest overwritten. Hybrid only.
typedef struct {
    uint64_t rip, a, cr3; // a: error code, iret target, or the CR3 value written
    uint32_t kind, vector; // kind: 'E' event delivered, 'I' iret (vector: target CS), 'C' CR3 write, 'S' syscall, 'R' sysret
} EngineEvent;
#define EVENT_RING 128

// Why translated blocks die, for the tally.
enum { KILL_STORE, KILL_NOTE, KILL_PT_LEAF, KILL_PT_TABLE, KILL_PT_FLOOD, KILL_RECLAIM, KILL_VIEW_DROP, KILL_DEVICE_MOVED, KILL_KINDS };

typedef struct {
    uint64_t x[31]; // +0: x0-x30, saved on every monitor entry
    uint64_t elr; // +248
    uint64_t spsr; // +256
    uint64_t esr; // +264
    uint64_t far; // +272
    // Read and written by translated code. Offsets are used in stubs; keep them fixed.
    int64_t df; // +280: +1 or -1
    uint64_t kernel_gs_base; // +288
    uint64_t rs_top; // +296: reset value for R_RS in the current view
    uint64_t rflags_sys; // +304: every RFLAGS bit except CF PF AF ZF SF OF DF. Bit 1 always set
    // EL0 x87 fast-mode state: bits 0..7 = fp_d valid bitmask, bit 8 = masked_ok, bit 9 = f64_ok,
    // bit 10 = store32_ok, bit 11 = cr0_ok, bit 12 = both, bit 13 = hybrid_f64, bit 14 = hybrid_load,
    // bit 15 = fast_all_d (X87_MODE_FAST && f64_ok && all occupied slots valid in fp_d[]).
    uint32_t x87_fast;   // +312
    uint32_t x87_mode;   // +316: X87_MODE_ACCURATE/BALANCED/FAST
    uint32_t seg_fast_mask;    // +320: bit sr (0,3,4,5) valid for EL0 live-GDT unchanged-selector reload (CPL 0)
    uint32_t mon_fp_mode;      // +324: MON_FP_* mode bits read by SAVE_ALL / _mon_enter_guest
    uint64_t l1_cache_va;      // +328: PRIV_VA + OFF_L1_CACHE + cpu_index * L1_CACHE_BYTES

    // Host request block.
    uint64_t req_a[6]; // +344
    uint64_t req_r[4];

    // Monitor-owned x86 system state; the host may read it stopped.
    uint64_t cr0, cr2, cr3, cr4, efer;
    uint64_t star, lstar, cstar, sfmask;
    uint64_t gdtr_base, idtr_base;
    uint32_t gdtr_limit, idtr_limit;
    uint16_t tr, ldtr, seg_sel[6]; // es cs ss ds fs gs
    uint64_t tss_base;
    uint32_t tss_limit;
    uint32_t cpl;
    uint32_t mxcsr; // control bits; status bits live in FPSR
    uint32_t view; // current view index
    uint32_t model_kernel; // 0 user-mode shim: syscall and faults go to the host. 1 full x86 kernel model.
    uint32_t vcpu_count; // in the first context: how many this VM runs. Set before any of them starts
    uint64_t irq_shadow_rip; // interrupts wait until the instruction at this rip has run: the sti shadow
    uint32_t irq_pending; // host or in-VM APIC has an interrupt ready
    uint32_t halted;
    uint32_t stepping; // walking to an x86 boundary with the software step
    uint32_t pool_limit; // shadow pool pages, 0 for all of them; tests shrink it
    uint32_t tr_flushed; // the translator reset the code cache; every return stack is stale
    uint64_t shared_dirs[SHARED_USER_DIRS]; // witnessed 64-bit directories or tagged 32-bit table/virtual-slot identities
    uint32_t shared_dir_count;
    uint32_t share_user; // 0: LC_HVDBT_NO_SHARE, or not hybrid
    uint32_t direct_flush; // device memory left the VM: shadows may still point at it, drop them before running on
    // x87 and MMX state, by physical register. mm holds the significands, and translated code loads and stores them.
    uint64_t mm[8];
    uint16_t fp_exp[8]; // sign and exponent
    // One word, so that an x87 store commits with one ARM store once its memory operand is written. MMX writes the first two bytes alone.
    uint8_t fp_top;
    uint8_t fp_tags; // bit set: register in use, as FXSAVE's abridged tag
    uint16_t fsw; // the TOP bits stay zero, TOP is fp_top
    uint16_t fcw, fop, fcs, fds;
    uint64_t fip, fdp;
    uint32_t compat; // CS.L clear: 32-bit user code. In this state the low eight GPRs always have their top halves clear, and the view is a separate one
    uint32_t seg_bad; // user eligibility in bits0–5, supervisor in8–13; see compat_segments.h
    uint64_t ldt_base;
    uint32_t ldt_limit, pad_ldt;
    uint64_t sysenter_cs, sysenter_esp, sysenter_eip;
    uint64_t ram_size;
    uint64_t kernel_view_tag;

    // Virtual local APIC. The host sets bits in apic_host_irr (edge) or apic_host_level (level) atomically from any thread and raises the IRQ line.
    uint64_t apic_base, hybrid_apic_page;
    uint32_t apic_enabled, apic_id, apic_tpr, apic_ldr, apic_dfr, apic_svr, apic_icr_lo, apic_icr_hi;
    uint32_t apic_lvt_timer, apic_lvt[5], apic_tmict, apic_tdcr, apic_timer_shift, stop_requested;
    uint32_t apic_irr[8], apic_isr[8], apic_tmr[8], apic_host_irr[8], apic_host_level[8];
    uint64_t apic_deadline_cnt, apic_timer_start_cnt, apic_tsc_deadline;
    uint64_t stat_apic_timer, stat_ipi_self;

    // Blocks, published by the host.
    uint64_t block_count, block_count_private; // the code cache's two parts: see "code cache" in translate.c
    uint64_t tsc_offset;

    // Statistics, read by the host.
    uint64_t stat_svc[128];
    uint64_t stat_fills, stat_dirty, stat_pf_delivered, stat_pt_writes, stat_pt_writes_zap, stat_pt_step, stat_smc,
        stat_mon_wait, stat_mon_hold[6], stat_irq, stat_steps, stat_hlt_polled, stat_cr3, stat_iret, stat_syscall, stat_mmio, stat_mmio_vm, stat_view_evictions, stat_pt_unshadow, stat_pool_reclaim;

    // Hybrid mode: QEMU's TCG owns everything the engine does not, and takes single instructions back through HC_FALLBACK.
    uint32_t hybrid;
    uint32_t irq_line; // set from any thread: QEMU's APIC may have an interrupt. Level, not edge: stays set while IF is clear.
    uint32_t resume_mxcsr;
    uint32_t clts_on_host;
    uint64_t tsc_ns_offset, tsc_num, tsc_den; // TSC = ns + ns * num / den + tsc_offset; see tsc_counter_offset below.
    // Frames written behind the monitor's back (DMA, TCG), holding code or page tables. Many producers, consumed in the monitor.
    uint32_t note_head, note_tail, note_overflow, pad4;
    uint32_t note_ring[256]; // frame + 1
    uint64_t stat_note_code, stat_note_pt, stat_nm, stat_pt_stale, stat_links_here, stat_stack_deepest;
    uint64_t stat_vector[256], vector_last_rip[256], vector_last_err[256], vector_last_cr3[256]; // every delivery, software int and #GP included
    uint64_t event_next;
    EngineEvent events[EVENT_RING];
    uint64_t user_pf_next;
    EngineEvent user_pf[32]; // user page faults: rip, a is CR2, vector is the error code. What a process that dies of a signal touched last
    // Opt-in observations only, appended to preserve every existing assembly/emitter offset. Per-vCPU, not c0 aggregates.
    uint32_t profile_mmu_observations, pad_mmu_observations;
    uint64_t stat_mmu_counter_hz;
    uint64_t stat_mmu_first_walk_calls, stat_mmu_first_walk_samples, stat_mmu_first_walk_ticks;
    uint64_t stat_mmu_locked_rewalk_calls, stat_mmu_locked_rewalk_samples, stat_mmu_locked_rewalk_ticks;
    // Indices: plain32, plain64, LSE32, LSE64. Compare operand-width values observed before/after; no store is skipped.
    uint64_t stat_mmu_store_observed[4], stat_mmu_store_unchanged[4];
    // Per-vCPU count-only census: cause(threshold/inactive/both)*2 + keeper; X marks reason*4 + keeper*2 + valid.
    uint64_t stat_mmu_flood_decisions[6], stat_mmu_xmark_zaps[KILL_KINDS * 4];
    // Experimental/default off. State is per-vCPU; counters do not imply elapsed time or saved body kills.
    uint32_t keeper_inactive_guard, pad_keeper_inactive_guard;
    uint64_t stat_keeper_inactive_suppressed, stat_keeper_inactive_threshold_fallbacks;
    // Opt-in, per-vCPU helper-entry counts, not retired instructions or time.
    // Index: ((((kind*4 + log2(bytes))*2 + memory)*2 + CL)*2 + masked_zero).
    // masked_zero tests the x86 31/63 mask, before a rotate's further modulo.
    uint32_t profile_shift_helpers, pad_shift_helpers;
    uint64_t stat_shift_helpers_unclassified;
    uint64_t stat_shift_helpers[SHIFT_HELPER_PROFILE_BUCKETS];
    // Experimental/default off. Append only: preserve all earlier emitter/assembly offsets.
    // Exchanges/equal/changed count stores; leaf/xmark skips count nonempty shadow mirrors, not saved bodies or time.
    uint32_t pte_same64, pad_pte_same64;
    uint64_t stat_pte_same64_exchanges, stat_pte_same64_equal, stat_pte_same64_changed;
    uint64_t stat_pte_same64_leaf_skips, stat_pte_same64_xmark_skips;
    uint64_t stat_rep_page_prefixes, stat_rep_page_bytes; // per-vCPU positive commits only; no invocation/decline inference
    // Add the HVF virtual-counter offset BEFORE converting to nanoseconds.
    // Splitting the conversion into two rounded terms differs from QEMU.
    uint64_t tsc_counter_offset;
    // Opt-in helper-entry census, not retired instructions/time. Append only.
    // 0..63: memory esc*8+reg;64..575: register esc*64+(ModRM&63);576:FWAIT.
    uint32_t profile_x87_helpers, pad_x87_helpers;
    uint64_t stat_x87_helpers_unclassified, stat_x87_helpers[577];
    // Enabled only with the existing explicit MMU-observation diagnostic.
    // Append only: preserve earlier assembly/emitter offsets and slot size.
    EngineNoteRescanRing note_rescans;
    // vCPU zero publishes the VM's effective FPCR.NEP before translating.
    uint32_t fpcr_merges_scalar;
    // Code publication generation: the host translator stores a new value in
    // every vCPU's slot after writing code and before publishing a lookup for it.
    // code_synced is the last value this vCPU saw before executing ISB in
    // stub_lookup. A hit runs code another thread wrote, and on Apple M3 (H15)
    // cores only this vCPU's own ISB discards instructions fetched before that write.
    uint64_t code_gen __attribute__((aligned(8)));
    uint64_t code_synced;
    // Upper 128 bits of YMM0..15 for AVX/AVX2 (low 128 bits live in ARM64 v0..v15).
    uint64_t ymm_hi[16][2] __attribute__((aligned(16)));
    uint64_t xcr0; // synced from host/QEMU; bit 2 (0x4) enables AVX state
    // Batched host CSPRNG entropy cache for RDRAND (refilled 64 words per HC_RDRAND).
    uint64_t rdrand_buf[64];
    uint32_t rdrand_left, shared_slot_active;
    // Active view's shared 1 GB user directory keys (indexed by (rip - SHARED_USER_BASE) >> 30, 0..30) for EL0 _stub_lookup_shared.
    uint32_t shared_slot_key[32];
    // Active view's kernel PML4 domain keys (for CPL0 upper-half rips) for EL0 _stub_lookup_shared.
    uint32_t kern_pml4_active, kern_pml4_pad;
    uint32_t kern_pml4_idx[4];
    uint32_t kern_pml4_key[4];
    // Lazy IEEE-double x87 register shadows indexed by physical slot (bits 0..7 of x87_fast mark active slots).
    // Placed here (< 32760) so EL0 x87 stubs and translated blocks can use 12-bit scaled [x18/base, #imm] addressing.
    uint64_t fp_d[8] __attribute__((aligned(8)));
    // Expanded DMA/TCG write-notification ring (4096 entries = 16 MB of tracked DMA frames in flight before overflow).
#define NOTE_RING_EXT_LEN 4096u
    uint32_t note_ring_ext[NOTE_RING_EXT_LEN];
    // Hybrid in-VM xAPIC/x2APIC state (appended to preserve all existing field offsets).
    uint32_t apic_x2apic, apic_id_x2;
    uint64_t irq_ack_gen; // incremented on every mon_irq entry so host clears irqLine without HC_IRQ
    // Hybrid-only: keep inactive non-keeper user page tables tracked for this many writes before unshadowing (0 = immediate, preserving legacy standalone tests).
    // apic_irr_pending: non-zero whenever any vector may be pending in apic_irr/apic_host_irr/apic_host_level (checked by EL0 OP_STI).
    uint32_t nobody_home_flood_writes, apic_irr_pending;
    // Batched executable-page invalidations queued during zap_table / pt_slot_changed to amortize VM exits & translatorLock.
#define INV_BATCH_MAX 64u
    uint32_t inv_count, host_kick_pending;
    uint64_t inv_va[INV_BATCH_MAX];
    uint64_t inv_meta[INV_BATCH_MAX]; // [0..15]: view, [16..23]: why, [24]: unmoved, [25]: keeper
    // Per-vCPU epoch-tagged 256-entry direct-mapped cache of 2 MB (L1) shared user PT domains
    // for EL0 _stub_lookup_shared on classic macOS 10.6-10.12 (pmap_nest 2 MB shared PTs).
    // Entry value: ((uint64_t)((epoch << 14) | slot_2mb) << 32) | domain_key.
    uint32_t shared_pt_epoch, shared_pt_pad;
    uint64_t shared_pt_cache[256];
    // Windows fork extensions (appended after upstream 2.3 fields).
    uint32_t apic_irr_prio; // hybrid: highest pending QEMU APIC IRR priority class (vector & 0xf0), or 0 when empty
    // HPET main counter fast path (c0 only): seqlock-protected calibration against QEMU's HPET
    // (0xfed000f0/0xf4, 10 ns/tick). ticks = ((cntvct_el0 + tsc_counter_offset) * 125 / 3 + hpet_base_ns) / 10.
    uint64_t hpet_base_ns;
    uint32_t hpet_enabled;
    uint32_t hpet_seq;
    // Direct-mapped 64-bit PCI BAR ranges above ram_size (c0 only, e.g. virtio-gpu hostmem-background).
    uint64_t high_direct_base[4];
    uint64_t high_direct_end[4];
    // Hybrid deferred edge-triggered LAPIC EOI fast path (per-vCPU).
    uint32_t hybrid_apic_vapic;  // 1 when QEMU APIC has vapic_paddr != 0 (disables deferred EOI)
    uint32_t hybrid_eoi_pending; // 1 when EL1 cleared edge-triggered apic_isr bits not yet synced to QEMU
    // Stage-1 huge pages (2 MiB L2 Block + 64 KiB PTE_CONT).
    uint32_t hugepages_disabled; // bit 0: no 2M block, bit 1: no 64K cont, bit 2: no 4K-PTE 64K cont, bit 3: no zap_table batched tlbi
    uint32_t hugepages_pad;
    uint64_t stat_hp_2m_fills;
    uint64_t stat_hp_2m_splits;
    uint64_t stat_hp_64k_fills;
    uint64_t stat_hp_64k_breaks;
    // ACPI PM1a Timer fast path (port 0x608, 3579545 Hz, c0 only): seqlock-protected calibration against QEMU's acpi-tmr.
    uint64_t pm_tmr_base_ns;
    uint32_t pm_tmr_enabled;
    uint32_t pm_tmr_seq;
    // Cached expected GDT descriptors for zero-WP EL0 live-GDT MOV SEG fast path (for SEG_FS, non-base bits 0x00FFFF000000FFFF).
    uint64_t seg_fast_desc[6];
    uint64_t tsc_aux;
    uint64_t x87_turbo_tmp[6];
    // EL1 monitor timing profile, sampled only when profile_el1 != 0 (LC_HVDBT_TALLY / VAG_HVDBT_TALLY):
    // counter ticks in mon_sync by SVC number, by data-abort kind (0 PT store, 1 shadow fill, 2 device, 3 other),
    // mon_irq ticks, and shadow fills by VA region (0 user private, 1 shared, 2 kernel, 3 user <4GB).
    uint32_t profile_el1, pad_profile_el1;
    uint64_t prof_svc_ticks[128], prof_abort_ticks[4], prof_abort_n[4], prof_irq_ticks, prof_irq_n;
    uint64_t prof_fill_kind[4];
    // Earliest EL1-owned Hyper-V direct-mode STIMER0..3 deadline in cntvct_el0 ticks (0 = none armed).
    uint64_t hv_stimer_deadline_cnt;
    // Fine-grained shadow PT lock ablation switch (LC_HVDBT_GLOBAL_MON_LOCK=1 forces legacy global mon_lock). Append-only.
    uint32_t global_mon_lock;
    uint32_t global_mon_lock_pad;
    // Architectural debug registers DR0..DR7. Append-only to preserve all earlier assembly/emitter offsets.
    uint64_t dr[8];
    // Set by host/translator on init when resident 32-bit x87 mode is disabled (VAG_X87_RES=0 / LC_HVDBT_NO_X87_RES=1).
    uint32_t x87_res_disabled, x87_res_pad;
    // Per-vCPU spill slots for fused AES-NI chains with >8 distinct memory round keys
    // so preloading all keys before mutating dst[] stays strictly in v24..v31 without touching v16..v23 (V_YMM_HI).
    uint64_t aes_key_scratch[9][2] __attribute__((aligned(16)));
    // Monotonic floor (full ticks) for the hybrid ACPI PM-Timer EL1 fast path (published under pm_tmr_seq). Append-only.
    uint64_t pm_tmr_floor_tick;
    // Architectural vulnerability immunity & speculation control MSRs (EL1 fast path, 0 TCG fallback). Append-only.
    uint64_t msr_arch_capabilities;
    uint64_t msr_spec_ctrl;
    // Higher-level (L1/L2/L3) PT write classification & fast-path telemetry. Append-only.
    // stat_pt_high_class[level - 1][cls]: level 1=PD, 2=PDPT, 3=PML4;
    //   0: live-to-live preserved (sw/A/D-nonleaf/RW-upgrade, skipped KILL_PT_TABLE)
    //   1: live-to-live RW-clear or 2M/1G PS=1 D-clear (AP_RW->AP_RO downgrade, skipped KILL_PT_TABLE)
    //   2: live-to-live PFN/ADDR changed (real remap -> KILL_PT_TABLE)
    //   3: live-to-live PS changed (2M/1G split/collapse -> KILL_PT_TABLE)
    //   4: live-to-live US or NX changed (-> KILL_PT_TABLE)
    //   5: present -> non-present (unmap/teardown -> KILL_PT_TABLE)
    //   6: unknown old value (sub-64b/split/retain -> KILL_PT_TABLE)
    uint64_t stat_pt_high_class[3][7];
    uint64_t stat_pt_sw_lockfree;
    uint64_t stat_view_forget_skip;
    // Hyper-V SynIC SINT AutoEOI vector bitmaps (append-only, preserving all fixed offsets).
    uint32_t apic_auto_eoi[8];
    uint32_t apic_host_auto_eoi[8] __attribute__((aligned(8)));
    // Lockless EL1 direct-mode Hyper-V STIMER0..3 handoff staging (synced in hvdbt_get_state under BQL).
    uint64_t hv_stimer_handoff_cfg[4];
    uint64_t hv_stimer_handoff_cnt[4];
    uint32_t hv_stimer_handoff_mask, hv_stimer_handoff_pad;
    // Non-zero when HC_BOUNDARY exited from SVC_HLT: holds the post-HLT RIP so QEMU can
    // retire HLT cleanly if a queued vCPU-thread timer work item posts an interrupt.
    uint64_t hlt_boundary_next_rip;
    // Non-zero when the VM advertises AVX/VEX support (options.tzcntLzcnt); monitor separates views when AVX is disabled.
    uint32_t avx_cap, avx_cap_pad;
    // Lockless host->EL1 Hyper-V STIMER0..3 adoption staging (populated by engine_apic_sync_from_host).
    uint64_t hv_stimer_adopt_cfg[4];
    uint64_t hv_stimer_adopt_cnt[4];
    uint32_t hv_stimer_adopt_mask, hv_stimer_adopt_pad;
    // Lockless host->EL1 SynIC SIMP/SINT snapshot and bidirectional STIMER pending-message handoff.
    uint64_t hv_synic_simp;
    uint64_t hv_synic_sint[16];
    uint32_t hv_synic_valid;
    uint32_t hv_stimer_handoff_pending_mask;
    uint64_t hv_stimer_handoff_pending_exp[4];
    uint32_t hv_stimer_adopt_pending_mask;
    uint32_t hv_stimer_adopt_pending_pad;
    uint64_t hv_stimer_adopt_pending_exp[4];
    // 4 KiB-granule Stage-1 GPA->IPA remap window for 64-bit PCI BAR4 (c0 only, e.g. virtio-gpu hostmem). Append-only.
    uint64_t hostmem_remap_base;
    uint64_t hostmem_remap_end;
    // Stage-2 bounce IPA arena bounds (c0 only) for targeted hostmem-only shadow zaps.
    uint64_t hostmem_arena_base;
    uint64_t hostmem_arena_end;
    // Monotonic flush generations for synchronized hostmem bounce-IPA quarantine (c0 only).
    uint64_t hostmem_flush_req_gen;
    uint64_t hostmem_flush_done_gen;
    // Per-vCPU host-side hv_vcpu_run active flag & exit epoch for deadlock-free active-vCPU drain.
    uint32_t host_in_vcpu_run;
    uint32_t host_in_vcpu_run_pad;
    uint64_t host_vcpu_exit_epoch;
    // Non-zero when Stage-2 maps anonymous demand-paged background RAM at [hostmem_remap_base, hostmem_remap_end) (c0 only).
    uint32_t hostmem_bg_mapped;
    // Dekker flag (c0 only): set SEQ_CST by EL1 before installing a background BAR4 PTE;
    // exchanged to 0 SEQ_CST by host mapHostmemBlob() after writing hostmem_remap[].
    uint32_t hostmem_bg_installed;
} EngineCtx;

// Bitmask flags for EngineCtx.direct_flush.
#define DIRECT_FLUSH_ALL     1u
#define DIRECT_FLUSH_HOSTMEM 2u

#define MON_FP_RES_X87_BIT    1
#define MON_FP_RELOAD_X87_BIT 3
#define MON_FP_RES_X87        (1u << MON_FP_RES_X87_BIT)
#define MON_FP_RELOAD_X87     (1u << MON_FP_RELOAD_X87_BIT)
_Static_assert(sizeof(EngineCtx) <= CTX_SLOT, "EngineCtx must fit its existing per-vCPU slot");
// Monitor/vectors.s reads these from x18 with fixed offsets.
#define CTX_MON_FP_MODE_OFFSET 324
#define CTX_L1_CACHE_OFFSET 328
#define CTX_VCPU_COUNT_OFFSET 556
#define CTX_CODE_GEN_OFFSET 30680
#define CTX_CODE_SYNCED_OFFSET 30688
#define CTX_SHARED_SLOT_ACTIVE_OFFSET 31484
#define CTX_SHARED_SLOT_KEY_OFFSET 31488
#define CTX_KERN_PML4_ACTIVE_OFFSET 31616
#define CTX_KERN_PML4_IDX_OFFSET 31624
#define CTX_KERN_PML4_KEY_OFFSET 31640
#define CTX_FP_D_OFFSET 31656
#define CTX_SHARED_PT_EPOCH_OFFSET 49160
#define CTX_SHARED_PT_CACHE_OFFSET 49168
#define CTX_X87_FAST_OFFSET 312
#define CTX_X87_MODE_OFFSET 316
#define CTX_CR0_OFFSET 416
#define CTX_MM_OFFSET 4704
#define CTX_FP_EXP_OFFSET 4768
#define CTX_FP_TOP_OFFSET 4784
#define CTX_FCW_OFFSET 4788
#define CTX_MXCSR_OFFSET 544
#define CTX_HYBRID_OFFSET 6416
_Static_assert(__builtin_offsetof(EngineCtx, code_gen) == CTX_CODE_GEN_OFFSET, "update CTX_CODE_GEN in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, code_synced) == CTX_CODE_SYNCED_OFFSET, "update CTX_CODE_SYNCED in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, shared_slot_active) == CTX_SHARED_SLOT_ACTIVE_OFFSET, "update CTX_SHARED_SLOT_ACTIVE in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, shared_slot_key) == CTX_SHARED_SLOT_KEY_OFFSET, "update CTX_SHARED_SLOT_KEY in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, kern_pml4_active) == CTX_KERN_PML4_ACTIVE_OFFSET, "update CTX_KERN_PML4_ACTIVE in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, kern_pml4_idx) == CTX_KERN_PML4_IDX_OFFSET, "update CTX_KERN_PML4_IDX in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, kern_pml4_key) == CTX_KERN_PML4_KEY_OFFSET, "update CTX_KERN_PML4_KEY in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, fp_d) == CTX_FP_D_OFFSET, "update CTX_FP_D in Monitor/vectors.s");
_Static_assert((CTX_FP_D_OFFSET % 8) == 0 && CTX_FP_D_OFFSET + 7 * 8 <= 32760, "fp_d must be reachable with 12-bit scaled offset");
_Static_assert(__builtin_offsetof(EngineCtx, shared_pt_epoch) == CTX_SHARED_PT_EPOCH_OFFSET, "update CTX_SHARED_PT_EPOCH in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, shared_pt_cache) == CTX_SHARED_PT_CACHE_OFFSET, "update CTX_SHARED_PT_CACHE in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, x87_fast) == CTX_X87_FAST_OFFSET, "update CTX_X87_FAST in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, x87_mode) == CTX_X87_MODE_OFFSET, "update CTX_X87_MODE in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, seg_fast_mask) == 320, "seg_fast_mask offset changed");
_Static_assert(__builtin_offsetof(EngineCtx, mon_fp_mode) == CTX_MON_FP_MODE_OFFSET, "update CTX_MON_FP_MODE in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, l1_cache_va) == CTX_L1_CACHE_OFFSET, "update CTX_L1_CACHE in Monitor/vectors.s");
_Static_assert(OFF_PT + PT_STATIC_BYTES <= OFF_L1_CACHE && OFF_L1_CACHE + L1_CACHE_TOTAL_BYTES <= OFF_NOTE_BITMAP,
               "OFF_L1_CACHE must sit cleanly between OFF_PT and OFF_NOTE_BITMAP");
_Static_assert((OFF_L1_CACHE - OFF_CTX) == (14ULL << 20) && L1_CACHE_BYTES == CTX_SLOT,
               "update L1_CACHE_CTX_DELTA in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, vcpu_count) == CTX_VCPU_COUNT_OFFSET, "update CTX_VCPU_COUNT in Monitor/vectors.s");
_Static_assert(HASH_BYTES == (1ULL << 21) && MAX_VIEWS <= 512, "update L1 view-tag shift (x19 << 34) in Monitor/vectors.s");
_Static_assert(OFF_RSTACKS + (uint64_t)MAX_VCPUS * MAX_VIEWS * RSTACK_SLOT <= OFF_RMAP2M_HEAD, "return stacks overlap OFF_RMAP2M_HEAD");
_Static_assert(__builtin_offsetof(EngineCtx, req_a) == 336, "req_a offset changed");
_Static_assert(__builtin_offsetof(EngineCtx, cr0) == CTX_CR0_OFFSET, "update CTX_CR0 in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, mm) == CTX_MM_OFFSET, "update CTX_MM in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, fp_exp) == CTX_FP_EXP_OFFSET, "update CTX_FP_EXP in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, fp_top) == CTX_FP_TOP_OFFSET, "update CTX_FP_TOP in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, fcw) == CTX_FCW_OFFSET, "update CTX_FCW in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, mxcsr) == CTX_MXCSR_OFFSET, "update CTX_MXCSR in Monitor/vectors.s");
_Static_assert(__builtin_offsetof(EngineCtx, hybrid) == CTX_HYBRID_OFFSET, "update CTX_HYBRID in Monitor/vectors.s");

// Translation domain tag for per-PFN shared user blocks (Windows DLLs mapped by per-process page tables
// onto identical physical frames). Bit 30 is set (same as KEY_DOMAIN) so they live in Part 0 and share
// Part 0's shared_hash_views; bit 29 separates them from kernel/XNU directory keys and bit 31 = 0
// separates them from compat directory keys (0xC0000000 | i).
#define KEY_PFN_USER 0x60000000u
#define KEY_PFN_COMPAT 0x01000000u
#define KEY_PFN_KERN 0x02000000u
#define IS_KEY_PFN_USER(k) (((uint32_t)(k) & 0xE0000000u) == KEY_PFN_USER)

enum {
    X87_MODE_ACCURATE = 0,
    X87_MODE_BALANCED = 1,
    X87_MODE_FAST     = 2,
};

// Block table, one entry per translated block, ordered by arm_off because the code cache only grows.
typedef struct {
    uint64_t rip;
    uint32_t arm_off; // words from the code cache base
    uint32_t arm_words;
    uint32_t map_off; // index of the first PcMap in the map array
    uint32_t map_count;
    uint32_t key, pad; // a view, or a shared domain: links stay within one
} BlockEntry;

// One x86 instruction boundary inside a block.
typedef struct {
    uint16_t arm_word;
    uint16_t rip_off;
} PcMap;

enum {
    FDEOPT_LOGIC       = 1,  // AND/OR/XOR: result in dst; CF=0, OF=0, AF=0, ZF/SF/PF from dst
    FDEOPT_ADD         = 2,  // ADD: old = new - s
    FDEOPT_SUB         = 3,  // SUB: old = new + s
    FDEOPT_INC         = 4,  // INC: old = new - 1, preserves CF from c->spsr
    FDEOPT_DEC         = 5,  // DEC: old = new + 1, preserves CF from c->spsr
    FDEOPT_CONST_EQ    = 6,  // CMP/TEST+JNE fallthrough: ZF=1, PF=1, SF=CF=OF=AF=0
    FDEOPT_SHL         = 7,  // SHL/SAL $imm (1..bits-1): old in R_PF (FDEOPT_F_OLD_PF) or src
    FDEOPT_SHR         = 8,  // SHR $imm (1..bits-1)
    FDEOPT_SAR         = 9,  // SAR $imm (1..bits-1)
    FDEOPT_IMUL_NO_OVF = 10, // IMUL proven not to overflow: CF=0, OF=0, preserves N/Z/PF/AF
    FDEOPT_IMUL        = 11, // IMUL dst, src, imm (dst != src): CF=OF=signed overflow, preserves N/Z/PF/AF
    FDEOPT_MMX_SPILL   = 12, // Deferred MMX store: c->mm[dst&7] = d28, c->fp_exp[dst&7] = 0xFFFF
    FDEOPT_SHL_CL      = 13, // SHL/SAL %cl: old in R_PF (FDEOPT_F_OLD_PF), count in src (low bits)
    FDEOPT_SHR_CL      = 14, // SHR %cl
    FDEOPT_SAR_CL      = 15, // SAR %cl
    FDEOPT_ROL         = 16, // ROL $imm (1..bits-1): result in dst, preserves SF/ZF/PF/AF (+ OF if n!=1)
    FDEOPT_ROR         = 17, // ROR $imm (1..bits-1): result in dst, preserves SF/ZF/PF/AF (+ OF if n!=1)
};
#define FDEOPT_F_IMM    1u
#define FDEOPT_F_MEMVAL 0x02u // result kept in R_PF (x21), untouched by safe middle insns
#define FDEOPT_F_OLD_PF 0x04u // pre-op operand kept in R_PF (x21) for standalone shifts
#define FDEOPT_F_CF0    0x08u // preceding op cleared CF=0 (for INC/DEC)
#define FDEOPT_F_CMP    0x10u // CMP (with FDEOPT_SUB) / TEST (with FDEOPT_LOGIC): dst was not written
#define FDEOPT_REG_PF   16u   // sentinel register encoding: read snapshot from c->x[R_PF]
#define FDEOPT_REG_AF   17u   // sentinel register encoding: read snapshot from c->x[R_AF]

// Deferred flag reconstruction entry keyed by [arm_lo, arm_hi) word offsets from BlockEntry.arm_off.
typedef struct {
    uint16_t arm_lo;
    uint16_t arm_hi;
    uint8_t  op;
    uint8_t  sz;
    uint8_t  dst;
    uint8_t  src;
    uint8_t  flags;
    uint8_t  pad[3];
    int32_t  imm;
} FlagDeopt;

// ---- Hyper-V Enlightenments shared block (OFF_MON_DATA + 0x101000, 16 KiB) ----
// Shared across Monitor/monitor.c (EL1), CEngine/api_atomics.c, Engine.swift, and Tally.swift.
#define HV_SHARED_OFF (OFF_MON_DATA + 0x101000ULL)
#define HV_SHARED_SIZE 16384u
#define HV_SHARED_MAGIC 0x4856454E4C494748ULL // "HVENLIGH"
#define HV_SHARED_VERSION 1u

#define HV_FEAT_VP_RUNTIME        (1u << 0)
#define HV_FEAT_TIME_REF_COUNT    (1u << 1)
#define HV_FEAT_SYNIC             (1u << 2)
#define HV_FEAT_SYNTIMERS         (1u << 3)
#define HV_FEAT_APIC_ACCESS       (1u << 4)
#define HV_FEAT_HYPERCALL         (1u << 5)
#define HV_FEAT_VP_INDEX          (1u << 6)
#define HV_FEAT_REFERENCE_TSC     (1u << 9)
#define HV_FEAT_ACCESS_FREQ_MSRS  (1u << 11)
#define HV_FEAT_STIMER_DIRECT_EDX (1u << 19)

typedef struct {
    uint64_t apic_assist_msr;
    uint64_t stat_msr_time_ref;
    uint64_t stat_msr_ref_tsc_w;
    uint64_t stat_msr_eoi;
    uint64_t stat_msr_eoi_fast;
    uint64_t stat_msr_tpr_r;
    uint64_t stat_msr_tpr_w;
    uint64_t stat_msr_icr_r;
    uint64_t stat_msr_icr_w;
    uint64_t stat_msr_apic_assist_w;
    uint64_t stat_msr_vp_index;
    uint64_t stat_msr_guest_os_id_w;
    uint64_t stat_msr_hypercall_w;
    uint64_t stat_hc_spinwait;
    uint64_t stat_hc_flush_space;
    uint64_t stat_hc_flush_list;
    uint64_t stat_hc_flush_space_ex;
    uint64_t stat_hc_flush_list_ex;
    uint64_t stat_hc_flush_gva_reps;
    uint64_t stat_hc_unknown;
    uint64_t last_unknown_code;
    uint64_t pending_apic_assist_val;
    uint32_t pending_apic_assist;
    uint32_t pad_u32;
    uint64_t pad_u64;
} HvCpuShared __attribute__((aligned(64)));

typedef struct {
    uint64_t magic;
    uint32_t version;
    uint32_t enabled;
    uint32_t feat_eax;
    uint32_t feat_edx;
    uint32_t enlighten_eax;
    uint32_t spinlock_attempts;
    uint64_t guest_os_id;
    uint64_t hypercall_msr;
    uint64_t ref_tsc_msr;
    uint32_t tsc_seq;
    uint32_t fast_stimer_ctl; // bit 0: EL1 Hyper-V STIMER fast path enabled; bits 31:1: VM reset generation
    HvCpuShared cpu[MAX_VCPUS];
    // Partition-wide host->EL1 sync mailbox (host writes under gate.hvSyncLock; EL1 advances part_sync_done_gen under mon_lock).
    uint64_t part_sync_seq;           // odd = host updating; even = stable snapshot
    uint64_t part_sync_done_gen;      // last even part_sync_seq applied by EL1
    uint64_t part_sync_gen_os_id;     // even seq of last host update to pending_guest_os_id
    uint64_t part_sync_gen_hypercall; // even seq of last host update to pending_hypercall_msr
    uint64_t part_sync_gen_ref_tsc;   // even seq of last host update to pending_ref_tsc_msr
    uint64_t pending_guest_os_id;
    uint64_t pending_hypercall_msr;
    uint64_t pending_ref_tsc_msr;
} HvSharedBlock;

_Static_assert(sizeof(HvCpuShared) == 192, "HvCpuShared must be 192 bytes (3 cache lines) to match Swift");
_Static_assert(__builtin_offsetof(HvSharedBlock, cpu) == 64, "HvSharedBlock.cpu offset must be 64 to match Swift");
_Static_assert(sizeof(HvSharedBlock) <= HV_SHARED_SIZE, "HvSharedBlock must fit within 16 KiB reservation");
_Static_assert(HV_SHARED_OFF + sizeof(HvSharedBlock) <= OFF_MON_CPU, "HvSharedBlock overlaps OFF_MON_CPU");
