// Integer x86-64 to AArch64 emitters. Rule for every emitter: nothing guest-visible (registers, NZCV, lazy PF/AF) changes
// before the instruction's last access that can fault, so any data abort is precise at the x86 instruction start.
#include <stddef.h>
#include "tr_internal.h"

bool tr_muldiv_hi_live = true;

// ---- basics ----
void movimm(int rd, u64 v) {
    int zeros = 0, ones = 0;
    for (int i = 0; i < 4; i++) {
        u32 h = (v >> (i * 16)) & 0xffff;
        zeros += h == 0;
        ones += h == 0xffff;
    }
    if (zeros == 4) {
        mov_reg(1, rd, XZR);
        return;
    }
    if (zeros < 3 && ones < 3) {
        u32 enc;
        if (logimm(v, 1, &enc)) {
            E(0xB2000000u | enc | XZR << 5 | rd); // orr x_rd, xzr, #bitmask
            return;
        }
    }
    bool inv = ones > zeros, first = true;
    for (int i = 0; i < 4; i++) {
        u32 h = (v >> (i * 16)) & 0xffff;
        if (h == (inv ? 0xffffu : 0))
            continue;
        if (first)
            E((inv ? 0x92800000u : 0xD2800000u) | i << 21 | (inv ? ~h & 0xffff : h) << 5 | rd);
        else
            E(0xF2800000u | i << 21 | h << 5 | rd);
        first = false;
    }
    if (first)
        E(0x92800000u | rd); // all ones
}

bool logimm(u64 v, int sf, u32 *out) {
    if (!sf)
        v = (v & 0xffffffffULL) | (v << 32);
    if (v == 0 || v == ~0ULL)
        return false;
    int size = 64;
    while (size > 2) {
        int half = size / 2;
        u64 mask = (1ULL << half) - 1;
        if ((v & mask) != ((v >> half) & mask))
            break;
        size = half;
    }
    u64 mask = size == 64 ? ~0ULL : (1ULL << size) - 1, elt = v & mask;
    for (int r = 0; r < size; r++) {
        u64 rot = r ? ((elt >> r) | (elt << (size - r))) & mask : elt;
        if ((rot & (rot + 1)) == 0) {
            int ones = __builtin_popcountll(rot), immr = (size - r) % size;
            int imms = ((~(size * 2 - 1)) & 0x3f) | (ones - 1);
            *out = (size == 64) << 22 | immr << 16 | imms << 10;
            return true;
        }
    }
    return false;
}

// Extract reg[bit] directly into x86 CF (NZCV.C = !reg[bit]) without clobbering NZV/R_PF/R_AF.
static inline void emit_bit_to_cf(int sf, int reg, int bit) {
    if (bit == 0)
        add_reg_sh(0, 1, 1, XZR, XZR, reg, 0, 31);
    else {
        ubfx(sf, S3, reg, bit, 1);
        add_reg(0, 1, 1, XZR, XZR, S3, 0);
    }
}

bool tr_try_emit_shift_alu(const Insn *sh_in, int sh_live, const Insn *alu_in, int alu_live) {
    if (sh_in->op != OP_SHIFT || sh_in->memop || !sh_in->rm_reg || sh_in->high_rm ||
        sh_in->by_cl || !sh_in->has_imm || (sh_in->sz != 4 && sh_in->sz != 8) || sh_live != 0)
        return false;
    int kind = sh_in->sub == SH_SAL ? SH_SHL : sh_in->sub;
    if (kind != SH_SHL && kind != SH_SHR && kind != SH_SAR && kind != SH_ROR)
        return false;
    if (alu_in->op != OP_ALU || alu_in->lock || alu_in->memop || !alu_in->rm_reg ||
        alu_in->has_imm || alu_in->high_reg || alu_in->high_rm || alu_in->sz != sh_in->sz)
        return false;
    int alu = alu_in->sub;
    if (alu != ALU_ADD && alu != ALU_AND && alu != ALU_OR && alu != ALU_XOR)
        return false;
    if (kind == SH_ROR && alu == ALU_ADD)
        return false; // ARM64 ADD shifted-register does not support ROR
    int sh_dst = sh_in->rm;
    int alu_dst = alu_in->to_reg ? alu_in->reg : alu_in->rm;
    int other = alu_in->to_reg ? alu_in->rm : alu_in->reg;
    if (alu_dst != sh_dst || other == sh_dst)
        return false;
    int live = alu_live;
    if (live & (F_A | F_P))
        return false;
    if ((alu == ALU_OR || alu == ALU_XOR) && live != 0)
        return false;
    int sf = sh_in->sz == 8;
    int count = (int)sh_in->imm & (sf ? 63 : 31);
    int arm_shift = (kind == SH_SHL) ? 0 : (kind == SH_SHR) ? 1 : (kind == SH_SAR) ? 2 : 3;
    if (count == 0)
        arm_shift = 0;
    bool sets = live != 0;
    if (alu == ALU_ADD) {
        add_reg_sh(sf, 0, sets, sh_dst, other, sh_dst, arm_shift, count);
        if (live & F_C)
            cfinv();
    } else {
        int opc = (alu == ALU_AND) ? (sets ? 3 : 0) : (alu == ALU_OR) ? 1 : 2;
        logic_sh(sf, opc, 0, sh_dst, other, sh_dst, arm_shift, count);
        if (live & F_C)
            cfinv();
    }
    return true;
}

static void and_imm_w(int rd, int rn, u32 imm) { // imm must encode
    u32 enc;
    logimm(imm, 0, &enc);
    E(0x12000000u | enc | rn << 5 | rd);
}

static void add_disp(int sf, int rd, int rn, i64 disp) {
    if (disp > 0 && disp < 4096) {
        add_imm(sf, 0, 0, rd, rn, (u32)disp);
    } else if (disp < 0 && disp > -4096) {
        add_imm(sf, 1, 0, rd, rn, (u32)-disp);
    } else if (disp > 0 && disp < (1LL << 24)) {
        u32 d = (u32)disp;
        add_imm_sh(sf, 0, 0, rd, rn, d >> 12, 1);
        if (d & 0xfffu)
            add_imm(sf, 0, 0, rd, rd, d & 0xfffu);
    } else if (disp < 0 && disp > -(1LL << 24)) {
        u32 d = (u32)(-disp);
        add_imm_sh(sf, 1, 0, rd, rn, d >> 12, 1);
        if (d & 0xfffu)
            add_imm(sf, 1, 0, rd, rd, d & 0xfffu);
    } else {
        movimm(S4, (u64)disp);
        add_reg(sf, 0, 0, rd, rn, S4, 0);
    }
}

static struct {
    bool valid;
    bool is_const;
    u8 sf, base, index, scale;
    u32 const_val;
} tr_ad_cache;
static bool tr_ad_cache_enabled = true;

void tr_ad_cache_forget(void) {
    tr_ad_cache.valid = false;
}

void tr_ad_cache_set_enabled(bool enabled) {
    tr_ad_cache_enabled = enabled;
    if (!enabled)
        tr_ad_cache.valid = false;
}

void tr_ad_cache_kill_gpr(int reg) {
    if (tr_ad_cache.valid && !tr_ad_cache.is_const &&
        (tr_ad_cache.base == (u8)reg || tr_ad_cache.index == (u8)reg))
        tr_ad_cache.valid = false;
}

static void emit_ad_base_index(int sf, int base, int index, int scale) {
    if (tr_ad_cache_enabled && base < 16 && index < 16 &&
        tr_ad_cache.valid && !tr_ad_cache.is_const && tr_ad_cache.sf == (u8)sf &&
        tr_ad_cache.base == (u8)base && tr_ad_cache.index == (u8)index &&
        tr_ad_cache.scale == (u8)scale)
        return;
    add_reg(sf, 0, 0, AD, base, index, scale);
    if (tr_ad_cache_enabled && base < 16 && index < 16) {
        tr_ad_cache.valid = true;
        tr_ad_cache.is_const = false;
        tr_ad_cache.sf = (u8)sf;
        tr_ad_cache.base = (u8)base;
        tr_ad_cache.index = (u8)index;
        tr_ad_cache.scale = (u8)scale;
    } else {
        tr_ad_cache.valid = false;
    }
}

static void emit_ad_const32(u32 val) {
    if (tr_ad_cache_enabled && tr_ad_cache.valid && tr_ad_cache.is_const) {
        if (tr_ad_cache.const_val == val)
            return;
        i64 diff = (i64)val - (i64)tr_ad_cache.const_val;
        u64 mag = diff < 0 ? (u64)(-diff) : (u64)diff;
        if (mag < 4096) {
            add_imm(0, diff < 0, 0, AD, AD, (u32)mag);
            tr_ad_cache.const_val = val;
            return;
        }
        if ((mag & 0xfffULL) == 0 && (mag >> 12) < 4096) {
            add_imm_sh(0, diff < 0, 0, AD, AD, (u32)(mag >> 12), 1);
            tr_ad_cache.const_val = val;
            return;
        }
    }
    movimm(AD, val);
    tr_ad_cache.valid = tr_ad_cache_enabled;
    tr_ad_cache.is_const = true;
    tr_ad_cache.const_val = val;
}

int addr_reg(const Insn *in) {
    int cur = XZR;
    int segr = in->seg == 1 ? R_FS : in->seg == 2 ? R_GS : -1;
    int sf = !tr_compat; // 32-bit code's sums wrap at 4 GB, and its registers already have clear top halves
    if (!in->riprel && !in->addr16 && segr < 0 && !in->disp && !in->no_base && !in->no_index &&
        !(in->addr32 && !tr_compat)) {
        emit_ad_base_index(sf, in->base, in->index, in->scale);
        return AD;
    }
    if (in->riprel || !in->no_index || in->disp || in->addr16 || (in->addr32 && !tr_compat) || segr >= 0 ||
        in->no_base)
        tr_ad_cache_forget();
    if (in->riprel) {
        movimm(AD, in->next + in->disp);
        cur = AD;
    } else if (in->no_base && !in->no_index && in->disp != 0 &&
               (in->disp <= -(1LL << 24) || in->disp >= (1LL << 24))) {
        movimm(AD, tr_compat ? (u32)in->disp : (u64)in->disp);
        add_reg(sf, 0, 0, AD, AD, in->index, in->scale);
        cur = AD;
    } else {
        if (!in->no_base)
            cur = in->base;
        if (!in->no_index) {
            add_reg(sf, 0, 0, AD, cur, in->index, in->scale);
            cur = AD;
        }
        if (in->disp) {
            if (cur == XZR)
                movimm(AD, tr_compat ? (u32)in->disp : (u64)in->disp);
            else
                add_disp(sf, AD, cur, in->disp);
            cur = AD;
        }
    }
    if (in->addr16) {
        ubfx(0, AD, cur, 0, 16);
        cur = AD;
    } else if (in->addr32 && !tr_compat) {
        mov_reg(0, AD, cur);
        cur = AD;
    }
    if (segr >= 0) {
        add_reg(sf, 0, 0, AD, cur, segr, 0);
        cur = AD;
    }
    if (cur == XZR) { // address 0: x31 as a base would be SP
        mov_reg(1, AD, XZR);
        cur = AD;
    }
    return cur;
}

Addr addr_prepare(const Insn *in, int access) {
    Addr a = {0};
    int segr = in->seg == 1 ? R_FS : in->seg == 2 ? R_GS : -1;
    if (in->addr32 || in->riprel) {
        if (tr_compat && in->addr32 && !in->riprel && !in->addr16 && !tr_single_step) {
            if (segr >= 0) {
                if (in->no_base && in->no_index && in->disp >= 0 && !(in->disp & (access - 1)) && (in->disp >> log2sz(access)) < 4096) {
                    a.base = segr;
                    a.imm = in->disp;
                    return a;
                }
                a.base = addr_reg(in);
                return a;
            }
            if (!in->no_base && in->no_index &&
                ((in->disp >= 0 && !(in->disp & (access - 1)) && (in->disp >> log2sz(access)) < 4096) ||
                 (in->disp >= -256 && in->disp < 256))) {
                a.base = in->base;
                a.imm = in->disp;
                return a;
            }
            if (!in->no_base && !in->no_index && in->disp != 0 && tr_cpl == 3 &&
                ((in->disp > 0 && !(in->disp & (access - 1)) && (in->disp >> log2sz(access)) < 4096) ||
                 (in->disp >= -256 && in->disp < 256))) {
                emit_ad_base_index(0, in->base, in->index, in->scale);
                a.base = AD;
                a.imm = in->disp;
                return a;
            }
            if (segr < 0 && in->no_base && !in->no_index &&
                (in->scale == 0 || in->scale == log2sz(access)) &&
                (((tr_zext8_mask | tr_zext16_mask) >> in->index) & 1u)) {
                u32 base = (u32)in->disp;
                if (base <= 0xFFF00000u) {
                    emit_ad_const32(base);
                    a.base = AD;
                    a.index = in->index;
                    a.shift = in->scale;
                    a.reg_form = true;
                    return a;
                }
            }
            // Indexed 32-bit forms [base + index*scale] fall through to addr_reg() because
            // negative 32-bit base/index wrap modulo 2^32 (e.g. base = -4, index = buf + 4).
        }
        a.base = addr_reg(in);
        return a;
    }
    if (segr >= 0) {
        if (in->no_base && in->no_index) {
            a.base = segr;
            a.imm = in->disp;
            return a;
        }
        if (in->no_index) {
            tr_ad_cache_forget();
            add_reg(1, 0, 0, AD, in->base, segr, 0);
            a.base = AD;
            a.imm = in->disp;
            return a;
        }
        a.base = addr_reg(in);
        return a;
    }
    if (in->no_base && in->no_index) {
        tr_ad_cache_forget();
        movimm(AD, (u64)in->disp);
        a.base = AD;
        return a;
    }
    if (in->no_base) {
        tr_ad_cache_forget();
        add_reg(1, 0, 0, AD, XZR, in->index, in->scale);
        a.base = AD;
        a.imm = in->disp;
        return a;
    }
    if (in->no_index) {
        a.base = in->base;
        a.imm = in->disp;
        return a;
    }
    if (!in->disp && (in->scale == 0 || in->scale == log2sz(access))) {
        a.base = in->base;
        a.index = in->index;
        a.shift = in->scale;
        a.reg_form = true;
        return a;
    }
    emit_ad_base_index(1, in->base, in->index, in->scale);
    a.base = AD;
    a.imm = in->disp;
    return a;
}

void ldst(int opc, int sz, int rt, Addr a) {
    u32 s = log2sz(sz);
    if (a.reg_form) {
        E(s << 30 | 0x38200800u | opc << 22 | a.index << 16 | 3u << 13 | (a.shift ? 1u : 0) << 12 | a.base << 5 | rt);
    } else if (a.imm >= 0 && !(a.imm & (sz - 1)) && (a.imm >> s) < 4096) {
        E(s << 30 | 0x39000000u | opc << 22 | (u32)(a.imm >> s) << 10 | a.base << 5 | rt);
    } else if (a.imm >= -256 && a.imm < 256) {
        E(s << 30 | 0x38000000u | opc << 22 | ((u32)a.imm & 0x1ff) << 12 | a.base << 5 | rt);
    } else {
        movimm(S4, (u64)a.imm);
        E(s << 30 | 0x38200800u | opc << 22 | S4 << 16 | 3u << 13 | a.base << 5 | rt);
    }
}

int gpr_read(int reg, int sz, bool high, int scratch) {
    if (sz == 1 && high) {
        ubfx(0, scratch, reg - 4, 8, 8);
        return scratch;
    }
    return reg;
}

void gpr_write(int reg, int sz, bool high, int src) {
    if (sz == 8) {
        if (reg != src)
            mov_reg(1, reg, src);
    } else if (sz == 4)
        mov_reg(0, reg, src);
    else if (sz == 2)
        bfi(1, reg, src, 0, 16);
    else if (high)
        bfi(1, reg - 4, src, 8, 8);
    else
        bfi(1, reg, src, 0, 8);
}

void tr_emit_parity_raw_bit0(int rd, int src_r) {
    logic_sh(0, 2, 0, S5, src_r, src_r, 1, 4);
    and_imm_w(S5, S5, 0xf);
    movimm(rd, 0x9669);
    var_shift(0, 1, rd, rd, S5); // bit 0 = 1 iff even parity (PF=1), 0 iff odd parity (PF=0)
}

void tr_emit_parity_from_reg(int rd, int src_r, bool invert) {
    if (tr_has_cssc) {
        ubfx(0, rd, src_r, 0, 8);
        cnt(0, rd, rd);
        if (invert) {
            and_imm_w(rd, rd, 1);
        } else {
            movimm(S5, 1);
            logic_reg(0, 0, 1, rd, S5, rd); // 1 & ~cnt: 1 if even parity, 0 if odd
        }
        return;
    }
    logic_sh(0, 2, 0, S5, src_r, src_r, 1, 4);
    and_imm_w(S5, S5, 0xf);
    movimm(rd, invert ? 0x6996 : 0x9669);
    var_shift(0, 1, rd, rd, S5);
    and_imm_w(rd, rd, 1);
}

void emit_parity(int rd) {
    tr_emit_parity_from_reg(rd, R_PF, false);
}

static void uext(int rd, int rn, int sz) { // zero-extend to the operand size
    if (sz == 8) {
        if (rd != rn)
            mov_reg(1, rd, rn);
    } else if (sz == 4)
        mov_reg(0, rd, rn);
    else
        ubfx(0, rd, rn, 0, sz * 8);
}
static void sext64(int rd, int rn, int sz) {
    if (sz == 8) {
        if (rd != rn)
            mov_reg(1, rd, rn);
    } else
        sbfx(1, rd, rn, 0, sz * 8);
}

// Atomics. op: 0 add, 1 clr, 2 eor, 3 set; 8 is swp.
static void lse(int op, int sz, int rs, int rt, int rn) {
    u32 s = log2sz(sz);
    E(s << 30 | 0x38E00000u | (op & 7) << 12 | (op == 8 ? 0x8000u : 0) | rs << 16 | rn << 5 | rt);
}
static void casal(int sz, int rs, int rt, int rn) {
    E((u32)log2sz(sz) << 30 | 0x08E0FC00u | rs << 16 | rn << 5 | rt);
}

// ---- ALU ----
static void alu_value(int alu, int sz, int rd, int a, int b) {
    int sf = sz == 8;
    switch (alu) {
        case ALU_ADD:
            add_reg(sf, 0, 0, rd, a, b, 0);
            break;
        case ALU_SUB:
        case ALU_CMP:
            add_reg(sf, 1, 0, rd, a, b, 0);
            break;
        case ALU_AND:
        case ALU_TEST:
            logic_reg(sf, 0, 0, rd, a, b);
            break;
        case ALU_OR:
            logic_reg(sf, 1, 0, rd, a, b);
            break;
        case ALU_XOR:
            logic_reg(sf, 2, 0, rd, a, b);
            break;
        case ALU_ADC: // NZCV must survive: flags are computed after the store
            cset(S4, 3);
            add_reg(sf, 0, 0, rd, a, b, 0);
            add_reg(sf, 0, 0, rd, rd, S4, 0);
            break;
        case ALU_SBB:
            adc(sf, 1, 0, rd, a, b);
            break;
    }
}

// Sets flags for a op b; r holds the value (needed for PF and for or/xor). Uses S3, S4, S5, AD.
static void alu_flags(int alu, int sz, int live, int a, int b, int r) {
    if (!live)
        return;
    int sf = sz == 8, narrow = sz < 4, k = 32 - sz * 8;
    bool arith = alu == ALU_ADD || alu == ALU_SUB || alu == ALU_CMP || alu == ALU_ADC || alu == ALU_SBB;
    if (arith && (live & F_A))
        logic_reg(1, 2, 0, R_AF, a, b);
    if (alu == ALU_ADD || alu == ALU_SUB || alu == ALU_CMP) {
        bool sub = alu != ALU_ADD;
        if (narrow) {
            lsl_imm(0, S5, a, k);
            add_reg(0, sub, 1, XZR, S5, b, k);
        } else
            add_reg(sf, sub, 1, XZR, a, b, 0);
        if (!sub && (live & F_C))
            cfinv();
    } else if (alu == ALU_ADC || alu == ALU_SBB) {
        bool sub = alu == ALU_SBB;
        if (!narrow) {
            if (!sub)
                cfinv();
            adc(sf, sub, 1, XZR, a, b);
            if (!sub && (live & F_C))
                cfinv();
        } else {
            cset(S4, 3); // CF. AD is free here: any store already happened, and a or b may be S3 (a high byte)
            tr_ad_cache_forget();
            sext64(S5, a, sz);
            sext64(AD, b, sz);
            add_reg(1, sub, 0, S5, S5, AD, 0);
            add_reg(1, sub, 0, S5, S5, S4, 0);
            if (sz == 1)
                setf8(S5);
            else
                setf16(S5);
            uext(S5, a, sz);
            uext(AD, b, sz);
            add_reg(1, sub, 0, S5, S5, AD, 0);
            add_reg(1, sub, 0, S5, S5, S4, 0);
            logic_reg(1, 1, 1, S5, XZR, S5); // canonical C is the inverse of carry or borrow
            rmif(S5, (sz * 8 - 1) & 63, 2);
        }
    } else { // logic: C=0 in x86 terms, V=0
        if (narrow) {
            if (alu == ALU_AND || alu == ALU_TEST) {
                lsl_imm(0, S5, a, k);
                logic_sh(0, 3, 0, XZR, S5, b, 0, k);
            } else if (!(live & (F_C | F_V))) {
                // FEAT_FlagM2 SETF8/SETF16: 1-instruction N/Z when C and V are dead.
                if (sz == 1)
                    setf8(r);
                else
                    setf16(r);
            } else {
                lsl_imm(0, S5, r, k);
                logic_reg(0, 3, 0, XZR, S5, S5);
            }
        } else if (alu == ALU_AND || alu == ALU_TEST)
            logic_reg(sf, 3, 0, XZR, a, b);
        else
            logic_reg(sf, 3, 0, XZR, r, r);
        if (live & F_C)
            cfinv();
    }
    if (!arith && (live & F_A))
        mov_reg(0, R_AF, r);
    if (live & F_P)
        mov_reg(0, R_PF, r);
}

static int imm_to(const Insn *in, int scratch) {
    u64 v = (u64)in->imm;
    if (in->sz == 4)
        v &= 0xffffffffULL;
    else if (in->sz == 2)
        v &= 0xffff;
    else if (in->sz == 1)
        v &= 0xff;
    if (!v)
        return XZR;
    movimm(scratch, v);
    return scratch;
}

static void emit_ud(void) { svc(SVC_UD); }

// lock-prefixed ALU, memory destination. Value is computed without touching NZCV; flags follow the atomic.
static void emit_lock_alu(const Insn *in, int live) {
    int alu = in->sub, sz = in->sz;
    if (in->rm_reg || alu == ALU_CMP || alu == ALU_TEST) {
        emit_ud();
        return;
    }
    int src = in->has_imm ? imm_to(in, S1) : gpr_read(in->reg, sz, in->high_reg, S1);
    int addr = addr_reg(in);
    int r = S2;
    switch (alu) {
        case ALU_ADD:
            lse(0, sz, src, S0, addr);
            break;
        case ALU_SUB:
            add_reg(1, 1, 0, S3, XZR, src, 0);
            lse(0, sz, S3, S0, addr);
            break;
        case ALU_AND:
            logic_reg(1, 1, 1, S3, XZR, src);
            lse(1, sz, S3, S0, addr);
            break;
        case ALU_XOR:
            lse(2, sz, src, S0, addr);
            break;
        case ALU_OR:
            lse(3, sz, src, S0, addr);
            break;
        default: { // adc, sbb: compare and swap loop; C is read inside and NZCV stays put until the swap lands
            u32 *head = tr_cc;
            Addr a = {.base = addr};
            ldst(1, sz, S0, a);
            alu_value(alu, sz, r, S0, src);
            mov_reg(1, S3, S0);
            casal(sz, S3, r, addr);
            logic_reg(1, 2, 0, S3, S3, S0);
            cbz(1, 1, S3, (int)(head - tr_cc));
        }
    }
    if ((live & F_P) || alu == ALU_OR || alu == ALU_XOR) {
        if (alu != ALU_ADC && alu != ALU_SBB)
            alu_value(alu, sz, r, S0, src);
    }
    alu_flags(alu, sz, live, S0, src, r);
}

