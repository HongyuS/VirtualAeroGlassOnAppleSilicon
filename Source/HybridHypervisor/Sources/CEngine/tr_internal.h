// Translator internals: AArch64 encoders, the decoded x86 instruction, and what the emit files share.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "engine_abi.h"
#include "translator.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;

#define S0 R_S0
#define S1 R_S1
#define S2 R_S2
#define S3 R_S3
#define S4 R_S4
#define S5 R_S5
#define AD R_AD
#define PFR R_PF
#define AFR R_AF
#define RS R_RS
#define LR R_LR
#define CTX R_CTX
#define XZR 31
#define V_S0 24 // SIMD scratch: v24-v31 (v24-v25 scratch + d26-d31 x87 Turbo pool). v16-v23 are the upper halves of ymm0-7, see engine_abi.h
#define V_S1 25
#define V_S2 26
#define V_MEM 30 // memory operand of the current SSE instruction

// x86 flags as tracked by liveness.
enum { F_V = 1, F_C = 2, F_Z = 4, F_N = 8, F_P = 16, F_A = 32, F_ARITH = 63, F_NZCV = 15 };

enum { ALU_ADD, ALU_OR, ALU_ADC, ALU_SBB, ALU_AND, ALU_SUB, ALU_XOR, ALU_CMP, ALU_TEST };
enum { SH_ROL, SH_ROR, SH_RCL, SH_RCR, SH_SHL, SH_SHR, SH_SAL, SH_SAR };
enum { BMI_ANDN, BMI_BLSR, BMI_BLSMSK, BMI_BLSI, BMI_BEXTR, BMI_BZHI, BMI_MULX, BMI_SHLX, BMI_SARX, BMI_SHRX, BMI_RORX, BMI_PDEP, BMI_PEXT };

enum {
    OP_BAD,
    OP_NOP,
    OP_ALU,
    OP_INCDEC, // sub: 0 inc, 1 dec
    OP_MOV,
    OP_LEA,
    OP_MOVZX,
    OP_MOVSX,
    OP_XCHG,
    OP_XADD,
    OP_CMPXCHG,
    OP_CMPXCHG8B,
    OP_PUSH, // reg, imm or mem
    OP_POP, // reg or mem
    OP_PUSHF,
    OP_POPF,
    OP_LEAVE,
    OP_ENTER, // imm size, sub level
    OP_SHIFT,
    OP_SHD, // shld/shrd; sub 0 left, 1 right
    OP_NEG,
    OP_NOT,
    OP_MUL, // one operand; sub 0 unsigned, 1 signed
    OP_IMUL, // two or three operand
    OP_DIV, // sub 0 unsigned, 1 signed
    OP_CMOV,
    OP_SETCC,
    OP_JCC,
    OP_JRCXZ, // sub 0 jrcxz, 1 jecxz, 2 loop, 3 loope, 4 loopne
    OP_JMP,
    OP_CALL,
    OP_JMPI,
    OP_CALLI,
    OP_RET, // imm: extra pop
    OP_BT, // sub 0 bt, 1 bts, 2 btr, 3 btc
    OP_BSF,
    OP_BSR,
    OP_TZCNT,
    OP_LZCNT,
    OP_POPCNT,
    OP_CRC32,
    OP_BSWAP,
    OP_CBW, // cbw, cwde, cdqe per size
    OP_CWD, // cwd, cdq, cqo per size
    OP_LAHF,
    OP_SAHF,
    OP_CMC,
    OP_CLC,
    OP_STC,
    OP_CLD,
    OP_STD,
    OP_STRING, // sub: 0 movs, 1 cmps, 2 stos, 3 lods, 4 scas
    OP_XLAT,
    OP_MOVBE,
    OP_FENCE, // sub 0 mfence, 1 sfence, 2 lfence
    OP_PREFETCH,
    OP_CLFLUSH,
    OP_SSE,
    OP_SYSCALL,
    OP_SYSRET,
    OP_IRET,
    OP_INT,
    OP_INT3,
    OP_HLT,
    OP_UD,
    OP_CPUID,
    OP_RDTSC,
    OP_RDTSCP,
    OP_RDMSR,
    OP_WRMSR,
    OP_CLI,
    OP_STI,
    OP_MOV_CR, // to_reg: read
    OP_MOV_DR,
    OP_INVLPG,
    OP_INVPCID,
    OP_WBINVD,
    OP_CLTS,
    OP_LGDT, // sub 0 lgdt, 1 lidt, 2 sgdt, 3 sidt
    OP_LTR, // sub 0 ltr, 1 str, 2 lldt, 3 sldt
    OP_MOV_SEG, // to_reg: read segment into reg
    OP_IN,
    OP_OUT,
    OP_SWAPGS,
    OP_LDMXCSR,
    OP_STMXCSR,
    OP_FXSAVE,
    OP_FXRSTOR,
    OP_X87, // sub: low three bits of the escape byte, 8 for fwait. opc: the modrm byte
    OP_FSGSBASE, // sub: 0 rdfsbase, 1 rdgsbase, 2 wrfsbase, 3 wrgsbase
    OP_PUSHA, // sub 0 pushad, 1 popad
    OP_SYSENTER,
    OP_SYSEXIT,
    OP_FAR, // sub 0 retf, 1 call, 2 jmp. has_imm: direct, imm the offset, disp the selector
    OP_BMI, // VEX-encoded BMI1/BMI2 integer ops (sub: BMI_*)
    OP_VEX, // VEX-encoded AVX/AVX2/FMA ops
    OP_XSAVE, // xsave / xsaveopt
    OP_XRSTOR,
    OP_RDRAND,
    OP_RDSEED,
    OP_RDPID,
    OP_SERIALIZE,
    OP_ADX, // sub: 0 adcx, 1 adox
    OP_XGETBV,
    OP_XSETBV,
    OP_LSL,
    OP_LAR,
    OP_AAD, // 32-bit BCD adjust before division (D5 imm8)
};

