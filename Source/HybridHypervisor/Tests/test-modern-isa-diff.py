#!/usr/bin/env python3
"""
Bare-metal x86_64 Multiboot1 differential test: QEMU TCG vs HVDBT (M2+ and M1 fallback).

Verifies bit-identical GPRs, RFLAGS, XMM/YMM results, architectural exceptions (#UD/#GP/#PF),
and zero unexpected translation fallbacks across:
  1. 256-bit VAES (vaesenc/vaesenclast/vaesdec/vaesdeclast) and VPCLMULQDQ across ymm0..7
     and ymm8..15, register aliasing triples, unaligned memory operands, L=0 upper-128b
     zeroing, all imm8 selectors, and illegal L=1 / vvvv!=0 #UD on VAESIMC / VAESKEYGENASSIST,
     cross-checked against both QEMU TCG and a pure-C FIPS-197 / GF(2) reference.
  2. ADX (adcx/adox 32/64-bit, dual carry chains, illegal 66+F3 #UD), RDSEED (16/32/64-bit
     flag semantics), and SHA-NI (all 7 instructions + unaligned memory #GP(0)).
  3. RDPID (CPL 0, CPL 3 with CR4.TSD=1, REX.W 32->64 zero-extend, REX.B r8..r15, illegal
     66 / F2 prefixes #UD).
  4. SERIALIZE (CPL 0 & CPL 3, legal REX prefixes, register/flag preservation, illegal
     66/F2/F3/LOCK prefixes #UD) and WBNOINVD (CPL 0 ok, CPL 3 #GP(0)).
  5. CLFLUSHOPT and CLWB (RW & RO pages at CPL 0/3, unmapped #PF, supervisor-page CPL 3 #PF,
     non-canonical #GP(0), illegal mod==3 and LOCK #UD).
  6. UMIP (CR4.UMIP=0 vs 1 at CPL 3 and CPL 0 across all 5 protected instructions:
     SGDT, SIDT, SLDT, STR, SMSW, verifying destination unchanged on #GP(0)).
  7. IA32_ARCH_CAPABILITIES (0x10A), IA32_SPEC_CTRL (0x48), and IA32_PRED_CMD (0x49)
     at CPL 0 (valid values, reserved-bit #GP(0), write-only RDMSR 0x49 #GP(0), read-only
     WRMSR 0x10A #GP(0)) and CPL 3 (#GP(0)).
  8. XGETBV1 (ECX=0/1 constant & dynamic, high-32b RCX ignored, RFLAGS preservation across
     distinct flag bitmasks, CPL 3, and ECX=2 / 0xFFFFFFFF #GP(0)).

Usage:
  python3 Source/HybridHypervisor/Tests/test-modern-isa-diff.py [--qemu /path/to/qemu-system-x86_64]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
DEFAULT_QEMU = REPO_ROOT / "Source/Build/QEMU-arm64/qemu-system-x86_64"
DEFAULT_BIOS = REPO_ROOT / "Source/vendor/qemu/pc-bios"

CPU_MODEL = (
    "Haswell-noTSX,-tsc-deadline,-invpcid"
    ",+adx,+rdseed,+sha-ni,+clflushopt,+clwb,+umip"
    ",+vaes,+vpclmulqdq,+rdpid,+serialize,+wbnoinvd,+fzrm,+xgetbv1"
    ",+arch-capabilities,+spec-ctrl"
    ",+rdctl-no,+ibrs-all,+mds-no,+ssb-no,+skip-l1dfl-vmentry"
    ",+pschange-mc-no,+taa-no,+sbdr-ssdp-no,+fbsdp-no,+psdp-no"
    ",+bhi-no,+pbrsb-no,+gds-no,+rfds-no"
)

BOOT_ASM = r"""
.set MB_MAGIC, 0x1BADB002
.set MB_FLAGS, 0x00010000
.set MB_CHECK, -(MB_MAGIC + MB_FLAGS)

.section .text.boot, "ax"
.code32
.globl _start
_start:
    jmp boot32
.balign 4
mb_header:
    .long MB_MAGIC
    .long MB_FLAGS
    .long MB_CHECK
    .long mb_header
    .long _start
    .long _edata
    .long _ebss
    .long _start

boot32:
    cli
    mov $0xff, %al
    out %al, $0x21
    out %al, $0xa1
    mov $stack_top, %esp

    /* Zero PML4, PDPTs, PD, and 4 KiB probe PT */
    mov $pml4, %edi
    xor %eax, %eax
    mov $(4096 * 5 / 4), %ecx
    rep stosl

    mov $pdpt_low, %eax
    or $0x07, %eax
    mov %eax, pml4
    mov $pdpt_hi, %eax
    or $0x07, %eax
    mov %eax, pml4 + 511*8

    mov $pd_shared, %eax
    or $0x07, %eax
    mov %eax, pdpt_low
    mov %eax, pdpt_hi + 510*8

    /* 0..4 MiB: 2 MiB User+RW+Present+PS */
    movl $0x00000087, pd_shared
    movl $0x00000000, pd_shared + 4
    movl $0x00200087, pd_shared + 8
    movl $0x00000000, pd_shared + 12

    /* 4..6 MiB: 4 KiB page table (pt_probe) for RW/RO/supervisor/unmapped probes */
    mov $pt_probe, %eax
    or $0x07, %eax
    mov %eax, pd_shared + 16

    /* Page 0 (0x00400000): RW + User + Present */
    mov $probe_page_rw, %eax
    or $0x07, %eax
    mov %eax, pt_probe + 0
    /* Page 1 (0x00401000): RO + User + Present */
    mov $probe_page_ro, %eax
    or $0x05, %eax
    mov %eax, pt_probe + 8
    /* Page 2 (0x00402000): RW + Supervisor + Present */
    mov $probe_page_sup, %eax
    or $0x03, %eax
    mov %eax, pt_probe + 16
    /* Page 3 (0x00403000): Unmapped (0) */

    lgdt gdt_ptr

    /* Enable PAE | OSFXSR | OSXMMEXCPT | OSXSAVE */
    mov %cr4, %eax
    or $0x40620, %eax
    mov %eax, %cr4

    mov $pml4, %eax
    mov %eax, %cr3

    mov $0xC0000080, %ecx
    rdmsr
    or $0x00000100, %eax /* LME */
    wrmsr

    /* Clear CR0.EM/TS, set PE | MP | NE | WP | PG */
    mov %cr0, %eax
    and $~0x0000000C, %eax
    or $0x80010023, %eax
    mov %eax, %cr0

    ljmp $0x08, $lm64

.code64
lm64:
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss

    /* Enable XCR0 = x87 | SSE | AVX (7) */
    xor %ecx, %ecx
    mov $7, %eax
    xor %edx, %edx
    xsetbv

    /* Jump to canonical high half so HVDBT takes over */
    mov $0xffffffff80000000, %rax
    lea high_main(%rip), %rcx
    add %rax, %rcx
    mov $stack_top, %rsp
    add %rax, %rsp
    jmp *%rcx

high_main:
    call setup_tables
    call run_tests
    mov %eax, %eax
    out %eax, $0xf4
1:  hlt
    jmp 1b

/* ---- Exception ISRs: record vector/err/cr2 and resume caller at ring 0 ---- */
.globl ud_isr
ud_isr:
    movq $6, trap_vec(%rip)
    movq $0, trap_err(%rip)
    movq $0, trap_cr2(%rip)
    movq ring0_rsp(%rip), %rsp
    movq ring0_ret(%rip), %rax
    jmp *%rax

.globl gp_isr
gp_isr:
    movq $13, trap_vec(%rip)
    movq (%rsp), %rax
    movq %rax, trap_err(%rip)
    movq $0, trap_cr2(%rip)
    movq ring0_rsp(%rip), %rsp
    movq ring0_ret(%rip), %rax
    jmp *%rax

.globl pf_isr
pf_isr:
    movq $14, trap_vec(%rip)
    movq (%rsp), %rax
    movq %rax, trap_err(%rip)
    mov %cr2, %rax
    movq %rax, trap_cr2(%rip)
    movq ring0_rsp(%rip), %rsp
    movq ring0_ret(%rip), %rax
    jmp *%rax

.globl int80_isr
int80_isr:
    movq $0, trap_vec(%rip)
    movq $0, trap_err(%rip)
    movq $0, trap_cr2(%rip)
    movq %rax, trap_ret(%rip)
    movq ring0_rsp(%rip), %rsp
    movq ring0_ret(%rip), %rax
    jmp *%rax

/* uint64_t call_cpl0_trap(void (*fn)(uint64_t), uint64_t arg) */
.globl call_cpl0_trap
call_cpl0_trap:
    push %rbx
    push %rbp
    push %r12
    push %r13
    push %r14
    push %r15
    mov %rsp, ring0_rsp(%rip)
    lea 1f(%rip), %rax
    mov %rax, ring0_ret(%rip)
    movq $0, trap_vec(%rip)
    movq $0xDEAD, trap_err(%rip)
    movq $0, trap_cr2(%rip)
    movq $0, trap_ret(%rip)
    mov %rdi, %rax
    mov %rsi, %rdi
    call *%rax
    movq %rax, trap_ret(%rip)
1:
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbp
    pop %rbx
    mov trap_vec(%rip), %rax
    ret

/* Ring-3 trampoline: calls %r11(%rdi), then returns %rax to ring 0 via int $0x80 */
ring3_tramp:
    call *%r11
    int $0x80