static void emit_alu(const Insn *in, int live) {
    if (in->lock) {
        emit_lock_alu(in, live);
        return;
    }
    int sz = in->sz, sf = sz == 8, alu = in->sub;
    bool narrow = sz < 4, wb = alu != ALU_CMP && alu != ALU_TEST;
    bool mem = !in->rm_reg;

    // Fast path: narrow (8/16-bit) sbb r, r (AL..R15B, AH/CH/DH/BH, AX..R15W) -> 2..4 ARM64 insns, zero AD clobber!
    if (narrow && alu == ALU_SBB && !mem && !in->has_imm &&
        in->reg == in->rm && in->high_reg == in->high_rm) {
        if (live & F_A)
            mov_reg(1, R_AF, XZR);
        if (live & F_NZCV)
            adc(0, 1, 1, S2, XZR, XZR); // sbcs wS2, wzr, wzr (exact N,Z,C,V and wS2 = -CF)
        else
            adc(0, 1, 0, S2, XZR, XZR); // sbc wS2, wzr, wzr
        if (live & (F_P | F_A))
            mov_reg(0, R_PF, S2);
        gpr_write(in->reg, sz, in->high_reg, S2);
        return;
    }

    Addr a = {0};
    if (mem) {
        a = addr_prepare(in, sz);
        ldst(1, sz, S0, a);
    }
    int dst, src = XZR;
    bool use_imm = false;
    if (in->to_reg) {
        dst = gpr_read(in->reg, sz, in->high_reg, S3);
        src = mem ? S0 : gpr_read(in->rm, sz, in->high_rm, S1);
    } else {
        dst = mem ? S0 : gpr_read(in->rm, sz, in->high_rm, S3);
        if (in->has_imm)
            use_imm = true;
        else
            src = gpr_read(in->reg, sz, in->high_reg, S1);
    }
    bool dst_is_reg = in->to_reg || !mem;
    int dst_gpr = in->to_reg ? in->reg : in->rm;
    bool dst_high = in->to_reg ? in->high_reg : in->high_rm;

    // Fast path for narrow (8/16-bit) CMP and TEST when only flags computable
    // directly on zero-extended 32-bit values are live (covers nearly all
    // boolean / byte-tag / bitmask checks: `cmp byte [mem], imm; je/jne/jb/ja`,
    // `test al, al; je/jne`, `test byte [mem], imm; je/jne`).
    if (narrow && !wb) {
        if (!live)
            return; // dead compare/test (memory load already ran for fault precision)
        u32 mask = sz == 1 ? 0xffu : 0xffffu;
        if (alu == ALU_TEST && !(live & (F_P | F_A))) {
            // ARM64 ANDS/TST sets Z=(res==0), C=0, V=0. x86 TEST clears CF (canonical C=1) and OF (V=0).
            if (use_imm) {
                u32 uimm = (u32)in->imm & mask;
                bool sign_zero = (uimm & (1u << (sz * 8 - 1))) == 0;
                u32 enc;
                if (!(live & F_N) || sign_zero) {
                    if (uimm == 0) {
                        logic_reg(0, 3, 0, XZR, XZR, XZR);
                        if (live & F_C)
                            cfinv();
                        return;
                    }
                    if (logimm(uimm, 0, &enc)) {
                        // Upper bits of dst are masked out by uimm (which only has bits in 0..sz*8-1).
                        E(0x72000000u | enc | dst << 5 | XZR); // tst w_dst, #uimm
                        if (live & F_C)
                            cfinv();
                        return;
                    }
                }
            } else if (!(live & F_N) && dst == src) {
                u32 enc;
                if (logimm(mask, 0, &enc)) {
                    E(0x72000000u | enc | dst << 5 | XZR); // tst w_dst, #0xff / #0xffff
                    if (live & F_C)
                        cfinv();
                    return;
                }
            } else if (!(live & F_N) && mem) {
                // ldst(1, 1/2, S0, a) already zero-extended S0 to 32 bits, so upper bits of dst & src are 0.
                logic_reg(0, 3, 0, XZR, dst, src);
                if (live & F_C)
                    cfinv();
                return;
            }
        } else if (alu == ALU_CMP && !(live & (F_N | F_V | F_P | F_A))) {
            // For zero-extended unsigned 8/16-bit operands a, b in [0..mask]:
            // 32-bit `subs wzr, a, b` sets exact Z=(a==b) and C=(a>=b)=!CF_x86.
            u32 zmask = (sz == 1) ? tr_zext8_mask : tr_zext16_mask;
            if (use_imm) {
                u32 uimm = (u32)in->imm & mask;
                if (uimm < 4096 || sz == 2) {
                    int z_dst = dst;
                    if (!mem && !dst_high && !((zmask >> dst) & 1u)) {
                        and_imm_w(S0, dst, mask);
                        z_dst = S0;
                    }
                    if (uimm < 4096) {
                        add_imm(0, 1, 1, XZR, z_dst, uimm); // cmp w_zdst, #uimm
                    } else {
                        movimm(S1, uimm);
                        add_reg(0, 1, 1, XZR, z_dst, S1, 0);
                    }
                    return;
                }
            } else if (!in->high_reg && !in->high_rm) {
                int z_dst = dst, z_src = src;
                if (mem) {
                    // ldst(1, 1/2, S0, a) already zero-extended S0 to 32 bits.
                    int reg_op = in->reg;
                    if (!((zmask >> reg_op) & 1u)) {
                        and_imm_w(S1, reg_op, mask);
                        if (in->to_reg)
                            z_dst = S1;
                        else
                            z_src = S1;
                    }
                } else {
                    if (!((zmask >> dst) & 1u)) {
                        and_imm_w(S0, dst, mask);
                        z_dst = S0;
                    }
                    if (src == dst) {
                        z_src = z_dst;
                    } else if (!((zmask >> src) & 1u)) {
                        and_imm_w(S1, src, mask);
                        z_src = S1;
                    }
                }
                add_reg(0, 1, 1, XZR, z_dst, z_src, 0); // cmp w_zdst, w_zsrc
                return;
            }
        }
    }

    // Fast path: narrow (8/16-bit) dead-flags OR/XOR/AND on low register with immediate (`or/xor/and al/ax, imm`).
    if (!live && narrow && dst_is_reg && !dst_high && use_imm &&
        (alu == ALU_OR || alu == ALU_XOR || alu == ALU_AND)) {
        u64 mask = (sz == 1) ? 0xffULL : 0xffffULL;
        u64 uimm = (u64)in->imm & mask;
        if (alu == ALU_AND) {
            if (uimm == mask)
                return;
            u64 and_imm = (~mask) | uimm;
            u32 enc;
            if (logimm(and_imm, 1, &enc)) {
                E(0x92000000u | enc | (u32)dst_gpr << 5 | (u32)dst_gpr);
            } else {
                movimm(S1, and_imm);
                logic_reg(1, 0, 0, dst_gpr, dst_gpr, S1);
            }
            return;
        }
        if (uimm == 0)
            return;
        u32 opc = (alu == ALU_OR) ? 1u : 2u;
        u32 enc;
        if (logimm(uimm, 1, &enc)) {
            E(0x92000000u | (opc << 29) | enc | (u32)dst_gpr << 5 | (u32)dst_gpr);
        } else {
            movimm(S1, uimm);
            logic_reg(1, (int)opc, 0, dst_gpr, dst_gpr, S1);
        }
        return;
    }

    // Fast path: 32/64-bit, no store. One flag-setting ALU instruction.
    if (!narrow && (dst_is_reg || !wb)) {
        int rd = !wb ? XZR : dst_gpr;
        bool sets = live != 0;
        bool arith = alu == ALU_ADD || alu == ALU_SUB || alu == ALU_CMP;
        i64 imm = (u64)in->imm;
        if (sz == 4)
            imm &= 0xffffffffLL;
        if (use_imm && arith) {
            bool sub = alu != ALU_ADD;
            i64 simm = (sz == 4) ? (i64)(i32)in->imm : (i64)in->imm;
            bool neg = simm < 0;
            u64 mag = neg ? (0ULL - (u64)simm) : (u64)simm;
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
                bool arm_sub = neg ? !sub : sub;
                if (live & F_A) {
                    // Lazy AF observes only bit 4 of (R_AF ^ R_PF).
                    u32 enc;
                    if (logimm((u64)imm & 0x10, 1, &enc))
                        E(0xD2000000u | enc | dst << 5 | R_AF);
                    else
                        mov_reg(1, R_AF, dst);
                }
                if (rd == XZR && !sets)
                    return; // a dead compare
                if ((live & F_P) && rd == XZR) { // compare whose result feeds PF
                    if (live == F_P) {
                        add_imm_sh(sf, arm_sub, 0, R_PF, dst, imm12, sh12);
                        return;
                    }
                    add_imm_sh(sf, arm_sub, 1, S2, dst, imm12, sh12);
                    rd = S2;
                } else
                    add_imm_sh(sf, arm_sub, sets, rd, dst, imm12, sh12);
                if (live & F_P)
                    mov_reg(0, R_PF, rd);
                if (!sub && (live & F_C))
                    cfinv();
                return;
            }
        }
        if (use_imm && !arith && alu != ALU_ADC && alu != ALU_SBB) {
            if (!live && alu == ALU_AND && !mem && dst_is_reg && !dst_high &&
                (((u64)imm == 0xFFULL && ((tr_zext8_mask >> dst_gpr) & 1u)) ||
                 ((u64)imm == 0xFFFFULL && ((tr_zext16_mask >> dst_gpr) & 1u)) ||
                 (sz == 8 && (u64)imm == 0xFFFFFFFFULL && ((tr_zext32_cur >> dst_gpr) & 1u))))
                return;
            u32 enc;
            if (logimm((u64)imm, sf, &enc)) {
                if (alu == ALU_TEST && !sets && live == F_P) {
                    E((u32)sf << 31 | 0x12000000u | enc | dst << 5 | R_PF);
                    return;
                }
                u32 opc = alu == ALU_OR ? 1 : alu == ALU_XOR ? 2 : sets ? 3 : 0;
                int d = rd == XZR ? (live & F_P ? S2 : XZR) : rd;
                E((u32)sf << 31 | opc << 29 | 0x12000000u | enc | dst << 5 | d);
                if (sets && (alu == ALU_OR || alu == ALU_XOR))
                    logic_reg(sf, 3, 0, XZR, d, d);
                if (live & F_A)
                    mov_reg(0, R_AF, d);
                if (live & F_P)
                    mov_reg(0, R_PF, d);
                if (live & F_C)
                    cfinv();
                return;
            }
        }
        if (use_imm)
            src = imm_to(in, S1);
        if (alu == ALU_ADC && use_imm && !live && src == XZR && dst_is_reg && !mem) {
            csinc(sf, rd, dst, dst, 2); // C==1 (x86 CF==0) -> dst; else -> dst + 1
            return;
        }
        if (alu == ALU_SBB && !use_imm && dst == src && dst_is_reg && !mem) {
            int d = rd == XZR ? (live & F_P ? S2 : XZR) : rd;
            if (!live) {
                csinv(sf, d, XZR, XZR, 2); // C==1 (x86 CF==0) -> 0; else -> -1
                return;
            }
            if (live & F_A)
                mov_reg(1, R_AF, XZR);
            adc(sf, 1, true, d, XZR, XZR); // sbcs d, xzr, xzr (breaks false dep on dst)
            if (live & F_P)
                mov_reg(0, R_PF, d);
            return;
        }
        if (alu == ALU_XOR && dst == src && dst_is_reg && !mem && !(live & F_P) && !live) {
            mov_reg(sf, rd, XZR);
            return;
        }
        if (arith || alu == ALU_ADC || alu == ALU_SBB) {
            if (live & F_A)
                logic_reg(1, 2, 0, R_AF, dst, src);
            int d = rd == XZR ? (live == F_P ? R_PF : (live & F_P ? S2 : XZR)) : rd;
            if (alu == ALU_ADC) {
                cfinv();
                adc(sf, 0, sets, d, dst, src);
                if (live & F_C)
                    cfinv();
            } else if (alu == ALU_SBB)
                adc(sf, 1, sets, d, dst, src);
            else {
                add_reg(sf, alu != ALU_ADD, (live == F_P && rd == XZR) ? 0 : sets, d, dst, src, 0);
                if (alu == ALU_ADD && (live & F_C))
                    cfinv();
            }
            if ((live & F_P) && d != R_PF)
                mov_reg(0, R_PF, d);
            return;
        }
        if (alu == ALU_TEST && !sets && live == F_P) {
            if (dst == src)
                mov_reg(0, R_PF, dst);
            else
                logic_reg(0, 0, 0, R_PF, dst, src);
            return;
        }
        int d = rd == XZR ? (live & F_P ? S2 : XZR) : rd;
        if (alu == ALU_AND || alu == ALU_TEST)
            logic_reg(sf, sets ? 3 : 0, 0, d, dst, src);
        else {
            logic_reg(sf, alu == ALU_OR ? 1 : 2, 0, d, dst, src);
            if (sets)
                logic_reg(sf, 3, 0, XZR, d, d);
        }
        if (live & F_A)
            mov_reg(0, R_AF, d);
        if (live & F_P)
            mov_reg(0, R_PF, d);
        if (live & F_C)
            cfinv();
        return;
    }

    // Fast path: dead-flags memory or narrow-register RMW with immediate (`add/sub/and/or/xor dst, imm`).
    if (!live && use_imm && wb) {
        if (alu == ALU_ADD || alu == ALU_SUB) {
            bool sub = alu == ALU_SUB;
            i64 simm = sz == 1 ? (i64)(int8_t)in->imm :
                       sz == 2 ? (i64)(int16_t)in->imm :
                       sz == 4 ? (i64)(i32)in->imm : (i64)in->imm;
            bool neg = simm < 0;
            u64 mag = neg ? (0ULL - (u64)simm) : (u64)simm;
            int sh12 = -1;
            u32 imm12 = 0;
            if (mag < 4096) {
                sh12 = 0;
                imm12 = (u32)mag;
            } else if (!narrow && (mag & 0xfffULL) == 0 && (mag >> 12) < 4096) {
                sh12 = 1;
                imm12 = (u32)(mag >> 12);
            }
            if (sh12 >= 0) {
                add_imm_sh(sf, neg ? !sub : sub, 0, S2, dst, imm12, sh12);
                if (!dst_is_reg)
                    ldst(0, sz, S2, a);
                else
                    gpr_write(dst_gpr, sz, dst_high, S2);
                return;
            }
        } else if (alu == ALU_AND || alu == ALU_OR || alu == ALU_XOR) {
            u64 uimm = (u64)in->imm;
            if (sz == 1)
                uimm &= 0xffULL;
            else if (sz == 2)
                uimm &= 0xffffULL;
            else if (sz == 4)
                uimm &= 0xffffffffULL;
            u32 enc;
            if (logimm(uimm, sf, &enc)) {
                u32 opc = alu == ALU_OR ? 1 : alu == ALU_XOR ? 2 : 0;
                E((u32)sf << 31 | opc << 29 | 0x12000000u | enc | dst << 5 | S2);
                if (!dst_is_reg)
                    ldst(0, sz, S2, a);
                else
                    gpr_write(dst_gpr, sz, dst_high, S2);
                return;
            }
        }
    }

    // Fast path: live-flags 32/64-bit memory RMW with immediate (`add/sub/and/or/xor [mem], imm`).
    // Store runs before flags so any write #PF leaves NZCV/AF/PF intact.
    if (live && !narrow && !dst_is_reg && wb && use_imm) {
        i64 imm = (u64)in->imm;
        if (sz == 4)
            imm &= 0xffffffffLL;
        if (alu == ALU_ADD || alu == ALU_SUB) {
            bool sub = alu == ALU_SUB;
            i64 simm = sf ? (i64)in->imm : (i64)(i32)in->imm;
            bool neg = simm < 0;
            u64 mag = neg ? (0ULL - (u64)simm) : (u64)simm;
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
                bool arm_sub = neg ? !sub : sub;
                if (!tr_precise_flags) {
                    if (live & F_A) {
                        u32 enc;
                        if (logimm((u64)imm & 0x10, 1, &enc))
                            E(0xD2000000u | enc | dst << 5 | R_AF);
                        else
                            mov_reg(1, R_AF, dst);
                    }
                    add_imm_sh(sf, arm_sub, 1, S2, dst, imm12, sh12);
                    if (live & F_P)
                        mov_reg(0, R_PF, S2);
                    if (!sub && (live & F_C))
                        cfinv();
                    ldst(0, sz, S2, a);
                    return;
                }
                add_imm_sh(sf, arm_sub, 0, S2, dst, imm12, sh12);
                ldst(0, sz, S2, a);
                if (live & F_A) {
                    u32 enc;
                    if (logimm((u64)imm & 0x10, 1, &enc))
                        E(0xD2000000u | enc | dst << 5 | R_AF);
                    else
                        mov_reg(1, R_AF, dst);
                }
                add_imm_sh(sf, arm_sub, 1, XZR, dst, imm12, sh12);
                if (live & F_P)
                    mov_reg(0, R_PF, S2);
                if (!sub && (live & F_C))
                    cfinv();
                return;
            }
        } else if (alu == ALU_AND || alu == ALU_OR || alu == ALU_XOR) {
            u64 uimm = (u64)imm;
            u32 enc;
            if (logimm(uimm, sf, &enc)) {
                u32 opc = alu == ALU_OR ? 1 : alu == ALU_XOR ? 2 : 0;
                if (!tr_precise_flags && alu == ALU_AND) {
                    E((u32)sf << 31 | 3u << 29 | 0x12000000u | enc | dst << 5 | S2);
                    if (live & F_A)
                        mov_reg(0, R_AF, S2);
                    if (live & F_P)
                        mov_reg(0, R_PF, S2);
                    if (live & F_C)
                        cfinv();
                    ldst(0, sz, S2, a);
                    return;
                }
                E((u32)sf << 31 | opc << 29 | 0x12000000u | enc | dst << 5 | S2);
                ldst(0, sz, S2, a);
                logic_reg(sf, 3, 0, XZR, S2, S2);
                if (live & F_A)
                    mov_reg(0, R_AF, S2);
                if (live & F_P)
                    mov_reg(0, R_PF, S2);
                if (live & F_C)
                    cfinv();
                return;
            }
        }
    }

    // General path: value, then store or register write, then flags.
    if (use_imm)
        src = imm_to(in, S1);
    if (!tr_precise_flags && wb && !dst_is_reg && live && sz >= 4 &&
        (alu == ALU_ADD || alu == ALU_SUB || alu == ALU_AND)) {
        if (alu == ALU_ADD || alu == ALU_SUB) {
            if (live & F_A)
                logic_reg(1, 2, 0, R_AF, dst, src);
            add_reg(sf, alu == ALU_SUB, 1, S2, dst, src, 0);
            if (alu == ALU_ADD && (live & F_C))
                cfinv();
        } else {
            logic_reg(sf, 3, 0, S2, dst, src);
            if (live & F_A)
                mov_reg(0, R_AF, S2);
            if (live & F_C)
                cfinv();
        }
        if (live & F_P)
            mov_reg(0, R_PF, S2);
        ldst(0, sz, S2, a);
        return;
    }
    bool need_r = wb || (live & F_P) || alu == ALU_OR || alu == ALU_XOR;
    if (need_r)
        alu_value(alu, sz, S2, dst, src);
    if (wb && !dst_is_reg)
        ldst(0, sz, S2, a);
    if (live) {
        // A register destination must keep its old value until flags are done: dst may be a pinned register.
        alu_flags(alu, sz, live, dst, src, S2);
    }
    if (wb && dst_is_reg)
        gpr_write(dst_gpr, sz, dst_high, S2);
}

void emit_alu_mem_rmw_cached(const Insn *in, int cached_r, int live) {
    int alu = in->sub, sz = in->sz, sf = (sz == 8);
    Addr a = addr_prepare(in, sz);
    if (!live && in->has_imm) {
        if (alu == ALU_ADD || alu == ALU_SUB) {
            bool sub = alu == ALU_SUB;
            i64 simm = sf ? (i64)in->imm : (i64)(i32)in->imm;
            bool neg = simm < 0;
            u64 mag = neg ? (0ULL - (u64)simm) : (u64)simm;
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
                add_imm_sh(sf, neg ? !sub : sub, 0, S2, cached_r, imm12, sh12);
                ldst(0, sz, S2, a);
                return;
            }
        } else if (alu == ALU_AND || alu == ALU_OR || alu == ALU_XOR) {
            u64 uimm = sf ? (u64)in->imm : (u32)in->imm;
            u32 enc;
            if (logimm(uimm, sf, &enc)) {
                u32 opc = alu == ALU_OR ? 1 : alu == ALU_XOR ? 2 : 0;
                E((u32)sf << 31 | opc << 29 | 0x12000000u | enc | (u32)cached_r << 5 | S2);
                ldst(0, sz, S2, a);
                return;
            }
        }
    }
    int src = in->has_imm ? imm_to(in, S1) : in->reg;
    alu_value(alu, sz, S2, cached_r, src);
    ldst(0, sz, S2, a);
    if (live)
        alu_flags(alu, sz, live, cached_r, src, S2);
}

static bool rmw_addr_matches(const Insn *first, const Insn *n) {
    if (n->sz != first->sz || n->seg != first->seg || n->addr16 != first->addr16 ||
        n->addr32 != first->addr32 || n->riprel != first->riprel ||
        n->no_base != first->no_base || n->no_index != first->no_index)
        return false;
    if (!n->riprel) {
        return !((!n->no_base && n->base != first->base) ||
                 (!n->no_index && (n->index != first->index || n->scale != first->scale)) ||
                 n->disp != first->disp);
    }
    return (u64)(n->next + n->disp) == (u64)(first->next + first->disp);
}

static bool same_addr_rmw_op_ok(const Insn *n) {
    if (n->lock || n->rm_reg)
        return false;
    if (n->sz == 2) {
        if (n->op == OP_INCDEC)
            return true;
        if (n->op == OP_SHIFT && n->has_imm) {
            int k = n->sub;
            u32 cnt = (u32)(n->imm & 31);
            return (k == SH_SHL || k == SH_SAL || k == SH_SHR || k == SH_SAR) &&
                   cnt >= 1u && cnt <= 16u;
        }
        if (n->op == OP_ALU && !n->to_reg && !n->high_reg)
            return n->sub == ALU_ADD || n->sub == ALU_SUB || n->sub == ALU_AND ||
                   n->sub == ALU_OR || n->sub == ALU_XOR;
        return false;
    }
    if (n->sz != 4 && n->sz != 8)
        return false;
    if (n->op == OP_INCDEC)
        return true;
    if (n->op == OP_SHD)
        return n->has_imm || n->by_cl;
    if (n->op == OP_ALU && !n->to_reg && !n->high_reg)
        return n->sub == ALU_ADD || n->sub == ALU_SUB || n->sub == ALU_AND ||
               n->sub == ALU_OR || n->sub == ALU_XOR;
    return false;
}

static bool rmw_gpr_clobbered_by_setcc(const Insn *first, const Insn *set_in, const Insn *after) {
    int sr = set_in->high_rm ? (set_in->rm - 4) : set_in->rm;
    if (!first->no_base && first->base == sr)
        return true;
    if (!first->no_index && first->index == sr)
        return true;
    if (after->op == OP_ALU && !after->has_imm) {
        int rr = after->high_reg ? (after->reg - 4) : after->reg;
        if (rr == sr)
            return true;
    }
    return false;
}

int tr_try_emit_same_addr_rmw_run(const Insn *list, int idx, int span_end, const u8 *arch_live_after, const u8 *live_after) {
    const Insn *first = &list[idx];
    if (!same_addr_rmw_op_ok(first))
        return 0;
    const Insn *ops[16];
    const Insn *set_after[16];
    int op_end[16];
    ops[0] = first;
    set_after[0] = NULL;
    op_end[0] = idx + 1;
    const Insn *pending_set_scan = NULL;
    int nops = 1;
    int cur_end = idx + 1;
    while (nops < 16 && cur_end < span_end) {
        const Insn *prev = ops[nops - 1];
        int prev_idx = op_end[nops - 1] - 1;
        if (!pending_set_scan && first->sz == 2 && prev->op == OP_SHIFT && cur_end + 1 < span_end &&
            (arch_live_after[prev_idx] & ~F_C) == 0) {
            const Insn *mid = &list[cur_end];
            const Insn *after = &list[cur_end + 1];
            if (mid->op == OP_SETCC && mid->rm_reg && (mid->cc == 2 || mid->cc == 3) &&
                (arch_live_after[cur_end] & prev->writes) == 0 && after->op == OP_ALU &&
                same_addr_rmw_op_ok(after) && rmw_addr_matches(first, after) &&
                !rmw_gpr_clobbered_by_setcc(first, mid, after)) {
                set_after[nops - 1] = mid;
                pending_set_scan = mid;
                ops[nops] = after;
                set_after[nops] = NULL;
                op_end[nops] = cur_end + 2;
                nops++;
                cur_end += 2;
                continue;
            }
        }
        u8 prev_w = (prev->op == OP_SHD && prev->by_cl) ? F_ARITH : prev->writes;
        if ((arch_live_after[prev_idx] & prev_w) != 0)
            break;
        const Insn *n = &list[cur_end];
        if (!same_addr_rmw_op_ok(n) || !rmw_addr_matches(first, n) ||
            (pending_set_scan && rmw_gpr_clobbered_by_setcc(first, pending_set_scan, n)))
            break;
        ops[nops] = n;
        set_after[nops] = NULL;
        op_end[nops] = cur_end + 1;
        nops++;
        cur_end++;
    }
    if (nops < 2)
        return 0;
    int sz = first->sz, bits = sz * 8, sf = (sz == 8);
    Addr a = addr_prepare(first, sz);
    ldst(1, sz, S0, a);
    const Insn *pending_set = NULL;
    for (int j = 0; j < nops; j++) {
        const Insn *n = ops[j];
        bool last = (j + 1 == nops);
        int dst_r = last ? S2 : S0;
        if (n->op == OP_INCDEC) {
            add_imm(sf, n->sub, 0, dst_r, S0, 1);
            if (!last && sz == 2)
                ubfx(0, dst_r, dst_r, 0, 16);
            if (last) {
                ldst(0, sz, S2, a);
                if (pending_set)
                    gpr_write(pending_set->rm, 1, pending_set->high_rm, S4);
                int live = live_after[op_end[j] - 1];
                if (live) {
                    if (live & F_C)
                        cset(S4, 2);
                    if (live & F_A)
                        mov_reg(1, R_AF, S0);
                    if (sz == 2) {
                        lsl_imm(0, S3, S0, 16);
                        movimm(S1, 1u << 16);
                        add_reg(0, n->sub, 1, XZR, S3, S1, 0);
                    } else {
                        add_imm(sf, n->sub, 1, XZR, S0, 1);
                    }
                    if (live & (F_P | F_A))
                        mov_reg(0, R_PF, S2);
                    if (live & F_C)
                        rmif(S4, 63, 2);
                }
            }
            continue;
        }
        if (n->op == OP_SHIFT) {
            int kind = n->sub;
            int cnt = (int)(n->imm & 31);
            if (set_after[j]) {
                int bit = (kind == SH_SHL || kind == SH_SAL) ? (16 - cnt) : (cnt - 1);
                ubfx(0, S4, S0, bit, 1);
                if (set_after[j]->cc == 3) {
                    movimm(S1, 1);
                    logic_reg(0, 2, 0, S4, S4, S1);
                }
                pending_set = set_after[j];
            }
            if (kind == SH_SHL || kind == SH_SAL) {
                lsl_imm(0, dst_r, S0, cnt);
                ubfx(0, dst_r, dst_r, 0, 16);
            } else if (kind == SH_SHR) {
                lsr_imm(0, dst_r, S0, cnt);
            } else {
                sbfx(0, dst_r, S0, 0, 16);
                E(0x13007C00u | (u32)cnt << 16 | (u32)dst_r << 5 | (u32)dst_r);
                ubfx(0, dst_r, dst_r, 0, 16);
            }
            if (last) {
                ldst(0, sz, S2, a);
                if (pending_set)
                    gpr_write(pending_set->rm, 1, pending_set->high_rm, S4);
                int live = live_after[op_end[j] - 1];
                if (live) {
                    lsl_imm(0, S3, S2, 16);
                    logic_reg(0, 3, 0, XZR, S3, S3);
                    if (live & F_C) {
                        int bit = (kind == SH_SHL || kind == SH_SAL) ? (16 - cnt) : (cnt - 1);
                        logic_reg(1, 1, 1, S4, XZR, S0);
                        rmif(S4, (bit - 1) & 63, 2);
                    }
                    if ((live & F_V) && cnt == 1) {
                        if (kind == SH_SHL || kind == SH_SAL) {
                            lsr_imm(0, S3, S0, 15);
                            logic_sh(0, 2, 0, S3, S3, S2, 1, 15);
                            rmif(S3, 0, 1);
                        } else if (kind == SH_SHR) {
                            rmif(S0, 15, 1);
                        } else {
                            rmif(XZR, 0, 1);
                        }
                    }
                    if (live & (F_P | F_A))
                        mov_reg(0, R_PF, S2);
                    if (live & F_A)
                        mov_reg(1, R_AF, R_PF);
                }
            }
            continue;
        }
        if (n->op == OP_SHD) {
            bool right = (n->sub == 1);
            if (n->has_imm) {
                int sh = (int)(n->imm & (bits - 1));
                if (sh == 0) {
                    if (dst_r != S0)
                        mov_reg(sf, dst_r, S0);
                    if (last) {
                        ldst(0, sz, S2, a);
                        if (pending_set)
                            gpr_write(pending_set->rm, 1, pending_set->high_rm, S4);
                    }
                    continue;
                }
                if (right)
                    extr(sf, dst_r, n->reg, S0, sh);
                else
                    extr(sf, dst_r, S0, n->reg, bits - sh);
                if (last) {
                    ldst(0, sz, S2, a);
                    if (pending_set)
                        gpr_write(pending_set->rm, 1, pending_set->high_rm, S4);
                    int live = live_after[op_end[j] - 1];
                    if (live) {
                        int bit = right ? sh - 1 : bits - sh;
                        if (!(live & (F_N | F_Z | F_V))) {
                            if (live & F_C) {
                                if (bit == 0) {
                                    add_reg_sh(sf, 1, 1, XZR, XZR, S0, 0, bits - 1);
                                } else {
                                    ubfx(sf, S3, S0, bit, 1);
                                    add_reg(0, 1, 1, XZR, XZR, S3, 0);
                                }
                            }
                            if (live & (F_P | F_A))
                                mov_reg(0, R_PF, S2);
                            if (live & F_A)
                                mov_reg(1, R_AF, R_PF);
                        } else {
                            logic_reg(sf, 3, 0, XZR, S2, S2);
                            if (live & F_C) {
                                logic_reg(1, 1, 1, S3, XZR, S0);
                                rmif(S3, (bit - 1) & 63, 2);
                            }
                            if ((live & F_V) && sh == 1) {
                                logic_reg(1, 2, 0, S3, S0, S2);
                                rmif(S3, bits - 1, 1);
                            }
                            if (live & F_P)
                                mov_reg(0, R_PF, S2);
                        }
                    }
                }
                continue;
            }
            and_imm_w(S5, 1, bits - 1);
            if (sz == 4) {
                if (right) {
                    lsl_imm(1, S3, n->reg, 32);
                    var_shift(1, 1, S3, S3, S5);
                    var_shift(0, 1, S2, S0, S5);
                    logic_reg(0, 1, 0, S2, S2, S3);
                } else {
                    mov_reg(0, S3, n->reg);
                    var_shift(1, 0, S3, S3, S5);
                    lsr_imm(1, S3, S3, 32);
                    var_shift(0, 0, S2, S0, S5);
                    logic_reg(0, 1, 0, S2, S2, S3);
                }
                if (dst_r != S2)
                    mov_reg(0, dst_r, S2);
            } else {
                if (dst_r != S0)
                    mov_reg(1, dst_r, S0);
                u32 *zero = tr_cc;
                cbz(0, 0, S5, 0);
                if (right) {
                    var_shift(1, 1, S2, S0, S5);
                    add_reg(0, 1, 0, S3, XZR, S5, 0);
                    var_shift(1, 0, S3, n->reg, S3);
                } else {
                    var_shift(1, 0, S2, S0, S5);
                    add_reg(0, 1, 0, S3, XZR, S5, 0);
                    var_shift(1, 1, S3, n->reg, S3);
                }
                logic_reg(1, 1, 0, dst_r, S2, S3);
                *zero |= ((u32)(tr_cc - zero) & 0x7ffffu) << 5;
            }
            if (last) {
                ldst(0, sz, S2, a);
                if (pending_set)
                    gpr_write(pending_set->rm, 1, pending_set->high_rm, S4);
                int live = live_after[op_end[j] - 1];
                if (live) {
                    u32 *skip_f = tr_cc;
                    cbz(0, 0, S5, 0);
                    if (live & F_C) {
                        if (right) {
                            add_imm(0, 1, 0, S3, S5, 1);
                            var_shift(sf, 1, S3, S0, S3);
                        } else {
                            add_reg(0, 1, 0, S3, XZR, S5, 0);
                            var_shift(sf, 1, S3, S0, S3);
                        }
                    }
                    if (!(live & (F_N | F_Z | F_V))) {
                        if (live & F_C)
                            add_reg_sh(0, 1, 1, XZR, XZR, S3, 0, 31);
                        if (live & (F_P | F_A))
                            mov_reg(0, R_PF, S2);
                        if (live & F_A)
                            mov_reg(1, R_AF, R_PF);
                    } else {
                        logic_reg(sf, 3, 0, XZR, S2, S2);
                        if (live & F_C) {
                            logic_reg(1, 1, 1, S3, XZR, S3);
                            rmif(S3, 63, 2);
                        }
                        if (live & F_V) {
                            logic_reg(1, 2, 0, S3, S0, S2);
                            rmif(S3, bits - 1, 1);
                        }
                        if (live & (F_P | F_A))
                            mov_reg(0, R_PF, S2);
                        if (live & F_A)
                            mov_reg(1, R_AF, R_PF);
                    }
                    *skip_f |= ((u32)(tr_cc - skip_f) & 0x7ffffu) << 5;
                }
            }
            continue;
        }
        int alu = n->sub;
        bool done_alu = false;
        if (n->has_imm) {
            if (alu == ALU_ADD || alu == ALU_SUB) {
                bool sub = alu == ALU_SUB;
                i64 simm = sf ? (i64)n->imm : (i64)(i32)n->imm;
                if (sz == 2)
                    simm = (i64)(int16_t)simm;
                bool neg = simm < 0;
                u64 mag = neg ? (0ULL - (u64)simm) : (u64)simm;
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
                    add_imm_sh(sf, neg ? !sub : sub, 0, dst_r, S0, imm12, sh12);
                    done_alu = true;
                }
            } else {
                u64 uimm = sf ? (u64)n->imm : (sz == 2 ? (u16)n->imm : (u32)n->imm);
                u32 enc;
                if (logimm(uimm, sf, &enc)) {
                    u32 opc = alu == ALU_OR ? 1 : alu == ALU_XOR ? 2 : 0;
                    E((u32)sf << 31 | opc << 29 | 0x12000000u | enc | S0 << 5 | (u32)dst_r);
                    done_alu = true;
                }
            }
        }
        int src = n->has_imm ? (done_alu ? XZR : imm_to(n, S1)) : n->reg;
        if (!done_alu)
            alu_value(alu, sz, dst_r, S0, src);
        if (!last && sz == 2)
            ubfx(0, dst_r, dst_r, 0, 16);
        if (last) {
            ldst(0, sz, S2, a);
            if (pending_set)
                gpr_write(pending_set->rm, 1, pending_set->high_rm, S4);
            int live = live_after[op_end[j] - 1];
            if (live) {
                if (n->has_imm)
                    src = imm_to(n, S1);
                alu_flags(alu, sz, live, S0, src, S2);
            }
        }
    }
    return cur_end - idx;
}