typedef struct {
    u8 op, sz, srcsz, sub, cc, rm, reg, base, index, scale;
    u8 reads, writes; // flag liveness
    u8 seg; // 0 none, 1 fs, 2 gs
    u8 rep; // 0 none, 0xF2, 0xF3
    u8 pfx; // SSE mandatory prefix: 0 none, 0x66, 0xF2, 0xF3
    u8 opc; // SSE/VEX: opcode byte
    u8 imm_len;
    u8 vvvv, vex_map; // VEX non-destructive source register (0..15) and map (1=0F, 2=0F38, 3=0F3A)
    bool rm_reg, to_reg, has_imm, by_cl, lock, addr32, addr16, pop_seg, riprel, no_base, no_index, high_reg, high_rm, memop;
    bool vex_l, vex_w; // VEX.L (0=128-bit, 1=256-bit) and VEX.W
    i64 disp, imm;
    u64 rip, next, target;
    const char *why;
} Insn;

extern const signed char x86_to_arm_cc[16];
extern const u8 cc_reads[16];

// Reads up to n guest bytes at va. Returns the count readable (may stop at an unmapped page).
int tr_fetch(u64 va, u8 *out, int n);
void x86_decode(u64 rip, Insn *in);
extern int (*tr_zydis_insn_len_fn)(const u8 *b, int avail, bool compat, bool *out_is_ud);
int x86_zydis_insn_len(const u8 *b, int avail, bool compat, bool *out_is_ud);
int x86_zydis_format_insn(u64 rip, const u8 *b, int avail, bool compat, char *out, size_t out_sz);
bool insn_is_terminator(const Insn *in);