/* uint64_t call_cpl3_trap(void (*fn)(uint64_t), uint64_t arg) */
.globl call_cpl3_trap
call_cpl3_trap:
    push %rbx
    push %rbp
    push %r12
    push %r13
    push %r14
    push %r15
    mov %rsp, ring0_rsp(%rip)
    lea 1f(%rip), %rax
    mov %rax, ring0_ret(%rip)
    movq $0, trap_vec(%rip)
    movq $0xDEAD, trap_err(%rip)
    movq $0, trap_cr2(%rip)
    movq $0, trap_ret(%rip)

    mov $0x000000007fffffff, %rcx
    mov %rdi, %r11
    and %rcx, %r11                /* low-half alias of fn */
    mov %rsi, %rdi                /* arg in %rdi */
    lea user_stack_top(%rip), %rax
    and %rcx, %rax
    lea ring3_tramp(%rip), %rdx
    and %rcx, %rdx
    pushq $0x23                   /* SS (user DS, RPL 3) */
    pushq %rax                    /* RSP */
    pushq $0x2                    /* RFLAGS */
    pushq $0x1b                   /* CS (user CS64, RPL 3) */
    pushq %rdx                    /* RIP */
    iretq
1:
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbp
    pop %rbx
    mov trap_vec(%rip), %rax
    ret

/* ---- Encoded probe stubs ---- */
.globl probe_vaesimc_l1
probe_vaesimc_l1:
    .byte 0xc4, 0xe2, 0x7d, 0xdb, 0xc1
    ret

.globl probe_vaesimc_vvvv
probe_vaesimc_vvvv:
    .byte 0xc4, 0xe2, 0x71, 0xdb, 0xc1
    ret

.globl probe_vaeskeygen_l1
probe_vaeskeygen_l1:
    .byte 0xc4, 0xe3, 0x7d, 0xdf, 0xc1, 0x01
    ret

.globl probe_vaeskeygen_vvvv
probe_vaeskeygen_vvvv:
    .byte 0xc4, 0xe3, 0x71, 0xdf, 0xc1, 0x01
    ret

.globl probe_adx_f2
probe_adx_f2:
    .byte 0xf2, 0x0f, 0x38, 0xf6, 0xc3
    ret

.globl probe_shani_unaligned
probe_shani_unaligned:
    /* sha256msg1 xmm0, [rdi] */
    .byte 0x0f, 0x38, 0xcc, 0x07
    ret

.globl probe_rdpid_rax
probe_rdpid_rax:
    mov $0xffffffffdeadbeef, %rax
    .byte 0xf3, 0x0f, 0xc7, 0xf8
    ret

.globl probe_rdpid_rexw
probe_rdpid_rexw:
    mov $0xffffffffdeadbeef, %rax
    .byte 0xf3, 0x48, 0x0f, 0xc7, 0xf8
    ret

.globl probe_rdpid_r12
probe_rdpid_r12:
    mov $0xffffffffdeadbeef, %r12
    .byte 0xf3, 0x41, 0x0f, 0xc7, 0xfc
    mov %r12, %rax
    ret

.globl probe_rdpid_66
probe_rdpid_66:
    .byte 0x66, 0xf3, 0x0f, 0xc7, 0xf8
    ret

.globl probe_rdpid_f2
probe_rdpid_f2:
    .byte 0xf2, 0x0f, 0xc7, 0xf8
    ret

.globl probe_serialize_plain
probe_serialize_plain:
    .byte 0x0f, 0x01, 0xe8
    mov %rdi, %rax
    ret

.globl probe_serialize_rexw
probe_serialize_rexw:
    .byte 0x48, 0x0f, 0x01, 0xe8
    mov %rdi, %rax
    ret

.globl probe_serialize_rexb
probe_serialize_rexb:
    .byte 0x41, 0x0f, 0x01, 0xe8
    mov %rdi, %rax
    ret

.globl probe_serialize_66
probe_serialize_66:
    .byte 0x66, 0x0f, 0x01, 0xe8
    ret

.globl probe_serialize_f2
probe_serialize_f2:
    .byte 0xf2, 0x0f, 0x01, 0xe8
    ret

.globl probe_serialize_f3
probe_serialize_f3:
    .byte 0xf3, 0x0f, 0x01, 0xe8
    ret

.globl probe_serialize_lock
probe_serialize_lock:
    .byte 0xf0, 0x0f, 0x01, 0xe8
    ret

.globl probe_wbnoinvd
probe_wbnoinvd:
    .byte 0xf3, 0x0f, 0x09
    xor %eax, %eax
    ret

.globl probe_clflushopt
probe_clflushopt:
    .byte 0x66, 0x0f, 0xae, 0x3f
    xor %eax, %eax
    ret

.globl probe_clwb
probe_clwb:
    .byte 0x66, 0x0f, 0xae, 0x37
    xor %eax, %eax
    ret

.globl probe_clflushopt_reg
probe_clflushopt_reg:
    .byte 0x66, 0x0f, 0xae, 0xf8
    ret

.globl probe_clwb_reg
probe_clwb_reg:
    .byte 0x66, 0x0f, 0xae, 0xf0
    ret

.globl probe_clflushopt_lock
probe_clflushopt_lock:
    .byte 0xf0, 0x66, 0x0f, 0xae, 0x3f
    ret

.globl probe_clwb_lock
probe_clwb_lock:
    .byte 0xf0, 0x66, 0x0f, 0xae, 0x37
    ret

.globl probe_sgdt
probe_sgdt:
    sgdt (%rdi)
    xor %eax, %eax
    ret

.globl probe_sidt
probe_sidt:
    sidt (%rdi)
    xor %eax, %eax
    ret

.globl probe_sldt_mem
probe_sldt_mem:
    sldt (%rdi)
    xor %eax, %eax
    ret

.globl probe_sldt_reg
probe_sldt_reg:
    mov $0xcafebabe12345678, %rax
    sldt %ax
    ret

.globl probe_str_mem
probe_str_mem:
    str (%rdi)
    xor %eax, %eax
    ret

.globl probe_str_reg
probe_str_reg:
    mov $0xcafebabe12345678, %rax
    str %ax
    ret

.globl probe_smsw_mem
probe_smsw_mem:
    smsw (%rdi)
    xor %eax, %eax
    ret

.globl probe_smsw_reg
probe_smsw_reg:
    mov $0xcafebabe12345678, %rax
    smsw %eax
    ret

.globl probe_rdmsr
probe_rdmsr:
    mov %edi, %ecx
    rdmsr
    shl $32, %rdx
    or %rdx, %rax
    ret

.globl probe_wrmsr
probe_wrmsr:
    /* arg (%rdi) points to { uint32_t msr; uint32_t pad; uint64_t val; } */
    mov (%rdi), %ecx
    mov 8(%rdi), %eax
    mov 12(%rdi), %edx
    wrmsr
    xor %eax, %eax
    ret

.globl probe_xgetbv
probe_xgetbv:
    mov %rdi, %rcx
    xgetbv
    shl $32, %rdx
    or %rdx, %rax
    ret

.section .data
.balign 16
.globl gdt64
gdt64:
    .quad 0x0000000000000000 /* 0x00 null */
    .quad 0x00af9a000000ffff /* 0x08 kernel CS64 */
    .quad 0x00cf92000000ffff /* 0x10 kernel DS */
    .quad 0x00affa000000ffff /* 0x18 user CS64 (RPL 3 -> 0x1b) */
    .quad 0x00cff2000000ffff /* 0x20 user DS   (RPL 3 -> 0x23) */
.globl gdt_tss_desc
gdt_tss_desc:
    .quad 0x0000000000000000 /* 0x28 TSS low */
    .quad 0x0000000000000000 /* 0x30 TSS high */
gdt64_end:

gdt_ptr:
    .word gdt64_end - gdt64 - 1
    .long gdt64

.section .bss
.balign 4096
pml4:           .space 4096
pdpt_low:       .space 4096
pdpt_hi:        .space 4096
pd_shared:      .space 4096
pt_probe:       .space 4096
probe_page_rw:  .space 4096
probe_page_ro:  .space 4096
probe_page_sup: .space 4096
.balign 16
.globl tss64
tss64:          .space 104
.balign 16
.globl idt64
idt64:          .space 256 * 16
.balign 16
.globl trap_vec
trap_vec:       .quad 0
.globl trap_err
trap_err:       .quad 0
.globl trap_cr2
trap_cr2:       .quad 0
.globl trap_ret
trap_ret:       .quad 0
ring0_rsp:      .quad 0
ring0_ret:      .quad 0
.balign 16
stack_bot:      .space 16384
.globl stack_top
stack_top:
.balign 16
user_stack_bot: .space 4096
user_stack_top:
"""

TEST_C = r"""
#include <stdint.h>
#include <stddef.h>

extern uint64_t gdt64[];
extern uint64_t gdt_tss_desc[2];
extern uint8_t tss64[104];
extern uint64_t idt64[256 * 2];
extern uint8_t stack_top[];
extern void ud_isr(void);
extern void gp_isr(void);
extern void pf_isr(void);
extern void int80_isr(void);
extern volatile uint64_t trap_vec, trap_err, trap_cr2, trap_ret;

typedef void (*probe_fn)(uint64_t);
extern uint64_t call_cpl0_trap(probe_fn fn, uint64_t arg);
extern uint64_t call_cpl3_trap(probe_fn fn, uint64_t arg);