void tr_emit_cmp_test_low8(const Insn *in, int rd) {
    int sz = in->sz, sf = sz == 8;
    bool is_cmp = in->sub == ALU_CMP;
    int src_r = S1, dst_r = S2;
    if (in->has_imm) {
        if (in->rm_reg)
            dst_r = gpr_read(in->rm, sz, in->high_rm, S2);
        else
            ldst(1, sz, dst_r, addr_prepare(in, sz));
        if (is_cmp) {
            i64 simm = sf ? (i64)in->imm : (sz == 1 ? (i64)(int8_t)in->imm : sz == 2 ? (i64)(int16_t)in->imm : (i64)(i32)in->imm);
            u64 mag = simm < 0 ? 0ULL - (u64)simm : (u64)simm;
            if (mag < 4096) {
                add_imm_sh(sf, simm >= 0, 0, rd, dst_r, (u32)mag, 0);
                return;
            }
            if ((mag & 0xfffULL) == 0 && (mag >> 12) < 4096) {
                add_imm_sh(sf, simm >= 0, 0, rd, dst_r, (u32)(mag >> 12), 1);
                return;
            }
        } else {
            u64 uimm = sf ? (u64)in->imm : sz == 4 ? (u32)in->imm : sz == 2 ? (u16)in->imm : (u8)in->imm;
            u32 enc;
            if (logimm(uimm, sf, &enc)) {
                E((u32)sf << 31 | 0u << 29 | 0x12000000u | enc | (u32)dst_r << 5 | (u32)rd);
                return;
            }
        }
        src_r = imm_to(in, S1);
    } else if (in->to_reg) {
        dst_r = gpr_read(in->reg, sz, in->high_reg, S2);
        if (in->rm_reg)
            src_r = gpr_read(in->rm, sz, in->high_rm, S1);
        else
            ldst(1, sz, src_r, addr_prepare(in, sz));
    } else {
        src_r = gpr_read(in->reg, sz, in->high_reg, S1);
        if (in->rm_reg)
            dst_r = gpr_read(in->rm, sz, in->high_rm, S2);
        else
            ldst(1, sz, dst_r, addr_prepare(in, sz));
    }
    if (is_cmp)
        add_reg(sf, 1, 0, rd, dst_r, src_r, 0);
    else
        logic_reg(sf, 0, 0, rd, dst_r, src_r);
}

static void emit_incdec(const Insn *in, int live) {
    int sz = in->sz, sf = sz == 8;
    bool dec = in->sub, mem = !in->rm_reg;
    if (!(live & ~F_C))
        live = 0; // INC/DEC never modifies CF; non-flag-setting add/sub preserves CF natively.
    if (in->lock && mem) {
        movimm(S1, dec ? ~0ULL : 1);
        int addr = addr_reg(in);
        lse(0, sz, S1, S0, addr);
        if (live & F_C)
            cset(S2, 2);
        if (live) {
            if (sz >= 4) {
                if (live & F_A)
                    mov_reg(1, R_AF, S0);
                add_imm(sf, dec, 1, (live & (F_P | F_A)) ? S3 : XZR, S0, 1);
                if (live & (F_P | F_A))
                    mov_reg(0, R_PF, S3);
                if (live & F_C)
                    rmif(S2, 63, 2);
            } else {
                movimm(S1, 1);
                alu_value(dec ? ALU_SUB : ALU_ADD, sz, S3, S0, S1);
                tr_ad_cache_forget();
                mov_reg(1, AD, S2);
                alu_flags(dec ? ALU_SUB : ALU_ADD, sz, live & ~F_C, S0, S1, S3);
                if (live & F_C)
                    rmif(AD, 63, 2);
            }
        }
        return;
    }
    Addr a = {0};
    if (mem) {
        a = addr_prepare(in, sz);
        ldst(1, sz, S0, a);
    }
    int d = mem ? S0 : gpr_read(in->rm, sz, in->high_rm, S3);
    if (sz >= 4 && !mem) {
        if (live & F_C)
            cset(S2, 2);
        if (live & F_A)
            mov_reg(1, R_AF, d);
        add_imm(sf, dec, live != 0, in->rm, d, 1);
        if (live & (F_P | F_A))
            mov_reg(0, R_PF, in->rm);
        if (live & F_C)
            rmif(S2, 63, 2);
        return;
    }
    if (sz >= 4 && mem) {
        add_imm(sf, dec, 0, S2, d, 1);
        // Store before updating flags so a write #PF leaves NZCV/AF/PF intact.
        ldst(0, sz, S2, a);
        if (live) {
            if (live & F_C)
                cset(S4, 2);
            if (live & F_A)
                mov_reg(1, R_AF, d);
            add_imm(sf, dec, 1, XZR, d, 1);
            if (live & (F_P | F_A))
                mov_reg(0, R_PF, S2);
            if (live & F_C)
                rmif(S4, 63, 2);
        }
        return;
    }
    if (!live) {
        add_imm(0, dec, 0, S2, d, 1);
        if (mem)
            ldst(0, sz, S2, a);
        else
            gpr_write(in->rm, sz, in->high_rm, S2);
        return;
    }
    movimm(S1, 1);
    alu_value(dec ? ALU_SUB : ALU_ADD, sz, S2, d, S1);
    if (mem)
        ldst(0, sz, S2, a);
    if (live) {
        if (live & F_C)
            cset(S0 == d ? S4 : S0, 2);
        int saved = S0 == d ? S4 : S0;
        if (saved == S4) {
            // alu_flags clobbers S4 only for adc/sbb, which is not this path.
        }
        alu_flags(dec ? ALU_SUB : ALU_ADD, sz, live & ~F_C, d, S1, S2);
        if (live & F_C)
            rmif(saved, 63, 2);
    }
    if (!mem)
        gpr_write(in->rm, sz, in->high_rm, S2);
}

static void emit_neg_not(const Insn *in, int live) {
    int sz = in->sz, sf = sz == 8;
    bool mem = !in->rm_reg, neg = in->op == OP_NEG;
    if (in->lock && !mem) {
        emit_ud();
        return;
    }
    if (in->lock) {
        int addr = addr_reg(in);
        Addr a0 = {.base = addr};
        u32 *head = tr_cc;
        ldst(1, sz, S0, a0);
        if (neg)
            add_reg(1, 1, 0, S2, XZR, S0, 0);
        else
            logic_reg(1, 1, 1, S2, XZR, S0);
        mov_reg(1, S3, S0);
        casal(sz, S3, S2, addr);
        logic_reg(1, 2, 0, S3, S3, S0);
        cbz(1, 1, S3, (int)(head - tr_cc));
        if (neg)
            alu_flags(ALU_SUB, sz, live, XZR, S0, S2);
        return;
    }
    Addr a = {0};
    if (mem) {
        a = addr_prepare(in, sz);
        ldst(1, sz, S0, a);
    }
    int d = mem ? S0 : gpr_read(in->rm, sz, in->high_rm, S3);
    if (!mem && sz >= 4) {
        if (!neg) {
            logic_reg(sf, 1, 1, in->rm, XZR, d);
            return;
        }
        if (live & F_A)
            mov_reg(1, R_AF, d);
        add_reg(sf, 1, live != 0, in->rm, XZR, d, 0);
        if (live & F_P)
            mov_reg(0, R_PF, in->rm);
        return;
    }
    if (neg)
        add_reg(1, 1, 0, S2, XZR, d, 0);
    else
        logic_reg(1, 1, 1, S2, XZR, d);
    if (mem)
        ldst(0, sz, S2, a);
    if (neg)
        alu_flags(ALU_SUB, sz, live, XZR, d, S2);
    if (!mem)
        gpr_write(in->rm, sz, in->high_rm, S2);
}

// ---- shifts ----
static void apply_helper_flags(void) {
    msr_nzcv(S2);
    mov_reg(1, R_PF, S3);
    mov_reg(1, R_AF, S4);
}

static u64 shift_helper_descriptor(const Insn *in, int kind) {
    u64 descriptor = (u64)kind | (u64)in->sz << 8;
    if (tr_profile_shift_helpers) {
        descriptor |= SHIFT_HELPER_PROFILE_MARK;
        if (!in->rm_reg)
            descriptor |= SHIFT_HELPER_PROFILE_MEM;
        if (in->by_cl)
            descriptor |= SHIFT_HELPER_PROFILE_CL;
    }
    return descriptor;
}