// ---- emit state ----
extern u32 *tr_cc; // write cursor
extern bool tr_precise_flags, tr_has_tzcnt, tr_has_avx, tr_has_i8mm, tr_has_cssc, tr_hybrid, tr_no_bulk_rep;
extern bool tr_opt_ymm_cache, tr_opt_pmovmskb_shrn;
extern bool tr_muldiv_hi_live;
extern bool tr_single_step;
extern u32 tr_x87_stubs_mask;
extern u32 tr_x87_mode;
extern bool tr_x87_turbo;
extern bool tr_x87_resident;
extern u64 tr_ad_page;
extern bool tr_fpcr_merges_scalar;
extern bool tr_profile_shift_helpers;
extern bool tr_inline_shr8;
extern bool tr_page_rep;
extern bool tr_recip_tables;
extern int tr_cpl;
extern bool tr_compat; // the block being built is 32-bit user code
extern u32 tr_const_gpr_mask;
extern u64 tr_const_gpr[16];
extern u32 tr_zext8_mask;
extern u32 tr_zext16_mask;
extern u16 tr_zext32_cur;
extern bool tr_edx_is_cdq, tr_rdx_is_cqo;

// True when a 32-bit signed immediate IMUL cannot overflow int32 due to known 8/16-bit zero-extension of rm.
static inline bool imul32_imm_no_ovf(const Insn *in) {
    if (in->op != OP_IMUL || in->sz != 4 || !in->has_imm || !in->rm_reg || in->high_rm)
        return false;
    i64 simm = (i64)(i32)in->imm;
    u64 amag = simm < 0 ? (u64)(-simm) : (u64)simm;
    if (((tr_zext8_mask >> in->rm) & 1u) && amag <= 8421504ULL)
        return true;
    if (((tr_zext16_mask >> in->rm) & 1u) && amag <= 32768ULL)
        return true;
    return false;
}
static inline void E(u32 v) { *tr_cc++ = v; }

// Global to the block being built.
u64 tr_cc_va(const u32 *p);