extern void probe_vaesimc_l1(uint64_t);
extern void probe_vaesimc_vvvv(uint64_t);
extern void probe_vaeskeygen_l1(uint64_t);
extern void probe_vaeskeygen_vvvv(uint64_t);
extern void probe_adx_f2(uint64_t);
extern void probe_shani_unaligned(uint64_t);
extern void probe_rdpid_rax(uint64_t);
extern void probe_rdpid_rexw(uint64_t);
extern void probe_rdpid_r12(uint64_t);
extern void probe_rdpid_66(uint64_t);
extern void probe_rdpid_f2(uint64_t);
extern void probe_serialize_plain(uint64_t);
extern void probe_serialize_rexw(uint64_t);
extern void probe_serialize_rexb(uint64_t);
extern void probe_serialize_66(uint64_t);
extern void probe_serialize_f2(uint64_t);
extern void probe_serialize_f3(uint64_t);
extern void probe_serialize_lock(uint64_t);
extern void probe_wbnoinvd(uint64_t);
extern void probe_clflushopt(uint64_t);
extern void probe_clwb(uint64_t);
extern void probe_clflushopt_reg(uint64_t);
extern void probe_clwb_reg(uint64_t);
extern void probe_clflushopt_lock(uint64_t);
extern void probe_clwb_lock(uint64_t);
extern void probe_sgdt(uint64_t);
extern void probe_sidt(uint64_t);
extern void probe_sldt_mem(uint64_t);
extern void probe_sldt_reg(uint64_t);
extern void probe_str_mem(uint64_t);
extern void probe_str_reg(uint64_t);
extern void probe_smsw_mem(uint64_t);
extern void probe_smsw_reg(uint64_t);
extern void probe_rdmsr(uint64_t);
extern void probe_wrmsr(uint64_t);
extern void probe_xgetbv(uint64_t);

#define VA_RW       0x00400000ULL
#define VA_RO       0x00401000ULL
#define VA_SUP      0x00402000ULL
#define VA_UNMAPPED 0x00403000ULL

static void outb(uint16_t port, uint8_t v) {
    asm volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
static void putc(char c) { outb(0x3f8, (uint8_t)c); }
static void puts(const char *s) { while (*s) putc(*s++); }
static void put_hex64(uint64_t v) {
    static const char hx[] = "0123456789abcdef";
    for (int i = 60; i >= 0; i -= 4) putc(hx[(v >> i) & 0xF]);
}
static void put_hex32(uint32_t v) {
    static const char hx[] = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) putc(hx[(v >> i) & 0xF]);
}

static void set_idt_gate(int vec, uint64_t addr, uint8_t attr) {
    uint64_t lo = (addr & 0xFFFFULL)
                | (0x08ULL << 16)
                | ((uint64_t)attr << 40)
                | (((addr >> 16) & 0xFFFFULL) << 48);
    uint64_t hi = addr >> 32;
    idt64[vec * 2] = lo;
    idt64[vec * 2 + 1] = hi;
}

void setup_tables(void) {
    uint64_t rsp0 = (uint64_t)stack_top - 4096;
    *(uint64_t *)(tss64 + 4) = rsp0;
    uint64_t tb = (uint64_t)tss64;
    uint64_t lim = 103;
    gdt_tss_desc[0] = (lim & 0xFFFFULL)
                    | ((tb & 0xFFFFFFULL) << 16)
                    | (0x89ULL << 40)
                    | (((tb >> 24) & 0xFFULL) << 56);
    gdt_tss_desc[1] = tb >> 32;

    struct __attribute__((packed)) { uint16_t lim; uint64_t base; } gdtr = { 7 * 8 - 1, (uint64_t)gdt64 };
    asm volatile("lgdt %0" : : "m"(gdtr));
    asm volatile("ltr %w0" : : "r"((uint16_t)0x28));

    set_idt_gate(6, (uint64_t)ud_isr, 0x8E);
    set_idt_gate(13, (uint64_t)gp_isr, 0x8E);
    set_idt_gate(14, (uint64_t)pf_isr, 0x8E);
    set_idt_gate(0x80, (uint64_t)int80_isr, 0xEE);
    struct __attribute__((packed)) { uint16_t lim; uint64_t base; } idtr = { 256 * 16 - 1, (uint64_t)idt64 };
    asm volatile("lidt %0" : : "m"(idtr));
}

static uint64_t fnv_hash = 0xcbf29ce484222325ULL;
static int fails = 0;
static int sdm_fails = 0;

static void mix64(uint64_t v) {
    fnv_hash ^= v;
    fnv_hash *= 0x100000001b3ULL;
}

static void check(const char *tag, uint64_t got, uint64_t exp) {
    mix64(got);
    if (got != exp) {
        puts("FAIL "); puts(tag); puts(" got="); put_hex64(got); puts(" exp="); put_hex64(exp); putc('\n');
        fails++;
    }
}

/* Strict SDM fault check enforced on HVDBT (not mixed into TCG-vs-HVDBT hash when upstream
 * QEMU TCG intentionally treats cache/alignment/WBINVD checks as no-ops). */
static void check_sdm(const char *tag, uint64_t got, uint64_t exp) {
    if (got != exp) {
        puts("SDM_FAIL "); puts(tag); puts(" got="); put_hex64(got); puts(" exp="); put_hex64(exp); putc('\n');
        sdm_fails++;
    }
}

static void check_bytes(const char *tag, const uint8_t *got, const uint8_t *exp, int n) {
    for (int i = 0; i < n; i += 8) {
        uint64_t g = 0, e = 0;
        for (int b = 0; b < 8 && i + b < n; b++) {
            g |= (uint64_t)got[i + b] << (b * 8);
            e |= (uint64_t)exp[i + b] << (b * 8);
        }
        check(tag, g, e);
    }
}

/* ---- Pure-C FIPS-197 AES & GF(2) CLMUL reference implementations ---- */
static const uint8_t AES_SBOX[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};
static uint8_t AES_INV_SBOX[256];

static void init_aes_inv_sbox(void) {
    for (int i = 0; i < 256; i++) AES_INV_SBOX[AES_SBOX[i]] = (uint8_t)i;
}

static uint8_t gf_mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1) r ^= a;
        uint8_t hi = (uint8_t)(a & 0x80u);
        a <<= 1;
        if (hi) a ^= 0x1bu;
        b >>= 1;
    }
    return r;
}

static void ref_aesenc_128(uint8_t out[16], const uint8_t st[16], const uint8_t rk[16], int last) {
    static const uint8_t sr[16] = {0,5,10,15, 4,9,14,3, 8,13,2,7, 12,1,6,11};
    uint8_t t[16];
    for (int i = 0; i < 16; i++) t[i] = AES_SBOX[st[sr[i]]];
    if (!last) {
        for (int c = 0; c < 4; c++) {
            uint8_t a0 = t[c*4+0], a1 = t[c*4+1], a2 = t[c*4+2], a3 = t[c*4+3];
            out[c*4+0] = (uint8_t)(gf_mul(2,a0) ^ gf_mul(3,a1) ^ a2 ^ a3) ^ rk[c*4+0];
            out[c*4+1] = (uint8_t)(a0 ^ gf_mul(2,a1) ^ gf_mul(3,a2) ^ a3) ^ rk[c*4+1];
            out[c*4+2] = (uint8_t)(a0 ^ a1 ^ gf_mul(2,a2) ^ gf_mul(3,a3)) ^ rk[c*4+2];
            out[c*4+3] = (uint8_t)(gf_mul(3,a0) ^ a1 ^ a2 ^ gf_mul(2,a3)) ^ rk[c*4+3];
        }
    } else {
        for (int i = 0; i < 16; i++) out[i] = t[i] ^ rk[i];
    }
}

static void ref_aesdec_128(uint8_t out[16], const uint8_t st[16], const uint8_t rk[16], int last) {
    static const uint8_t isr[16] = {0,13,10,7, 4,1,14,11, 8,5,2,15, 12,9,6,3};
    uint8_t t[16];
    for (int i = 0; i < 16; i++) t[i] = AES_INV_SBOX[st[isr[i]]];
    if (!last) {
        for (int c = 0; c < 4; c++) {
            uint8_t a0 = t[c*4+0], a1 = t[c*4+1], a2 = t[c*4+2], a3 = t[c*4+3];
            out[c*4+0] = (uint8_t)(gf_mul(14,a0) ^ gf_mul(11,a1) ^ gf_mul(13,a2) ^ gf_mul(9,a3)) ^ rk[c*4+0];
            out[c*4+1] = (uint8_t)(gf_mul(9,a0) ^ gf_mul(14,a1) ^ gf_mul(11,a2) ^ gf_mul(13,a3)) ^ rk[c*4+1];
            out[c*4+2] = (uint8_t)(gf_mul(13,a0) ^ gf_mul(9,a1) ^ gf_mul(14,a2) ^ gf_mul(11,a3)) ^ rk[c*4+2];
            out[c*4+3] = (uint8_t)(gf_mul(11,a0) ^ gf_mul(13,a1) ^ gf_mul(9,a2) ^ gf_mul(14,a3)) ^ rk[c*4+3];
        }
    } else {
        for (int i = 0; i < 16; i++) out[i] = t[i] ^ rk[i];
    }
}

static void ref_aes256(uint8_t out[32], const uint8_t st[32], const uint8_t rk[32], int dec, int last) {
    if (!dec) {
        ref_aesenc_128(out, st, rk, last);
        ref_aesenc_128(out + 16, st + 16, rk + 16, last);
    } else {
        ref_aesdec_128(out, st, rk, last);
        ref_aesdec_128(out + 16, st + 16, rk + 16, last);
    }
}

static void ref_clmul_128(uint8_t out[16], const uint8_t a_b[16], const uint8_t b_b[16], int imm) {
    uint64_t a = 0, b = 0;
    int ao = (imm & 1) ? 8 : 0;
    int bo = ((imm >> 4) & 1) ? 8 : 0;
    for (int i = 0; i < 8; i++) {
        a |= (uint64_t)a_b[ao + i] << (i * 8);
        b |= (uint64_t)b_b[bo + i] << (i * 8);
    }
    uint64_t lo = 0, hi = 0;
    for (int i = 0; i < 64; i++) {
        if ((b >> i) & 1ULL) {
            lo ^= (a << i);
            if (i > 0) hi ^= (a >> (64 - i));
        }
    }
    for (int i = 0; i < 8; i++) {
        out[i] = (uint8_t)(lo >> (i * 8));
        out[8 + i] = (uint8_t)(hi >> (i * 8));
    }
}