static void emit_shift(const Insn *in, int live) {
    int sz = in->sz, sf = sz == 8, bits = sz * 8, kind = in->sub == SH_SAL ? SH_SHL : in->sub;
    bool mem = !in->rm_reg, rot = kind < SH_SHL, thru = kind == SH_RCL || kind == SH_RCR;
    Addr a = {0};
    if (in->has_imm && !in->imm && !(thru && false)) {
        // Masked count of zero: nothing happens except the implicit zero-extension of a 32-bit register.
        if (!mem && sz == 4)
            mov_reg(0, in->rm, in->rm);
        return;
    }
    if (mem) {
        a = addr_prepare(in, sz);
        ldst(1, sz, S0, a);
    }
    int d = mem ? S0 : gpr_read(in->rm, sz, in->high_rm, S3);
    if (sz < 4 && !thru && !live && !(in->by_cl && rot)) {
        // Narrow with no flags wanted: the value extended to 32 bits, a 32-bit shift, whose count is masked to 5 bits as x86's is, then the low part.
        if (kind == SH_SAR)
            sbfx(0, S0, d, 0, bits);
        else
            ubfx(0, S0, d, 0, bits);
        if (in->by_cl) {
            var_shift(0, kind == SH_SHL ? 0 : kind == SH_SHR ? 1 : 2, S0, S0, 1);
        } else {
            int count = (int)in->imm & 31;
            if (rot) {
                int k = count % bits;
                k = kind == SH_ROL ? k : (bits - k) % bits;
                if (k) { // as a left rotate
                    lsl_imm(0, S1, S0, k);
                    logic_sh(0, 1, 0, S0, S1, S0, 1, bits - k);
                }
            } else if (count) {
                if (kind == SH_SHL)
                    lsl_imm(0, S0, S0, count);
                else if (kind == SH_SHR)
                    lsr_imm(0, S0, S0, count);
                else
                    asr_imm(0, S0, S0, count);
            }
        }
        if (mem)
            ldst(0, sz, S0, a);
        else
            gpr_write(in->rm, sz, in->high_rm, S0);
        return;
    }
    if (!mem && sz == 2 && kind == SH_SAR && in->has_imm) {
        // Keep the narrow helper's complete flag model live without an SVC. The signed 32-bit result has
        // the same N/Z as its low word; BFI below preserves the destination's other 48 bits.
        int n = (int)in->imm & 31; // zero was handled above; SAR saturates at the operand's sign bit
        sbfx(0, S0, d, 0, 16);
        asr_imm(0, S0, S0, n);
        logic_reg(0, 3, 0, XZR, S0, S0); // N/Z, V=0 for every nonzero count, as h_shift
        if (live & F_C) {
            int bit = n < 16 ? n - 1 : 15;
            logic_reg(1, 1, 1, S4, XZR, d);
            rmif(S4, (bit - 1) & 63, 2);
        }
        if (live & F_P)
            mov_reg(0, R_PF, S0);
        if (live & F_A)
            mov_reg(0, R_AF, S0); // h_shift reports undefined AF as zero: AF = R_AF ^ R_PF
        gpr_write(in->rm, sz, in->high_rm, S0);
        return;
    }
    if (!mem && sz == 2 && kind == SH_SAR && in->by_cl) {
        and_imm_w(S1, 1, 31);
        u32 *zero = tr_cc;
        cbz(0, 0, S1, 0);
        sbfx(0, S0, d, 0, 16);
        add_imm(0, 1, 0, S2, S1, 1); // cnt - 1 (0..30); bit 0 after asrv is exact x86 CF
        var_shift(0, 2, S2, S0, S2);
        asr_imm(0, S0, S2, 1);
        logic_reg(0, 3, 0, XZR, S0, S0); // N=SF, Z=ZF, C=0, V=0
        if (live & F_C) {
            logic_reg(1, 1, 1, S4, XZR, S2);
            rmif(S4, 63, 2);
        }
        if (live & (F_P | F_A))
            mov_reg(0, R_PF, S0);
        if (live & F_A)
            mov_reg(1, R_AF, R_PF);
        gpr_write(in->rm, 2, false, S0);
        *zero |= (u32)(tr_cc - zero) << 5;
        return;
    }
    if (!mem && sz == 2 && kind == SH_SHR && in->has_imm) {
        // Common in period 32-bit graphics libraries. Preserve the helper's
        // complete flag model, including deterministic undefined OF/AF,
        // without an EL0->monitor service for an ordinary register shift.
        // Masked-zero counts returned above; no guest memory can fault here.
        int n = (int)in->imm & 31;
        ubfx(0, S1, d, 0, 16);
        if (n < 16)
            lsr_imm(0, S0, S1, n);
        else
            movimm(S0, 0);
        logic_reg(0, 3, 0, XZR, S0, S0);
        if (live & F_C) {
            if (n <= 16)
                rmif(S1, (n - 2) & 63, 2);
            cfinv();
        }
        if (live & F_V)
            rmif(S1, 15, 1);
        if (live & (F_P | F_A))
            mov_reg(0, R_PF, S0);
        if (live & F_A)
            mov_reg(1, R_AF, R_PF);
        gpr_write(in->rm, sz, in->high_rm, S0);
        return;
    }
    if (tr_inline_shr8 && !mem && sz == 1 && kind == SH_SHR && in->has_imm) {
        // Match h_shift, including its deterministic undefined OF/AF model.
        // Keep the original byte for CF/OF; high-byte aliases were extracted above.
        int n = (int)in->imm & 31; // the masked-zero path returned before any write
        ubfx(0, S1, d, 0, 8);
        if (n < 8)
            lsr_imm(0, S0, S1, n);
        else
            movimm(S0, 0);
        logic_reg(0, 3, 0, XZR, S0, S0); // N/Z, C=0, V=0
        if (live & F_C) {
            if (n <= 8)
                rmif(S1, (n - 2) & 63, 2);
            cfinv(); // CF is zero for counts above 8; canonical C is inverted
        }
        if (live & F_V)
            rmif(S1, 7, 1); // h_shift keeps the original bit 7 for every nonzero count
        if (live & (F_P | F_A))
            mov_reg(0, R_PF, S0);
        if (live & F_A)
            mov_reg(1, R_AF, R_PF); // AF = bit4(R_AF ^ R_PF) = 0, even for AF-only liveness
        gpr_write(in->rm, sz, in->high_rm, S0);
        return;
    }
    if (!tr_profile_shift_helpers && sz < 4 && !thru) {
        if (in->has_imm) {
            int n = (int)in->imm & 31; // masked-zero returned above
            if (!rot && !mem && !in->high_rm && n < bits && (kind == SH_SHL || kind == SH_SHR) &&
                !(live & (F_N | F_Z | F_V))) {
                if (live & F_C) {
                    int bit = (kind == SH_SHL) ? (bits - n) : (n - 1);
                    if (bit == 0) {
                        add_reg_sh(0, 1, 1, XZR, XZR, d, 0, 31);
                    } else {
                        ubfx(0, S4, d, bit, 1);
                        add_reg(0, 1, 1, XZR, XZR, S4, 0);
                    }
                }
                if (kind == SH_SHL)
                    lsl_imm(0, S2, d, n);
                else
                    ubfx(0, S2, d, n, bits - n);
                if (live & (F_P | F_A))
                    mov_reg(0, R_PF, S2);
                if (live & F_A)
                    mov_reg(1, R_AF, R_PF);
                bfi(1, in->rm, S2, 0, bits);
                return;
            }
            if (kind == SH_SAR)
                sbfx(0, S1, d, 0, bits);
            else
                ubfx(0, S1, d, 0, bits);
            if (rot) {
                int k = n % bits;
                int lk = kind == SH_ROL ? k : (bits - k) % bits;
                if (lk) {
                    lsl_imm(0, S2, S1, lk);
                    logic_sh(0, 1, 0, S2, S2, S1, 1, bits - lk);
                } else {
                    mov_reg(0, S2, S1);
                }
                if (mem)
                    ldst(0, sz, S2, a);
                else
                    gpr_write(in->rm, sz, in->high_rm, S2);
                if (live & F_C) {
                    if (!(live & (F_N | F_Z | F_V))) {
                        if (kind == SH_ROL) {
                            add_reg_sh(0, 1, 1, XZR, XZR, S2, 0, 31);
                        } else {
                            ubfx(0, S4, S2, bits - 1, 1);
                            add_reg(0, 1, 1, XZR, XZR, S4, 0);
                        }
                    } else {
                        logic_reg(1, 1, 1, S4, XZR, S2);
                        rmif(S4, kind == SH_ROL ? 63 : (bits - 2) & 63, 2);
                    }
                }
                if (live & F_V) {
                    if (kind == SH_ROL) {
                        logic_sh(0, 2, 0, S3, S2, S2, 1, bits - 1);
                        rmif(S3, 0, 1);
                    } else {
                        logic_sh(0, 2, 0, S3, S2, S2, 1, 1);
                        rmif(S3, bits - 2, 1);
                    }
                }
                return;
            }
            if (kind == SH_SHL) {
                if (n == 1 && live && (live & (F_N | F_Z | F_V))) {
                    lsl_imm(0, S3, S1, 32 - bits);
                    lsl_imm(0, S2, S1, 1);
                    if (mem)
                        ldst(0, sz, S2, a);
                    else
                        gpr_write(in->rm, sz, in->high_rm, S2);
                    add_reg(0, 0, 1, XZR, S3, S3, 0); // sets exact N, Z, ~CF, V
                    if (live & F_C)
                        cfinv();
                    if (live & (F_P | F_A))
                        mov_reg(0, R_PF, S2);
                    if (live & F_A)
                        mov_reg(1, R_AF, R_PF);
                    return;
                }
                if (n < bits) {
                    lsl_imm(0, S2, S1, n);
                } else {
                    movimm(S2, 0);
                }
            } else if (kind == SH_SHR) {
                if (n < bits)
                    lsr_imm(0, S2, S1, n);
                else
                    movimm(S2, 0);
            } else {
                asr_imm(0, S2, S1, n);
            }
            if (mem)
                ldst(0, sz, S2, a);
            else
                gpr_write(in->rm, sz, in->high_rm, S2);
            if (!live)
                return;
            if (!(live & (F_N | F_Z | F_V))) {
                if (live & F_C) {
                    if (kind == SH_SHL || kind == SH_SHR) {
                        if (n > bits) {
                            add_reg(0, 1, 1, XZR, XZR, XZR, 0);
                        } else {
                            int bit = (kind == SH_SHL) ? (bits - n) : (n - 1);
                            if (bit == 0) {
                                add_reg_sh(0, 1, 1, XZR, XZR, S1, 0, 31);
                            } else {
                                ubfx(0, S4, S1, bit, 1);
                                add_reg(0, 1, 1, XZR, XZR, S4, 0);
                            }
                        }
                    } else {
                        int bit = n < bits ? n - 1 : bits - 1;
                        if (bit == 0) {
                            add_reg_sh(0, 1, 1, XZR, XZR, S1, 0, 31);
                        } else {
                            ubfx(0, S4, S1, bit, 1);
                            add_reg(0, 1, 1, XZR, XZR, S4, 0);
                        }
                    }
                }
                if (live & (F_P | F_A))
                    mov_reg(0, R_PF, S2);
                if (live & F_A)
                    mov_reg(1, R_AF, R_PF);
                return;
            }
            if (kind == SH_SAR) {
                logic_reg(0, 3, 0, XZR, S2, S2); // S2 is already sign-extended to 32 bits
            } else {
                lsl_imm(0, S3, S2, 32 - bits);
                logic_reg(0, 3, 0, XZR, S3, S3);
            }
            if (live & F_C) {
                if (kind == SH_SHL) {
                    if (n <= bits) {
                        logic_reg(1, 1, 1, S4, XZR, S1);
                        rmif(S4, (bits - n - 1) & 63, 2);
                    } else {
                        logic_reg(1, 1, 1, S4, XZR, XZR);
                        rmif(S4, 0, 2);
                    }
                } else if (kind == SH_SHR) {
                    if (n <= bits) {
                        logic_reg(1, 1, 1, S4, XZR, S1);
                        rmif(S4, (n - 2) & 63, 2);
                    } else {
                        logic_reg(1, 1, 1, S4, XZR, XZR);
                        rmif(S4, 0, 2);
                    }
                } else {
                    int bit = n < bits ? n - 1 : bits - 1;
                    logic_reg(1, 1, 1, S4, XZR, S1);
                    rmif(S4, (bit - 1) & 63, 2);
                }
            }
            if (live & F_V) {
                if (kind == SH_SHL && n <= bits) {
                    lsr_imm(0, S3, S1, bits - n);
                    logic_sh(0, 2, 0, S3, S3, S2, 1, bits - 1);
                    rmif(S3, 0, 1);
                } else if (kind == SH_SHR) {
                    rmif(S1, bits - 1, 1);
                }
            }
            if (live & (F_P | F_A))
                mov_reg(0, R_PF, S2);
            if (live & F_A)
                mov_reg(1, R_AF, R_PF);
            return;
        }
        if (in->by_cl && !rot) {
            and_imm_w(S5, 1, 31);
            if (kind == SH_SAR)
                sbfx(1, S1, d, 0, bits);
            else
                ubfx(1, S1, d, 0, bits);
            if (kind == SH_SHL) {
                var_shift(1, 0, S2, S1, S5);
            } else if (kind == SH_SHR) {
                var_shift(1, 1, S2, S1, S5);
            } else {
                var_shift(1, 2, S2, S1, S5);
            }
            if (mem)
                ldst(0, sz, S2, a);
            else
                gpr_write(in->rm, sz, in->high_rm, S2);
            if (live) {
                u32 *skip = tr_cc;
                cbz(0, 0, S5, 0);
                if (!(live & (F_N | F_Z | F_V))) {
                    if (live & F_C) {
                        if (kind == SH_SHL) {
                            ubfx(0, S4, S2, bits, 1);
                            add_reg(0, 1, 1, XZR, XZR, S4, 0);
                        } else {
                            add_imm(0, 1, 0, S3, S5, 1);
                            var_shift(1, 1, S3, S1, S3);
                            add_reg_sh(0, 1, 1, XZR, XZR, S3, 0, 31);
                        }
                    }
                    if (live & (F_P | F_A))
                        mov_reg(0, R_PF, S2);
                    if (live & F_A)
                        mov_reg(1, R_AF, R_PF);
                    *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
                    return;
                }
                lsl_imm(0, S3, S2, 32 - bits);
                logic_reg(0, 3, 0, XZR, S3, S3);
                if (kind == SH_SHL) {
                    if (live & F_C) {
                        logic_reg(1, 1, 1, S4, XZR, S2);
                        rmif(S4, bits - 1, 2);
                    }
                    if (live & F_V) {
                        logic_sh(1, 2, 0, S3, S2, S2, 1, 1);
                        rmif(S3, bits - 1, 1);
                    }
                } else {
                    if (live & F_C) {
                        add_imm(0, 1, 0, S3, S5, 1);
                        var_shift(1, 1, S3, S1, S3);
                        logic_reg(1, 1, 1, S3, XZR, S3);
                        rmif(S3, 63, 2);
                    }
                    if ((live & F_V) && kind == SH_SHR)
                        rmif(S1, bits - 1, 1);
                }
                if (live & (F_P | F_A))
                    mov_reg(0, R_PF, S2);
                if (live & F_A)
                    mov_reg(1, R_AF, R_PF);
                *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
            }
            return;
        }
        if (in->by_cl && rot) {
            and_imm_w(S5, 1, 31);
            if (bits == 16) {
                mov_reg(0, S1, d);
                bfi(0, S1, d, 16, 16);
            } else {
                ubfx(0, S1, d, 0, 8);
                logic_sh(0, 1, 0, S1, S1, S1, 0, 8);
                logic_sh(0, 1, 0, S1, S1, S1, 0, 16);
            }
            if (kind == SH_ROL) {
                add_reg(0, 1, 0, S3, XZR, S5, 0);
                var_shift(0, 3, S2, S1, S3);
            } else {
                var_shift(0, 3, S2, S1, S5);
            }
            if (mem)
                ldst(0, sz, S2, a);
            else
                gpr_write(in->rm, sz, in->high_rm, S2);
            if (live & (F_C | F_V)) {
                u32 *skip = tr_cc;
                cbz(0, 0, S5, 0);
                if (live & F_C) {
                    if (!(live & (F_N | F_Z | F_V))) {
                        if (kind == SH_ROL) {
                            add_reg_sh(0, 1, 1, XZR, XZR, S2, 0, 31);
                        } else {
                            ubfx(0, S3, S2, bits - 1, 1);
                            add_reg(0, 1, 1, XZR, XZR, S3, 0);
                        }
                    } else {
                        logic_reg(1, 1, 1, S3, XZR, S2);
                        rmif(S3, kind == SH_ROL ? 63 : (bits - 2) & 63, 2);
                    }
                }
                if (live & F_V) {
                    if (kind == SH_ROL) {
                        logic_sh(0, 2, 0, S3, S2, S2, 1, bits - 1);
                        rmif(S3, 0, 1);
                    } else {
                        logic_sh(0, 2, 0, S3, S2, S2, 1, 1);
                        rmif(S3, bits - 2, 1);
                    }
                }
                *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
            }
            return;
        }
    }
    if (thru && sz >= 4 && !tr_profile_shift_helpers) {
        // rcl and rcr rotate the operand and CF as one value of bits + 1. Only CF and OF change, as h_shift has them: CF the last bit out, OF from
        // the result at every count. A count below the width is never 0 modulo bits + 1, so no round trips. S4 is free only until the store.
        bool left = kind == SH_RCL;
        int r = S2;
        if (in->by_cl && !left) {
            and_imm_w(S5, 1, bits - 1);
            if (!mem && !sf && !tr_compat && !((tr_zext32_cur >> in->rm) & 1u))
                mov_reg(0, in->rm, in->rm);
            u32 *skip = tr_cc;
            cbz(0, 0, S5, 0);
            add_reg(0, 1, 0, S3, XZR, S5, 0);
            var_shift(sf, 1, S2, d, S5);
            lsl_imm(sf, S4, d, 1);
            movimm(S1, 1);
            var_shift(sf, 0, S4, S4, S3);
            var_shift(sf, 0, S1, S1, S3);
            if (live & F_C) {
                add_imm(0, 1, 0, S3, S5, 1);
                var_shift(sf, 1, S3, d, S3);
            }
            csel(sf, S1, XZR, S1, 2);
            logic_reg(sf, 1, 0, S2, S2, S1);
            int rd_dst = mem ? S2 : in->rm;
            logic_reg(sf, 1, 0, rd_dst, S2, S4);
            if (mem) {
                ldst(0, sz, rd_dst, a);
                if (live & F_C) {
                    if (!(live & (F_N | F_Z | F_V))) {
                        add_reg_sh(0, 1, 1, XZR, XZR, S3, 0, 31);
                    } else {
                        logic_reg(1, 1, 1, S4, XZR, S3);
                        rmif(S4, 63, 2);
                    }
                }
                if (live & F_V) {
                    logic_sh(sf, 2, 0, S3, rd_dst, rd_dst, 1, 1);
                    rmif(S3, bits - 2, 1);
                }
                u32 *done = tr_cc;
                b_rel(0);
                *skip |= ((u32)(tr_cc - skip) & 0x7ffffu) << 5;
                ldst(0, sz, S0, a);
                *done |= (u32)(tr_cc - done) & 0x3ffffffu;
                return;
            }
            if (live & F_C) {
                if (!(live & (F_N | F_Z | F_V))) {
                    add_reg_sh(0, 1, 1, XZR, XZR, S3, 0, 31);
                } else {
                    logic_reg(1, 1, 1, S4, XZR, S3);
                    rmif(S4, 63, 2);
                }
            }
            if (live & F_V) {
                logic_sh(sf, 2, 0, S3, rd_dst, rd_dst, 1, 1);
                rmif(S3, bits - 2, 1);
            }
            *skip |= ((u32)(tr_cc - skip) & 0x7ffffu) << 5;
            return;
        }
        if (in->by_cl) {
            and_imm_w(S5, 1, bits - 1);
            if (!mem && !sf && !tr_compat && !((tr_zext32_cur >> in->rm) & 1u))
                mov_reg(0, in->rm, in->rm); // count 0 still clears upper 32 bits of 64-bit register
            u32 *zero = NULL;
            u32 *skip = NULL;
            if (mem) {
                mov_reg(sf, r, d); // a count of zero still writes back the operand as it was
                zero = tr_cc;
                cbz(0, 0, S5, 0);
            } else {
                skip = tr_cc;
                cbz(0, 0, S5, 0);
            }
            cset(S1, 3); // CF: canonical C is its inverse
            add_reg(0, 1, 0, S3, XZR, S5, 0); // -count: bits - count to a variable shift
            var_shift(sf, left ? 0 : 1, r, d, S5);
            if (left) {
                lsr_imm(sf, S4, d, 1); // the bits wrapping round skip CF's place: one position, then bits - count more
                var_shift(sf, 1, S4, S4, S3);
                logic_reg(sf, 1, 0, r, r, S4);
                add_imm(0, 1, 0, S4, S5, 1);
                var_shift(sf, 0, S4, S1, S4); // CF lands at count - 1
            } else {
                logic_sh(sf, 1, 0, S4, S1, d, 0, 1); // CF below the operand, then both up by bits - count
                var_shift(sf, 0, S4, S4, S3);
            }
            logic_reg(sf, 1, 0, r, r, S4);
            if (mem) {
                *zero |= ((u32)(tr_cc - zero) & 0x7ffff) << 5;
                ldst(0, sz, r, a);
            }
            if (live & (F_C | F_V)) {
                if (mem) {
                    skip = tr_cc;
                    cbz(0, 0, S5, 0);
                }
                if (!left)
                    add_imm(0, 1, 0, S3, S5, 1);
                var_shift(sf, 1, S3, d, S3); // bit 0: the last bit out, at bits - count going left and count - 1 going right
                if (live & F_C) {
                    if (!(live & (F_N | F_Z | F_V))) {
                        add_reg_sh(0, 1, 1, XZR, XZR, S3, 0, 31);
                    } else {
                        logic_reg(1, 1, 1, S4, XZR, S3);
                        rmif(S4, 63, 2);
                    }
                }
                if (live & F_V) {
                    if (left) {
                        logic_sh(1, 2, 0, S3, S3, r, 1, bits - 1);
                        rmif(S3, 0, 1);
                    } else {
                        logic_sh(1, 2, 0, S3, r, r, 1, 1);
                        rmif(S3, bits - 2, 1);
                    }
                }
            }
            if (!mem) {
                gpr_write(in->rm, sz, in->high_rm, r);
                *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
                return;
            }
            if (live & (F_C | F_V))
                *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
            return;
        } else {
            int n = (int)in->imm; // 1 to bits - 1: the decoder masked it and zero returned above
            cset(S1, 3);
            if (left) {
                lsl_imm(sf, r, d, n);
                if (n > 1)
                    logic_sh(sf, 1, 0, r, r, d, 1, bits + 1 - n);
                logic_sh(sf, 1, 0, r, r, S1, 0, n - 1);
            } else {
                lsr_imm(sf, r, d, n);
                if (n > 1)
                    logic_sh(sf, 1, 0, r, r, d, 0, bits + 1 - n);
                logic_sh(sf, 1, 0, r, r, S1, 0, bits - n);
            }
            if (mem)
                ldst(0, sz, r, a);
            if (live & F_C) {
                logic_reg(1, 1, 1, S4, XZR, d);
                rmif(S4, ((left ? bits - n : n - 1) - 1) & 63, 2);
            }
            if (live & F_V) {
                if (left) {
                    logic_sh(1, 2, 0, S3, r, d, 0, n - 1); // the result's top bit against the bit that went out
                    rmif(S3, bits - 1, 1);
                } else {
                    logic_sh(1, 2, 0, S3, r, r, 1, 1);
                    rmif(S3, bits - 2, 1);
                }
            }
        }
        if (!mem)
            gpr_write(in->rm, sz, in->high_rm, r);
        return;
    }
    if (sz < 4 || thru || (tr_profile_shift_helpers && in->by_cl && rot && live)) {
        // Helper: exact semantics for the rare forms. Flags come back as data so a store can still fault first.
        if (d != S0)
            mov_reg(1, S0, d);
        if (in->by_cl)
            mov_reg(1, S1, 1);
        else
            movimm(S1, (u64)in->imm);
        movimm(S2, shift_helper_descriptor(in, kind));
        svc(SVC_H_SHIFT);
        if (mem)
            ldst(0, sz, S0, a);
        apply_helper_flags();
        if (!mem)
            gpr_write(in->rm, sz, in->high_rm, S0);
        return;
    }
    bool cf_only_imm = !rot && !in->by_cl && live && !(live & (F_N | F_Z | F_V));
    bool need_old_d = mem || (!rot && (in->by_cl
        ? ((live & F_C) || ((live & F_V) && kind != SH_SAR))
        : (!cf_only_imm && ((live & F_C) || ((live & F_V) && (int)in->imm == 1 && kind != SH_SAR)))));
    if (need_old_d) {
        if (d != S0)
            mov_reg(1, S0, d);
        d = S0;
    }
    int rd = mem ? S2 : in->rm;
    if (in->by_cl) {
        if (rot) {
            and_imm_w(S5, 1, bits - 1);
            if (kind == SH_ROL) {
                add_reg(0, 1, 0, S3, XZR, S5, 0);
                var_shift(sf, 3, rd, d, S3);
            } else {
                var_shift(sf, 3, rd, d, S5);
            }
            if (mem)
                ldst(0, sz, rd, a);
            if (live & (F_C | F_V)) {
                u32 *skip = tr_cc;
                cbz(0, 0, S5, 0);
                if (live & F_C) {
                    if (!(live & (F_N | F_Z | F_V))) {
                        if (kind == SH_ROL) {
                            add_reg_sh(0, 1, 1, XZR, XZR, rd, 0, 31);
                        } else {
                            ubfx(sf, S3, rd, bits - 1, 1);
                            add_reg(0, 1, 1, XZR, XZR, S3, 0);
                        }
                    } else {
                        logic_reg(1, 1, 1, S4, XZR, rd);
                        rmif(S4, kind == SH_ROL ? 63 : (bits - 2) & 63, 2);
                    }
                }
                if (live & F_V) {
                    if (kind == SH_ROL) {
                        logic_sh(1, 2, 0, S3, rd, rd, 1, bits - 1);
                        rmif(S3, 0, 1);
                    } else {
                        logic_sh(1, 2, 0, S3, rd, rd, 1, 1);
                        rmif(S3, bits - 2, 1);
                    }
                }
                *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
            }
            return;
        }
        int op2 = kind == SH_SHL ? 0 : kind == SH_SHR ? 1 : 2;
        // RCX/ECX can be both the value and CL. Save the effective flag count before writing it.
        // Do not move this ahead of memory shifts: their prepared address may still occupy S1.
        bool count_in_destination = !mem && in->rm == 1 && live;
        if (count_in_destination)
            and_imm_w(S1, 1, bits - 1);
        var_shift(sf, op2, rd, d, 1);
        if (mem)
            ldst(0, sz, rd, a);
        if (live) {
            if (!count_in_destination)
                and_imm_w(S1, 1, bits - 1);
            u32 *skip = tr_cc;
            cbz(0, 0, S1, 0);
            if (kind == SH_SHL) {
                if ((live & F_C) || (live & F_V)) {
                    add_reg(0, 1, 0, S3, XZR, S1, 0); // -count, mod width: bits - count
                    var_shift(sf, 1, S3, d, S3);
                }
            } else if (live & F_C) {
                add_imm(0, 1, 0, S3, S1, 1);
                var_shift(sf, 1, S3, d, S3);
            }
            if (!(live & (F_N | F_Z | F_V))) {
                if (live & F_C)
                    add_reg_sh(0, 1, 1, XZR, XZR, S3, 0, 31);
                if (live & F_P)
                    mov_reg(0, R_PF, rd);
                if (live & F_A)
                    mov_reg(1, R_AF, R_PF);
                *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
                return;
            }
            logic_reg(sf, 3, 0, XZR, rd, rd);
            if (live & F_C) {
                logic_reg(0, 1, 1, S4, XZR, S3);
                rmif(S4, 63, 2);
            }
            if (live & F_V) { // only count 1 defines OF; the other counts may take the same value
                if (kind == SH_SHL) {
                    logic_sh(1, 2, 0, S3, S3, rd, 1, bits - 1);
                    rmif(S3, 0, 1);
                } else if (kind == SH_SHR)
                    rmif(d, bits - 1, 1);
            }
            if (live & (F_P | F_A))
                mov_reg(0, R_PF, rd);
            if (live & F_A)
                mov_reg(1, R_AF, R_PF);
            *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
        }
        return;
    }
    int n = (int)in->imm;
    if (rot) {
        int amount = kind == SH_ROL ? bits - n : n;
        extr(sf, rd, d, d, amount);
        if (mem)
            ldst(0, sz, rd, a);
        if ((live & F_C) && !(live & (F_N | F_Z | F_V))) {
            if (kind == SH_ROL)
                add_reg_sh(0, 1, 1, XZR, XZR, rd, 0, 31);
            else
                add_reg_sh(sf, 1, 1, XZR, XZR, rd, 1, bits - 1);
            return;
        }
        if (live & F_C) {
            rmif(rd, kind == SH_ROL ? 63 : (bits - 2) & 63, 2);
            cfinv();
        }
        if ((live & F_V) && n == 1) {
            if (kind == SH_ROL) {
                logic_sh(1, 2, 0, S3, rd, rd, 1, bits - 1); // r ^ (r >> msb): bit 0 is msb ^ bit 0
                rmif(S3, 0, 1);
            } else {
                logic_sh(1, 2, 0, S3, rd, rd, 1, 1);
                rmif(S3, bits - 2, 1);
            }
        }
        return;
    }
    if (cf_only_imm) {
        int bit = kind == SH_SHL ? bits - n : n - 1;
        if (!mem && (live & F_C))
            emit_bit_to_cf(sf, d, bit);
        if (kind == SH_SHL)
            lsl_imm(sf, rd, d, n);
        else
            bitfield(sf, kind == SH_SHR ? 2 : 0, rd, d, n, bits - 1);
        if (mem) {
            ldst(0, sz, rd, a);
            if (live & F_C)
                emit_bit_to_cf(sf, d, bit);
        }
        if (live & (F_P | F_A))
            mov_reg(0, R_PF, rd);
        if (live & F_A)
            mov_reg(1, R_AF, R_PF);
        return;
    }
    if (kind == SH_SHL)
        lsl_imm(sf, rd, d, n);
    else
        bitfield(sf, kind == SH_SHR ? 2 : 0, rd, d, n, bits - 1);
    if (mem)
        ldst(0, sz, rd, a);
    if (live) {
        logic_reg(sf, 3, 0, XZR, rd, rd);
        if (live & F_C) {
            int bit = kind == SH_SHL ? bits - n : n - 1;
            logic_reg(1, 1, 1, S3, XZR, d);
            rmif(S3, (bit - 1) & 63, 2);
        }
        if ((live & F_V) && n == 1) {
            if (kind == SH_SHL) {
                logic_sh(1, 2, 0, S3, d, d, 0, 1);
                rmif(S3, bits - 1, 1);
            } else if (kind == SH_SHR)
                rmif(d, bits - 1, 1);
        }
        if (live & (F_P | F_A))
            mov_reg(0, R_PF, rd);
        if (live & F_A)
            mov_reg(1, R_AF, R_PF);
    }
}

static void emit_shd(const Insn *in, int live) {
    int sz = in->sz, sf = sz == 8, bits = sz * 8;
    bool mem = !in->rm_reg, right = in->sub;
    Addr a = {0};
    if (in->has_imm && !(in->imm & (sz == 8 ? 63 : 31))) {
        if (!mem && sz == 4)
            mov_reg(0, in->rm, in->rm);
        return;
    }
    if (mem) {
        a = addr_prepare(in, sz);
        ldst(1, sz, S0, a);
    }
    int d = mem ? S0 : in->rm;
    if (sz == 2 && in->has_imm) {
        int n = (int)in->imm & 31;
        if (n <= 16) {
            ubfx(0, S0, d, 0, 16);
            ubfx(0, S1, in->reg, 0, 16);
            if (right)
                logic_sh(0, 1, 0, S2, S0, S1, 0, 16); // (src16 << 16) | d16
            else
                logic_sh(0, 1, 0, S2, S1, S0, 0, 16); // (d16 << 16) | src16
            lsr_imm(0, S2, S2, right ? n : 16 - n);
            if (mem)
                ldst(0, 2, S2, a);
            else
                bfi(1, in->rm, S2, 0, 16);
            if (live && !(live & (F_N | F_Z | F_V))) {
                if (live & F_C) {
                    int bit = right ? n - 1 : 16 - n;
                    if (bit == 0) {
                        add_reg_sh(0, 1, 1, XZR, XZR, S0, 0, 31);
                    } else {
                        ubfx(0, S3, S0, bit, 1);
                        add_reg(0, 1, 1, XZR, XZR, S3, 0);
                    }
                }
                if (live & (F_P | F_A))
                    mov_reg(0, R_PF, S2);
                if (live & F_A)
                    mov_reg(1, R_AF, R_PF);
                return;
            }
            if (live) {
                lsl_imm(0, S3, S2, 16);
                logic_reg(0, 3, 0, XZR, S3, S3);
                if (live & F_C) {
                    int bit = right ? n - 1 : 16 - n;
                    rmif(S0, (bit - 1) & 63, 2);
                    cfinv();
                }
                if ((live & F_V) && n == 1) {
                    logic_reg(0, 2, 0, S3, S0, S2);
                    rmif(S3, 15, 1);
                }
                if (live & (F_P | F_A))
                    mov_reg(0, R_PF, S2);
                if (live & F_A)
                    mov_reg(1, R_AF, R_PF);
            }
            return;
        }
    }
    if (sz >= 4 && in->has_imm) {
        int n = (int)in->imm;
        int rd = mem ? S2 : in->rm;
        if (!mem && !(live & (F_N | F_Z | F_V)) && (live & F_C)) {
            int bit = right ? n - 1 : bits - n;
            if (bit == 0) {
                add_reg_sh(sf, 1, 1, XZR, XZR, d, 0, bits - 1);
            } else {
                ubfx(sf, S3, d, bit, 1);
                add_reg(0, 1, 1, XZR, XZR, S3, 0);
            }
            if (right)
                extr(sf, rd, in->reg, d, n);
            else
                extr(sf, rd, d, in->reg, bits - n);
            if (live & (F_P | F_A))
                mov_reg(0, R_PF, rd);
            if (live & F_A)
                mov_reg(1, R_AF, R_PF);
            return;
        }
        bool save_old = ((live & F_V) && n == 1) || ((live & F_C) && mem);
        if (save_old && d != S0) {
            mov_reg(1, S0, d);
            d = S0;
        } else if (!mem && (live & F_C)) {
            logic_reg(1, 1, 1, S3, XZR, d);
        }
        if (right)
            extr(sf, rd, in->reg, d, n);
        else
            extr(sf, rd, d, in->reg, bits - n);
        if (mem)
            ldst(0, sz, rd, a);
        if (live) {
            if (!(live & (F_N | F_Z | F_V))) {
                if (live & F_C) {
                    int bit = right ? n - 1 : bits - n;
                    if (bit == 0) {
                        add_reg_sh(sf, 1, 1, XZR, XZR, d, 0, bits - 1);
                    } else {
                        ubfx(sf, S3, d, bit, 1);
                        add_reg(0, 1, 1, XZR, XZR, S3, 0);
                    }
                }
                if (live & (F_P | F_A))
                    mov_reg(0, R_PF, rd);
                if (live & F_A)
                    mov_reg(1, R_AF, R_PF);
                return;
            }
            logic_reg(sf, 3, 0, XZR, rd, rd);
            if (live & F_C) {
                int bit = right ? n - 1 : bits - n;
                if (save_old)
                    logic_reg(1, 1, 1, S3, XZR, d); // orn: invert target carry bit before rmif
                rmif(S3, (bit - 1) & 63, 2);
            }
            if ((live & F_V) && n == 1) {
                logic_reg(1, 2, 0, S3, d, rd);
                rmif(S3, bits - 1, 1);
            }
            if (live & F_P)
                mov_reg(0, R_PF, rd);
        }
        return;
    }
    if (sz >= 4 && in->by_cl) {
        and_imm_w(S5, 1, bits - 1);
        if (sz == 4) {
            if (d != S0 && live) {
                mov_reg(0, S0, d);
                d = S0;
            }
            if (right) {
                lsl_imm(1, S3, in->reg, 32);
                var_shift(1, 1, S3, S3, S5);       // low 32b = src << (32 - cnt), or 0 when cnt == 0
                var_shift(0, 1, S2, d, S5);        // d >> cnt
                logic_reg(0, 1, 0, S2, S2, S3);
            } else {
                mov_reg(0, S3, in->reg);
                var_shift(1, 0, S3, S3, S5);       // ((u64)src << cnt) >> 32, or 0 when cnt == 0
                lsr_imm(1, S3, S3, 32);
                var_shift(0, 0, S2, d, S5);        // d << cnt
                logic_reg(0, 1, 0, S2, S2, S3);
            }
            if (mem)
                ldst(0, 4, S2, a);
            else
                mov_reg(0, in->rm, S2);
        } else {
            if (d != S0) {
                mov_reg(1, S0, d);
                d = S0;
            }
            mov_reg(sf, S2, S0);
            u32 *zero = tr_cc;
            cbz(0, 0, S5, 0);
            if (right) {
                var_shift(sf, 1, S2, S0, S5);
                add_reg(0, 1, 0, S3, XZR, S5, 0);
                var_shift(sf, 0, S3, in->reg, S3);
            } else {
                var_shift(sf, 0, S2, S0, S5);
                add_reg(0, 1, 0, S3, XZR, S5, 0);
                var_shift(sf, 1, S3, in->reg, S3);
            }
            logic_reg(sf, 1, 0, S2, S2, S3);
            *zero |= ((u32)(tr_cc - zero) & 0x7ffff) << 5;
            if (mem)
                ldst(0, sz, S2, a);
            else
                mov_reg(sf, in->rm, S2);
        }
        if (live) {
            u32 *skip_f = tr_cc;
            cbz(0, 0, S5, 0);
            if (live & F_C) {
                if (right) {
                    add_imm(0, 1, 0, S3, S5, 1);
                    var_shift(sf, 1, S3, S0, S3);
                } else {
                    add_reg(0, 1, 0, S3, XZR, S5, 0);
                    var_shift(sf, 1, S3, S0, S3);
                }
            }
            if (!(live & (F_N | F_Z | F_V))) {
                if (live & F_C)
                    add_reg_sh(0, 1, 1, XZR, XZR, S3, 0, 31);
                if (live & (F_P | F_A))
                    mov_reg(0, R_PF, S2);
                if (live & F_A)
                    mov_reg(1, R_AF, R_PF);
                *skip_f |= ((u32)(tr_cc - skip_f) & 0x7ffff) << 5;
                return;
            }
            logic_reg(sf, 3, 0, XZR, S2, S2);
            if (live & F_C) {
                logic_reg(1, 1, 1, S3, XZR, S3); // orn: invert bit 0 before rmif
                rmif(S3, 63, 2);
            }
            if (live & F_V) {
                logic_reg(1, 2, 0, S3, S0, S2);
                rmif(S3, bits - 1, 1);
            }
            if (live & (F_P | F_A))
                mov_reg(0, R_PF, S2);
            if (live & F_A)
                mov_reg(1, R_AF, R_PF);
            *skip_f |= ((u32)(tr_cc - skip_f) & 0x7ffff) << 5;
        }
        return;
    }
    if (d != S0)
        mov_reg(1, S0, d);
    mov_reg(1, S1, in->reg);
    if (in->by_cl)
        mov_reg(1, S2, 1);
    else
        movimm(S2, (u64)in->imm);
    movimm(S3, (u64)sz | (u64)right << 8);
    svc(SVC_H_SHD);
    if (mem)
        ldst(0, sz, S0, a);
    apply_helper_flags();
    if (!mem)
        gpr_write(in->rm, sz, false, S0);
}

// ---- multiply and divide ----
// Flags after multiply: CF=OF=(hi != cmp). The other arithmetic flags are undefined and left.
static void mul_flags(int hi, int cmp_val, int live) {
    if (!(live & (F_C | F_V)))
        return;
    add_reg(1, 1, 1, XZR, hi, cmp_val, 0);
    cset(S4, 0);
    add_imm(1, 0, 0, S4, S4, 1);
    rmif(S4, 0, 3);
}