// ---- AArch64 encoders, integer ----
static inline void add_imm_sh(int sf, int sub, int s, int rd, int rn, u32 imm, int sh12) {
    E((u32)sf << 31 | sub << 30 | s << 29 | 0x11u << 24 | (u32)(sh12 & 1) << 22 | (imm & 0xfffu) << 10 | rn << 5 | rd);
}
static inline void add_imm(int sf, int sub, int s, int rd, int rn, u32 imm) {
    add_imm_sh(sf, sub, s, rd, rn, imm, 0);
}
// shift: 0 lsl, 1 lsr, 2 asr
static inline void add_reg_sh(int sf, int sub, int s, int rd, int rn, int rm, int shift, int amt) {
    E((u32)sf << 31 | sub << 30 | s << 29 | 0x0Bu << 24 | shift << 22 | rm << 16 | amt << 10 | rn << 5 | rd);
}
static inline void add_reg(int sf, int sub, int s, int rd, int rn, int rm, int lsl) {
    add_reg_sh(sf, sub, s, rd, rn, rm, 0, lsl);
}
// option: 0 uxtb, 1 uxth, 2 uxtw, 3 uxtx, 4 sxtb, 5 sxth, 6 sxtw, 7 sxtx; imm3 in 0..4
static inline void add_ext(int sf, int sub, int s, int rd, int rn, int rm, int opt, int imm3) {
    E((u32)sf << 31 | (u32)sub << 30 | (u32)s << 29 | 0x0B200000u | (u32)rm << 16 |
      (u32)(opt & 7) << 13 | (u32)(imm3 & 7) << 10 | (u32)rn << 5 | (u32)rd);
}
static inline void adc(int sf, int sub, int s, int rd, int rn, int rm) {
    E((u32)sf << 31 | sub << 30 | s << 29 | 0x1A000000u | rm << 16 | rn << 5 | rd);
}
// opc: 0 and, 1 orr, 2 eor, 3 ands. n inverts rm. shift 0 lsl, 1 lsr, 2 asr, 3 ror
static inline void logic_sh(int sf, int opc, int n, int rd, int rn, int rm, int shift, int amt) {
    E((u32)sf << 31 | opc << 29 | 0x0Au << 24 | shift << 22 | n << 21 | rm << 16 | amt << 10 | rn << 5 | rd);
}
static inline void logic_reg(int sf, int opc, int n, int rd, int rn, int rm) { logic_sh(sf, opc, n, rd, rn, rm, 0, 0); }
static inline void mov_reg(int sf, int rd, int rm) { logic_reg(sf, 1, 0, rd, XZR, rm); }
// add x, sp-capable form is never needed: x31 is never used as sp here.
static inline void bitfield(int sf, int opc, int rd, int rn, int immr, int imms) { // opc 0 sbfm, 1 bfm, 2 ubfm
    E((u32)sf << 31 | opc << 29 | 0x26u << 23 | sf << 22 | immr << 16 | imms << 10 | rn << 5 | rd);
}
static inline void lsl_imm(int sf, int rd, int rn, int n) {
    int sz = sf ? 64 : 32;
    bitfield(sf, 2, rd, rn, (sz - n) % sz, sz - 1 - n);
}
static inline void lsr_imm(int sf, int rd, int rn, int n) { bitfield(sf, 2, rd, rn, n, sf ? 63 : 31); }
static inline void asr_imm(int sf, int rd, int rn, int n) { bitfield(sf, 0, rd, rn, n, sf ? 63 : 31); }
static inline void ubfx(int sf, int rd, int rn, int lsb, int width) { bitfield(sf, 2, rd, rn, lsb, lsb + width - 1); }
static inline void sbfx(int sf, int rd, int rn, int lsb, int width) { bitfield(sf, 0, rd, rn, lsb, lsb + width - 1); }
// rd[lsb+width-1:lsb] = rn[width-1:0], rest of rd kept
static inline void bfi(int sf, int rd, int rn, int lsb, int width) {
    int sz = sf ? 64 : 32;
    bitfield(sf, 1, rd, rn, (sz - lsb) % sz, width - 1);
}
static inline void extr(int sf, int rd, int rn, int rm, int lsb) {
    E((u32)sf << 31 | 0x13800000u | (u32)sf << 22 | rm << 16 | lsb << 10 | rn << 5 | rd);
}
static inline void var_shift(int sf, int op2, int rd, int rn, int rm) { // op2 0 lsl, 1 lsr, 2 asr, 3 ror
    E(0x1AC02000u | (u32)sf << 31 | rm << 16 | op2 << 10 | rn << 5 | rd);
}
static inline void csel(int sf, int rd, int rn, int rm, int cond) {
    E(0x1A800000u | (u32)sf << 31 | rm << 16 | cond << 12 | rn << 5 | rd);
}
static inline void csinc(int sf, int rd, int rn, int rm, int cond) {
    E(0x1A800400u | (u32)sf << 31 | rm << 16 | cond << 12 | rn << 5 | rd);
}
static inline void csinv(int sf, int rd, int rn, int rm, int cond) {
    E(0x5A800000u | (u32)sf << 31 | rm << 16 | cond << 12 | rn << 5 | rd);
}
static inline void cset(int rd, int cond) { csinc(1, rd, XZR, XZR, cond ^ 1); }
static inline void cfinv(void) { E(0xD500401Fu); }
static inline void rmif(int rn, int shift, int mask) { E(0xBA000400u | shift << 15 | rn << 5 | mask); }
static inline void setf8(int rn) { E(0x3A00080Du | rn << 5); }
static inline void setf16(int rn) { E(0x3A00480Du | rn << 5); }
static inline void axflag(void) { E(0xD500405Fu); }
static inline void mrs_nzcv(int rt) { E(0xD53B4200u | rt); }
static inline void msr_nzcv(int rt) { E(0xD51B4200u | rt); }
static inline void svc(u32 imm) { E(0xD4000001u | imm << 5); }
static inline void cbz(int nz, int sf, int rt, int words) {
    E((u32)sf << 31 | 0x34000000u | nz << 24 | ((u32)words & 0x7ffff) << 5 | rt);
}
static inline void tbz(int nz, int rt, int bit, int words) {
    E((u32)(bit >> 5) << 31 | 0x36000000u | nz << 24 | (bit & 31) << 19 | ((u32)words & 0x3fff) << 5 | rt);
}
static inline void b_cond(int cond, int words) { E(0x54000000u | ((u32)words & 0x7ffff) << 5 | cond); }
static inline void b_rel(int words) { E(0x14000000u | ((u32)words & 0x3ffffff)); }
static inline void bl_rel(int words) { E(0x94000000u | ((u32)words & 0x3ffffff)); }
static inline void br(int rn) { E(0xD61F0000u | rn << 5); }
static inline void blr(int rn) { E(0xD63F0000u | rn << 5); }
static inline void ret_reg(int rn) { E(0xD65F0000u | rn << 5); }
static inline void adr_words(int rd, int words) { // pc-relative, words forward or back
    i32 off = words * 4;
    E(0x10000000u | ((u32)off & 3) << 29 | (((u32)off >> 2) & 0x7ffff) << 5 | rd);
}
static inline void madd(int sf, int rd, int rn, int rm, int ra) {
    E(0x1B000000u | (u32)sf << 31 | rm << 16 | ra << 10 | rn << 5 | rd);
}
static inline void msub(int sf, int rd, int rn, int rm, int ra) {
    E(0x1B008000u | (u32)sf << 31 | rm << 16 | ra << 10 | rn << 5 | rd);
}
static inline void mul(int sf, int rd, int rn, int rm) { madd(sf, rd, rn, rm, XZR); }
static inline void smulh(int rd, int rn, int rm) { E(0x9B407C00u | rm << 16 | rn << 5 | rd); }
static inline void umulh(int rd, int rn, int rm) { E(0x9BC07C00u | rm << 16 | rn << 5 | rd); }
static inline void udiv(int sf, int rd, int rn, int rm) { E(0x1AC00800u | (u32)sf << 31 | rm << 16 | rn << 5 | rd); }
static inline void sdiv(int sf, int rd, int rn, int rm) { E(0x1AC00C00u | (u32)sf << 31 | rm << 16 | rn << 5 | rd); }
static inline void rbit(int sf, int rd, int rn) { E(0x5AC00000u | (u32)sf << 31 | rn << 5 | rd); }
static inline void clz(int sf, int rd, int rn) { E(0x5AC01000u | (u32)sf << 31 | rn << 5 | rd); }
static inline void ctz(int sf, int rd, int rn) { E(0x5AC01800u | (u32)sf << 31 | rn << 5 | rd); }
static inline void cnt(int sf, int rd, int rn) { E(0x5AC01C00u | (u32)sf << 31 | rn << 5 | rd); }
static inline void rev16w(int rd, int rn) { E(0x5AC00400u | rn << 5 | rd); }
static inline void rev32(int sf, int rd, int rn) { E(sf ? 0xDAC00800u | rn << 5 | rd : 0x5AC00800u | rn << 5 | rd); }
static inline void rev64(int rd, int rn) { E(0xDAC00C00u | rn << 5 | rd); }
static inline void dmb(int opt) { E(0xD50330BFu | opt << 8); }
void movimm(int rd, u64 v);
bool logimm(u64 v, int sf, u32 *out);