static void ref_clmul_256(uint8_t out[32], const uint8_t a[32], const uint8_t b[32], int imm) {
    ref_clmul_128(out, a, b, imm);
    ref_clmul_128(out + 16, a + 16, b + 16, imm);
}

/* ---- Suite 1: 256-bit VAES & VPCLMULQDQ + VAESIMC/VAESKEYGENASSIST #UD ---- */
static void test_vaes_vpclmul(void) {
    init_aes_inv_sbox();
    uint8_t a[32] __attribute__((aligned(32)));
    uint8_t b[32] __attribute__((aligned(32)));
    uint8_t unaligned_b[48] __attribute__((aligned(32)));
    uint8_t got[32] __attribute__((aligned(32)));
    uint8_t exp[32] __attribute__((aligned(32)));
    uint8_t poison[32] __attribute__((aligned(32)));
    for (int i = 0; i < 32; i++) {
        a[i] = (uint8_t)(0x13u * (uint32_t)i + 0x5Au);
        b[i] = (uint8_t)(0x29u * (uint32_t)i + 0xA7u);
        unaligned_b[i + 5] = b[i];
        poison[i] = 0xA5u;
    }

    /* 256-bit VAESENC/ENCLAST/DEC/DECLAST: low regs, high regs, mixed, aliasing, unaligned mem */
    ref_aes256(exp, a, b, 0, 0);
    asm volatile("vmovdqa (%[a]), %%ymm1; vmovdqa (%[b]), %%ymm2; vaesenc %%ymm2, %%ymm1, %%ymm0; vmovdqa %%ymm0, (%[o]); vzeroupper"
                 : : [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm0", "ymm1", "ymm2", "memory");
    check_bytes("vaesenc.lo", got, exp, 32);

    asm volatile("vmovdqa (%[a]), %%ymm9; vmovdqa (%[b]), %%ymm10; vaesenc %%ymm10, %%ymm9, %%ymm8; vmovdqa %%ymm8, (%[o]); vzeroupper"
                 : : [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm8", "ymm9", "ymm10", "memory");
    check_bytes("vaesenc.hi", got, exp, 32);

    /* Aliasing: dst == rm (both low and high) */
    asm volatile("vmovdqa (%[a]), %%ymm9; vmovdqa (%[b]), %%ymm8; vaesenc %%ymm8, %%ymm9, %%ymm8; vmovdqa %%ymm8, (%[o]); vzeroupper"
                 : : [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm8", "ymm9", "memory");
    check_bytes("vaesenc.d_eq_rm_hi", got, exp, 32);

    asm volatile("vmovdqa (%[a]), %%ymm8; vmovdqa (%[b]), %%ymm0; vaesenc %%ymm0, %%ymm8, %%ymm0; vmovdqa %%ymm0, (%[o]); vzeroupper"
                 : : [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm0", "ymm8", "memory");
    check_bytes("vaesenc.d_eq_rm_mix", got, exp, 32);

    /* Unaligned memory operand */
    asm volatile("vmovdqa (%[a]), %%ymm11; vaesenc (%[m]), %%ymm11, %%ymm12; vmovdqa %%ymm12, (%[o]); vzeroupper"
                 : : [a]"r"(a), [m]"r"(unaligned_b + 5), [o]"r"(got) : "ymm11", "ymm12", "memory");
    check_bytes("vaesenc.mem_unaligned", got, exp, 32);

    /* dst == vvvv == rm */
    ref_aes256(exp, a, a, 0, 0);
    asm volatile("vmovdqa (%[a]), %%ymm15; vaesenc %%ymm15, %%ymm15, %%ymm15; vmovdqa %%ymm15, (%[o]); vzeroupper"
                 : : [a]"r"(a), [o]"r"(got) : "ymm15", "memory");
    check_bytes("vaesenc.all_same_hi", got, exp, 32);

    /* VAESENCLAST, VAESDEC, VAESDECLAST */
    ref_aes256(exp, a, b, 0, 1);
    asm volatile("vmovdqa (%[a]), %%ymm2; vmovdqa (%[b]), %%ymm13; vaesenclast %%ymm13, %%ymm2, %%ymm9; vmovdqa %%ymm9, (%[o]); vzeroupper"
                 : : [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm2", "ymm9", "ymm13", "memory");
    check_bytes("vaesenclast.mix", got, exp, 32);

    ref_aes256(exp, a, b, 1, 0);
    asm volatile("vmovdqa (%[a]), %%ymm14; vmovdqa (%[b]), %%ymm3; vaesdec %%ymm3, %%ymm14, %%ymm14; vmovdqa %%ymm14, (%[o]); vzeroupper"
                 : : [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm3", "ymm14", "memory");
    check_bytes("vaesdec.d_eq_v", got, exp, 32);

    ref_aes256(exp, a, b, 1, 1);
    asm volatile("vmovdqa (%[a]), %%ymm4; vaesdeclast (%[m]), %%ymm4, %%ymm10; vmovdqa %%ymm10, (%[o]); vzeroupper"
                 : : [a]"r"(a), [m]"r"(unaligned_b + 5), [o]"r"(got) : "ymm4", "ymm10", "memory");
    check_bytes("vaesdeclast.mem", got, exp, 32);

    /* 128-bit VAES (L=0) MUST zero upper 128 bits of YMM */
    ref_aesenc_128(exp, a, b, 0);
    for (int i = 16; i < 32; i++) exp[i] = 0;
    asm volatile("vmovdqa (%[p]), %%ymm8; vmovdqa (%[a]), %%xmm9; vmovdqa (%[b]), %%xmm10; vaesenc %%xmm10, %%xmm9, %%xmm8; vmovdqa %%ymm8, (%[o]); vzeroupper"
                 : : [p]"r"(poison), [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm8", "ymm9", "ymm10", "memory");
    check_bytes("vaesenc.128_zext_hi", got, exp, 32);

    /* 256-bit VPCLMULQDQ across all 4 imm8 selectors, aliasing, high regs, unaligned mem, and L=0 zext */
    ref_clmul_256(exp, a, b, 0x00);
    asm volatile("vmovdqa (%[a]), %%ymm1; vmovdqa (%[b]), %%ymm2; vpclmulqdq $0x00, %%ymm2, %%ymm1, %%ymm0; vmovdqa %%ymm0, (%[o]); vzeroupper"
                 : : [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm0", "ymm1", "ymm2", "memory");
    check_bytes("vpclmul.256.00", got, exp, 32);

    ref_clmul_256(exp, a, b, 0x01);
    asm volatile("vmovdqa (%[a]), %%ymm9; vmovdqa (%[b]), %%ymm8; vpclmulqdq $0x01, %%ymm8, %%ymm9, %%ymm8; vmovdqa %%ymm8, (%[o]); vzeroupper"
                 : : [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm8", "ymm9", "memory");
    check_bytes("vpclmul.256.01.d_eq_rm", got, exp, 32);

    ref_clmul_256(exp, a, b, 0x10);
    asm volatile("vmovdqa (%[a]), %%ymm12; vpclmulqdq $0x10, (%[m]), %%ymm12, %%ymm12; vmovdqa %%ymm12, (%[o]); vzeroupper"
                 : : [a]"r"(a), [m]"r"(unaligned_b + 5), [o]"r"(got) : "ymm12", "memory");
    check_bytes("vpclmul.256.10.mem", got, exp, 32);

    ref_clmul_256(exp, a, b, 0x11);
    asm volatile("vmovdqa (%[a]), %%ymm2; vmovdqa (%[b]), %%ymm11; vpclmulqdq $0x11, %%ymm11, %%ymm2, %%ymm14; vmovdqa %%ymm14, (%[o]); vzeroupper"
                 : : [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm2", "ymm11", "ymm14", "memory");
    check_bytes("vpclmul.256.11.mix", got, exp, 32);

    ref_clmul_256(exp, a, a, 0x10);
    asm volatile("vmovdqa (%[a]), %%ymm13; vpclmulqdq $0x10, %%ymm13, %%ymm13, %%ymm13; vmovdqa %%ymm13, (%[o]); vzeroupper"
                 : : [a]"r"(a), [o]"r"(got) : "ymm13", "memory");
    check_bytes("vpclmul.256.all_same", got, exp, 32);

    ref_clmul_128(exp, a, b, 0x11);
    for (int i = 16; i < 32; i++) exp[i] = 0;
    asm volatile("vmovdqa (%[p]), %%ymm9; vmovdqa (%[a]), %%xmm1; vmovdqa (%[b]), %%xmm2; vpclmulqdq $0x11, %%xmm2, %%xmm1, %%xmm9; vmovdqa %%ymm9, (%[o]); vzeroupper"
                 : : [p]"r"(poison), [a]"r"(a), [b]"r"(b), [o]"r"(got) : "ymm1", "ymm2", "ymm9", "memory");
    check_bytes("vpclmul.128_zext_hi", got, exp, 32);

    /* Illegal 256-bit / non-zero vvvv forms of VAESIMC and VAESKEYGENASSIST MUST #UD (vec 6) */
    check("vaesimc.l1.ud",      call_cpl0_trap(probe_vaesimc_l1, 0), 6ULL);
    check("vaesimc.vvvv.ud",    call_cpl0_trap(probe_vaesimc_vvvv, 0), 6ULL);
    check("vaeskeygen.l1.ud",   call_cpl0_trap(probe_vaeskeygen_l1, 0), 6ULL);
    check("vaeskeygen.vvvv.ud", call_cpl0_trap(probe_vaeskeygen_vvvv, 0), 6ULL);
}

/* ---- Suite 2: ADX, RDSEED, SHA-NI spot checks + fault corners ---- */
static void test_adx_rdseed_shani(void) {
    uint64_t a = 0xFFFFFFFFFFFFFFFFULL, b = 0x8000000000000001ULL;
    uint64_t c = 0x7FFFFFFFFFFFFFFFULL, d = 0x0000000000000002ULL;
    uint64_t fl = 0;
    asm volatile(
        "xor %%eax, %%eax\n" /* CF=0, OF=0, ZF=1, SF=0, PF=1 */
        "adcx %[b], %[a]\n"  /* a = 0x8000000000000000, CF=1, OF=0, ZF=1 */
        "adox %[d], %[c]\n"  /* c = 0x8000000000000001, OF=0, CF=1, ZF=1 */
        "adox %[a], %[c]\n"  /* c = 0x0000000000000001, OF=1, CF=1, ZF=1 */
        "adcx %[d], %[a]\n"  /* a = 0x8000000000000003, CF=0, OF=1, ZF=1 */
        "pushfq; popq %[fl]\n"
        : [a]"+r"(a), [c]"+r"(c), [fl]"=r"(fl)
        : [b]"r"(b), [d]"r"(d)
        : "rax", "cc"
    );
    check("adx.chain.a", a, 0x8000000000000003ULL);
    check("adx.chain.c", c, 0x0000000000000001ULL);
    check("adx.chain.fl", fl & 0x8D5ULL, 0x844ULL); /* OF=1, ZF=1, PF=1, CF=0, SF=0, AF=0 */
    check("adx.f2.ud", call_cpl0_trap(probe_adx_f2, 0), 6ULL);

    /* RDSEED flag semantics (16/32/64b) */
    uint64_t r64 = 0, fl64 = 0, fl32 = 0, fl16 = 0;
    uint32_t r32 = 0;
    uint16_t r16 = 0;
    asm volatile("rdseed %[r]; pushfq; popq %[f]" : [r]"=r"(r64), [f]"=r"(fl64) : : "cc");
    asm volatile("rdseed %[r]; pushfq; popq %[f]" : [r]"=r"(r32), [f]"=r"(fl32) : : "cc");
    asm volatile("rdseed %[r]; pushfq; popq %[f]" : [r]"=r"(r16), [f]"=r"(fl16) : : "cc");
    check("rdseed64.fl", fl64 & 0x8D5ULL, 1ULL);
    check("rdseed32.fl", fl32 & 0x8D5ULL, 1ULL);
    check("rdseed16.fl", fl16 & 0x8D5ULL, 1ULL);
    (void)r64; (void)r32; (void)r16;

    /* SHA-NI all 7 instructions (deterministic differential cross-check) */
    uint32_t s_a[4] __attribute__((aligned(16))) = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u };
    uint32_t s_b[4] __attribute__((aligned(16))) = { 0x01234567u, 0x89ABCDEFu, 0xFEDCBA98u, 0x76543210u };
    uint32_t s_k[4] __attribute__((aligned(16))) = { 0x428A2F98u, 0x71374491u, 0xB5C0FBCFu, 0xE9B5DBA5u };
    uint32_t s_out[4] __attribute__((aligned(16)));
    asm volatile(
        "movdqa (%[a]), %%xmm1; movdqa (%[b]), %%xmm2\n"
        "sha1msg1 %%xmm2, %%xmm1\n"
        "sha1msg2 %%xmm2, %%xmm1\n"
        "sha1nexte %%xmm1, %%xmm2\n"
        "sha1rnds4 $0, %%xmm2, %%xmm1\n"
        "sha1rnds4 $1, %%xmm2, %%xmm1\n"
        "sha1rnds4 $2, %%xmm2, %%xmm1\n"
        "sha1rnds4 $3, %%xmm2, %%xmm1\n"
        "movdqa %%xmm1, (%[o])\n"
        : : [a]"r"(s_a), [b]"r"(s_b), [o]"r"(s_out) : "xmm1", "xmm2", "memory"
    );
    for (int i = 0; i < 4; i++) mix64(s_out[i]);
    asm volatile(
        "movdqa (%[k]), %%xmm0; movdqa (%[a]), %%xmm1; movdqa (%[b]), %%xmm2\n"
        "sha256msg1 %%xmm2, %%xmm1\n"
        "sha256msg2 %%xmm2, %%xmm1\n"
        "sha256rnds2 %%xmm0, %%xmm2, %%xmm1\n"
        "sha256rnds2 %%xmm0, %%xmm1, %%xmm0\n" /* xmm0 dst alias */
        "pxor %%xmm1, %%xmm0\n"
        "movdqa %%xmm0, (%[o])\n"
        : : [k]"r"(s_k), [a]"r"(s_a), [b]"r"(s_b), [o]"r"(s_out) : "xmm0", "xmm1", "xmm2", "memory"
    );
    for (int i = 0; i < 4; i++) mix64(s_out[i]);

    /* SHA-NI unaligned memory operand MUST #GP(0) per Intel SDM */
    uint8_t buf[32] __attribute__((aligned(16)));
    for (int i = 0; i < 32; i++) buf[i] = (uint8_t)i;
    check_sdm("shani.unaligned.gp", call_cpl0_trap(probe_shani_unaligned, (uint64_t)(buf + 4)), 13ULL);
    check_sdm("shani.unaligned.err", trap_err, 0ULL);
}

/* ---- Suite 3: RDPID ---- */
static void test_rdpid(void) {
    struct { uint32_t msr, pad; uint64_t val; } w = { 0xC0000103u, 0, 0x1234ABCDULL };
    check("rdpid.wrmsr_aux", call_cpl0_trap(probe_wrmsr, (uint64_t)&w), 0ULL);

    check("rdpid.cpl0.ok", call_cpl0_trap(probe_rdpid_rax, 0), 0ULL);
    check("rdpid.cpl0.val", trap_ret, 0x000000001234ABCDULL);

    check("rdpid.rexw.ok", call_cpl0_trap(probe_rdpid_rexw, 0), 0ULL);
    check("rdpid.rexw.val", trap_ret, 0x000000001234ABCDULL);

    check("rdpid.r12.ok", call_cpl0_trap(probe_rdpid_r12, 0), 0ULL);
    check("rdpid.r12.val", trap_ret, 0x000000001234ABCDULL);

    /* Set CR4.TSD (bit 2): RDPID MUST still succeed at CPL 3 */
    uint64_t cr4_orig = 0;
    asm volatile("mov %%cr4, %0" : "=r"(cr4_orig));
    asm volatile("mov %0, %%cr4" : : "r"(cr4_orig | (1ULL << 2)) : "memory");
    check("rdpid.cpl3_tsd.ok", call_cpl3_trap(probe_rdpid_rax, 0), 0ULL);
    check("rdpid.cpl3_tsd.val", trap_ret, 0x000000001234ABCDULL);
    check("rdpid.cpl3_rexw.ok", call_cpl3_trap(probe_rdpid_rexw, 0), 0ULL);
    check("rdpid.cpl3_rexw.val", trap_ret, 0x000000001234ABCDULL);
    asm volatile("mov %0, %%cr4" : : "r"(cr4_orig) : "memory");

    /* Illegal prefixes MUST raise #UD (vec 6) */
    check("rdpid.66.ud", call_cpl0_trap(probe_rdpid_66, 0), 6ULL);
    check("rdpid.f2.ud", call_cpl0_trap(probe_rdpid_f2, 0), 6ULL);
}

/* ---- Suite 4: SERIALIZE & WBNOINVD ---- */
static void test_serialize_wbnoinvd(void) {
    /* SERIALIZE at CPL 0 and CPL 3 + legal REX + flag/register preservation */
    check("serialize.cpl0",      call_cpl0_trap(probe_serialize_plain, 0x1122334455667788ULL), 0ULL);
    check("serialize.cpl0.arg",  trap_ret, 0x1122334455667788ULL);
    check("serialize.cpl3",      call_cpl3_trap(probe_serialize_plain, 0x8877665544332211ULL), 0ULL);
    check("serialize.cpl3.arg",  trap_ret, 0x8877665544332211ULL);
    check("serialize.rexw",      call_cpl0_trap(probe_serialize_rexw, 0xCAFEBABE00000001ULL), 0ULL);
    check("serialize.rexw.arg",  trap_ret, 0xCAFEBABE00000001ULL);
    check("serialize.rexb",      call_cpl3_trap(probe_serialize_rexb, 0xCAFEBABE00000002ULL), 0ULL);
    check("serialize.rexb.arg",  trap_ret, 0xCAFEBABE00000002ULL);

    uint64_t fl_before = 0, fl_after = 0;
    asm volatile(
        "mov $0x7fffffffffffffff, %%rax\n"
        "add $1, %%rax\n" /* OF=1, SF=1, AF=1, PF=1, ZF=0, CF=0 */
        "pushfq; popq %[b]\n"
        ".byte 0x0f, 0x01, 0xe8\n"
        "pushfq; popq %[a]\n"
        : [b]"=r"(fl_before), [a]"=r"(fl_after) : : "rax", "cc"
    );
    check("serialize.flags", fl_after & 0x8D5ULL, fl_before & 0x8D5ULL);

    /* Illegal prefixes MUST #UD */
    check("serialize.66.ud",   call_cpl0_trap(probe_serialize_66, 0), 6ULL);
    check("serialize.f2.ud",   call_cpl0_trap(probe_serialize_f2, 0), 6ULL);
    check("serialize.f3.ud",   call_cpl0_trap(probe_serialize_f3, 0), 6ULL);
    check("serialize.lock.ud", call_cpl0_trap(probe_serialize_lock, 0), 6ULL);

    /* WBNOINVD: CPL 0 succeeds, CPL 3 raises #GP(0) per Intel SDM */
    check("wbnoinvd.cpl0",         call_cpl0_trap(probe_wbnoinvd, 0), 0ULL);
    check_sdm("wbnoinvd.cpl3.gp",  call_cpl3_trap(probe_wbnoinvd, 0), 13ULL);
    check_sdm("wbnoinvd.cpl3.err", trap_err, 0ULL);
}

/* ---- Suite 5: CLFLUSHOPT & CLWB ---- */
static void test_clflushopt_clwb(void) {
    /* RW and RO pages succeed at CPL 0 and CPL 3 */
    check("clflushopt.rw.cpl0", call_cpl0_trap(probe_clflushopt, VA_RW), 0ULL);
    check("clflushopt.ro.cpl0", call_cpl0_trap(probe_clflushopt, VA_RO), 0ULL);
    check("clflushopt.rw.cpl3", call_cpl3_trap(probe_clflushopt, VA_RW), 0ULL);
    check("clflushopt.ro.cpl3", call_cpl3_trap(probe_clflushopt, VA_RO), 0ULL);
    check("clwb.rw.cpl0",       call_cpl0_trap(probe_clwb, VA_RW), 0ULL);
    check("clwb.ro.cpl0",       call_cpl0_trap(probe_clwb, VA_RO), 0ULL);
    check("clwb.rw.cpl3",       call_cpl3_trap(probe_clwb, VA_RW), 0ULL);
    check("clwb.ro.cpl3",       call_cpl3_trap(probe_clwb, VA_RO), 0ULL);

    /* Unmapped page -> #PF (read, not-present) per Intel SDM */
    check_sdm("clflushopt.unmap.pf",  call_cpl0_trap(probe_clflushopt, VA_UNMAPPED), 14ULL);
    check_sdm("clflushopt.unmap.cr2", trap_cr2, VA_UNMAPPED);
    check_sdm("clflushopt.unmap.err", trap_err & 7ULL, 0ULL);
    check_sdm("clwb.unmap.pf",        call_cpl3_trap(probe_clwb, VA_UNMAPPED), 14ULL);
    check_sdm("clwb.unmap.cr2",       trap_cr2, VA_UNMAPPED);
    check_sdm("clwb.unmap.err",       trap_err & 7ULL, 4ULL); /* User, read, not-present */

    /* Supervisor-only page from CPL 3 -> #PF (P=1, W=0, U=1 -> 5) per Intel SDM */
    check_sdm("clflushopt.sup.pf",  call_cpl3_trap(probe_clflushopt, VA_SUP), 14ULL);
    check_sdm("clflushopt.sup.cr2", trap_cr2, VA_SUP);
    check_sdm("clflushopt.sup.err", trap_err & 7ULL, 5ULL);
    check_sdm("clwb.sup.pf",        call_cpl3_trap(probe_clwb, VA_SUP), 14ULL);
    check_sdm("clwb.sup.cr2",       trap_cr2, VA_SUP);
    check_sdm("clwb.sup.err",       trap_err & 7ULL, 5ULL);

    /* Non-canonical address -> #GP(0) per Intel SDM */
    check_sdm("clflushopt.noncanon.gp",  call_cpl0_trap(probe_clflushopt, 0x0000800000000000ULL), 13ULL);
    check_sdm("clflushopt.noncanon.err", trap_err, 0ULL);
    check_sdm("clwb.noncanon.gp",        call_cpl3_trap(probe_clwb, 0x0000800000000000ULL), 13ULL);
    check_sdm("clwb.noncanon.err",       trap_err, 0ULL);

    /* Illegal mod==3 and LOCK -> #UD */
    check("clflushopt.reg.ud",  call_cpl0_trap(probe_clflushopt_reg, 0), 6ULL);
    check("clwb.reg.ud",        call_cpl0_trap(probe_clwb_reg, 0), 6ULL);
    check("clflushopt.lock.ud", call_cpl0_trap(probe_clflushopt_lock, VA_RW), 6ULL);
    check("clwb.lock.ud",       call_cpl0_trap(probe_clwb_lock, VA_RW), 6ULL);
}

/* ---- Suite 6: UMIP (CR4[11]) across all 5 protected instructions ---- */
static void fill_sentinel(uint8_t *p, int n, uint8_t v) {
    for (int i = 0; i < n; i++) p[i] = v;
}
static uint64_t all_equal(const uint8_t *p, int n, uint8_t v) {
    for (int i = 0; i < n; i++) if (p[i] != v) return 0ULL;
    return 1ULL;
}

static void test_umip(void) {
    uint8_t *u_buf = (uint8_t *)VA_RW;
    uint64_t cr4_orig = 0;
    asm volatile("mov %%cr4, %0" : "=r"(cr4_orig));

    /* Ensure UMIP=0: all 5 instructions succeed at CPL 3 */
    asm volatile("mov %0, %%cr4" : : "r"(cr4_orig & ~(1ULL << 11)) : "memory");
    fill_sentinel(u_buf, 16, 0x5Au);
    check("umip0.sgdt.cpl3", call_cpl3_trap(probe_sgdt, VA_RW), 0ULL);
    check("umip0.sgdt.mut",  all_equal(u_buf, 10, 0x5Au), 0ULL);

    fill_sentinel(u_buf, 16, 0x5Au);
    check("umip0.sidt.cpl3", call_cpl3_trap(probe_sidt, VA_RW), 0ULL);
    check("umip0.sidt.mut",  all_equal(u_buf, 10, 0x5Au), 0ULL);

    fill_sentinel(u_buf, 16, 0x5Au);
    check("umip0.sldt_m.cpl3", call_cpl3_trap(probe_sldt_mem, VA_RW), 0ULL);
    check("umip0.sldt_m.val",  *(uint16_t *)u_buf, 0ULL);
    check("umip0.sldt_r.cpl3", call_cpl3_trap(probe_sldt_reg, 0), 0ULL);
    check("umip0.sldt_r.val",  trap_ret & 0xFFFFULL, 0ULL);

    fill_sentinel(u_buf, 16, 0x5Au);
    check("umip0.str_m.cpl3",  call_cpl3_trap(probe_str_mem, VA_RW), 0ULL);
    check("umip0.str_m.val",   *(uint16_t *)u_buf, 0x28ULL);
    check("umip0.str_r.cpl3",  call_cpl3_trap(probe_str_reg, 0), 0ULL);
    check("umip0.str_r.val",   trap_ret & 0xFFFFULL, 0x28ULL);

    fill_sentinel(u_buf, 16, 0x5Au);
    check("umip0.smsw_m.cpl3", call_cpl3_trap(probe_smsw_mem, VA_RW), 0ULL);
    check("umip0.smsw_m.pe",   (*(uint16_t *)u_buf) & 1ULL, 1ULL);
    check("umip0.smsw_r.cpl3", call_cpl3_trap(probe_smsw_reg, 0), 0ULL);
    check("umip0.smsw_r.pe",   trap_ret & 1ULL, 1ULL);

    /* Enable CR4.UMIP (bit 11): CPL 3 MUST #GP(0) and leave destination untouched */
    asm volatile("mov %0, %%cr4" : : "r"(cr4_orig | (1ULL << 11)) : "memory");

    fill_sentinel(u_buf, 16, 0xA5u);
    check("umip1.sgdt.gp",      call_cpl3_trap(probe_sgdt, VA_RW), 13ULL);
    check("umip1.sgdt.err",     trap_err, 0ULL);
    check("umip1.sgdt.untouch", all_equal(u_buf, 16, 0xA5u), 1ULL);

    fill_sentinel(u_buf, 16, 0xA5u);
    check("umip1.sidt.gp",      call_cpl3_trap(probe_sidt, VA_RW), 13ULL);
    check("umip1.sidt.err",     trap_err, 0ULL);
    check("umip1.sidt.untouch", all_equal(u_buf, 16, 0xA5u), 1ULL);

    fill_sentinel(u_buf, 16, 0xA5u);
    check("umip1.sldt_m.gp",      call_cpl3_trap(probe_sldt_mem, VA_RW), 13ULL);
    check("umip1.sldt_m.err",     trap_err, 0ULL);
    check("umip1.sldt_m.untouch", all_equal(u_buf, 16, 0xA5u), 1ULL);
    check("umip1.sldt_r.gp",      call_cpl3_trap(probe_sldt_reg, 0), 13ULL);
    check("umip1.sldt_r.err",     trap_err, 0ULL);

    fill_sentinel(u_buf, 16, 0xA5u);
    check("umip1.str_m.gp",      call_cpl3_trap(probe_str_mem, VA_RW), 13ULL);
    check("umip1.str_m.err",     trap_err, 0ULL);
    check("umip1.str_m.untouch", all_equal(u_buf, 16, 0xA5u), 1ULL);
    check("umip1.str_r.gp",      call_cpl3_trap(probe_str_reg, 0), 13ULL);
    check("umip1.str_r.err",     trap_err, 0ULL);

    fill_sentinel(u_buf, 16, 0xA5u);
    check("umip1.smsw_m.gp",      call_cpl3_trap(probe_smsw_mem, VA_RW), 13ULL);
    check("umip1.smsw_m.err",     trap_err, 0ULL);
    check("umip1.smsw_m.untouch", all_equal(u_buf, 16, 0xA5u), 1ULL);
    check("umip1.smsw_r.gp",      call_cpl3_trap(probe_smsw_reg, 0), 13ULL);
    check("umip1.smsw_r.err",     trap_err, 0ULL);

    /* CPL 0 with UMIP=1 MUST still succeed for all 5 */
    check("umip1.sgdt.cpl0",   call_cpl0_trap(probe_sgdt, VA_RW), 0ULL);
    check("umip1.sidt.cpl0",   call_cpl0_trap(probe_sidt, VA_RW), 0ULL);
    check("umip1.sldt.cpl0",   call_cpl0_trap(probe_sldt_reg, 0), 0ULL);
    check("umip1.str.cpl0",    call_cpl0_trap(probe_str_reg, 0), 0ULL);
    check("umip1.smsw.cpl0",   call_cpl0_trap(probe_smsw_reg, 0), 0ULL);

    asm volatile("mov %0, %%cr4" : : "r"(cr4_orig) : "memory");
}

/* ---- Suite 7: IA32_ARCH_CAPABILITIES (0x10A), SPEC_CTRL (0x48), PRED_CMD (0x49) ---- */
static void test_spec_msrs(void) {
    /* Expected non-vulnerability bits set on -cpu:
     * RDCL_NO(0), IBRS_ALL(1), SKIP_L1DFL(3), SSB_NO(4), MDS_NO(5), PSCHANGE_MC_NO(6),
     * TAA_NO(8), SBDR_SSDP_NO(13), FBSDP_NO(14), PSDP_NO(15), BHI_NO(20),
     * PBRSB_NO(24), GDS_NO(26), RFDS_NO(27) = 0x0D10E17B. */
    const uint64_t want_arch = 0x0D10E17BULL;
    check("arch_cap.rdmsr.ok", call_cpl0_trap(probe_rdmsr, 0x10Au), 0ULL);
    check("arch_cap.bits",     trap_ret & want_arch, want_arch);
    check("arch_cap.no_rsba",  (trap_ret >> 2) & 1ULL, 0ULL);

    struct { uint32_t msr, pad; uint64_t val; } w = { 0x10Au, 0, 0 };
    check("arch_cap.wrmsr.gp",  call_cpl0_trap(probe_wrmsr, (uint64_t)&w), 13ULL);
    check("arch_cap.wrmsr.err", trap_err, 0ULL);

    /* IA32_SPEC_CTRL (0x48): valid values 0, 1, 7, 0x407 roundtrip; reserved bits #GP(0) */
    static const uint64_t valid_sc[] = { 0x001ULL, 0x007ULL, 0x407ULL, 0x000ULL };
    for (int i = 0; i < 4; i++) {
        w.msr = 0x48u; w.val = valid_sc[i];
        check("spec_ctrl.wr.ok", call_cpl0_trap(probe_wrmsr, (uint64_t)&w), 0ULL);
        check("spec_ctrl.rd.ok", call_cpl0_trap(probe_rdmsr, 0x48u), 0ULL);
        check("spec_ctrl.val",   trap_ret, valid_sc[i]);
    }
    static const uint64_t bad_sc[] = { 0x008ULL, 0x800ULL, (1ULL << 32) };
    for (int i = 0; i < 3; i++) {
        w.msr = 0x48u; w.val = bad_sc[i];
        check("spec_ctrl.bad.gp",  call_cpl0_trap(probe_wrmsr, (uint64_t)&w), 13ULL);
        check("spec_ctrl.bad.err", trap_err, 0ULL);
    }

    /* IA32_PRED_CMD (0x49): write-only (bit 0 IBPB ok, bit 1 #GP(0), RDMSR #GP(0)) */
    w.msr = 0x49u; w.val = 1ULL;
    check("pred_cmd.wr1.ok",   call_cpl0_trap(probe_wrmsr, (uint64_t)&w), 0ULL);
    w.msr = 0x49u; w.val = 2ULL;
    check("pred_cmd.wr2.gp",   call_cpl0_trap(probe_wrmsr, (uint64_t)&w), 13ULL);
    check("pred_cmd.wr2.err",  trap_err, 0ULL);
    check("pred_cmd.rd.gp",    call_cpl0_trap(probe_rdmsr, 0x49u), 13ULL);
    check("pred_cmd.rd.err",   trap_err, 0ULL);

    /* CPL 3 access to all three MSRs MUST #GP(0) */
    check("arch_cap.cpl3.gp",  call_cpl3_trap(probe_rdmsr, 0x10Au), 13ULL);
    check("spec_ctrl.cpl3.gp", call_cpl3_trap(probe_rdmsr, 0x48u), 13ULL);
    check("pred_cmd.cpl3.gp",  call_cpl3_trap(probe_rdmsr, 0x49u), 13ULL);
}

/* ---- Suite 8: XGETBV1 (ECX=0/1, RFLAGS preservation, high-32b RCX, invalid ECX #GP(0)) ---- */
static void test_xgetbv1(void) {
    /* Constant ECX=0 and ECX=1 with explicit RFLAGS preservation across two distinct flag sets */
    uint32_t lo = 0, hi = 0;
    uint64_t fl_before = 0, fl_after = 0;

    asm volatile(
        "mov $0x7fffffffffffffff, %%r8\n"
        "add $1, %%r8\n" /* OF=1, SF=1, AF=1, PF=1, ZF=0, CF=0 */
        "pushfq; popq %[b]\n"
        "mov $0, %%ecx\n" /* MOV does not alter flags */
        "xgetbv\n"
        "pushfq; popq %[a]\n"
        : "=&a"(lo), "=&d"(hi), [b]"=&r"(fl_before), [a]"=&r"(fl_after)
        : : "rcx", "r8", "cc"
    );
    check("xgetbv.c0.val", ((uint64_t)hi << 32) | lo, 7ULL);
    check("xgetbv.c0.fl1", fl_after & 0x8D5ULL, fl_before & 0x8D5ULL);

    asm volatile(
        "mov $0x7fffffffffffffff, %%r8\n"
        "add $1, %%r8\n" /* OF=1, SF=1, AF=1, PF=1, ZF=0, CF=0 */
        "pushfq; popq %[b]\n"
        "mov $1, %%ecx\n"
        "xgetbv\n"
        "pushfq; popq %[a]\n"
        : "=&a"(lo), "=&d"(hi), [b]"=&r"(fl_before), [a]"=&r"(fl_after)
        : : "rcx", "r8", "cc"
    );
    check("xgetbv.c1.val", ((uint64_t)hi << 32) | lo, 7ULL);
    check("xgetbv.c1.fl1", fl_after & 0x8D5ULL, fl_before & 0x8D5ULL);

    asm volatile(
        "xor %%r8, %%r8\n" /* ZF=1, PF=1, OF=0, SF=0, AF=0 */
        "stc\n"            /* CF=1 */
        "pushfq; popq %[b]\n"
        "mov $1, %%ecx\n"
        "xgetbv\n"
        "pushfq; popq %[a]\n"
        : "=&a"(lo), "=&d"(hi), [b]"=&r"(fl_before), [a]"=&r"(fl_after)
        : : "rcx", "r8", "cc"
    );
    check("xgetbv.c1.val2", ((uint64_t)hi << 32) | lo, 7ULL);
    check("xgetbv.c1.fl2", fl_after & 0x8D5ULL, fl_before & 0x8D5ULL);

    /* Runtime-dynamic ECX=0, ECX=1, and RCX with non-zero upper 32 bits */
    volatile uint64_t dyn_rcx[3] = { 0ULL, 1ULL, 0xDEADBEEF00000001ULL };
    for (int i = 0; i < 3; i++) {
        uint64_t rcx_in = dyn_rcx[i];
        asm volatile(
            "mov $0x7fffffffffffffff, %%r8\n"
            "add $1, %%r8\n"
            "pushfq; popq %[b]\n"
            "xgetbv\n"
            "pushfq; popq %[a]\n"
            : "=&a"(lo), "=&d"(hi), [b]"=&r"(fl_before), [a]"=&r"(fl_after)
            : "c"(rcx_in)
            : "r8", "cc"
        );
        check("xgetbv.dyn.val", ((uint64_t)hi << 32) | lo, 7ULL);
        check("xgetbv.dyn.fl1", fl_after & 0x8D5ULL, fl_before & 0x8D5ULL);

        asm volatile(
            "xor %%r8, %%r8\n"
            "stc\n"
            "pushfq; popq %[b]\n"
            "xgetbv\n"
            "pushfq; popq %[a]\n"
            : "=&a"(lo), "=&d"(hi), [b]"=&r"(fl_before), [a]"=&r"(fl_after)
            : "c"(rcx_in)
            : "r8", "cc"
        );
        check("xgetbv.dyn.fl2", fl_after & 0x8D5ULL, fl_before & 0x8D5ULL);
    }

    /* CPL 3 XGETBV(ECX=1) succeeds; ECX=2 and 0xFFFFFFFF raise #GP(0) at CPL 0 and CPL 3 */
    check("xgetbv.cpl3.c1.ok",  call_cpl3_trap(probe_xgetbv, 0xDEADBEEF00000001ULL), 0ULL);
    check("xgetbv.cpl3.c1.val", trap_ret, 7ULL);
    check("xgetbv.c2.gp",       call_cpl0_trap(probe_xgetbv, 2ULL), 13ULL);
    check("xgetbv.c2.err",      trap_err, 0ULL);
    check("xgetbv.cmax.gp",     call_cpl0_trap(probe_xgetbv, 0xFFFFFFFFULL), 13ULL);
    check("xgetbv.cmax.err",    trap_err, 0ULL);
    check("xgetbv.cpl3.c2.gp",  call_cpl3_trap(probe_xgetbv, 2ULL), 13ULL);
    check("xgetbv.cpl3.c2.err", trap_err, 0ULL);
}

int run_tests(void) {
    uint32_t eax, ebx, ecx, edx;
    asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(7), "c"(0));
    puts("\nCPUID7_0="); put_hex32(ebx); putc(':'); put_hex32(ecx); putc(':'); put_hex32(edx); putc('\n');
    check("cpuid.rdseed",     (ebx >> 18) & 1u, 1u);
    check("cpuid.adx",        (ebx >> 19) & 1u, 1u);
    check("cpuid.clflushopt", (ebx >> 23) & 1u, 1u);
    check("cpuid.clwb",       (ebx >> 24) & 1u, 1u);
    check("cpuid.shani",      (ebx >> 29) & 1u, 1u);
    check("cpuid.umip",       (ecx >> 2)  & 1u, 1u);
    check("cpuid.vaes",       (ecx >> 9)  & 1u, 1u);
    check("cpuid.vpclmulqdq", (ecx >> 10) & 1u, 1u);
    check("cpuid.rdpid",      (ecx >> 22) & 1u, 1u);
    check("cpuid.serialize",  (edx >> 14) & 1u, 1u);
    check("cpuid.spec_ctrl",  (edx >> 26) & 1u, 1u);
    check("cpuid.arch_cap",   (edx >> 29) & 1u, 1u);

    asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(7), "c"(1));
    check("cpuid.fzrm", (eax >> 10) & 1u, 1u);

    asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000008u), "c"(0));
    check("cpuid.wbnoinvd", (ebx >> 9) & 1u, 1u);

    asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x0Du), "c"(1));
    check("cpuid.xgetbv1", (eax >> 2) & 1u, 1u);

    test_vaes_vpclmul();
    test_adx_rdseed_shani();
    test_rdpid();
    test_serialize_wbnoinvd();
    test_clflushopt_clwb();
    test_umip();
    test_spec_msrs();
    test_xgetbv1();

    puts("HASH="); put_hex64(fnv_hash); putc('\n');
    puts("FAILS="); put_hex32((uint32_t)fails); putc('\n');
    puts("SDM_FAILS="); put_hex32((uint32_t)sdm_fails); putc('\n');
    return fails ? 1 : 0;
}
"""

LINKER_LD = r"""
ENTRY(_start)
SECTIONS {
    . = 0x100000;
    .text : { *(.text.boot) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    _edata = .;
    .bss : { *(.bss*) }
    _ebss = .;
}
"""

# Intentional TCG fallbacks strictly limited to:
# - SMSW (decoded to TCG)
# - Negative #UD probes (monitor routes SVC_UD -> FB_UD in hybrid mode so TCG resolves #UD)
# - Illegal mod==3 0x66 0x0F 0xAE register-form negative #UD probes
# - Final HLT after isa-debug-exit
ALLOWED_TALLY_FALLBACKS = {
    "smsw, lmsw",
    "unsupported 0F 01 register form",
    "0F AE with a mandatory prefix",
    "unknown opcode: #UD or a feature only TCG has",
    "hlt",
}
EXPECTED_UD_FALLBACK_COUNT = 13


def build_kernel(tmpdir: Path) -> Path:
    boot_s = tmpdir / "boot.S"
    test_c = tmpdir / "test.c"
    ld_file = tmpdir / "kernel.ld"
    boot_o = tmpdir / "boot.o"
    test_o = tmpdir / "test.o"
    elf = tmpdir / "kernel.elf"
    boot_s.write_text(BOOT_ASM)
    test_c.write_text(TEST_C)
    ld_file.write_text(LINKER_LD)
    subprocess.run(["clang", "-target", "x86_64-unknown-none-elf", "-c", str(boot_s), "-o", str(boot_o)], check=True)
    subprocess.run([
        "clang", "-target", "x86_64-unknown-none-elf", "-march=haswell",
        "-madx", "-msha", "-mrdseed", "-mvaes", "-mvpclmulqdq",
        "-mrdpid", "-mclflushopt", "-mclwb", "-mserialize", "-mwbnoinvd",
        "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-mno-red-zone", "-fPIE",
        "-c", str(test_c), "-o", str(test_o),
    ], check=True)
    subprocess.run(["ld.lld", "-T", str(ld_file), "-nostdlib", str(boot_o), str(test_o), "-o", str(elf)], check=True)
    return elf


def check_tally(tally_path: Path, label: str):
    if not tally_path.exists():
        print(f"ERROR [{label}]: LC_HVDBT_TALLY file was not created at {tally_path}")
        sys.exit(1)
    text = tally_path.read_text(errors="replace")
    unexpected = []
    in_fb = False
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("== stops and fallbacks"):
            in_fb = True
            continue
        if in_fb:
            if not s or s.startswith("=="):
                in_fb = False
                continue
            m = re.match(r"^(\d+)\s+([0-9.]+)\s+(.+)$", s)
            if not m:
                continue
            reason = m.group(3).strip()
            cnt = int(m.group(1))
            if reason == "unknown opcode: #UD or a feature only TCG has":
                if cnt != EXPECTED_UD_FALLBACK_COUNT:
                    unexpected.append(f"{s} (expected exactly {EXPECTED_UD_FALLBACK_COUNT} intentional #UD probes)")
                continue
            if reason not in ALLOWED_TALLY_FALLBACKS and not any(reason.startswith(a) for a in ALLOWED_TALLY_FALLBACKS):
                unexpected.append(s)
    if unexpected:
        print(f"ERROR [{label}]: unexpected HVDBT fallbacks in tally ({tally_path}):")
        for u in unexpected:
            print(f"  - {u}")
        sys.exit(1)


def run_mode(qemu: Path, bios: Path, elf: Path, label: str, extra_env: dict, tally_path: Path | None = None, expect_no_tcg_warn: bool = True):
    env = os.environ.copy()
    env.pop("LC_HVDBT_TALLY", None)
    env.update(extra_env)
    if tally_path is not None:
        env["LC_HVDBT_TALLY"] = str(tally_path)
    cmd = [
        str(qemu), "-L", str(bios),
        "-machine", "pc", "-accel", "tcg,thread=multi",
        "-cpu", CPU_MODEL, "-m", "128M",
        "-nographic", "-serial", "stdio", "-monitor", "none",
        "-no-reboot",
        "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04",
        "-kernel", str(elf),
    ]
    res = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=30)
    kv = {}
    for line in res.stdout.splitlines():
        if "=" in line:
            k, v = line.strip().split("=", 1)
            kv[k] = v
        elif line.strip().startswith("FAIL "):
            print(f"  [{label}] {line.strip()}")
    if expect_no_tcg_warn and "warning: TCG doesn't support requested feature" in res.stderr:
        print(f"ERROR [{label}]: unexpected QEMU TCG feature warning:\n{res.stderr}")
        sys.exit(1)
    took_over = "hvdbt: the engine takes over" in res.stderr
    print(f"[{label:18s}] rc={res.returncode} hvdbt={int(took_over)} cpuid7_0={kv.get('CPUID7_0')} hash={kv.get('HASH')} fails={kv.get('FAILS')} sdm_fails={kv.get('SDM_FAILS')}")
    if kv.get("FAILS") != "00000000":
        print(res.stdout)
        print(res.stderr)
        sys.exit(1)
    if extra_env.get("LC_HVDBT") == "1":
        if not took_over:
            print(f"ERROR: HVDBT did not take over in {label}!\n{res.stderr}")
            sys.exit(1)
        if kv.get("SDM_FAILS") != "00000000":
            print(f"ERROR [{label}]: strict SDM fault check failed (sdm_fails={kv.get('SDM_FAILS')})!\n{res.stdout}")
            sys.exit(1)
        if tally_path is not None:
            check_tally(tally_path, label)
    return kv


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", type=Path, default=DEFAULT_QEMU)
    ap.add_argument("--bios", type=Path, default=DEFAULT_BIOS)
    args = ap.parse_args()
    if not args.qemu.exists():
        sys.exit(f"QEMU binary not found: {args.qemu}")

    with tempfile.TemporaryDirectory(prefix="hvdbt-modern-isa-") as td:
        tmp = Path(td)
        elf = build_kernel(tmp)
        tally_path = tmp / "hvdbt-tally.txt"
        tcg = run_mode(args.qemu, args.bios, elf, "TCG", {"LC_HVDBT": "0"})
        hv_m2 = run_mode(args.qemu, args.bios, elf, "HVDBT+I8MM", {"LC_HVDBT": "1", "LC_HVDBT_NO_I8MM": "0"}, tally_path=tally_path)
        hv_m1 = run_mode(args.qemu, args.bios, elf, "HVDBT+M1-fallback", {"LC_HVDBT": "1", "LC_HVDBT_NO_I8MM": "1"})

        assert tcg.get("CPUID7_0") is not None, "missing CPUID7_0 output"
        tcg_b, tcg_c, tcg_d = tcg["CPUID7_0"].split(":")
        m2_b, m2_c, m2_d = hv_m2["CPUID7_0"].split(":")
        m1_b, m1_c, _ = hv_m1["CPUID7_0"].split(":")
        assert tcg_b == m2_b == m1_b and tcg_c == m2_c == m1_c, f"CPUID7_0 EBX/ECX mismatch: {tcg['CPUID7_0']} vs {hv_m2['CPUID7_0']}"
        # HVDBT auto-ORs STIBP|SSBD (0x88000000) in cpu.c; all other EDX bits must match TCG identically.
        assert (int(m2_d, 16) & ~0x88000000) == int(tcg_d, 16), f"CPUID7_0 EDX mismatch: {m2_d} vs {tcg_d}"
        assert hv_m2["CPUID7_0"] == hv_m1["CPUID7_0"], f"HVDBT M2 vs M1 CPUID7_0 mismatch: {hv_m2['CPUID7_0']} vs {hv_m1['CPUID7_0']}"
        assert tcg["HASH"] == hv_m2["HASH"], f"TCG vs HVDBT+I8MM mismatch: {tcg['HASH']} != {hv_m2['HASH']}"
        assert tcg["HASH"] == hv_m1["HASH"], f"TCG vs HVDBT+M1 mismatch: {tcg['HASH']} != {hv_m1['HASH']}"
        print(f"PASS: 0 bit differences across TCG, HVDBT+I8MM, and HVDBT+M1-fallback (hvdbt_sdm_fails=0, tally=clean, hash={tcg['HASH']})")


if __name__ == "__main__":
    main()