static void emit_mul1(const Insn *in, int live) {
    int sz = in->sz;
    bool sign = in->sub;
    if (!in->rm_reg)
        ldst(1, sz, S0, addr_prepare(in, sz));
    int s = in->rm_reg ? gpr_read(in->rm, sz, in->high_rm, S0) : S0;
    if (sz == 8) {
        if (!tr_muldiv_hi_live && !(live & (F_C | F_V))) {
            mul(1, 0, 0, s);
            return;
        }
        if (!(live & (F_C | F_V)) && s != 2) {
            if (sign)
                smulh(2, 0, s);
            else
                umulh(2, 0, s);
            mul(1, 0, 0, s);
            return;
        }
        int hi = (tr_muldiv_hi_live && s != 2) ? 2 : S2;
        int lo = (s != 0) ? 0 : S3;
        if (sign)
            smulh(hi, 0, s);
        else
            umulh(hi, 0, s);
        mul(1, lo, 0, s);
        if (sign) {
            asr_imm(1, S1, lo, 63);
            mul_flags(hi, S1, live);
        } else
            mul_flags(hi, XZR, live);
        if (lo != 0)
            mov_reg(1, 0, lo);
        if (tr_muldiv_hi_live && hi != 2)
            mov_reg(1, 2, hi);
        return;
    }
    if (!tr_muldiv_hi_live && !(live & (F_C | F_V)) && (sz == 4 || sz == 2)) {
        if (sz == 4)
            mul(0, 0, 0, s);
        else {
            mul(0, S2, 0, s);
            bfi(1, 0, S2, 0, 16);
        }
        return;
    }
    if (sign) {
        sext64(S1, 0, sz);
        sext64(S3, s, sz);
    } else {
        uext(S1, 0, sz);
        uext(S3, s, sz);
    }
    mul(1, S2, S1, S3);
    if (sign)
        sext64(S1, S2, sz);
    else
        uext(S1, S2, sz);
    mul_flags(S2, S1, live);
    if (sz == 4) {
        mov_reg(0, 0, S2);
        lsr_imm(1, S2, S2, 32);
        mov_reg(0, 2, S2);
    } else if (sz == 2) {
        bfi(1, 0, S2, 0, 16);
        lsr_imm(0, S2, S2, 16);
        bfi(1, 2, S2, 0, 16);
    } else
        bfi(1, 0, S2, 0, 16);
}

static void emit_imul(const Insn *in, int live) {
    int sz = in->sz;
    if (!in->rm_reg)
        ldst(1, sz, S0, addr_prepare(in, sz));
    int s = in->rm_reg ? in->rm : S0;
    int a = in->has_imm ? S1 : in->reg;
    if (in->has_imm)
        movimm(S1, (u64)in->imm);
    if (sz == 8) {
        if (live & (F_C | F_V)) {
            smulh(S3, a, s);
            mul(1, S2, a, s);
            asr_imm(1, S4, S2, 63);
            add_reg(1, 1, 1, XZR, S3, S4, 0);
            cset(S4, 0);
            add_imm(1, 0, 0, S4, S4, 1);
            rmif(S4, 0, 3);
            mov_reg(1, in->reg, S2);
        } else
            mul(1, in->reg, a, s);
        return;
    }
    if (sz == 4 && (!(live & (F_C | F_V)) || imul32_imm_no_ovf(in))) {
        mul(0, in->reg, a, s);
        if (live & (F_C | F_V)) {
            movimm(S4, 2);
            rmif(S4, 0, 3);
        }
        return;
    }
    sext64(S3, a, sz);
    sext64(S2, s, sz);
    mul(1, S2, S3, S2);
    sext64(S3, S2, sz);
    mul_flags(S2, S3, live);
    gpr_write(in->reg, sz, false, S2);
}

static void emit_div(const Insn *in) {
    int sz = in->sz;
    bool sign = in->sub;
    if (!in->rm_reg)
        ldst(1, sz, S0, addr_prepare(in, sz));
    int s = in->rm_reg ? gpr_read(in->rm, sz, in->high_rm, S0) : S0;
    if (sz == 4) {
        if (!sign && (tr_const_gpr_mask & (1u << 2)) && (u32)tr_const_gpr[2] == 0) {
            udiv(0, S2, 0, s); // zero/reg scratch only: overlaps zero-check latency cleanly
            cbz(1, 0, s, 2);
            svc(SVC_DE);
            if (tr_muldiv_hi_live)
                msub(0, 2, S2, s, 0);
            mov_reg(0, 0, S2);
            return;
        }
        if (sign && tr_edx_is_cdq) {
            sdiv(0, S2, 0, s);
            cbz(1, 0, s, 2);
            svc(SVC_DE);
            add_imm(0, 0, 0, S1, s, 1);
            u32 *not_m1 = tr_cc;
            cbz(1, 0, S1, 0);
            u32 enc;
            logimm(0x80000000ULL, 0, &enc);
            E(0x52000000u | enc | (0u << 5) | S3);
            u32 *ok_m1 = tr_cc;
            cbz(1, 0, S3, 0);
            svc(SVC_DE);
            *not_m1 |= ((u32)(tr_cc - not_m1) & 0x7ffffu) << 5;
            *ok_m1 |= ((u32)(tr_cc - ok_m1) & 0x7ffffu) << 5;
            if (tr_muldiv_hi_live)
                msub(0, 2, S2, s, 0);
            mov_reg(0, 0, S2);
            return;
        }
        // edx:eax in 64 bits fits the hardware divider; issue sdiv/udiv before zero-check to hide divider latency.
        if (sign)
            sext64(S1, s, 4);
        else
            uext(S1, s, 4);
        mov_reg(0, S3, 0);
        logic_sh(1, 1, 0, S3, S3, 2, 0, 32);
        if (sign)
            sdiv(1, S2, S3, S1);
        else
            udiv(1, S2, S3, S1);
        cbz(1, 1, S1, 2);
        svc(SVC_DE);
        if (sign)
            sext64(S4, S2, 4);
        else
            uext(S4, S2, 4);
        logic_reg(1, 2, 0, S4, S4, S2);
        cbz(0, 1, S4, 2);
        svc(SVC_DE);
        if (tr_muldiv_hi_live) {
            msub(1, S3, S2, S1, S3);
            mov_reg(0, 2, S3);
        }
        mov_reg(0, 0, S2);
        return;
    }
    if (sz == 8) {
        if (sign)
            sdiv(1, S2, 0, s);
        else
            udiv(1, S2, 0, s);
        cbz(1, 1, s, 2);
        svc(SVC_DE);
        if (!sign && (tr_const_gpr_mask & (1u << 2)) && tr_const_gpr[2] == 0) {
            if (tr_muldiv_hi_live)
                msub(1, 2, S2, s, 0);
            mov_reg(1, 0, S2);
            return;
        }
        if (sign && tr_rdx_is_cqo) {
            add_imm(1, 0, 0, S1, s, 1);
            u32 *not_m1 = tr_cc;
            cbz(1, 1, S1, 0);
            u32 enc;
            logimm(0x8000000000000000ULL, 1, &enc);
            E(0xD2000000u | enc | (0u << 5) | S3);
            u32 *ok_m1 = tr_cc;
            cbz(1, 1, S3, 0);
            svc(SVC_DE);
            *not_m1 |= ((u32)(tr_cc - not_m1) & 0x7ffffu) << 5;
            *ok_m1 |= ((u32)(tr_cc - ok_m1) & 0x7ffffu) << 5;
            if (tr_muldiv_hi_live)
                msub(1, 2, S2, s, 0);
            mov_reg(1, 0, S2);
            return;
        }
        u32 *to_slow;
        if (sign) {
            logic_sh(1, 2, 0, S1, 2, 0, 2, 63); // rdx ^ (rax >> 63), arithmetic
            to_slow = tr_cc;
            cbz(1, 1, S1, 0);
            add_imm(1, 0, 0, S1, s, 1);
            u32 *to_slow2 = tr_cc;
            cbz(0, 1, S1, 0);
            if (tr_muldiv_hi_live) {
                msub(1, S3, S2, s, 0);
                mov_reg(1, 2, S3);
            }
            mov_reg(1, 0, S2);
            u32 *done = tr_cc;
            b_rel(0);
            *to_slow |= ((u32)(tr_cc - to_slow) & 0x7ffff) << 5;
            *to_slow2 |= ((u32)(tr_cc - to_slow2) & 0x7ffff) << 5;
            mov_reg(1, S2, s);
            mov_reg(1, S0, 0);
            mov_reg(1, S1, 2);
            movimm(S3, 8 | 1 << 8);
            svc(SVC_H_DIV);
            mov_reg(1, 0, S0);
            mov_reg(1, 2, S1);
            *done |= (u32)(tr_cc - done) & 0x3ffffff;
        } else {
            to_slow = tr_cc;
            cbz(1, 1, 2, 0);
            if (tr_muldiv_hi_live) {
                msub(1, S3, S2, s, 0);
                mov_reg(1, 2, S3);
            }
            mov_reg(1, 0, S2);
            u32 *done = tr_cc;
            b_rel(0);
            *to_slow |= ((u32)(tr_cc - to_slow) & 0x7ffff) << 5;
            mov_reg(1, S2, s);
            mov_reg(1, S0, 0);
            mov_reg(1, S1, 2);
            movimm(S3, 8);
            svc(SVC_H_DIV);
            mov_reg(1, 0, S0);
            mov_reg(1, 2, S1);
            *done |= (u32)(tr_cc - done) & 0x3ffffff;
        }
        return;
    }
    // 8-bit (AX / r/m8 -> AL quo, AH rem) and 16-bit (DX:AX / r/m16 -> AX quo, DX rem) inline.
    if (sz == 1) {
        if (sign) {
            sbfx(0, S1, s, 0, 8);
            sbfx(0, S3, 0, 0, 16);
            sdiv(0, S2, S3, S1);
        } else {
            ubfx(0, S1, s, 0, 8);
            ubfx(0, S3, 0, 0, 16);
            udiv(0, S2, S3, S1);
        }
        cbz(1, 0, S1, 2);
        svc(SVC_DE);
        if (sign)
            sbfx(0, S4, S2, 0, 8);
        else
            ubfx(0, S4, S2, 0, 8);
        logic_reg(0, 2, 0, S4, S4, S2);
        cbz(0, 0, S4, 2);
        svc(SVC_DE);
        if (tr_muldiv_hi_live) {
            msub(0, S3, S2, S1, S3);
            bfi(1, 0, S3, 8, 8);
        }
        bfi(1, 0, S2, 0, 8);
        return;
    }
    ubfx(1, S3, 0, 0, 16);
    bfi(1, S3, 2, 16, 16);
    if (sign) {
        sbfx(1, S1, s, 0, 16);
        sbfx(1, S3, S3, 0, 32);
        sdiv(1, S2, S3, S1);
    } else {
        ubfx(1, S1, s, 0, 16);
        udiv(1, S2, S3, S1);
    }
    cbz(1, 1, S1, 2);
    svc(SVC_DE);
    if (sign)
        sbfx(1, S4, S2, 0, 16);
    else
        ubfx(1, S4, S2, 0, 16);
    logic_reg(1, 2, 0, S4, S4, S2);
    cbz(0, 1, S4, 2);
    svc(SVC_DE);
    if (tr_muldiv_hi_live) {
        msub(1, S3, S2, S1, S3);
        bfi(1, 2, S3, 0, 16);
    }
    bfi(1, 0, S2, 0, 16);
}

// ---- bit operations ----
static void emit_bt_set_cf(int bit_reg, int live) {
    if (!(live & F_C))
        return;
    if (!(live & (F_N | F_Z | F_V))) {
        add_reg_sh(0, 1, 1, XZR, XZR, bit_reg, 0, 31);
        return;
    }
    logic_reg(0, 1, 1, bit_reg, XZR, bit_reg);
    rmif(bit_reg, 63, 2);
}

static void emit_bt(const Insn *in, int live) {
    int sz = in->sz, bits = sz * 8, sub = in->sub;
    bool mem = !in->rm_reg;
    if (in->lock && (!mem || sub == 0)) {
        emit_ud();
        return;
    }
    if (!mem && sub == 0) {
        if (!(live & F_C))
            return;
        if (in->has_imm) {
            int bit = (int)in->imm & (bits - 1);
            if (!(live & (F_N | F_Z | F_V))) {
                if (bit == 0) {
                    add_reg_sh(0, 1, 1, XZR, XZR, in->rm, 0, 31);
                    return;
                }
                if (bit == 31) {
                    add_reg_sh(0, 1, 1, XZR, XZR, in->rm, 1, 31);
                    return;
                }
                if (bit == 63) {
                    add_reg_sh(1, 1, 1, XZR, XZR, in->rm, 1, 63);
                    return;
                }
                ubfx(sz == 8, S3, in->rm, bit, 1);
                add_reg_sh(0, 1, 1, XZR, XZR, S3, 0, 0);
                return;
            }
            logic_reg(1, 1, 1, S3, XZR, in->rm);
            rmif(S3, (bit - 1) & 63, 2);
            return;
        }
        if (sz >= 4) {
            var_shift(sz == 8, 1, S3, in->rm, in->reg);
            emit_bt_set_cf(S3, live);
            return;
        }
    }
    int cnt = S1;
    Addr a = {0};
    int addr = -1;
    if (mem && !in->has_imm && !in->lock && sub == 0) {
        if (sz == 8)
            asr_imm(1, S3, in->reg, 6);
        else {
            sext64(S3, in->reg, sz);
            asr_imm(1, S3, S3, bits == 32 ? 5 : 4);
        }
        if (!tr_compat && !in->riprel && !in->seg && !in->addr32 && !in->addr16 &&
            in->no_index && !in->no_base && in->disp == 0) {
            a = (Addr){.base = in->base, .index = S3, .shift = log2sz(sz), .reg_form = true};
        } else {
            addr = addr_reg(in);
            tr_ad_cache_forget();
            add_reg(!tr_compat, 0, 0, AD, addr, S3, log2sz(sz));
            a = (Addr){.base = AD};
        }
        ldst(1, sz, S0, a);
        if (sz >= 4) {
            var_shift(sz == 8, 1, S3, S0, in->reg);
        } else {
            and_imm_w(S1, in->reg, 15);
            var_shift(0, 1, S3, S0, S1);
        }
        emit_bt_set_cf(S3, live);
        return;
    }
    if (in->has_imm)
        movimm(S1, (u64)in->imm & (bits - 1));
    else if (!mem)
        and_imm_w(S1, in->reg, bits - 1);
    else {
        // The bit offset is signed and can reach outside the addressed operand.
        addr = addr_reg(in);
        tr_ad_cache_forget();
        sext64(S3, in->reg, sz);
        asr_imm(1, S3, S3, bits == 64 ? 6 : bits == 32 ? 5 : 4);
        add_reg(!tr_compat, 0, 0, AD, addr, S3, log2sz(sz));
        addr = AD;
        and_imm_w(S1, in->reg, bits - 1);
    }
    if (mem && addr < 0) {
        if (in->lock || sub) {
            addr = addr_reg(in);
        }
    }
    if (in->lock) {
        movimm(S4, 1);
        var_shift(1, 0, S4, S4, cnt);
        lse(sub == 1 ? 3 : sub == 2 ? 1 : 2, sz, S4, S0, addr);
        var_shift(1, 1, S3, S0, cnt);
        emit_bt_set_cf(S3, live);
        return;
    }
    if (mem) {
        if (addr >= 0) {
            a.base = addr;
            a.imm = 0;
            a.reg_form = false;
        } else
            a = addr_prepare(in, sz);
        ldst(1, sz, S0, a);
    }
    int v = mem ? S0 : in->rm;
    var_shift(1, 1, S3, v, cnt);
    if (sub) {
        movimm(S4, 1);
        var_shift(1, 0, S4, S4, cnt);
        logic_reg(1, sub == 1 ? 1 : sub == 2 ? 0 : 2, sub == 2, S2, v, S4);
        if (mem)
            ldst(0, sz, S2, a);
        else
            gpr_write(in->rm, sz, false, S2);
    } else if (!mem && sz == 4) {
        // bt does not write its register operand.
    }
    emit_bt_set_cf(S3, live);
}

bool tr_can_fuse_bt_adc0(const Insn *bt_in, const Insn *adc_in) {
    if (bt_in->op != OP_BT || bt_in->sub != 0 || bt_in->lock || (bt_in->sz != 4 && bt_in->sz != 8))
        return false;
    if (adc_in->op != OP_ALU || adc_in->sub != ALU_ADC || adc_in->lock || adc_in->memop ||
        !adc_in->rm_reg || adc_in->high_rm || !adc_in->has_imm || adc_in->imm != 0 ||
        (adc_in->sz != 4 && adc_in->sz != 8))
        return false;
    return true;
}

void tr_emit_bt_bit_to_s3(const Insn *bt_in) {
    int sz = bt_in->sz, bits = sz * 8;
    bool mem = !bt_in->rm_reg;
    if (!mem) {
        if (bt_in->has_imm) {
            int bit = (int)bt_in->imm & (bits - 1);
            ubfx(sz == 8, S3, bt_in->rm, bit, 1);
        } else {
            var_shift(sz == 8, 1, S3, bt_in->rm, bt_in->reg);
            ubfx(0, S3, S3, 0, 1);
        }
    } else if (bt_in->has_imm) {
        ldst(1, sz, S0, addr_prepare(bt_in, sz));
        int bit = (int)bt_in->imm & (bits - 1);
        ubfx(sz == 8, S3, S0, bit, 1);
    } else {
        if (sz == 8)
            asr_imm(1, S3, bt_in->reg, 6);
        else {
            sext64(S3, bt_in->reg, sz);
            asr_imm(1, S3, S3, 5);
        }
        Addr a;
        if (!tr_compat && !bt_in->riprel && !bt_in->seg && !bt_in->addr32 && !bt_in->addr16 &&
            bt_in->no_index && !bt_in->no_base && bt_in->disp == 0) {
            a = (Addr){.base = bt_in->base, .index = S3, .shift = log2sz(sz), .reg_form = true};
        } else {
            int addr = addr_reg(bt_in);
            tr_ad_cache_forget();
            add_reg(!tr_compat, 0, 0, AD, addr, S3, log2sz(sz));
            a = (Addr){.base = AD};
        }
        ldst(1, sz, S0, a);
        var_shift(sz == 8, 1, S3, S0, bt_in->reg);
        ubfx(0, S3, S3, 0, 1);
    }
}

void tr_emit_adc0_with_s3_flags(int sz, int rm, int live) {
    add_reg(sz == 8, 0, 0, S2, rm, S3, 0);
    if (live)
        alu_flags(ALU_ADD, sz, live, rm, S3, S2);
    mov_reg(sz == 8, rm, S2);
}

bool tr_try_emit_bt_adc0(const Insn *bt_in, const Insn *adc_in) {
    if (!tr_can_fuse_bt_adc0(bt_in, adc_in))
        return false;
    tr_emit_bt_bit_to_s3(bt_in);
    add_reg(adc_in->sz == 8, 0, 0, adc_in->rm, adc_in->rm, S3, 0);
    return true;
}

static void emit_bitscan(const Insn *in, int live) {
    int sz = in->sz, sf = sz == 8;
    if (!in->rm_reg)
        ldst(1, sz, S0, addr_prepare(in, sz));
    int s0 = in->rm_reg ? in->rm : S0;
    if (in->op == OP_BSF || in->op == OP_BSR) {
        if (sz >= 4) {
            logic_reg(sf, 3, 0, XZR, s0, s0); // Z set for a zero source; the other flags are undefined
            if (in->op == OP_BSF) {
                if (tr_has_cssc) {
                    ctz(sf, S2, s0);
                } else {
                    rbit(sf, S2, s0);
                    clz(sf, S2, S2);
                }
            } else {
                clz(sf, S2, s0);
                u32 enc;
                logimm(sf ? 63ULL : 31ULL, sf, &enc);
                E(((u32)sf << 31) | 0x52000000u | enc | (u32)S2 << 5 | S2); // eor w/x22, w/x22, #31/#63
            }
            if (live & F_P)
                mov_reg(0, R_PF, s0);
            // A zero source leaves the register unchanged (all 64 bits); nonzero 32-bit S2 is already zero-extended.
            csel(1, in->reg, in->reg, S2, 0);
            return;
        }
        uext(S1, s0, sz);
        logic_reg(1, 3, 0, XZR, S1, S1);
        if (in->op == OP_BSF) {
            if (tr_has_cssc) {
                ctz(1, S2, S1);
            } else {
                rbit(1, S2, S1);
                clz(1, S2, S2);
            }
        } else {
            clz(1, S2, S1);
            u32 enc;
            logimm(63ULL, 1, &enc);
            E(0xD2000000u | enc | (u32)S2 << 5 | S2);
        }
        mov_reg(0, S3, in->reg);
        csel(0, S3, S3, S2, 0);
        bfi(1, in->reg, S3, 0, 16);
        if (live & F_P)
            mov_reg(0, R_PF, S1);
        return;
    }
    uext(S1, s0, sz);
    // popcnt: ZF for a zero source, every other arithmetic flag clear.
    // In hybrid mode CR0.TS may be set so a kernel's own popcnt must not touch NEON (#NM).
    if (tr_has_cssc && sz >= 4) {
        int dst = in->reg;
        cnt(sz == 8, dst, s0);
        if (live) {
            add_imm(sz == 8, 1, 1, XZR, dst, 0); // N=0, Z=(dst==0), C=1 (!CF_x86), V=0
            if (live & F_P)
                movimm(R_PF, 1);
            if (live & F_A)
                mov_reg(1, R_AF, R_PF);
        }
        return;
    }
    if (tr_has_cssc) {
        cnt(1, S2, S1);
    } else if (!tr_hybrid || tr_sse_get_neon_touched()) {
        // fmov d24, x17; cnt v24.8b, v24.8b; addv b24, v24.8b; fmov w22, s24
        E(0x9E670000u | S1 << 5 | V_S0);
        E(0x0E205800u | V_S0 << 5 | V_S0);
        E(0x0E31B800u | V_S0 << 5 | V_S0);
        E(0x1E260000u | V_S0 << 5 | S2);
    } else {
        // Hybrid M1-M3 fast path: guard NEON popcnt on CR0.TS == 0 so POPCNT never
        // triggers a spurious #NM when CR0.TS is set (falls back to scalar SWAR).
        Addr cr0_a = {.base = CTX, .imm = (i64)__builtin_offsetof(EngineCtx, cr0)};
        ldst(1, 4, S2, cr0_a);
        u32 *slow = tr_cc;
        tbz(1, S2, 3, 0);
        E(0x9E670000u | S1 << 5 | V_S0);
        E(0x0E205800u | V_S0 << 5 | V_S0);
        E(0x0E31B800u | V_S0 << 5 | V_S0);
        E(0x1E260000u | V_S0 << 5 | S2);
        u32 *done = tr_cc;
        b_rel(0);
        *slow |= ((u32)(tr_cc - slow) & 0x3fffu) << 5;
        u32 m55, m33, m0f;
        logimm(0x5555555555555555ULL, 1, &m55);
        logimm(0x3333333333333333ULL, 1, &m33);
        logimm(0x0F0F0F0F0F0F0F0FULL, 1, &m0f);
        lsr_imm(1, S2, S1, 1);
        E(0x92000000u | m55 | S2 << 5 | S2); // and S2, S2, #0x5555...
        add_reg(1, 1, 0, S2, S1, S2, 0);     // sub S2, S1, S2
        E(0x92000000u | m33 | S2 << 5 | S3); // and S3, S2, #0x3333...
        lsr_imm(1, S4, S2, 2);
        E(0x92000000u | m33 | S4 << 5 | S4); // and S4, S4, #0x3333...
        add_reg(1, 0, 0, S2, S3, S4, 0);     // add S2, S3, S4
        add_reg_sh(1, 0, 0, S2, S2, S2, 1, 4); // add S2, S2, S2, lsr #4
        E(0x92000000u | m0f | S2 << 5 | S2); // and S2, S2, #0x0F0F...
        movimm(S3, 0x0101010101010101ULL);
        mul(1, S2, S2, S3);
        lsr_imm(1, S2, S2, 56);
        *done |= (u32)(tr_cc - done) & 0x3ffffffu;
    }
    gpr_write(in->reg, sz, false, S2);
    if (live) {
        logic_reg(1, 3, 0, XZR, S1, S1); // N from the source's sign bit is wrong for popcnt: clear N below
        rmif(XZR, 0, 8);
        cfinv();
        if (live & F_P) {
            movimm(R_PF, 1);
        }
        if (live & F_A)
            mov_reg(1, R_AF, R_PF);
    }
}

// ---- strings ----
static void emit_rle_fill_upto63(int dst_reg, int len_reg, int fill_reg) {
    u32 *b32 = tr_cc;
    tbz(0, len_reg, 5, 0);
    E(0xA9000000u | (0u << 15) | ((u32)fill_reg << 10) | ((u32)dst_reg << 5) | (u32)fill_reg);
    E(0xA9000000u | (2u << 15) | ((u32)fill_reg << 10) | ((u32)dst_reg << 5) | (u32)fill_reg);
    add_imm(1, 0, 0, dst_reg, dst_reg, 32);
    *b32 |= ((u32)(tr_cc - b32) & 0x3fffu) << 5;

    u32 *b16 = tr_cc;
    tbz(0, len_reg, 4, 0);
    E(0xA9000000u | (0u << 15) | ((u32)fill_reg << 10) | ((u32)dst_reg << 5) | (u32)fill_reg);
    add_imm(1, 0, 0, dst_reg, dst_reg, 16);
    *b16 |= ((u32)(tr_cc - b16) & 0x3fffu) << 5;

    u32 *b8 = tr_cc;
    tbz(0, len_reg, 3, 0);
    E(0xF8000400u | (8u << 12) | ((u32)dst_reg << 5) | (u32)fill_reg);
    *b8 |= ((u32)(tr_cc - b8) & 0x3fffu) << 5;

    u32 *b4 = tr_cc;
    tbz(0, len_reg, 2, 0);
    E(0xB8000400u | (4u << 12) | ((u32)dst_reg << 5) | (u32)fill_reg);
    *b4 |= ((u32)(tr_cc - b4) & 0x3fffu) << 5;

    u32 *b2 = tr_cc;
    tbz(0, len_reg, 1, 0);
    E(0x78000400u | (2u << 12) | ((u32)dst_reg << 5) | (u32)fill_reg);
    *b2 |= ((u32)(tr_cc - b2) & 0x3fffu) << 5;

    u32 *b1 = tr_cc;
    tbz(0, len_reg, 0, 0);
    E(0x38000400u | (1u << 12) | ((u32)dst_reg << 5) | (u32)fill_reg);
    *b1 |= ((u32)(tr_cc - b1) & 0x3fffu) << 5;
}