// Addressing.
typedef struct {
    int base, index, shift;
    i64 imm;
    bool reg_form;
} Addr;
Addr addr_prepare(const Insn *in, int access);
void tr_ad_cache_forget(void);
void tr_ad_cache_set_enabled(bool enabled);
void tr_ad_cache_kill_gpr(int reg);
// Leaves the effective address in AD (or returns a reg holding it).
int addr_reg(const Insn *in);
// opc: 0 store, 1 load, 2 signed load to 64, 3 signed load to 32. sz 1,2,4,8.
void ldst(int opc, int sz, int rt, Addr a);
void vldst(int kind, bool load, int rt, Addr a);
static inline int log2sz(int sz) { return sz == 16 ? 4 : sz == 8 ? 3 : sz == 4 ? 2 : sz == 2 ? 1 : 0; }

// Exact load/store of guest GPRs (handles ah..bh).
int gpr_read(int reg, int sz, bool high, int scratch);
void gpr_write(int reg, int sz, bool high, int src);

// Pushes the condition on `reg`: nonzero iff cc holds, via branches-free flags. PF conditions use lazy state.
void emit_parity(int rd); // rd = 1 if PF set, from R_PF. Clobbers S4 and S5 unless rd is one of them.
void tr_emit_parity_raw_bit0(int rd, int src_r); // bit 0 = 0 iff even parity (PF=1)
void tr_emit_parity_from_reg(int rd, int src_r, bool invert);
void emit_stop(u64 rip, const char *why);

void emit_int(const Insn *in, int live); // every non-control x86 op
void emit_alu_mem_rmw_cached(const Insn *in, int cached_r, int live);
int tr_try_emit_same_addr_rmw_run(const Insn *list, int idx, int span_end, const u8 *arch_live_after, const u8 *live_after);
bool tr_try_emit_mov_alu_fusion(const Insn *mov_in, const Insn *op_in, int op_live);
bool tr_try_emit_shift_alu(const Insn *sh_in, int sh_live, const Insn *alu_in, int alu_live);
bool tr_can_fuse_bt_adc0(const Insn *bt_in, const Insn *adc_in);
void tr_emit_bt_bit_to_s3(const Insn *bt_in);
void tr_emit_adc0_with_s3_flags(int sz, int rm, int live);
bool tr_try_emit_bt_adc0(const Insn *bt_in, const Insn *adc_in);
void emit_sse(const Insn *in, int live); // OP_SSE, ldmxcsr, stmxcsr
void tr_emit_fcmp_only(const Insn *in);
bool tr_try_emit_mov_shufps_fusion(const Insn *mov_in, const Insn *shuf_in);
bool tr_try_emit_mov_sse_alu_fusion(const Insn *mov_in, const Insn *alu_in);
bool tr_try_emit_pshufd_punpckldq_fusion(const Insn *in0, const Insn *in1, const Insn *in2);
int tr_try_emit_sha256_pair_fusion(const Insn *list, int idx, int span_end, const bool *is_target);
void tr_sha256_cache_before_insn(const Insn *in);
void tr_sha256_cache_invalidate(void);
void tr_emit_shrn_pmovmskb_head(int xmm_src, bool is256, bool known_mask);
void tr_emit_shrn_pmovmskb_bitscan(int xmm_src, bool is256, bool known_mask, const Insn *bs_in);
void tr_emit_pmovmskb_exact(int rd, int xmm_src, bool is256);
typedef struct {
    u8 base, index, scale, seg, form, low, bits;
} AlignEntry;

typedef struct {
    AlignEntry entries[8];
    int count;
} AlignSnapshot;