static void emit_string(const Insn *in, int live) {
    int sz = in->sz, sub = in->sub, ls = log2sz(sz);
    if (in->addr16 || in->seg) {
        emit_stop(in->rip, "string instruction with an address-size or segment override");
        return;
    }
    bool addr32_64 = (!tr_compat && in->addr32);
    int cnt_sf = (!tr_compat && !in->addr32) ? 1 : 0;
    int sf = cnt_sf;
    u32 *start = tr_cc;
    u32 *skip = 0;
    Addr rsi = {.base = addr32_64 ? S3 : 6}, rdi = {.base = addr32_64 ? AD : 7};
    u32 *const_done = NULL, *const_done_bwd = NULL, *const_done_rle = NULL, *const_done_pg_rle = NULL;
    bool skip_dyn_fast = false;
    if (in->rep && !addr32_64 && ((tr_const_gpr_mask >> 1) & 1u) && (sub == 0 || sub == 2)) {
        u64 cnt = tr_compat ? (u32)tr_const_gpr[1] : tr_const_gpr[1];
        if (cnt == 0)
            return;
        if (cnt == 1) {
            E(0xF9400000u | (u32)(offsetof(EngineCtx, df) / 8) << 10 | CTX << 5 | S4);
            if (sub == 0) {
                ldst(1, sz, S2, rsi);
                ldst(0, sz, S2, rdi);
                add_reg(sf, 0, 0, 6, 6, S4, ls);
                add_reg(sf, 0, 0, 7, 7, S4, ls);
            } else {
                ldst(0, sz, 0, rdi);
                add_reg(sf, 0, 0, 7, 7, S4, ls);
            }
            mov_reg(sf, 1, XZR);
            return;
        }
        if (cnt >= 2 && cnt <= 64 && cnt * (u64)sz <= 64 && !tr_no_bulk_rep) {
            u32 bytes = (u32)(cnt * (u64)sz);
            u32 back_off = bytes - (u32)sz;
            E(0xF9400000u | (u32)(offsetof(EngineCtx, df) / 8) << 10 | CTX << 5 | S4);
            u32 *bwd_df = tr_cc;
            tbz(1, S4, 63, 0);
            and_imm_w(S0, 7, 0xfff);
            add_imm(0, 0, 0, S0, S0, bytes - 1);
            u32 *slow_p1 = tr_cc;
            tbz(1, S0, 12, 0);
            u32 *slow_p2 = NULL;
            u32 *slow_ovl = NULL;
            if (sub == 0) {
                and_imm_w(S0, 6, 0xfff);
                add_imm(0, 0, 0, S0, S0, bytes - 1);
                slow_p2 = tr_cc;
                tbz(1, S0, 12, 0);
                if (bytes >= 16) {
                    add_reg(1, 1, 0, S0, 7, 6, 0); // x16 = rdi - rsi; bail to element loop if 0 <= rdi - rsi < 16
                    lsr_imm(1, S0, S0, 4);
                    slow_ovl = tr_cc;
                    cbz(0, 1, S0, 0);
                }
            }
            if (sub == 0) {
                if (bytes >= 16) {
                    u32 off = 0;
                    for (; off + 16 <= bytes; off += 16) {
                        u32 imm7 = (off / 8) & 0x7fu;
                        E(0xA9400000u | (imm7 << 15) | ((u32)S3 << 10) | (6u << 5) | (u32)S2); // ldp x22, x23, [x6, #off]
                        E(0xA9000000u | (imm7 << 15) | ((u32)S3 << 10) | (7u << 5) | (u32)S2); // stp x22, x23, [x7, #off]
                    }
                    for (u32 w = 8; w >= 1; w >>= 1) {
                        if (bytes - off >= w) {
                            ldst(1, (int)w, S2, (Addr){.base = 6, .imm = (i64)off});
                            ldst(0, (int)w, S2, (Addr){.base = 7, .imm = (i64)off});
                            off += w;
                        }
                    }
                } else {
                    for (u32 k = 0; k < (u32)cnt; k++) {
                        Addr rs = {.base = 6, .imm = (i64)(k * (u32)sz)};
                        Addr rd = {.base = 7, .imm = (i64)(k * (u32)sz)};
                        ldst(1, sz, S2, rs);
                        ldst(0, sz, S2, rd);
                    }
                }
                add_imm(sf, 0, 0, 6, 6, bytes);
            } else {
                int fill_r = 0;
                u64 elem_mask = (sz == 8) ? ~0ULL : ((1ULL << (sz * 8)) - 1ULL);
                if ((tr_const_gpr_mask & 1u) && (tr_const_gpr[0] & elem_mask) == 0ULL) {
                    fill_r = XZR;
                } else if (sz != 8) {
                    ubfx(1, S2, 0, 0, sz * 8);
                    int stop_w = (bytes >= 8) ? 64 : (bytes >= 4) ? 32 : 16;
                    for (int width = sz * 8; width < stop_w; width *= 2)
                        logic_sh(1, 1, 0, S2, S2, S2, 0, width);
                    fill_r = S2;
                }
                u32 off = 0;
                for (; off + 16 <= bytes; off += 16) {
                    u32 imm7 = (off / 8) & 0x7fu;
                    E(0xA9000000u | (imm7 << 15) | ((u32)fill_r << 10) | (7u << 5) | (u32)fill_r); // stp fill, fill, [x7, #off]
                }
                for (u32 w = 8; w >= 1; w >>= 1) {
                    if (bytes - off >= w) {
                        ldst(0, (int)w, fill_r, (Addr){.base = 7, .imm = (i64)off});
                        off += w;
                    }
                }
            }
            add_imm(sf, 0, 0, 7, 7, bytes);
            mov_reg(sf, 1, XZR);
            const_done = tr_cc;
            b_rel(0);

            // Backward (DF == -1) constant-count fast path: range [ptr - back_off .. ptr + sz - 1].
            *bwd_df |= ((u32)(tr_cc - bwd_df) & 0x3fffu) << 5;
            u32 *bslow[5] = {NULL, NULL, NULL, NULL, NULL};
            and_imm_w(S0, 7, 0xfff);
            add_imm(0, 1, 0, S1, S0, back_off);
            bslow[0] = tr_cc;
            tbz(1, S1, 31, 0);
            if (sz > 1) {
                add_imm(0, 0, 0, S0, S0, (u32)(sz - 1));
                bslow[1] = tr_cc;
                tbz(1, S0, 12, 0);
            }
            if (sub == 0) {
                and_imm_w(S0, 6, 0xfff);
                add_imm(0, 1, 0, S1, S0, back_off);
                bslow[2] = tr_cc;
                tbz(1, S1, 31, 0);
                if (sz > 1) {
                    add_imm(0, 0, 0, S0, S0, (u32)(sz - 1));
                    bslow[3] = tr_cc;
                    tbz(1, S0, 12, 0);
                }
                if (bytes >= 16) {
                    add_reg(1, 1, 0, S0, 6, 7, 0); // x16 = rsi - rdi; bail if 0 <= rsi - rdi < 16
                    lsr_imm(1, S0, S0, 4);
                    bslow[4] = tr_cc;
                    cbz(0, 1, S0, 0);
                }
                if (bytes >= 16) {
                    add_imm(sf, 1, 0, S0, 6, back_off);
                    add_imm(sf, 1, 0, S1, 7, back_off);
                    u32 rem = bytes;
                    for (u32 w = 1; w <= 4; w <<= 1) {
                        if (rem & w) {
                            rem -= w;
                            ldst(1, (int)w, S2, (Addr){.base = S0, .imm = (i64)rem});
                            ldst(0, (int)w, S2, (Addr){.base = S1, .imm = (i64)rem});
                        }
                    }
                    while (rem >= 16) {
                        rem -= 16;
                        u32 imm7 = (rem / 8) & 0x7fu;
                        E(0xA9400000u | (imm7 << 15) | ((u32)S3 << 10) | ((u32)S0 << 5) | (u32)S2);
                        E(0xA9000000u | (imm7 << 15) | ((u32)S3 << 10) | ((u32)S1 << 5) | (u32)S2);
                    }
                    if (rem == 8) {
                        ldst(1, 8, S2, (Addr){.base = S0});
                        ldst(0, 8, S2, (Addr){.base = S1});
                    }
                } else {
                    for (u32 k = 0; k < (u32)cnt; k++) {
                        Addr rs = {.base = 6, .imm = -(i64)(k * (u32)sz)};
                        Addr rd = {.base = 7, .imm = -(i64)(k * (u32)sz)};
                        ldst(1, sz, S2, rs);
                        ldst(0, sz, S2, rd);
                    }
                }
                add_imm(sf, 1, 0, 6, 6, bytes);
            } else {
                int fill_r = 0;
                u64 elem_mask = (sz == 8) ? ~0ULL : ((1ULL << (sz * 8)) - 1ULL);
                if ((tr_const_gpr_mask & 1u) && (tr_const_gpr[0] & elem_mask) == 0ULL) {
                    fill_r = XZR;
                } else if (sz != 8) {
                    ubfx(1, S2, 0, 0, sz * 8);
                    int stop_w = (bytes >= 8) ? 64 : (bytes >= 4) ? 32 : 16;
                    for (int width = sz * 8; width < stop_w; width *= 2)
                        logic_sh(1, 1, 0, S2, S2, S2, 0, width);
                    fill_r = S2;
                }
                add_imm(sf, 1, 0, S1, 7, back_off);
                u32 off = 0;
                for (; off + 16 <= bytes; off += 16) {
                    u32 imm7 = (off / 8) & 0x7fu;
                    E(0xA9000000u | (imm7 << 15) | ((u32)fill_r << 10) | ((u32)S1 << 5) | (u32)fill_r);
                }
                for (u32 w = 8; w >= 1; w >>= 1) {
                    if (bytes - off >= w) {
                        ldst(0, (int)w, fill_r, (Addr){.base = S1, .imm = (i64)off});
                        off += w;
                    }
                }
            }
            add_imm(sf, 1, 0, 7, 7, bytes);
            mov_reg(sf, 1, XZR);
            const_done_bwd = tr_cc;
            b_rel(0);

            u32 *slow_ovl_not1 = NULL;
            u32 *slow_pg_not1 = NULL;
            u32 *slow_pg_wrap = NULL;
            if (sub == 0 && sz == 1 && bytes >= 16 && slow_ovl) {
                *slow_ovl |= ((u32)(tr_cc - slow_ovl) & 0x7ffffu) << 5;
                slow_ovl = NULL;
                add_reg(1, 1, 0, S0, 7, 6, 0);
                add_imm(1, 1, 0, S0, S0, 1);
                slow_ovl_not1 = tr_cc;
                cbz(1, 1, S0, 0);
                ldst(1, 1, S2, rsi);
                for (int width = 8; width < 64; width *= 2)
                    logic_sh(1, 1, 0, S2, S2, S2, 0, width);
                u32 *same_pg_fill = tr_cc;
                u32 off = 0;
                for (; off + 16 <= bytes; off += 16) {
                    u32 imm7 = (off / 8) & 0x7fu;
                    E(0xA9000000u | (imm7 << 15) | ((u32)S2 << 10) | (7u << 5) | (u32)S2);
                }
                for (u32 w = 8; w >= 1; w >>= 1) {
                    if (bytes - off >= w) {
                        ldst(0, (int)w, S2, (Addr){.base = 7, .imm = (i64)off});
                        off += w;
                    }
                }
                add_imm(sf, 0, 0, 6, 6, bytes);
                add_imm(sf, 0, 0, 7, 7, bytes);
                mov_reg(sf, 1, XZR);
                const_done_rle = tr_cc;
                b_rel(0);

                // Page-crossing RLE (bytes 16..64, rdi - rsi == 1): read [rsi] first, then fill Page A & commit before Page B.
                *slow_p1 |= ((u32)(tr_cc - slow_p1) & 0x3fffu) << 5;
                slow_p1 = NULL;
                if (slow_p2) {
                    *slow_p2 |= ((u32)(tr_cc - slow_p2) & 0x3fffu) << 5;
                    slow_p2 = NULL;
                }
                add_reg(1, 1, 0, S0, 7, 6, 0);
                add_imm(1, 1, 0, S0, S0, 1);
                slow_pg_not1 = tr_cc;
                cbz(1, 1, S0, 0);
                if (tr_compat) {
                    add_imm(1, 0, 0, S0, 7, bytes);
                    lsr_imm(1, S0, S0, 32);
                    slow_pg_wrap = tr_cc;
                    cbz(1, 1, S0, 0);
                }
                ldst(1, 1, S2, rsi);
                for (int width = 8; width < 64; width *= 2)
                    logic_sh(1, 1, 0, S2, S2, S2, 0, width);
                and_imm_w(S0, 7, 0xfff);
                movimm(S1, 4096);
                add_reg(0, 1, 0, S0, S1, S0, 0);
                add_imm(0, 1, 0, S1, S0, bytes);
                tbz(0, S1, 31, (int)(same_pg_fill - tr_cc)); // zero-NZCV: if n1 >= bytes, all dst bytes fit on 1 page
                mov_reg(1, S3, 7);
                emit_rle_fill_upto63(S3, S0, S2);
                add_reg(sf, 0, 0, 6, 6, S0, 0);
                mov_reg(sf, 7, S3);
                add_reg(sf, 1, 0, 1, 1, S0, 0);
                movimm(S1, bytes);
                add_reg(0, 1, 0, S0, S1, S0, 0);
                emit_rle_fill_upto63(S3, S0, S2);
                add_reg(sf, 0, 0, 6, 6, S0, 0);
                mov_reg(sf, 7, S3);
                mov_reg(sf, 1, XZR);
                const_done_pg_rle = tr_cc;
                b_rel(0);
            }

            if (slow_p1)
                *slow_p1 |= ((u32)(tr_cc - slow_p1) & 0x3fffu) << 5;
            if (slow_p2)
                *slow_p2 |= ((u32)(tr_cc - slow_p2) & 0x3fffu) << 5;
            if (slow_ovl)
                *slow_ovl |= ((u32)(tr_cc - slow_ovl) & 0x7ffffu) << 5;
            if (slow_ovl_not1)
                *slow_ovl_not1 |= ((u32)(tr_cc - slow_ovl_not1) & 0x7ffffu) << 5;
            if (slow_pg_not1)
                *slow_pg_not1 |= ((u32)(tr_cc - slow_pg_not1) & 0x7ffffu) << 5;
            if (slow_pg_wrap)
                *slow_pg_wrap |= ((u32)(tr_cc - slow_pg_wrap) & 0x7ffffu) << 5;
            for (int b = 0; b < 4; b++)
                if (bslow[b])
                    *bslow[b] |= ((u32)(tr_cc - bslow[b]) & 0x3fffu) << 5;
            if (bslow[4])
                *bslow[4] |= ((u32)(tr_cc - bslow[4]) & 0x7ffffu) << 5;
            skip_dyn_fast = true;
        }
    }
    if (in->rep && (sub == 1 || sub == 4)) {
        // Preload DF<<ls and SCAS lhs once; scan without reloading DF or computing full flags on every byte.
        skip = tr_cc;
        cbz(0, sf, 1, 0);
        E(0xF9400000u | (u32)(offsetof(EngineCtx, df) / 8) << 10 | CTX << 5 | S4);
        if (ls)
            lsl_imm(1, S4, S4, ls);
        int lhs = S0, rhs = S1;
        if (sub == 4) {
            rhs = S0;
            if (sz == 1) {
                and_imm_w(S3, 0, 0xff);
                lhs = S3;
            } else if (sz == 2) {
                and_imm_w(S3, 0, 0xffff);
                lhs = S3;
            } else {
                lhs = 0;
            }
        }
        u32 *swar_br_stop = NULL;
        u32 *cmps_swar_mismatch = NULL;
        u32 *cmps_swar_eq_done = NULL;
        if (in->rep == 0xF2 && sub == 4 && sz == 1 && !tr_no_bulk_rep && !addr32_64) {
            tr_ad_cache_forget();
            u32 *to_byte_neg = tr_cc;
            tbz(1, S4, 63, 0);
            add_imm(1, 1, 1, XZR, 1, 8);
            u32 *to_byte_cnt = tr_cc;
            b_cond(9, 0); // b.ls byte_loop (rcx <= 8)
            and_imm_w(S0, 7, 0xfff);
            add_imm(0, 1, 1, XZR, S0, 4088);
            u32 *to_byte_page = tr_cc;
            b_cond(8, 0); // b.hi byte_loop (within 8B of page end)
            movimm(S0, 0x0101010101010101ULL);
            mul(1, S5, S3, S0);
            lsl_imm(1, AD, S0, 7); // AD = 0x8080808080808080
            u32 *swar_loop = tr_cc;
            ldst(1, 8, S1, rdi);
            logic_reg(1, 2, 0, S1, S1, S5);
            add_reg(1, 1, 0, S2, S1, S0, 0);
            logic_reg(1, 0, 1, S2, S2, S1);
            logic_reg(1, 0, 0, S2, S2, AD);
            swar_br_stop = tr_cc;
            cbz(1, 1, S2, 0); // cbnz S2, swar_hit
            add_imm(sf, 0, 0, 7, 7, 8);
            add_imm(1, 1, 0, 1, 1, 8);
            add_imm(1, 1, 1, XZR, 1, 8);
            u32 *swar_rem = tr_cc;
            b_cond(9, 0); // b.ls byte_loop
            and_imm_w(S1, 7, 0xfff);
            add_imm(0, 1, 1, XZR, S1, 4088);
            u32 *swar_pg2 = tr_cc;
            b_cond(8, 0); // b.hi byte_loop
            and_imm_w(S1, 1, 120);
            cbz(1, 0, S1, (int)(swar_loop - tr_cc));
            *to_byte_neg |= ((u32)(tr_cc - to_byte_neg) & 0x3fffu) << 5;
            *to_byte_cnt |= ((u32)(tr_cc - to_byte_cnt) & 0x7ffffu) << 5;
            *to_byte_page |= ((u32)(tr_cc - to_byte_page) & 0x7ffffu) << 5;
            *swar_rem |= ((u32)(tr_cc - swar_rem) & 0x7ffffu) << 5;
            *swar_pg2 |= ((u32)(tr_cc - swar_pg2) & 0x7ffffu) << 5;
        } else if (in->rep == 0xF3 && sub == 1 && sz == 1 && !tr_no_bulk_rep && !addr32_64) {
            u32 *c_neg = tr_cc;
            tbz(1, S4, 63, 0);
            lsr_imm(sf, S2, 1, 3);
            u32 *c_cnt = tr_cc;
            cbz(0, sf, S2, 0); // rcx < 8 -> byte loop (NZCV untouched)
            and_imm_w(S2, 6, 0xfff);
            add_imm(0, 0, 0, S2, S2, 7);
            and_imm_w(S3, 7, 0xfff);
            add_imm(0, 0, 0, S3, S3, 7);
            logic_reg(0, 1, 0, S2, S2, S3);
            u32 *c_page = tr_cc;
            tbz(1, S2, 12, 0); // either pointer within 8B of page end -> byte loop
            u32 *cmps_swar_loop = tr_cc;
            ldst(1, 8, S0, rsi);
            ldst(1, 8, S1, rdi);
            logic_reg(1, 2, 0, S2, S0, S1);
            cmps_swar_mismatch = tr_cc;
            cbz(1, 1, S2, 0);
            add_imm(sf, 0, 0, 6, 6, 8);
            add_imm(sf, 0, 0, 7, 7, 8);
            add_imm(sf, 1, 0, 1, 1, 8);
            cmps_swar_eq_done = tr_cc;
            cbz(0, sf, 1, 0);
            lsr_imm(sf, S2, 1, 3);
            u32 *c_rem = tr_cc;
            cbz(0, sf, S2, 0);
            and_imm_w(S2, 6, 0xfff);
            add_imm(0, 0, 0, S2, S2, 7);
            and_imm_w(S3, 7, 0xfff);
            add_imm(0, 0, 0, S3, S3, 7);
            logic_reg(0, 1, 0, S2, S2, S3);
            u32 *c_pg2 = tr_cc;
            tbz(1, S2, 12, 0);
            and_imm_w(S2, 1, 120);
            cbz(1, 0, S2, (int)(cmps_swar_loop - tr_cc));
            *c_neg |= ((u32)(tr_cc - c_neg) & 0x3fffu) << 5;
            *c_cnt |= ((u32)(tr_cc - c_cnt) & 0x7ffffu) << 5;
            *c_page |= ((u32)(tr_cc - c_page) & 0x3fffu) << 5;
            *c_rem |= ((u32)(tr_cc - c_rem) & 0x7ffffu) << 5;
            *c_pg2 |= ((u32)(tr_cc - c_pg2) & 0x3fffu) << 5;
        }
        u32 *elem = tr_cc;
        if (addr32_64) {
            tr_ad_cache_forget();
            if (sub == 1)
                mov_reg(0, S3, 6); // zero-extend ESI without mutating RSI before memop
            mov_reg(0, AD, 7);     // zero-extend EDI without mutating RDI before memop
        }
        if (sub == 4) {
            ldst(1, sz, S0, rdi);
            add_reg(sf, 0, 0, 7, 7, S4, 0);
        } else {
            ldst(1, sz, S0, rsi);
            ldst(1, sz, S1, rdi);
            add_reg(sf, 0, 0, 6, 6, S4, 0);
            add_reg(sf, 0, 0, 7, 7, S4, 0);
        }
        add_imm(sf, 1, 0, 1, 1, 1);
        logic_reg(sz == 8, 2, 0, S2, lhs, rhs);
        u32 *br_stop = tr_cc;
        cbz(in->rep == 0xF3 ? 1 : 0, sz == 8, S2, 0);
        u32 *br_zero = tr_cc;
        cbz(0, sf, 1, 0);
        and_imm_w(S2, 1, 15);
        cbz(1, 0, S2, (int)(elem - tr_cc));
        // Interrupt checkpoint every 16 elements: materialize F_ARITH before jumping to start.
        alu_value(ALU_SUB, sz, S2, lhs, rhs);
        alu_flags(ALU_SUB, sz, F_ARITH, lhs, rhs, S2);
        b_rel((int)(start - tr_cc));
        if (swar_br_stop) {
            *swar_br_stop |= ((u32)(tr_cc - swar_br_stop) & 0x7ffffu) << 5;
            rbit(1, S2, S2);
            clz(1, S2, S2);
            lsr_imm(1, S2, S2, 3);
            add_imm(1, 0, 0, S2, S2, 1);
            add_reg(sf, 0, 0, 7, 7, S2, 0);
            add_reg(1, 1, 0, 1, 1, S2, 0);
            mov_reg(0, S0, S3);
        }
        if (cmps_swar_mismatch) {
            *cmps_swar_mismatch |= ((u32)(tr_cc - cmps_swar_mismatch) & 0x7ffffu) << 5;
            if (tr_has_cssc)
                ctz(1, S2, S2);
            else {
                rbit(1, S2, S2);
                clz(1, S2, S2);
            }
            lsr_imm(1, S2, S2, 3);
            if (live) {
                lsl_imm(1, S3, S2, 3);
                var_shift(1, 1, S0, S0, S3);
                var_shift(1, 1, S1, S1, S3);
                and_imm_w(S0, S0, 0xff);
                and_imm_w(S1, S1, 0xff);
            }
            add_imm(1, 0, 0, S2, S2, 1);
            add_reg(sf, 0, 0, 6, 6, S2, 0);
            add_reg(sf, 0, 0, 7, 7, S2, 0);
            add_reg(sf, 1, 0, 1, 1, S2, 0);
            if (live)
                b_rel(3);
        }
        if (cmps_swar_eq_done && live) {
            *cmps_swar_eq_done |= ((u32)(tr_cc - cmps_swar_eq_done) & 0x7ffffu) << 5;
            mov_reg(0, S0, XZR);
            mov_reg(0, S1, XZR);
        }
        *br_stop |= ((u32)(tr_cc - br_stop) & 0x7ffffu) << 5;
        *br_zero |= ((u32)(tr_cc - br_zero) & 0x7ffffu) << 5;
        if (live) {
            alu_value(ALU_SUB, sz, S2, lhs, rhs);
            alu_flags(ALU_SUB, sz, live, lhs, rhs, S2);
        }
        if (cmps_swar_eq_done && !live)
            *cmps_swar_eq_done |= ((u32)(tr_cc - cmps_swar_eq_done) & 0x7ffffu) << 5;
        *skip |= ((u32)(tr_cc - skip) & 0x7ffffu) << 5;
        return;
    }

    u32 *rem_done = 0;
    u32 *pos_done1 = 0;
    u32 *done8 = 0;
    u32 *rle8_done = 0;
    u32 *gen_done = 0;
    u32 *bulk_br = NULL;
    u32 *neg_df = NULL;
    u32 *wraps[2] = {0, 0};
    u32 *pos_fast_entry = NULL;
    if (in->rep && !skip_dyn_fast) {
        skip = tr_cc;
        cbz(0, cnt_sf, 1, 0);
    }
    if (in->rep && !skip_dyn_fast && !tr_no_bulk_rep && !addr32_64 && (sub == 0 || sub == 2)) {
        // Preload DF before length branching; keep DF==+1 (<64B) fast path active in both 64-bit and 32-bit compat.
        E(0xF9400000u | (u32)(offsetof(EngineCtx, df) / 8) << 10 | CTX << 5 | S4);
        neg_df = tr_cc;
        tbz(1, S4, 63, 0); // tbnz S4, #63 -> generic loop on DF == -1
        if (tr_compat) {
            // Fast DF==+1 paths (bulk, 8B inline, post-index tail) advance 64-bit x6/x7 and use x1:
            // zero-extend ECX before 64-bit checks and fall back on 4 GB wrap.
            mov_reg(0, 1, 1);
            add_reg(1, 0, 0, S0, 7, 1, ls);
            lsr_imm(1, S0, S0, 32);
            wraps[0] = tr_cc;
            cbz(1, 1, S0, 0);
            if (sub == 0) {
                add_reg(1, 0, 0, S0, 6, 1, ls);
                lsr_imm(1, S0, S0, 32);
                wraps[1] = tr_cc;
                cbz(1, 1, S0, 0);
            }
        }
        u32 *to_loop8 = NULL;
        u32 *rle8_chk = NULL;
        if (sz < 8) {
            pos_fast_entry = tr_cc;
            add_imm(1, 1, 0, S0, 1, (u32)(8 / sz));
            to_loop8 = tr_cc;
            tbz(0, S0, 63, 0); // 8..63 bytes -> bulk check then inline 8-byte loop
        } else {
            add_imm(1, 1, 0, S0, 1, (u32)(64 / sz));
            bulk_br = tr_cc;
            tbz(0, S0, 63, 0); // tbz S0, #63 -> bulk stub when rcx >= 64/sz
            pos_fast_entry = tr_cc;
        }
        u32 *pos_elem = tr_cc;
        if (sub == 0) {
            ldst(1, sz, S2, rsi);
            E((u32)ls << 30 | 0x38000400u | ((u32)sz & 0x1ffu) << 12 | 7 << 5 | S2); // str [x7], #sz
            add_imm(1, 0, 0, 6, 6, (u32)sz);
        } else {
            E((u32)ls << 30 | 0x38000400u | ((u32)sz & 0x1ffu) << 12 | 7 << 5 | 0);  // str [x7], #sz
        }
        add_imm(1, 1, 0, 1, 1, 1);
        cbz(1, 1, 1, (int)(pos_elem - tr_cc));
        pos_done1 = tr_cc;
        b_rel(0);

        if (sz < 8) {
            *to_loop8 |= ((u32)(tr_cc - to_loop8) & 0x3fffu) << 5;
            add_imm(1, 1, 0, S0, 1, (u32)(64 / sz));
            bulk_br = tr_cc;
            tbz(0, S0, 63, 0); // tbz S0, #63 -> bulk stub when rcx >= 64/sz
            // Guard against crossing a 4 KB page boundary anywhere inside the <64B 8-byte loop (preserves exact #PF element state).
            add_imm(1, 0, 0, S0, 7, 63);
            logic_reg(1, 2, 0, S0, S0, 7);
            tbz(1, S0, 12, (int)(pos_elem - tr_cc));
            if (sub == 0) {
                add_imm(1, 0, 0, S0, 6, 63);
                logic_reg(1, 2, 0, S0, S0, 6);
                tbz(1, S0, 12, (int)(pos_elem - tr_cc));
                add_reg(1, 1, 0, S0, 7, 6, 0);
                lsr_imm(1, S0, S0, 3);
                if (sz == 1) {
                    rle8_chk = tr_cc;
                    cbz(0, 1, S0, 0);
                } else {
                    cbz(0, 1, S0, (int)(pos_elem - tr_cc)); // 0 <= rdi - rsi < 8: exact element loop
                }
            } else {
                ubfx(1, S2, 0, 0, sz * 8);
                for (int width = sz * 8; width < 64; width *= 2)
                    logic_sh(1, 1, 0, S2, S2, S2, 0, width);
            }
            u32 *loop8 = tr_cc;
            if (sub == 0) {
                ldst(1, 8, S2, rsi);
                E(0xF8000400u | 8u << 12 | 7u << 5 | S2); // str x22, [x7], #8
                add_imm(1, 0, 0, 6, 6, 8);
            } else {
                E(0xF8000400u | 8u << 12 | 7u << 5 | S2); // str x22, [x7], #8
            }
            add_imm(1, 1, 0, 1, 1, (u32)(8 / sz));
            add_imm(1, 1, 0, S0, 1, (u32)(8 / sz));
            tbz(0, S0, 63, (int)(loop8 - tr_cc));
            done8 = tr_cc;
            cbz(0, 1, 1, 0);
            b_rel((int)(pos_elem - tr_cc));
            if (rle8_chk) {
                *rle8_chk |= ((u32)(tr_cc - rle8_chk) & 0x7ffffu) << 5;
                add_reg(1, 1, 0, S0, 7, 6, 0);
                add_imm(1, 1, 0, S0, S0, 1);
                u32 *rle8_not1 = tr_cc;
                cbz(1, 1, S0, 0);
                ldst(1, 1, S2, rsi);
                for (int width = 8; width < 64; width *= 2)
                    logic_sh(1, 1, 0, S2, S2, S2, 0, width);
                u32 *loop_rle8 = tr_cc;
                E(0xF8000400u | 8u << 12 | 7u << 5 | S2);
                add_imm(1, 0, 0, 6, 6, 8);
                add_imm(1, 1, 0, 1, 1, 8);
                add_imm(1, 1, 0, S0, 1, 8);
                tbz(0, S0, 63, (int)(loop_rle8 - tr_cc));
                rle8_done = tr_cc;
                cbz(0, 1, 1, 0);
                *rle8_not1 |= ((u32)(tr_cc - rle8_not1) & 0x7ffffu) << 5;
                b_rel((int)(pos_elem - tr_cc));
            }
        }

        *bulk_br |= ((u32)(tr_cc - bulk_br) & 0x3fffu) << 5;
        movimm(S1, (u64)(32 / sz));
        if (sub == 2) { // pattern in integer register: under CR0.TS, NEON would trap
            if (sz == 8)
                mov_reg(1, S2, 0);
            else
                ubfx(1, S2, 0, 0, sz * 8);
            for (int width = sz * 8; width < 64; width *= 2)
                logic_sh(1, 1, 0, S2, S2, S2, 0, width);
        }
        u64 stub = tr_page_rep ? (sub == 0 ? STUB_OFF_REP_PAGE_MOVS : STUB_OFF_REP_PAGE_STOS)
                               : (sub == 0 ? STUB_OFF_REP_MOVS : STUB_OFF_REP_STOS);
        bl_abs(STUB(PRIV_VA + OFF_STUBS + stub));
        rem_done = tr_cc;
        cbz(0, 1, 1, 0);
        // Short tail (<64B) uses DF==+1 fast path; huge overlapping fallback uses generic interruptible loop.
        add_imm(1, 1, 0, S0, 1, (u32)(64 / sz));
        tbz(1, S0, 63, (int)(pos_fast_entry - tr_cc));
        *neg_df |= ((u32)(tr_cc - neg_df) & 0x3fffu) << 5;
        for (int i = 0; i < 2; i++)
            if (wraps[i])
                *wraps[i] |= ((u32)(tr_cc - wraps[i]) & 0x7ffffu) << 5;
    }
    u32 *gen_start = tr_cc;
    E(0xF9400000u | (u32)(offsetof(EngineCtx, df) / 8) << 10 | CTX << 5 | S4);
    if (ls)
        lsl_imm(1, S4, S4, ls);
    u32 *element = tr_cc;
    if (addr32_64) {
        tr_ad_cache_forget();
        if (sub == 0 || sub == 1 || sub == 3)
            mov_reg(0, S3, 6); // zero-extend ESI without mutating RSI before memop
        if (sub == 0 || sub == 1 || sub == 2 || sub == 4)
            mov_reg(0, AD, 7); // zero-extend EDI without mutating RDI before memop
    }
    switch (sub) {
        case 0: // movs
            ldst(1, sz, S2, rsi);
            ldst(0, sz, S2, rdi);
            add_reg(sf, 0, 0, 6, 6, S4, 0);
            add_reg(sf, 0, 0, 7, 7, S4, 0);
            break;
        case 2: // stos
            ldst(0, sz, 0, rdi);
            add_reg(sf, 0, 0, 7, 7, S4, 0);
            break;
        case 3: // lods
            ldst(1, sz, S2, rsi);
            gpr_write(0, sz, false, S2);
            add_reg(sf, 0, 0, 6, 6, S4, 0);
            break;
        case 4: // scas: rax minus [rdi]
            ldst(1, sz, S0, rdi);
            add_reg(sf, 0, 0, 7, 7, S4, 0);
            if (live) {
                alu_value(ALU_SUB, sz, S2, 0, S0);
                alu_flags(ALU_SUB, sz, live, 0, S0, S2);
            }
            break;
        case 1: // cmps: [rsi] minus [rdi]
            ldst(1, sz, S0, rsi);
            ldst(1, sz, S1, rdi);
            add_reg(sf, 0, 0, 6, 6, S4, 0);
            add_reg(sf, 0, 0, 7, 7, S4, 0);
            if (live) {
                alu_value(ALU_SUB, sz, S2, S0, S1);
                alu_flags(ALU_SUB, sz, live, S0, S1, S2);
            }
            break;
    }
    if (in->rep) {
        add_imm(cnt_sf, 1, 0, 1, 1, 1);
        // Registers are exact after every element; check for interrupts at start every 16 elements.
        gen_done = tr_cc;
        cbz(0, cnt_sf, 1, 0);
        and_imm_w(S0, 1, 15);
        cbz(1, 0, S0, (int)(element - tr_cc));
        b_rel((int)((const_done ? gen_start : start) - tr_cc));
        if (const_done)
            *const_done |= (u32)(tr_cc - const_done) & 0x3ffffffu;
        if (const_done_bwd)
            *const_done_bwd |= (u32)(tr_cc - const_done_bwd) & 0x3ffffffu;
        if (const_done_rle)
            *const_done_rle |= (u32)(tr_cc - const_done_rle) & 0x3ffffffu;
        if (const_done_pg_rle)
            *const_done_pg_rle |= (u32)(tr_cc - const_done_pg_rle) & 0x3ffffffu;
        if (rem_done)
            *rem_done |= ((u32)(tr_cc - rem_done) & 0x7ffff) << 5;
        if (pos_done1)
            *pos_done1 |= (u32)(tr_cc - pos_done1) & 0x3ffffffu;
        if (done8)
            *done8 |= ((u32)(tr_cc - done8) & 0x7ffff) << 5;
        if (rle8_done)
            *rle8_done |= ((u32)(tr_cc - rle8_done) & 0x7ffff) << 5;
        if (gen_done)
            *gen_done |= ((u32)(tr_cc - gen_done) & 0x7ffff) << 5;
        if (skip)
            *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
    }
}