void tr_emit_cmp_test_low8(const Insn *in, int rd);
bool tr_alignment_known(const Insn *in, int bits);
void tr_alignment_forget(void); // emit_sse.c: the 16-byte alignments a block has checked
void tr_alignment_update(const Insn *in);
bool tr_alignment_keeps(const Insn *in);
bool tr_insn_checked_align(const Insn *in, int *out_bits);
void tr_alignment_save(AlignSnapshot *out);
void tr_alignment_restore(const AlignSnapshot *in);
void tr_alignment_record_entry(const Insn *in, int bits);
void tr_sse_state_forget(void);
void tr_sse_set_neon_touched(bool touched);
bool tr_sse_get_neon_touched(void);
void tr_sse_mark_neon_used(void);
void tr_sse_set_mmx_state(bool entered, u8 exp_mask);
bool tr_insn_is_mmx_op(const Insn *in, int *out_write_mm);
void tr_mmx_set_defer_store(bool defer);
bool tr_sse_mmx_ready(int mm);
void tr_emit_mm_store_d28(int mm);
int emit_aes_chain(const Insn *list, int start_idx, int count, u32 **done_branch);
void emit_vex(const Insn *in, int live); // OP_VEX (AVX/AVX2/FMA3)
typedef struct {
    u16 next_use[8]; // distance to next read of ymm8..15 before drop/overwrite/exit (0xFFFF = none)
    u8 rewrite_mask; // bit r (0..7): ymm(8+r) will be written again before next flush point (safe to defer STR)
    u8 dead_kill_mask; // bit r (0..7): ymm(8+r) is not read here and guaranteed overwritten within <=3 cache-safe ops
} YmmInsnHint;
void tr_ymm_cache_reset(void);
bool tr_ymm_cache_has_dirty(void);
bool tr_ymm_cache_has_killed_dirty(void);
int tr_ymm_cache_dirty_run(void);
void tr_ymm_cache_set_defer(bool allow_defer);
void tr_ymm_cache_set_hint(const YmmInsnHint *hint);
void tr_ymm_cache_flush_dirty(void);
void tr_ymm_cache_flush_and_drop(void);
void tr_ymm_cache_drop_unpinned(void);
void tr_ymm_cache_emit_preload(const u8 *regs, int cnt);
void tr_ymm_cache_pin_loop(const u8 *regs, int cnt);
bool tr_vex_is_cache_safe_nonfaulting(const Insn *in);
int tr_vex_cache_preserved_slots(const Insn *in);
void tr_vex_ymm8_15_access(const Insn *in, u8 *out_rd, u8 *out_wr, bool *out_full_wr);
#define CALL_SUB_FTOL2_SSE 1
void emit_x87(const Insn *in); // OP_X87
void emit_x87_res(const Insn *in); // OP_X87 resident 32-bit mode
void emit_x87_fstp_cvttsd2si(const Insn *fstp_in, int dst_gpr);
typedef void (*X87PcMapFn)(void *ctx, u64 insn_rip);
typedef void (*X87CallEmitFn)(void *ctx, const Insn *in, int idx);
bool tr_try_emit_x87_fld_fstp_m80(const Insn *in_fld, const Insn *in_fstp,
                                  X87PcMapFn pcm_cb, void *pcm_ctx);
int emit_x87_try_fold(const Insn *list, int idx, int count, const bool *is_target,
                      const u8 *live_after, u32 *zext8, u32 *zext16,
                      X87PcMapFn pcm_cb, void *pcm_ctx,
                      X87CallEmitFn call_cb, void *call_ctx);
u32 *emit_fx_inline(bool save, bool wide); // emit_x87.c: fxsave and fxrstor at EL0, the monitor call the caller emits next as the slow path
int emit_x87_fldcw_fist_bracket(const Insn *list, int start_idx, int count);
int emit_x87_turbo_region(const Insn *list, const u8 *live_after, int start_idx, int count);
u32 *tr_internal_target(u64 target, int upto);
bool tr_can_add_pending(void);
void tr_add_pending(u32 *site, u64 target, int kind, int form);

static inline void bl_abs(u64 target) { bl_rel((int)((i64)(target - tr_cc_va(tr_cc)) / 4)); }

// Stub entry points, relative to the stubs region. Filled in by the Swift loader from the monitor image's symbols.
extern u64 tr_stub_lookup, tr_stub_ret_miss, tr_stub_pushf, tr_stub_sahf;
extern int cur_part;
u64 tr_stub_delta(void);
#define STUB(address) ((address) + tr_stub_delta()) // the copy in reach of the bank currently being written