// ---- everything else ----
static void emit_mov(const Insn *in) {
    int sz = in->sz;
    if (in->has_imm) {
        if (in->rm_reg || in->to_reg) {
            int rd = in->to_reg ? in->reg : in->rm;
            bool hi = in->to_reg ? in->high_reg : in->high_rm;
            if (sz == 8)
                movimm(rd, (u64)in->imm);
            else if (sz == 4)
                movimm(rd, (u64)in->imm & 0xffffffffULL);
            else {
                movimm(S0, (u64)in->imm & (sz == 2 ? 0xffff : 0xff));
                gpr_write(rd, sz, hi, S0);
            }
        } else {
            Addr a = addr_prepare(in, sz);
            int v = XZR;
            u64 m = sz == 8 ? (u64)in->imm : (u64)in->imm & ((1ULL << (sz * 8)) - 1);
            if (m) {
                movimm(S0, m);
                v = S0;
            }
            ldst(0, sz, v, a);
        }
    } else if (in->rm_reg) {
        if (!in->high_reg && !in->high_rm && sz == 4 && in->reg == in->rm &&
            (tr_compat || ((tr_zext32_cur >> in->reg) & 1u)))
            return;
        int src = gpr_read(in->to_reg ? in->rm : in->reg, sz, in->to_reg ? in->high_rm : in->high_reg, S0);
        gpr_write(in->to_reg ? in->reg : in->rm, sz, in->to_reg ? in->high_reg : in->high_rm, src);
    } else {
        Addr a = addr_prepare(in, sz);
        if (!in->to_reg) {
            int src = gpr_read(in->reg, sz, in->high_reg, S0);
            ldst(0, sz, src, a);
        } else if (sz >= 4)
            ldst(1, sz, in->reg, a);
        else {
            ldst(1, sz, S0, a);
            gpr_write(in->reg, sz, in->high_reg, S0);
        }
    }
}

static void emit_lea(const Insn *in) {
    if (in->sz >= 4 && !in->addr16) {
        int dest = in->reg;
        int sf = (in->sz == 8) && !in->addr32 && !tr_compat;
        if (in->riprel) {
            u64 target = in->next + in->disp;
            movimm(dest, sf ? target : (u32)target);
            return;
        }
        int cur = in->no_base ? XZR : in->base;
        bool wrote = false;
        if (!in->no_index) {
            add_reg(sf, 0, 0, dest, cur, in->index, in->scale);
            cur = dest;
            wrote = true;
        }
        if (in->disp) {
            if (cur == XZR)
                movimm(dest, sf ? (u64)in->disp : (u32)in->disp);
            else
                add_disp(sf, dest, cur, in->disp);
            return;
        }
        if (cur == XZR)
            mov_reg(sf, dest, XZR);
        else if (!wrote && (cur != dest || (!sf && !((tr_zext32_cur >> dest) & 1u))))
            mov_reg(sf, dest, cur);
        return;
    }
    Insn t = *in;
    t.seg = 0; // lea ignores segment bases
    int r = addr_reg(&t);
    gpr_write(in->reg, in->sz, false, r == XZR ? XZR : r);
}

static void emit_movx(const Insn *in) {
    bool sx = in->op == OP_MOVSX;
    int rd = in->reg, sz = in->sz, ss = in->srcsz;
    if (in->rm_reg) {
        int src = gpr_read(in->rm, ss, in->high_rm, S0);
        if (sz >= 4) {
            if (!sx && !in->high_rm &&
                ((ss == 1 && ((tr_zext8_mask >> in->rm) & 1u)) ||
                 (ss == 2 && ((tr_zext16_mask >> in->rm) & 1u)))) {
                if (rd != in->rm)
                    mov_reg(0, rd, in->rm);
                return;
            }
            if (!sx && ss == 4) {
                if (!tr_compat && rd == in->rm && ((tr_zext32_cur >> rd) & 1u))
                    return;
                mov_reg(0, rd, src);
            } else if (sx)
                bitfield(sz == 8, 0, rd, src, 0, ss * 8 - 1);
            else
                bitfield(0, 2, rd, src, 0, ss * 8 - 1);
        } else {
            if (sx)
                sext64(S0, src, ss);
            else
                uext(S0, src, ss);
            gpr_write(rd, sz, false, S0);
        }
        return;
    }
    Addr a = addr_prepare(in, ss);
    if (sz >= 4) {
        ldst(sx ? (sz == 8 ? 2 : (ss == 4 ? 1 : 3)) : 1, ss, rd, a);
    } else {
        ldst(sx ? 2 : 1, ss, S0, a);
        gpr_write(rd, sz, false, S0);
    }
}

static void emit_xchg(const Insn *in) {
    int sz = in->sz;
    if (in->rm_reg) {
        int a = gpr_read(in->rm, sz, in->high_rm, S0), b = gpr_read(in->reg, sz, in->high_reg, S1);
        mov_reg(1, S2, a);
        mov_reg(1, S3, b);
        gpr_write(in->rm, sz, in->high_rm, S3);
        gpr_write(in->reg, sz, in->high_reg, S2);
        return;
    }
    int addr = addr_reg(in);
    int src = gpr_read(in->reg, sz, in->high_reg, S1);
    lse(8, sz, src, S0, addr);
    gpr_write(in->reg, sz, in->high_reg, S0);
}

static void emit_xadd(const Insn *in, int live) {
    int sz = in->sz;
    int src = gpr_read(in->reg, sz, in->high_reg, S1);
    if (in->rm_reg) {
        int d = gpr_read(in->rm, sz, in->high_rm, S3);
        mov_reg(1, S0, d);
        add_reg(1, 0, 0, S2, S0, src, 0);
        alu_flags(ALU_ADD, sz, live, S0, src, S2);
        gpr_write(in->reg, sz, in->high_reg, S0); // destination last: xadd of a register with itself leaves the sum
        gpr_write(in->rm, sz, in->high_rm, S2);
        return;
    }
    if (in->lock) {
        int addr = addr_reg(in);
        lse(0, sz, src, S0, addr);
        add_reg(1, 0, 0, S2, S0, src, 0);
    } else {
        Addr a = addr_prepare(in, sz);
        ldst(1, sz, S0, a);
        add_reg(1, 0, 0, S2, S0, src, 0);
        ldst(0, sz, S2, a);
    }
    alu_flags(ALU_ADD, sz, live, S0, src, S2);
    gpr_write(in->reg, sz, in->high_reg, S0);
}

static void emit_cmpxchg(const Insn *in, int live) {
    int sz = in->sz;
    int src = gpr_read(in->reg, sz, in->high_reg, S1);
    uext(S0, 0, sz);
    uext(S3, 0, sz); // S3: accumulator, kept for the flags
    if (in->rm_reg) {
        int d = gpr_read(in->rm, sz, in->high_rm, S2);
        mov_reg(1, S0, d); // S0: old destination
        uext(S0, S0, sz);
        logic_reg(1, 2, 0, S4, S0, S3);
        u32 *ne = tr_cc;
        cbz(1, 1, S4, 0);
        gpr_write(in->rm, sz, in->high_rm, src);
        u32 *done = tr_cc;
        b_rel(0);
        *ne |= ((u32)(tr_cc - ne) & 0x7ffff) << 5;
        if (sz == 4)
            mov_reg(0, in->rm, in->rm); // the destination is written back in both cases, which zero-extends it
        gpr_write(0, sz, false, S0);
        *done |= (u32)(tr_cc - done) & 0x3ffffff;
    } else {
        int addr = addr_reg(in);
        casal(sz, S0, src, addr);
        if (sz == 8 || sz == 4) {
            int sf = (sz == 8);
            if (live) {
                int rreg = XZR;
                if (live & F_P) {
                    add_reg(sf, 1, 0, S2, S3, S0, 0);
                    rreg = S2;
                }
                alu_flags(ALU_CMP, sz, live, S3, S0, rreg);
            }
            // Predicted-hit skip breaks the casal -> x0 loop-carried dependency on
            // uncontended CAS and preserves RAX[63:32] on 32-bit hit (zero-extending on miss).
            logic_reg(sf, 2, 0, S4, S0, S3);
            cbz(0, sf, S4, 2);
            mov_reg(sf, 0, S0);
            return;
        }
        logic_reg(1, 2, 0, S4, S0, S3);
        u32 *eq = tr_cc;
        cbz(0, 1, S4, 0);
        gpr_write(0, sz, false, S0);
        *eq |= ((u32)(tr_cc - eq) & 0x7ffff) << 5;
    }
    if (live) {
        add_reg(1, 1, 0, S2, S3, S0, 0);
        alu_flags(ALU_CMP, sz, live, S3, S0, S2);
    }
}

static void emit_cmpxchg8b(const Insn *in, int live) {
    int addr = addr_reg(in);
    if (in->sz == 8) {
        if (!tr_alignment_known(in, 4)) {
            ubfx(1, S4, addr, 0, 4);
            cbz(0, 1, S4, 2);
            svc(SVC_GP0);
        }
        mov_reg(1, S0, 0);
        mov_reg(1, S1, 2);
        mov_reg(1, S2, 3);
        mov_reg(1, S3, 1);
        E(0x4860FC00u | S0 << 16 | addr << 5 | S2); // caspal x16, x17, x22, x23, [addr]
        if (live & F_Z) {
            logic_reg(1, 2, 0, S4, S0, 0);
            logic_reg(1, 2, 0, S5, S1, 2);
            logic_reg(1, 1, 0, S4, S4, S5);
            if (!(live & (F_N | F_C | F_V))) {
                logic_reg(1, 3, 0, XZR, S4, S4);
            } else {
                clz(1, S5, S4);
                lsr_imm(1, S5, S5, 6);
                rmif(S5, 62, 4);
            }
        }
        mov_reg(1, 0, S0);
        mov_reg(1, 2, S1);
        return;
    }
    mov_reg(0, S0, 0);
    logic_sh(1, 1, 0, S0, S0, 2, 0, 32);
    mov_reg(1, S1, S0);
    mov_reg(0, S2, 3);
    logic_sh(1, 1, 0, S2, S2, 1, 0, 32);
    casal(8, S0, S2, addr);
    bool have_xor = (live & F_Z) || !tr_compat;
    if (have_xor)
        logic_reg(1, 2, 0, S4, S0, S1);
    if (live & F_Z) {
        if (!(live & (F_N | F_C | F_V))) {
            logic_reg(1, 3, 0, XZR, S4, S4);
        } else {
            clz(1, S5, S4);
            lsr_imm(1, S5, S5, 6);
            rmif(S5, 62, 4);
        }
    }
    if (tr_compat) {
        mov_reg(0, 0, S0);
        lsr_imm(1, 2, S0, 32);
    } else {
        u32 *eq = tr_cc;
        cbz(0, 1, S4, 0);
        mov_reg(0, 0, S0);
        lsr_imm(1, 2, S0, 32);
        *eq |= ((u32)(tr_cc - eq) & 0x7ffff) << 5;
    }
}

static void emit_push(const Insn *in) {
    int sz = in->sz;
    int v;
    if (in->sub) { // a segment register, zero-extended as TCG writes it. Real parts may write only 16 bits.
        E(0x79400000u | (u32)((offsetof(EngineCtx, seg_sel) + (in->sub - 1) * 2) / 2) << 10 | CTX << 5 | S0);
        v = S0;
    } else if (in->has_imm) {
        u64 m = sz == 8 ? (u64)in->imm : sz == 4 ? (u32)in->imm : (u16)in->imm;
        if (m == 0) {
            v = XZR;
        } else {
            movimm(S0, m);
            v = S0;
        }
    } else if (in->rm_reg) {
        v = in->rm;
        if (v == 4) {
            mov_reg(1, S0, 4);
            v = S0;
        }
    } else {
        ldst(1, sz, S0, addr_prepare(in, sz));
        v = S0;
    }
    if (sz == 8)
        E(0xF8000C00u | ((u32)-8 & 0x1ff) << 12 | 4 << 5 | v);
    else if (sz == 4)
        E(0xB8000C00u | ((u32)-4 & 0x1ff) << 12 | 4 << 5 | v);
    else
        E(0x78000C00u | ((u32)-2 & 0x1ff) << 12 | 4 << 5 | v);
}

static void emit_pusha(const Insn *in) {
    static const u8 order[8] = {7, 6, 5, 4, 3, 2, 1, 0}; // edi at the lowest address
    int sz = in->sz;
    if (!in->sub) { // through a scratch pointer: esp moves only after the last store
        add_imm(0, 1, 0, S0, 4, sz * 8);
        for (int i = 7; i >= 0; i--) {
            Addr a = {.base = S0, .imm = i * sz};
            ldst(0, sz, order[i], a);
        }
        mov_reg(0, 4, S0);
        return;
    }
    // Both ends first, which covers any page boundary in 32 bytes: no register changes until no load can fault.
    Addr top = {.base = 4, .imm = 7 * sz}, bottom = {.base = 4};
    ldst(1, sz, XZR, top);
    ldst(1, sz, XZR, bottom);
    for (int i = 0; i < 8; i++) {
        if (order[i] == 4)
            continue; // the saved esp is dropped
        Addr a = {.base = 4, .imm = i * sz};
        if (sz == 4)
            ldst(1, 4, order[i], a);
        else {
            ldst(1, 2, S0, a);
            bfi(1, order[i], S0, 0, 16);
        }
    }
    add_imm(0, 0, 0, 4, 4, sz * 8);
}

static void emit_pop(const Insn *in) {
    int sz = in->sz;
    if (in->rm_reg) {
        if (in->rm == 4) {
            Addr a = {.base = 4};
            if (sz >= 4)
                ldst(1, sz, 4, a);
            else {
                ldst(1, 2, S0, a);
                add_imm(!tr_compat, 0, 0, 4, 4, 2);
                bfi(1, 4, S0, 0, 16);
            }
            return;
        }
        if (sz == 8)
            E(0xF8400400u | 8 << 12 | 4 << 5 | in->rm);
        else if (sz == 4)
            E(0xB8400400u | 4 << 12 | 4 << 5 | in->rm);
        else {
            Addr a = {.base = 4};
            ldst(1, 2, S0, a);
            bfi(1, in->rm, S0, 0, 16);
            add_imm(!tr_compat, 0, 0, 4, 4, 2);
        }
        return;
    }
    // pop m: load, then the address is computed with rsp already incremented; rsp itself moves after the store.
    Addr s = {.base = 4};
    ldst(1, sz, S2, s);
    Insn t = *in;
    add_imm(!tr_compat, 0, 0, S3, 4, sz);
    if (!t.no_base && t.base == 4)
        t.base = S3;
    if (!t.no_index && t.index == 4)
        t.index = S3;
    int addr = addr_reg(&t);
    Addr d = {.base = addr};
    ldst(0, sz, S2, d);
    add_imm(!tr_compat, 0, 0, 4, 4, sz);
}

static void emit_bmi(const Insn *in, int live) {
    int sf = in->sz == 8;
    int width = sf ? 64 : 32;
    int src = in->rm_reg ? in->rm : S0;
    if (!in->rm_reg)
        ldst(1, in->sz, S0, addr_prepare(in, in->sz));
    switch (in->sub) {
        case BMI_ANDN:
            logic_reg(sf, live ? 3 : 0, 1, in->reg, src, in->vvvv); // dst = src & ~vvvv
            if (live & F_C)
                cfinv();
            if (live & F_A)
                mov_reg(0, R_AF, in->reg);
            if (live & F_P)
                mov_reg(0, R_PF, in->reg);
            break;
        case BMI_BLSR:
        case BMI_BLSMSK:
        case BMI_BLSI:
            if (in->sub == BMI_BLSI) {
                add_reg(sf, 1, 0, S2, XZR, src, 0); // -src
                logic_reg(sf, 0, 0, S3, src, S2);   // src & -src
            } else {
                add_imm(sf, 1, 0, S2, src, 1); // src - 1
                logic_reg(sf, in->sub == BMI_BLSR ? 0 : 2, 0, S3, src, S2);
            }
            if (live) {
                logic_reg(sf, 3, 0, XZR, S3, S3);
                if (live & F_C) {
                    // BLSR/BLSMSK: CF = (src == 0) -> ARM C = (src != 0)
                    // BLSI: CF = (src != 0) -> ARM C = (src == 0)
                    cbz(in->sub == BMI_BLSI ? 1 : 0, sf, src, 2);
                    cfinv();
                }
                if (live & F_A)
                    mov_reg(0, R_AF, S3);
                if (live & F_P)
                    mov_reg(0, R_PF, S3);
            }
            mov_reg(sf, in->vvvv, S3);
            break;
        case BMI_BZHI:
            ubfx(1, S1, in->vvvv, 0, 8);
            movimm(S2, ~0ULL);
            var_shift(1, 0, S2, S2, S1);
            logic_reg(sf, 0, 1, S3, src, S2);
            add_imm(1, 1, 1, XZR, S1, width); // CS (cond 2) iff idx >= width
            csel(sf, S3, src, S3, 2);
            if (live) {
                if (live & F_C)
                    cset(S4, 3); // 1 iff idx < width (CF == 0 -> ARM C == 1)
                logic_reg(sf, 3, 0, XZR, S3, S3);
                if (live & F_C) {
                    cbz(0, 0, S4, 2);
                    cfinv();
                }
                if (live & F_A)
                    mov_reg(0, R_AF, S3);
                if (live & F_P)
                    mov_reg(0, R_PF, S3);
            }
            mov_reg(sf, in->reg, S3);
            break;
        case BMI_BEXTR:
            ubfx(1, S1, in->vvvv, 0, 8); // start
            ubfx(1, S2, in->vvvv, 8, 8); // len
            var_shift(sf, 1, S3, src, S1);
            add_imm(1, 1, 1, XZR, S1, width);
            csel(sf, S3, XZR, S3, 2); // start >= width -> 0
            movimm(S4, ~0ULL);
            var_shift(1, 0, S4, S4, S2);
            logic_reg(sf, 0, 1, S5, S3, S4);
            add_imm(1, 1, 1, XZR, S2, width);
            csel(sf, S3, S3, S5, 2); // len >= width -> keep S3
            if (live) {
                logic_reg(sf, 3, 0, XZR, S3, S3);
                if (live & F_C)
                    cfinv();
                if (live & F_A)
                    mov_reg(0, R_AF, S3);
                if (live & F_P)
                    mov_reg(0, R_PF, S3);
            }
            mov_reg(sf, in->reg, S3);
            break;
        case BMI_MULX:
            if (sf) {
                mul(1, S2, 2, src);
                umulh(S3, 2, src);
                mov_reg(1, in->vvvv, S2); // low half first; if reg == vvvv, high half wins
                mov_reg(1, in->reg, S3);
            } else {
                ubfx(1, S1, 2, 0, 32);
                ubfx(1, S2, src, 0, 32);
                mul(1, S2, S1, S2);
                lsr_imm(1, S3, S2, 32);
                mov_reg(0, in->vvvv, S2);
                mov_reg(0, in->reg, S3);
            }
            break;
        case BMI_SHLX:
        case BMI_SHRX:
        case BMI_SARX:
            var_shift(sf, in->sub == BMI_SHLX ? 0 : in->sub == BMI_SHRX ? 1 : 2, in->reg, src, in->vvvv);
            break;
        case BMI_RORX:
            extr(sf, in->reg, src, src, (int)in->imm & (width - 1));
            break;
        case BMI_PEXT:
        case BMI_PDEP: {
            if (in->rm_reg && ((tr_const_gpr_mask >> in->rm) & 1u)) {
                u64 mask = sf ? tr_const_gpr[in->rm] : (u32)tr_const_gpr[in->rm];
                struct { u8 lsb, width, pext_pos; } runs[8];
                int nruns = 0;
                u64 m = mask;
                u8 dst_pos = 0;
                while (m && nruns < 7) {
                    u8 lsb = (u8)__builtin_ctzll(m);
                    u64 shifted = m >> lsb;
                    u8 rw = (shifted == ~0ULL) ? 64u : (u8)__builtin_ctzll(~shifted);
                    runs[nruns].lsb = lsb;
                    runs[nruns].width = rw;
                    runs[nruns].pext_pos = dst_pos;
                    nruns++;
                    dst_pos += rw;
                    u64 bits = (rw == 64) ? ~0ULL : (((1ULL << rw) - 1ULL) << lsb);
                    m &= ~bits;
                }
                if (!m && nruns <= 6) {
                    if (nruns == 0) {
                        mov_reg(sf, in->reg, XZR);
                    } else if (in->sub == BMI_PEXT) {
                        if (nruns == 1) {
                            ubfx(sf, in->reg, in->vvvv, runs[0].lsb, runs[0].width);
                        } else {
                            for (int r = 0; r < nruns; r++) {
                                if (r == 0) {
                                    ubfx(sf, S3, in->vvvv, runs[0].lsb, runs[0].width);
                                } else {
                                    ubfx(sf, S1, in->vvvv, runs[r].lsb, runs[r].width);
                                    bfi(sf, S3, S1, runs[r].pext_pos, runs[r].width);
                                }
                            }
                            mov_reg(sf, in->reg, S3);
                        }
                    } else {
                        if (nruns == 1 && runs[0].lsb == 0 && runs[0].width == width) {
                            mov_reg(sf, in->reg, in->vvvv);
                        } else {
                            mov_reg(sf, S3, XZR);
                            for (int r = 0; r < nruns; r++) {
                                if (runs[r].pext_pos == 0) {
                                    bfi(sf, S3, in->vvvv, runs[r].lsb, runs[r].width);
                                } else {
                                    ubfx(sf, S1, in->vvvv, runs[r].pext_pos, runs[r].width);
                                    bfi(sf, S3, S1, runs[r].lsb, runs[r].width);
                                }
                            }
                            mov_reg(sf, in->reg, S3);
                        }
                    }
                    break;
                }
            }
            if (in->sub == BMI_PEXT) {
                mov_reg(sf, S1, in->vvvv); // src
                mov_reg(sf, S2, src);      // mask
                mov_reg(1, S3, XZR);       // res = 0
                movimm(S4, 1);             // outbit = 1
                u32 *skip = tr_cc;
                cbz(0, 1, S2, 0);
                u32 *loop = tr_cc;
                add_reg(1, 1, 0, S5, XZR, S2, 0);
                logic_reg(1, 0, 0, S5, S2, S5); // lsbit
                logic_reg(1, 0, 0, S5, S1, S5); // src & lsbit
                cbz(0, 1, S5, 2);
                logic_reg(1, 1, 0, S3, S3, S4);
                lsl_imm(1, S4, S4, 1);
                add_imm(1, 1, 0, S5, S2, 1);
                logic_reg(1, 0, 0, S2, S2, S5);
                cbz(1, 1, S2, (int)(loop - tr_cc));
                *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
                mov_reg(sf, in->reg, S3);
            } else {
                mov_reg(sf, S1, in->vvvv); // src
                mov_reg(sf, S2, src);      // mask
                mov_reg(1, S3, XZR);       // res = 0
                u32 *skip = tr_cc;
                cbz(0, 1, S2, 0);
                u32 *loop = tr_cc;
                add_reg(1, 1, 0, S5, XZR, S2, 0);
                logic_reg(1, 0, 0, S5, S2, S5); // lsbit
                tbz(0, S1, 0, 2);
                logic_reg(1, 1, 0, S3, S3, S5);
                lsr_imm(1, S1, S1, 1);
                add_imm(1, 1, 0, S5, S2, 1);
                logic_reg(1, 0, 0, S2, S2, S5);
                cbz(1, 1, S2, (int)(loop - tr_cc));
                *skip |= ((u32)(tr_cc - skip) & 0x7ffff) << 5;
                mov_reg(sf, in->reg, S3);
            }
            break;
        }
    }
}

void emit_int(const Insn *in, int live) {
    if (live & F_A)
        live |= F_P; // AF is read as R_AF ^ R_PF, so R_PF must be current as well
    int sz = in->sz;
    switch (in->op) {
        case OP_NOP:
            if (in->sub == 1)
                E(0xD503203Fu); // yield (for x86 F3 90 PAUSE)
            break;
        case OP_ALU:
            emit_alu(in, live);
            break;
        case OP_INCDEC:
            emit_incdec(in, live);
            break;
        case OP_NEG:
        case OP_NOT:
            emit_neg_not(in, live);
            break;
        case OP_SHIFT:
            emit_shift(in, live);
            break;
        case OP_SHD:
            emit_shd(in, live);
            break;
        case OP_MOV:
            emit_mov(in);
            break;
        case OP_LEA:
            emit_lea(in);
            break;
        case OP_MOVZX:
        case OP_MOVSX:
            emit_movx(in);
            break;
        case OP_XCHG:
            emit_xchg(in);
            break;
        case OP_XADD:
            emit_xadd(in, live);
            break;
        case OP_CMPXCHG:
            emit_cmpxchg(in, live);
            break;
        case OP_CMPXCHG8B:
            emit_cmpxchg8b(in, live);
            break;
        case OP_PUSH:
            emit_push(in);
            break;
        case OP_POP:
            emit_pop(in);
            break;
        case OP_PUSHA:
            emit_pusha(in);
            break;
        case OP_PUSHF:
            bl_abs(STUB(tr_stub_pushf));
            if (sz == 8)
                E(0xF8000C00u | ((u32)-8 & 0x1ff) << 12 | 4 << 5 | S0);
            else if (sz == 4)
                E(0xB8000C00u | ((u32)-4 & 0x1ff) << 12 | 4 << 5 | S0);
            else
                E(0x78000C00u | ((u32)-2 & 0x1ff) << 12 | 4 << 5 | S0);
            break;
        case OP_POPF: {
            Addr a = {.base = 4};
            ldst(1, sz, S0, a);
            u32 *slow = NULL, *done = NULL;
            if (sz != 2) {
                // What pushf stored comes back with the system bits the context still holds, and do_popf would then change only the arithmetic
                // flags and DF: do as its rflags_set does, here. A value with any other bit different goes to the monitor, wanted or masked alike.
                // NZCV is spent on the comparison first, which do_popf never notices, as every bit it would take from the old flags it replaces.
                Addr sys = {.base = CTX, .imm = offsetof(EngineCtx, rflags_sys)}, df = {.base = CTX, .imm = offsetof(EngineCtx, df)};
                ldst(1, 8, S1, sys);
                logic_reg(1, 2, 0, S1, S1, S0);
                movimm(S2, 0xCD5); // CF PF AF ZF SF DF OF
                logic_reg(1, 3, 1, XZR, S1, S2);
                slow = tr_cc;
                b_cond(1, 0);
                rmif(S0, 4, 12); // SF and ZF
                rmif(S0, 63, 2);
                cfinv(); // canonical C is inverse x86 CF
                rmif(S0, 11, 1);
                logic_reg(1, 1, 1, S1, XZR, S0);
                ubfx(1, R_PF, S1, 2, 1); // PF set is a low byte of even parity: 0
                and_imm_w(S1, S0, 0x10);
                logic_reg(1, 2, 0, R_AF, R_PF, S1);
                ubfx(1, S1, S0, 10, 1);
                movimm(S2, 1);
                add_reg(1, 1, 0, S1, S2, S1, 1); // 1, or -1 with DF
                ldst(0, 8, S1, df);
                add_imm(!tr_compat, 0, 0, 4, 4, sz);
                done = tr_cc;
                b_rel(0);
                *slow |= ((u32)(tr_cc - slow) & 0x7ffff) << 5;
            }
            add_imm(!tr_compat, 0, 0, S1, 4, sz);
            movimm(S2, (u64)sz);
            svc(SVC_POPF);
            if (done)
                *done |= (u32)(tr_cc - done) & 0x3ffffff;
            break;
        }
        case OP_ENTER: {
            int level = in->sub, size = (int)in->imm;
            if (level == 0 && (sz == 4 || sz == 8) && size >= 0 && size + sz < 4096) {
                Addr a = {.base = 4, .imm = -(i64)sz};
                ldst(0, sz, 5, a);
                add_imm(!tr_compat, 1, 0, 5, 4, (u32)sz);
                add_imm(!tr_compat, 1, 0, 4, 4, (u32)(size + sz));
                break;
            }
            // All stores go below rsp through a scratch pointer; registers change only after the last one.
            Addr a = {.base = S0};
            add_imm(!tr_compat, 1, 0, S0, 4, sz);
            ldst(0, sz, 5, a);
            mov_reg(1, S3, S0);
            for (int i = 1; i < level; i++) {
                Addr prev = {.base = 5, .imm = -(i64)i * sz};
                ldst(1, sz, S1, prev);
                add_imm(!tr_compat, 1, 0, S0, S0, sz);
                ldst(0, sz, S1, a);
            }
            if (level) {
                add_imm(!tr_compat, 1, 0, S0, S0, sz);
                ldst(0, sz, S3, a);
            }
            movimm(S2, (u64)size);
            add_reg(!tr_compat, 1, 0, 4, S0, S2, 0);
            gpr_write(5, sz, false, S3);
            break;
        }
        case OP_LEAVE: {
            if (sz == 2) {
                emit_stop(in->rip, "16-bit leave");
                break;
            }
            int sf_stk = !tr_compat;
            int lsz = tr_compat ? 4 : 8;
            Addr a = {.base = 5};
            add_imm(sf_stk, 0, 0, S0, 5, (u32)lsz);
            ldst(1, lsz, 5, a);
            mov_reg(sf_stk, 4, S0);
            break;
        }
        case OP_MUL:
            emit_mul1(in, live);
            break;
        case OP_IMUL:
            emit_imul(in, live);
            break;
        case OP_DIV:
            emit_div(in);
            break;
        case OP_BT:
            emit_bt(in, live);
            break;
        case OP_BSF:
        case OP_BSR:
        case OP_POPCNT:
            emit_bitscan(in, live);
            break;
        case OP_TZCNT:
        case OP_LZCNT: {
            if (!tr_has_tzcnt) { // as on a CPU without BMI1 and ABM, these encodings execute as bsf and bsr
                Insn t = *in;
                t.op = in->op == OP_TZCNT ? OP_BSF : OP_BSR;
                emit_bitscan(&t, live);
                break;
            }
            if (!in->rm_reg)
                ldst(1, sz, S0, addr_prepare(in, sz));
            int raw_src = in->rm_reg ? in->rm : S0;
            if (sz >= 4 && (!live || in->reg != raw_src)) {
                int dst = in->reg;
                if (in->op == OP_TZCNT) {
                    if (tr_has_cssc) {
                        ctz(sz == 8, dst, raw_src);
                    } else {
                        rbit(sz == 8, dst, raw_src);
                        clz(sz == 8, dst, dst);
                    }
                } else {
                    clz(sz == 8, dst, raw_src);
                }
                if (live & (F_C | F_Z)) {
                    add_imm(sz == 8, 1, 1, XZR, raw_src, 1); // C=1 iff src!=0 -> exact !CF_x86
                    clz(1, S3, dst);
                    lsr_imm(1, S3, S3, 6);
                    rmif(S3, 62, 4); // ZF: result is zero
                }
                break;
            }
            uext(S1, raw_src, sz);
            if (in->op == OP_TZCNT) {
                if (tr_has_cssc) {
                    if (sz == 8 || sz == 4) {
                        ctz(sz == 8, S2, S1);
                    } else {
                        movimm(S2, 1ULL << (sz * 8));
                        logic_reg(1, 1, 0, S2, S1, S2);
                        ctz(1, S2, S2);
                    }
                } else {
                    if (sz < 8) {
                        movimm(S2, 1ULL << (sz * 8));
                        logic_reg(1, 1, 0, S2, S1, S2);
                        rbit(1, S2, S2);
                    } else
                        rbit(1, S2, S1);
                    clz(1, S2, S2);
                }
            } else {
                clz(1, S2, S1);
                if (sz < 8)
                    add_imm(1, 1, 0, S2, S2, 64 - sz * 8);
            }
            if (live & (F_C | F_Z)) {
                add_imm(1, 1, 1, XZR, S1, 1); // C holds exactly when the source is non-zero, and C is the inverse of CF
                uext(S3, S2, sz);
                clz(1, S3, S3);
                lsr_imm(1, S3, S3, 6);
                rmif(S3, 62, 4); // ZF: the result is zero
            }
            gpr_write(in->reg, sz, false, S2);
            break;
        }
        case OP_BSWAP:
            if (sz == 8)
                rev64(in->rm, in->rm);
            else if (sz == 4)
                rev32(0, in->rm, in->rm);
            else
                bfi(1, in->rm, XZR, 0, 16); // bswap r16 clears the low word on real parts; the manual says undefined
            break;
        case OP_CBW:
            if (sz == 8)
                sbfx(1, 0, 0, 0, 32);
            else if (sz == 4)
                sbfx(0, 0, 0, 0, 16);
            else {
                sbfx(0, S0, 0, 0, 8);
                bfi(1, 0, S0, 0, 16);
            }
            break;
        case OP_CWD:
            if (sz == 8)
                asr_imm(1, 2, 0, 63);
            else if (sz == 4)
                asr_imm(0, 2, 0, 31);
            else {
                sbfx(0, S0, 0, 0, 16);
                asr_imm(0, S0, S0, 15);
                bfi(1, 2, S0, 0, 16);
            }
            break;
        case OP_LAHF: {
            u32 enc2;
            cset(S0, 3);
            logic_reg(0, 2, 0, S1, R_AF, R_PF);
            cset(S2, 0);
            and_imm_w(S1, S1, 0x10);
            cset(S3, 4);
            logic_sh(0, 1, 0, S0, S0, S1, 0, 0);
            tr_emit_parity_from_reg(S1, R_PF, false);
            logic_sh(0, 1, 0, S0, S0, S2, 0, 6);
            logic_sh(0, 1, 0, S0, S0, S3, 0, 7);
            logic_sh(0, 1, 0, S0, S0, S1, 0, 2);
            logimm(2ULL, 0, &enc2);
            E(0x32000000u | enc2 | (u32)S0 << 5 | (u32)S0);
            bfi(1, 0, S0, 8, 8);
            break;
        }
        case OP_SAHF:
            ubfx(0, S0, 0, 8, 8);
            rmif(S0, 4, 0xC);
            logic_reg(0, 1, 1, S1, XZR, S0);
            rmif(S1, 63, 2);
            ubfx(0, R_PF, S1, 2, 1);
            and_imm_w(S1, S0, 0x10);
            logic_reg(1, 2, 0, R_AF, R_PF, S1);
            break;
        case OP_CMC:
            cfinv();
            break;
        case OP_CLC:
            movimm(S0, 2);
            rmif(S0, 0, 2);
            break;
        case OP_STC:
            rmif(XZR, 0, 2);
            break;
        case OP_CLD:
        case OP_STD:
            movimm(S0, in->op == OP_CLD ? 1 : ~0ULL);
            E(0xF9000000u | (u32)(offsetof(EngineCtx, df) / 8) << 10 | CTX << 5 | S0);
            break;
        case OP_CMOV: {
            int src = in->rm_reg ? in->rm : S0;
            if (!in->rm_reg)
                ldst(1, sz, S0, addr_prepare(in, sz));
            int acc = x86_to_arm_cc[in->cc];
            if (acc < 0) {
                u32 *over;
                if (tr_has_cssc) {
                    ubfx(0, S4, R_PF, 0, 8);
                    cnt(0, S4, S4);
                    over = tr_cc;
                    tbz(in->cc == 10, S4, 0, 0);
                } else {
                    tr_emit_parity_raw_bit0(S4, R_PF);
                    over = tr_cc;
                    tbz(in->cc == 11, S4, 0, 0); // skip the move unless the condition holds
                }
                gpr_write(in->reg, sz, false, src);
                u32 *done = tr_cc;
                if (sz == 4) { // a 32-bit cmov zero-extends even when the move does not happen
                    b_rel(2);
                    *over |= ((u32)(tr_cc - over) & 0x3fff) << 5;
                    mov_reg(0, in->reg, in->reg);
                } else
                    *over |= ((u32)(tr_cc - over) & 0x3fff) << 5;
                (void)done;
            } else if (sz >= 4)
                csel(sz == 8, in->reg, src, in->reg, acc);
            else {
                csel(0, S1, src, in->reg, acc);
                bfi(1, in->reg, S1, 0, 16);
            }
            break;
        }
        case OP_SETCC: {
            int acc = x86_to_arm_cc[in->cc];
            if (acc < 0) {
                tr_emit_parity_from_reg(S0, R_PF, in->cc == 11);
            } else
                cset(S0, acc);
            if (in->rm_reg)
                gpr_write(in->rm, 1, in->high_rm, S0);
            else
                ldst(0, 1, S0, addr_prepare(in, 1));
            break;
        }
        case OP_STRING:
            emit_string(in, live);
            break;
        case OP_XLAT:
            if ((in->addr32 && !tr_compat) || in->addr16 || in->seg) {
                emit_stop(in->rip, "xlat with an override");
                break;
            }
            ubfx(0, S0, 0, 0, 8);
            if (tr_compat) {
                add_reg(0, 0, 0, S0, 3, S0, 0);
                E(0x39400000u | S0 << 5 | S0); // ldrb w16, [x16]
            } else
                E(0x38606800u | S0 << 16 | 3 << 5 | S0); // ldrb w16, [x3, x16]
            bfi(1, 0, S0, 0, 8);
            break;
        case OP_AAD:
            ubfx(0, S0, 0, 8, 8);
            movimm(S1, (u64)(u8)in->imm);
            ubfx(0, S2, 0, 0, 8);
            E(0x1B000000u | (u32)S1 << 16 | (u32)S2 << 10 | (u32)S0 << 5 | (u32)S0); // madd wS0, wS0, wS1, wS2
            ubfx(0, S0, S0, 0, 8);
            bfi(1, 0, S0, 0, 16);
            alu_flags(ALU_OR, 1, live, S0, S0, S0);
            break;
        case OP_CRC32: {
            int width = in->srcsz ? in->srcsz : sz, src = S0;
            if (in->rm_reg)
                src = gpr_read(in->rm, width, in->high_rm, S0);
            else
                ldst(1, width, S0, addr_prepare(in, width));
            int size = width == 1 ? 0 : width == 2 ? 1 : width == 4 ? 2 : 3;
            E((width == 8 ? 0x9AC05000u : 0x1AC05000u) | (u32)src << 16 | (u32)size << 10 | (u32)in->reg << 5 | (u32)in->reg); // crc32c directly zero-extends Wd->Xd
            break;
        }
        case OP_MOVBE: {
            if (in->rm_reg) {
                emit_ud();
                break;
            }
            Addr a = addr_prepare(in, sz);
            if (in->to_reg) {
                ldst(1, sz, S0, a);
                if (sz == 8) {
                    rev64(in->reg, S0);
                } else if (sz == 4) {
                    rev32(0, in->reg, S0);
                } else {
                    rev16w(S0, S0);
                    gpr_write(in->reg, 2, false, S0);
                }
            } else {
                if (sz == 8)
                    rev64(S0, in->reg);
                else if (sz == 4)
                    rev32(0, S0, in->reg);
                else
                    rev16w(S0, in->reg);
                ldst(0, sz, S0, a);
            }
            break;
        }
        case OP_BMI:
            emit_bmi(in, live);
            break;
        case OP_ADX: {
            bool is_adox = in->sub != 0;
            int sf = sz == 8, dst = in->reg, src = in->rm_reg ? in->rm : S0;
            if (!in->rm_reg)
                ldst(1, sz, S0, addr_prepare(in, sz));
            int flag_bit = is_adox ? F_V : F_C;
            cset(S2, is_adox ? 6 : 3); // OF (VS) or x86 CF (inverted NZCV.C -> LO/CC)
            if (!sf) {
                mov_reg(0, S1, dst);
                mov_reg(0, S0, src);
                add_reg(1, 0, 0, S1, S1, S0, 0);
                add_reg(1, 0, 0, S1, S1, S2, 0);
                mov_reg(0, dst, S1);
                if (live & flag_bit) {
                    if (!is_adox) {
                        logic_reg(1, 1, 1, S1, XZR, S1);
                        rmif(S1, 31, 2); // ~bit32 -> NZCV.C
                    } else {
                        rmif(S1, 32, 1); // bit32 -> NZCV.V
                    }
                }
            } else {
                add_reg(1, 0, 0, S1, dst, src, 0);
                add_reg(1, 0, 0, S3, S1, S2, 0);
                if (live & flag_bit) {
                    // Unsigned carry-out in bit 63 without touching NZCV: ((dst&src) | ((dst|src)&~S1)) | (S1&~S3)
                    logic_reg(1, 0, 0, S4, dst, src);
                    logic_reg(1, 1, 0, S5, dst, src);
                    logic_reg(1, 0, 1, S5, S5, S1);
                    logic_reg(1, 1, 0, S4, S4, S5);
                    logic_reg(1, 0, 1, S5, S1, S3);
                    logic_reg(1, 1, 0, S4, S4, S5);
                    if (!is_adox) {
                        logic_reg(1, 1, 1, S4, XZR, S4);
                        rmif(S4, 62, 2); // ~bit63 -> NZCV.C
                    } else {
                        rmif(S4, 63, 1); // bit63 -> NZCV.V
                    }
                }
                mov_reg(1, dst, S3);
            }
            break;
        }
        case OP_FENCE:
            dmb(in->sub == 0 ? 0xB : in->sub == 1 ? 0xA : 0x9);
            break;
        case OP_SERIALIZE:
            E(0xD5033B9Fu); // dsb ish
            E(0xD5033FDFu); // isb
            break;
        case OP_PREFETCH:
            break; // prefetch never faults
        case OP_CLFLUSH: {
            Addr a = addr_prepare(in, 1);
            ldst(1, 1, XZR, a); // probes the page as x86 does. shortcut: no cache maintenance, fine while all RAM is coherent
            break;
        }
        default:
            emit_stop(in->rip, "no emitter for this instruction");
    }
}

bool tr_try_emit_mov_alu_fusion(const Insn *mov_in, const Insn *op_in, int op_live) {
    if (mov_in->op != OP_MOV || mov_in->has_imm || mov_in->memop || !mov_in->rm_reg ||
        mov_in->high_reg || mov_in->high_rm || (mov_in->sz != 4 && mov_in->sz != 8))
        return false;
    int dst = mov_in->to_reg ? mov_in->reg : mov_in->rm;
    int src = mov_in->to_reg ? mov_in->rm : mov_in->reg;
    if (dst == src)
        return false;
    int sz = mov_in->sz, sf = sz == 8;
    int live = op_live;
    if (live & F_A)
        live |= F_P;

    if (op_in->op == OP_SHIFT && !op_in->memop && op_in->rm_reg && !op_in->high_rm &&
        !op_in->by_cl && op_in->has_imm && op_in->sz == sz && op_in->rm == dst &&
        (!(live & (F_C | F_V | F_P | F_A)) || !(live & (F_N | F_Z | F_V | F_P | F_A)))) {
        int kind = op_in->sub == SH_SAL ? SH_SHL : op_in->sub;
        if (kind != SH_SHL && kind != SH_SHR && kind != SH_SAR)
            return false;
        int count = (int)op_in->imm & (sf ? 63 : 31);
        if (live && count == 0)
            return false;
        if (count == 0)
            mov_reg(sf, dst, src);
        else if (kind == SH_SHL)
            lsl_imm(sf, dst, src, count);
        else if (kind == SH_SHR)
            lsr_imm(sf, dst, src, count);
        else
            asr_imm(sf, dst, src, count);
        if (live & F_C) {
            int bits = sf ? 64 : 32;
            emit_bit_to_cf(sf, src, kind == SH_SHL ? (bits - count) : (count - 1));
        } else if (live) {
            logic_reg(sf, 3, 0, XZR, dst, dst);
        }
        return true;
    }

    if (op_in->op == OP_INCDEC && !op_in->lock && !op_in->memop && op_in->rm_reg &&
        !op_in->high_rm && op_in->sz == sz && op_in->rm == dst &&
        !(live & (F_C | F_A | F_P))) {
        add_imm(sf, op_in->sub, live != 0, dst, src, 1);
        return true;
    }

    if (op_in->op != OP_ALU || op_in->lock || op_in->memop || !op_in->rm_reg || op_in->sz != sz ||
        op_in->high_reg || op_in->high_rm)
        return false;
    int alu = op_in->sub;
    if (alu == ALU_CMP || alu == ALU_TEST || alu == ALU_ADC || alu == ALU_SBB)
        return false;
    int op_dst = op_in->to_reg ? op_in->reg : op_in->rm;
    if (op_dst != dst)
        return false;

    bool sets = live != 0;
    bool arith = (alu == ALU_ADD || alu == ALU_SUB);
    if (op_in->has_imm) {
        i64 imm = (u64)op_in->imm;
        if (sz == 4)
            imm &= 0xffffffffLL;
        if (arith) {
            bool sub = alu != ALU_ADD;
            i64 simm = sf ? (i64)op_in->imm : (i64)(i32)op_in->imm;
            bool neg = simm < 0;
            u64 mag = neg ? (0ULL - (u64)simm) : (u64)simm;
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
                bool arm_sub = neg ? !sub : sub;
                if (live & F_A) {
                    u32 enc;
                    if (logimm((u64)imm & 0x10, 1, &enc))
                        E(0xD2000000u | enc | (u32)src << 5 | R_AF);
                    else
                        mov_reg(1, R_AF, src);
                }
                add_imm_sh(sf, arm_sub, sets, dst, src, imm12, sh12);
                if (live & F_P)
                    mov_reg(0, R_PF, dst);
                if (!sub && (live & F_C))
                    cfinv();
                return true;
            }
        } else {
            u32 enc;
            if (logimm((u64)imm, sf, &enc)) {
                u32 opc = alu == ALU_OR ? 1 : alu == ALU_XOR ? 2 : sets ? 3 : 0;
                E((u32)sf << 31 | opc << 29 | 0x12000000u | enc | (u32)src << 5 | (u32)dst);
                if (sets && (alu == ALU_OR || alu == ALU_XOR))
                    logic_reg(sf, 3, 0, XZR, dst, dst);
                if (live & F_A)
                    mov_reg(0, R_AF, dst);
                if (live & F_P)
                    mov_reg(0, R_PF, dst);
                if (live & F_C)
                    cfinv();
                return true;
            }
        }
        int r2 = imm_to(op_in, S1);
        if (arith) {
            if (live & F_A)
                logic_reg(1, 2, 0, R_AF, src, r2);
            add_reg(sf, alu != ALU_ADD, sets, dst, src, r2, 0);
            if (alu == ALU_ADD && (live & F_C))
                cfinv();
        } else {
            logic_reg(sf, alu == ALU_AND ? (sets ? 3 : 0) : alu == ALU_OR ? 1 : 2, 0, dst, src, r2);
            if (sets && alu != ALU_AND)
                logic_reg(sf, 3, 0, XZR, dst, dst);
            if (live & F_A)
                mov_reg(0, R_AF, dst);
            if (live & F_C)
                cfinv();
        }
        if (live & F_P)
            mov_reg(0, R_PF, dst);
        return true;
    }

    int op2 = op_in->to_reg ? op_in->rm : op_in->reg;
    int r2 = (op2 == dst) ? src : op2;
    if (arith) {
        if (live & F_A)
            logic_reg(1, 2, 0, R_AF, src, r2);
        add_reg(sf, alu != ALU_ADD, sets, dst, src, r2, 0);
        if (alu == ALU_ADD && (live & F_C))
            cfinv();
    } else {
        logic_reg(sf, alu == ALU_AND ? (sets ? 3 : 0) : alu == ALU_OR ? 1 : 2, 0, dst, src, r2);
        if (sets && alu != ALU_AND)
            logic_reg(sf, 3, 0, XZR, dst, dst);
        if (live & F_A)
            mov_reg(0, R_AF, dst);
        if (live & F_C)
            cfinv();
    }
    if (live & F_P)
        mov_reg(0, R_PF, dst);
    return true;
}
