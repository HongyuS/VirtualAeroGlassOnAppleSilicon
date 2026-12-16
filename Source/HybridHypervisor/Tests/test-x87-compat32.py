#!/usr/bin/env python3
"""Standalone 32-bit compatibility-mode x87 differential fuzz test.

Ported from samhenrigold@72a9bbbaa5 without modifying Tests/x86/compat/* or
changing run-all.sh's recorded TCG transcript hash. Builds a temporary compat
kernel image containing the 104 32-bit x87 arithmetic forms (D8/DC/DE register
forms C0..CF & E0..EF, plus D8/DC memory forms /0, /1, /4, /5) with x87 state
loading/saving (fuzz_load_x87 / fuzz_save_x87), then compares:
  1. engine-run --kernel (VAG_X87_MODE=accurate) vs QEMU LC_HVDBT=1 (VAG_X87_MODE=accurate)
  2. engine-run --kernel (VAG_X87_MODE=balanced) vs QEMU LC_HVDBT=1 (VAG_X87_MODE=balanced)

Usage:
  python3 Source/HybridHypervisor/Tests/test-x87-compat32.py [--no-qemu] [--qemu PATH]
"""
import argparse
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
HV_ROOT = os.path.abspath(os.path.join(HERE, ".."))
REPO_ROOT = os.path.abspath(os.path.join(HV_ROOT, "..", ".."))
X86_DIR = os.path.join(HERE, "x86")
COMPAT_DIR = os.path.join(X86_DIR, "compat")
IMAGES_DIR = os.path.join(HV_ROOT, ".build", "images")
ENGINE = os.path.join(HV_ROOT, ".build", "release", "engine-run")

# 32-bit x87 arithmetic forms from samhenrigold@72a9bbbaa5 (104 forms total).
F_ALL = 1 | 4 | 0x10 | 0x40 | 0x80 | 0x800


def find_qemu(explicit):
    if explicit:
        return explicit
    env_q = os.environ.get("QEMU")
    if env_q and os.path.isfile(env_q) and os.access(env_q, os.X_OK):
        return env_q
    candidates = [
        os.path.join(REPO_ROOT, "Source", "Build", "QEMU-arm64", "qemu-system-x86_64"),
        *sorted(
            glob.glob(os.path.join(REPO_ROOT, "Source", "Build", "AppRuntime-*", "qemu-system-x86_64")),
            key=os.path.getmtime,
            reverse=True,
        ),
    ]
    for p in candidates:
        if os.path.isfile(p) and os.access(p, os.X_OK):
            return p
    return None


def patch_fuzz_support32(src: str) -> str:
    old_globl = ".globl fuzz_load, fuzz_load_fp, fuzz_save, fuzz_call, fuzz_st"
    new_globl = ".globl fuzz_load, fuzz_load_fp, fuzz_load_x87, fuzz_save, fuzz_save_x87, fuzz_call, fuzz_st"
    assert old_globl in src, "unexpected fuzz_support32.s header"
    src = src.replace(old_globl, new_globl, 1)

    old_fp = "fuzz_load_fp:\n"
    x87_load = """// A control word and `depth` registers, the last one loaded ST0, as the 64-bit fuzz has them.
fuzz_load_x87:
    movl $fuzz_x87_in, %eax
    fninit
    fldcw (%eax)
    movzbl 2(%eax), %ecx
    addl $16, %eax
1:
    testl %ecx, %ecx
    jz 2f
    fldt (%eax)
    addl $16, %eax
    decl %ecx
    jmp 1b
2:
fuzz_load_fp:
"""
    assert old_fp in src, "unexpected fuzz_support32.s fuzz_load_fp"
    src = src.replace(old_fp, x87_load, 1)

    old_save = "fuzz_save:\n"
    x87_save = """fuzz_save_x87:
    fxsave fuzz_x87_out
    fninit
fuzz_save:
"""
    assert old_save in src, "unexpected fuzz_support32.s fuzz_save"
    src = src.replace(old_save, x87_save, 1)

    old_bss = ".globl fuzz_x87_in, fuzz_x87_out // fuzz_driver.c names them; no form here uses them\nfuzz_x87_in: .space 1024\nfuzz_x87_out: .space 512"
    new_bss = ".globl fuzz_x87_in, fuzz_x87_out\n.p2align 4\nfuzz_x87_in: .space 1024\n.p2align 4\nfuzz_x87_out: .space 512"
    assert old_bss in src, "unexpected fuzz_support32.s x87 buffers"
    return src.replace(old_bss, new_bss, 1)


def generate_x87_forms32_s() -> tuple[str, int]:
    forms = []
    for esc in (0xD8, 0xDC, 0xDE):
        for m in list(range(0xC0, 0xD0)) + list(range(0xE0, 0xF0)):
            forms.append((f"x87 {esc:02x} {m:02x}", [f".byte {esc}, {m}"]))
    for esc in (0xD8, 0xDC):
        for reg in (0, 1, 4, 5):
            forms.append((f"x87 {esc:02x} /{reg} m", [f".byte {esc}, {0x45 | (reg << 3)}, 32"]))

    out = [".text", ".p2align 4"]
    for i, (_name, body) in enumerate(forms):
        out.append(f"Lf{i}:")
        out.append("  call fuzz_load_x87")
        out.extend("  " + b for b in body)
        out.append("  jmp fuzz_save_x87")
        out.append(".p2align 2")
    out.extend([".data", ".globl fuzz_table", ".p2align 2", "fuzz_table:"])
    for i, _ in enumerate(forms):
        out.append(f"  .long Lf{i}, Ln{i}, {F_ALL}, 2")
    out.append("  .long 0, 0, 0, 0")
    for i, (name, _) in enumerate(forms):
        esc_name = name.replace("\\", "\\\\").replace('"', '\\"')
        out.append(f'Ln{i}: .asciz "{esc_name}"')
    out.extend([".bss", ".globl moff_cell", "moff_cell: .space 8"])
    return "\n".join(out) + "\n", len(forms)


def build_compat_x87_image(tmp: str) -> tuple[str, int]:
    sysroot_inc = os.path.join(tmp, "sysroot")
    os.makedirs(os.path.join(sysroot_inc, "sys"), exist_ok=True)
    for h in ("stdio", "string", "inttypes", "math", "signal", "setjmp", "errno", "unistd", "sys/ucontext", "sys/mman"):
        with open(os.path.join(sysroot_inc, f"{h}.h"), "w") as f:
            f.write("#include <stdlib.h>\n")

    forms_s, n_forms = generate_x87_forms32_s()
    forms_s_path = os.path.join(tmp, "fuzz_forms32.s")
    with open(forms_s_path, "w") as f:
        f.write(forms_s)

    support_src = open(os.path.join(COMPAT_DIR, "fuzz_support32.s")).read()
    support_s_path = os.path.join(tmp, "fuzz_support32.s")
    with open(support_s_path, "w") as f:
        f.write(patch_fuzz_support32(support_src))

    # Minimal 32-bit user entry: only runs fuzz_main(0, 0) on mode == 100 and skips test-i386 on mode == 101.
    user32_c_path = os.path.join(tmp, "user32_x87.c")
    with open(user32_c_path, "w") as f:
        f.write(
            "extern void exit(int);\n"
            "int fuzz_main(unsigned long a0, unsigned long a1);\n"
            "void abort(void) { exit(4); }\n"
            "typedef unsigned long long u64_;\n"
            "static u64_ divmod(u64_ n, u64_ d, u64_ *rem) {\n"
            "    u64_ q = 0, r = 0;\n"
            "    for (int i = 63; i >= 0; i--) { r = r << 1 | (n >> i & 1); if (r >= d) { r -= d; q |= 1ULL << i; } }\n"
            "    *rem = r; return q;\n"
            "}\n"
            "u64_ __udivdi3(u64_ n, u64_ d) { u64_ r; return divmod(n, d, &r); }\n"
            "u64_ __umoddi3(u64_ n, u64_ d) { u64_ r; divmod(n, d, &r); return r; }\n"
            "void c_main(int mode) { exit(mode == 100 ? fuzz_main(0, 0) : 0); }\n"
        )

    f32 = [
        "clang", "-target", "i386-unknown-none-elf", "-march=pentium4", "-mfpmath=sse",
        "-fno-pic", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
        "-fno-asynchronous-unwind-tables", "-nostdlibinc", "-w",
        f"-I{os.path.join(COMPAT_DIR, 'sysroot')}", f"-I{sysroot_inc}", f"-I{X86_DIR}",
        "-Dflat_main=fuzz_main",
    ]
    run = lambda cmd: subprocess.run(cmd, check=True)
    run(["clang", "-target", "i386-unknown-none-elf", "-c", os.path.join(COMPAT_DIR, "user32.s"), "-o", os.path.join(tmp, "user32_s.o")])
    run(f32 + ["-c", user32_c_path, "-o", os.path.join(tmp, "user32_c.o")])
    run(f32 + ["-c", os.path.join(X86_DIR, "fuzz_driver.c"), "-o", os.path.join(tmp, "fuzz_driver32.o")])
    run(f32 + ["-c", os.path.join(X86_DIR, "flatlibc.c"), "-o", os.path.join(tmp, "flatlibc32.o")])
    run(["clang", "-target", "i386-unknown-none-elf", "-c", forms_s_path, "-o", os.path.join(tmp, "fuzz_forms32.o")])
    run(["clang", "-target", "i386-unknown-none-elf", "-c", support_s_path, "-o", os.path.join(tmp, "fuzz_support32.o")])

    user_bin = os.path.join(tmp, "compat_user.bin")
    run([
        sys.executable, os.path.join(COMPAT_DIR, "link32.py"), "0x100000", user_bin,
        os.path.join(tmp, "user32_s.o"), os.path.join(tmp, "user32_c.o"),
        os.path.join(tmp, "fuzz_driver32.o"), os.path.join(tmp, "fuzz_forms32.o"),
        os.path.join(tmp, "fuzz_support32.o"), os.path.join(tmp, "flatlibc32.o"),
    ])
    # ckernel.c's T_REP_RESUME copies 200000 bytes from user_blob.
    if os.path.getsize(user_bin) < 256 * 1024:
        with open(user_bin, "ab") as f:
            f.write(b"\x00" * (256 * 1024 - os.path.getsize(user_bin)))

    run(["clang", "-target", "i386-unknown-none-elf", "-c", os.path.join(COMPAT_DIR, "kernel32.s"), "-o", os.path.join(tmp, "kernel32.o")])
    kernel32_bin = os.path.join(tmp, "compat_kernel32.bin")
    run([sys.executable, os.path.join(COMPAT_DIR, "link32.py"), "0x700000", kernel32_bin, os.path.join(tmp, "kernel32.o")])

    kflags = [
        "clang", "-target", "x86_64-apple-macos10.9", "-march=x86-64", "-O2",
        "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fno-unwind-tables",
        "-fno-asynchronous-unwind-tables", "-mno-red-zone", "-static", "-w",
        "-mno-implicit-float", "-fno-vectorize", "-fno-slp-vectorize",
    ]
    run(kflags + ["-c", os.path.join(COMPAT_DIR, "ckernel.c"), "-o", os.path.join(tmp, "ckernel.o")])
    run(["clang", "-target", "x86_64-apple-macos10.9", "-c", os.path.join(X86_DIR, "kernel", "kentry.s"), "-o", os.path.join(tmp, "kentry.o")])
    run(["clang", "-target", "x86_64-apple-macos10.9", f"-I{tmp}", "-c", os.path.join(COMPAT_DIR, "kstubs.s"), "-o", os.path.join(tmp, "ckstubs.o")])

    compat_img = os.path.join(tmp, "compat_x87")
    run([
        "ld", "-arch", "x86_64", "-preload", "-e", "_kstart", "-no_uuid", "-pagezero_size", "0",
        "-segaddr", "__TEXT", "0xFFFF800000100000", "-segaddr", "__DATA", "0xFFFF800000800000",
        "-o", compat_img,
        os.path.join(tmp, "kentry.o"), os.path.join(tmp, "ckernel.o"), os.path.join(tmp, "ckstubs.o"),
    ])
    return compat_img, n_forms


def parse_x87_hashes(text: str) -> dict[str, str]:
    hashes = {}
    for line in text.splitlines():
        m = re.match(r"^\s*(\d+)\s+([0-9a-fA-F]{16})\s+(x87 .+)$", line)
        if m:
            hashes[m.group(3).strip()] = m.group(2).lower()
    return hashes


def run_engine(compat_img: str, mode: str, capi: bool = False, extra_env: dict[str, str] | None = None) -> dict[str, str]:
    env = os.environ.copy()
    env["ENGINE_TZCNT"] = "1"
    env["ENGINE_ALARM"] = "120"
    env["VAG_X87_MODE"] = mode
    if extra_env:
        env.update(extra_env)
    flag = "--kernel-capi" if capi else "--kernel"
    res = subprocess.run([ENGINE, flag, compat_img], env=env, capture_output=True, text=True, timeout=120)
    if res.returncode != 0:
        raise RuntimeError(f"engine-run {flag} ({mode}) exited {res.returncode}:\n{res.stderr}\n{res.stdout[-500:]}")
    return parse_x87_hashes(res.stdout)


def run_qemu_hybrid(qemu: str, compat_img: str, tmp: str, mode: str) -> dict[str, str]:
    boot_o = os.path.join(tmp, "boot.o")
    boot_bin = os.path.join(tmp, "boot.bin")
    rom_bin = os.path.join(tmp, "rom.bin")
    ram_bin = os.path.join(tmp, "ram.bin")
    if not os.path.exists(ram_bin):
        subprocess.run(["clang", "-target", "i386-unknown-none-elf", "-c", os.path.join(COMPAT_DIR, "boot.s"), "-o", boot_o], check=True)
        subprocess.run([sys.executable, os.path.join(COMPAT_DIR, "link32.py"), "0xF0000", boot_bin, boot_o], check=True)
        subprocess.run([sys.executable, os.path.join(COMPAT_DIR, "mkqemu.py"), compat_img, boot_bin, rom_bin, ram_bin, "0x80000000"], check=True)

    con_path = os.path.join(tmp, f"hybrid_{mode}.raw")
    env = os.environ.copy()
    env["LC_HVDBT"] = "1"
    env["VAG_X87_MODE"] = mode
    cmd = [
        qemu, "-display", "none", "-no-user-config", "-nodefaults",
        "-M", "pc", "-accel", "tcg,thread=multi", "-cpu", "max,vendor=GenuineIntel",
        "-smp", "1", "-m", "2G", "-bios", rom_bin,
        "-device", f"loader,file={ram_bin},addr=0x100000,force-raw=on",
        "-chardev", f"file,id=con,path={con_path}",
        "-device", "isa-debugcon,iobase=0xe9,chardev=con",
        "-device", "isa-debug-exit,iobase=0xf4,iosize=4",
    ]
    res = subprocess.run(cmd, env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=180)
    if res.returncode != 1:
        raise RuntimeError(f"QEMU hybrid ({mode}) exited {res.returncode} (expected 1):\n{res.stderr}")
    if "hvdbt: the engine takes over" not in res.stderr or "staying on TCG" in res.stderr:
        raise RuntimeError(f"QEMU hybrid ({mode}) did not become active:\n{res.stderr}")
    return parse_x87_hashes(open(con_path).read())


def compare(label: str, ref: dict[str, str], dut: dict[str, str], expected_n: int) -> int:
    if len(ref) != expected_n or len(dut) != expected_n:
        print(f"FAIL {label}: expected {expected_n} forms, got ref={len(ref)} dut={len(dut)}")
        return 1
    diffs = []
    for name in ref:
        if dut.get(name) != ref[name]:
            diffs.append((name, ref[name], dut.get(name)))
    if diffs:
        print(f"FAIL {label}: {len(diffs)}/{expected_n} form diffs:")
        for name, a, b in diffs[:20]:
            print(f"  {name}: ref={a} dut={b}")
        return len(diffs)
    print(f"PASS {label}: {expected_n}/{expected_n} forms match (0 diffs)")
    return 0


FSTP80_PF_USER32_S = r"""
.text
.globl _start
_start:
    // ebx = (kind << 28) | target_va
    // kind 0: FSTP m80 of double-cached 2.0 (fast path)
    // kind 1: FSTP m80 of raw 80-bit FLDPI (use_raw80 fast path)
    // kind 2: FSTP m80 of +Inf (slow path via call_monitor)
    // kind 3: FBSTP m80 of 123456.0 (STORE80 slow path)
    movl %ebx, %eax
    andl $0x0FFFFFFF, %eax
    shrl $28, %ebx
    fninit
    cmpl $0, %ebx
    je 10f
    cmpl $1, %ebx
    je 11f
    cmpl $2, %ebx
    je 12f
    // kind 3: FBSTP of 123456
    pushl $123456
    fildl (%esp)
    addl $4, %esp
    fbstp (%eax)
    jmp 99f
10: // kind 0: double-cached 2.0
    fld1
    fadd %st(0), %st(0)
    fstpt (%eax)
    jmp 99f
11: // kind 1: raw 80-bit pi
    fldpi
    fstpt (%eax)
    jmp 99f
12: // kind 2: +Inf in fp_d (forces store_m80_fast slow path via exp==0x7FF)
    pushl $0x7FF00000
    pushl $0x00000000
    fldl (%esp)
    addl $8, %esp
    fstpt (%eax)
99:
    movl $1, %eax
    xorl %ebx, %ebx
    int $0x80
1:  hlt
    jmp 1b
"""

FSTP80_PF_KSTUBS_S = r"""
.set USER_CS, 0x17
.set USER_DS, 0x1f

.text
.macro ISR n, has_err
    .globl _isr\n
_isr\n:
    .if \has_err == 0
    pushq $0
    .endif
    pushq $\n
    jmp isr_common
.endm
ISR 6, 0
ISR 13, 1
ISR 14, 1
ISR 128, 0

isr_common:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, %rdi
    cld
    call _trap_dispatch
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    addq $16, %rsp
    iretq

.globl _enter_compat
_enter_compat:
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, _resume_rsp(%rip)
    movw $USER_DS, %ax
    movw %ax, %ds
    movw %ax, %es
    xorl %eax, %eax
    movw %ax, %fs
    movw %ax, %gs
    pushq $USER_DS
    pushq %rsi
    pushq $0x202
    pushq $USER_CS
    pushq %rdi
    movq %rdx, %rbx
    iretq

.globl _return_from_user
_return_from_user:
    movq _resume_rsp(%rip), %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret

.data
.p2align 3
.globl _resume_rsp
_resume_rsp: .quad 0

.const
.p2align 12
.globl _user_blob, _user_blob_end
_user_blob:
    .incbin "user32_pf.bin"
_user_blob_end:
.p2align 12
"""

FSTP80_PF_KERNEL_C = r"""
#include <stdbool.h>
#include <stdint.h>

#define PHYSMAP    0xFFFF880000000000ULL
#define P          1ULL
#define W          2ULL
#define U          4ULL
#define ADDR       0x000FFFFFFFFFF000ULL
#define UCODE      0x00100000ULL
#define USTACK_TOP 0x00200000ULL
#define TEST_P0    0x04000000ULL
#define TEST_P1    0x04001000ULL
#define KERNEL_LDT 0x40

static inline void outb(uint16_t port, uint8_t v) { __asm__ __volatile__("outb %0, %1" : : "a"(v), "Nd"(port)); }
static inline void outl(uint16_t port, uint32_t v) { __asm__ __volatile__("outl %0, %1" : : "a"(v), "Nd"(port)); }
static void putc_(char c) { outb(0xE9, (uint8_t)c); }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void putu(uint64_t v) {
    char b[24]; int n = 0;
    do { b[n++] = (char)('0' + (v % 10)); v /= 10; } while (v);
    while (n) putc_(b[--n]);
}
static void putx(uint64_t v) {
    char b[24]; int n = 0;
    do { b[n++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v);
    while (n) putc_(b[--n]);
}
static void mem_fill(void *p, uint8_t v, uint32_t n) {
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++) b[i] = v;
}
static __attribute__((noreturn)) void kexit(uint32_t code) { for (;;) outl(0xF4, code); }

static uint64_t next_frame, ram_size, g_root;
static inline uint64_t *phys(uint64_t pa) { return (uint64_t *)(PHYSMAP + pa); }
static uint64_t frame_alloc(void) {
    uint64_t f = next_frame; next_frame += 4096;
    if (next_frame > ram_size) { puts_("OOM\n"); kexit(90); }
    mem_fill(phys(f), 0, 4096);
    return f;
}
static uint64_t *pte_slot(uint64_t root, uint64_t va, bool create) {
    uint64_t table = root;
    for (int level = 3; level > 0; level--) {
        uint64_t *e = phys(table) + ((va >> (12 + 9 * level)) & 0x1ff);
        if (!(*e & P)) {
            if (!create) return 0;
            *e = frame_alloc() | P | W | U;
        }
        table = *e & ADDR;
    }
    return phys(table) + ((va >> 12) & 0x1ff);
}
static void map4k(uint64_t root, uint64_t va, uint64_t pa, uint64_t flags) {
    *pte_slot(root, va, true) = flags ? (pa | flags) : 0ULL;
    __asm__ __volatile__("invlpg (%0)" : : "r"(va) : "memory");
}

static uint64_t gdt[10] __attribute__((aligned(16)));
static uint64_t ldt[8]  __attribute__((aligned(16)));
static struct { uint32_t r0; uint64_t rsp[3]; uint64_t r1; uint64_t ist[7]; uint64_t r2; uint16_t r3, iomap; } __attribute__((packed)) tss;
typedef struct { uint16_t off0, sel; uint8_t ist, attr; uint16_t off1; uint32_t off2, r; } __attribute__((packed)) Gate;
static Gate idt[256] __attribute__((aligned(16)));
static uint8_t kstack[32768] __attribute__((aligned(16)));
static uint64_t kernel_pml4[512] __attribute__((aligned(4096)));

extern char isr6[], isr13[], isr14[], isr128[], user_blob[], user_blob_end[];
extern void enter_compat(uint64_t eip, uint64_t esp, uint64_t ebx_arg);
extern __attribute__((noreturn)) void return_from_user(void);

static void set_gate(int v, void *h, int dpl) {
    uint64_t a = (uint64_t)h;
    idt[v] = (Gate){(uint16_t)a, 8, 0, (uint8_t)(0x8E | (dpl << 5)), (uint16_t)(a >> 16), (uint32_t)(a >> 32), 0};
}
static void setup_tables(void) {
    gdt[1] = 0x00AF9A000000FFFFULL;
    gdt[2] = 0x00CF92000000FFFFULL;
    uint64_t t = (uint64_t)&tss;
    gdt[6] = ((t & 0xffff) << 16) | (((t >> 16) & 0xff) << 32) | (0x89ULL << 40) | (((t >> 24) & 0xff) << 56) | (sizeof tss - 1);
    gdt[7] = t >> 32;
    uint64_t l = (uint64_t)ldt;
    gdt[8] = ((l & 0xffff) << 16) | (((l >> 16) & 0xff) << 32) | (0x82ULL << 40) | (((l >> 24) & 0xff) << 56) | (sizeof ldt - 1);
    gdt[9] = l >> 32;
    ldt[2] = 0x00CFFA000000FFFFULL;
    ldt[3] = 0x00CFF2000000FFFFULL;
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) d = { sizeof gdt - 1, (uint64_t)gdt };
    __asm__ __volatile__("lgdt %0" : : "m"(d));
    __asm__ __volatile__("mov %0, %%ds\n mov %0, %%es\n mov %0, %%ss" : : "r"(0x10));
    __asm__ __volatile__("lldt %%ax" : : "a"(KERNEL_LDT));
    tss.rsp[0] = (uint64_t)kstack + sizeof kstack;
    __asm__ __volatile__("ltr %%ax" : : "a"(0x30));
    set_gate(6, isr6, 0);
    set_gate(13, isr13, 0);
    set_gate(14, isr14, 0);
    set_gate(128, isr128, 3);
    d.limit = sizeof idt - 1; d.base = (uint64_t)idt;
    __asm__ __volatile__("lidt %0" : : "m"(d));
}

typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rbp, rdx, rcx, rbx, rax, vector, err, rip, cs, rflags, rsp, ss;
} Frame;

static uint8_t fx_snap[512] __attribute__((aligned(16)));
static volatile uint64_t g_last_vec, g_last_err, g_last_cr2;
static volatile uint32_t g_pf_count;
static uint64_t g_pa0, g_pa1;
static bool g_demand_replay;

static inline uint64_t read_cr2(void) {
    uint64_t v;
    __asm__ __volatile__("mov %%cr2, %0" : "=r"(v));
    return v;
}

void trap_dispatch(Frame *f) {
    if (f->vector == 14) {
        uint64_t cr2 = read_cr2();
        g_pf_count++;
        g_last_vec = 14;
        g_last_err = f->err;
        g_last_cr2 = cr2;
        if (g_demand_replay && g_pf_count == 1 && (cr2 & ~0xfffULL) == TEST_P1) {
            map4k(g_root, TEST_P1, g_pa1, P | W | U);
            return; // replay faulting FSTP/FBSTP
        }
        mem_fill(fx_snap, 0, sizeof fx_snap);
        __asm__ __volatile__("fxsave (%0)" : : "r"(fx_snap) : "memory");
        return_from_user();
    }
    if (f->vector == 128 && f->rax == 1) {
        g_last_vec = 128;
        mem_fill(fx_snap, 0, sizeof fx_snap);
        __asm__ __volatile__("fxsave (%0)" : : "r"(fx_snap) : "memory");
        return_from_user();
    }
    puts_("UNEXPECTED TRAP vec="); putu(f->vector);
    puts_(" rip=0x"); putx(f->rip); puts_(" err=0x"); putx(f->err); puts_("\n");
    kexit(99);
}

static uint32_t check_all_byte(const uint8_t *p, uint8_t want) {
    for (uint32_t i = 0; i < 4096; i++)
        if (p[i] != want)
            return i + 1;
    return 0;
}

void kmain(uint64_t ram) {
    ram_size = ram;
    next_frame = 32ULL << 20;
    setup_tables();

    uint64_t boot_root;
    __asm__ __volatile__("mov %%cr3, %0" : "=r"(boot_root));
    uint64_t *bp = phys(boot_root & ADDR);
    for (int i = 0; i < 512; i++) kernel_pml4[i] = bp[i];

    g_root = frame_alloc();
    uint64_t *r = phys(g_root);
    for (int i = 256; i < 512; i++) r[i] = kernel_pml4[i];
    uint64_t usize = (uint64_t)(user_blob_end - user_blob);
    for (uint64_t off = 0; off < usize + 4096; off += 4096) {
        uint64_t f = frame_alloc();
        if (off < usize) {
            uint64_t n = usize - off; if (n > 4096) n = 4096;
            uint8_t *dst = (uint8_t *)phys(f);
            for (uint64_t j = 0; j < n; j++) dst[j] = (uint8_t)user_blob[off + j];
        }
        map4k(g_root, UCODE + off, f, P | W | U);
    }
    for (uint64_t off = 0; off < 16384; off += 4096)
        map4k(g_root, USTACK_TOP - 16384 + off, frame_alloc(), P | W | U);

    g_pa0 = frame_alloc();
    g_pa1 = frame_alloc();
    __asm__ __volatile__("mov %0, %%cr3" : : "r"(g_root) : "memory");

    static const uint8_t want_st0[4][10] = {
        {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x40}, // 2.0
#if TEST_MODE_FAST
        {0x00, 0xC0, 0x68, 0x21, 0xA2, 0xDA, 0x0F, 0xC9, 0x00, 0x40}, // pi (53-bit f64 in fast mode)
#else
        {0x35, 0xC2, 0x68, 0x21, 0xA2, 0xDA, 0x0F, 0xC9, 0x00, 0x40}, // pi (exact 64-bit mantissa)
#endif
        {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xFF, 0x7F}, // +Inf
        {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0xF1, 0x0F, 0x40}, // 123456.0
    };
    static const uint8_t want_mem[4][10] = {
        {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x40}, // 2.0
#if TEST_MODE_FAST
        {0x00, 0xC0, 0x68, 0x21, 0xA2, 0xDA, 0x0F, 0xC9, 0x00, 0x40}, // pi (53-bit f64 in fast mode)
#else
        {0x35, 0xC2, 0x68, 0x21, 0xA2, 0xDA, 0x0F, 0xC9, 0x00, 0x40}, // pi (exact 64-bit mantissa)
#endif
        {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xFF, 0x7F}, // +Inf
        {0x56, 0x34, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, // BCD +123456
    };
    static const uint32_t offs[3] = {0xFF7, 0xFF8, 0xFFC};
    static const uint64_t perm_cases[4][4] = {
        // {p0_flags, p1_flags, expected_fault_page, require_pf_write}
        {P | W | U, 0,         TEST_P1, 0}, // P0=RW, P1=NP
        {P | W | U, P | U,     TEST_P1, 1}, // P0=RW, P1=RO
        {P | U,     P | W | U, TEST_P0, 1}, // P0=RO, P1=RW
        {0,         P | W | U, TEST_P0, 0}, // P0=NP, P1=RW
    };

    uint8_t *p0 = (uint8_t *)phys(g_pa0);
    uint8_t *p1 = (uint8_t *)phys(g_pa1);
    uint32_t fails = 0, checks = 0;

    for (uint32_t kind = 0; kind < 4; kind++) {
        for (uint32_t oi = 0; oi < 3; oi++) {
            uint32_t off = offs[oi];
            uint32_t va = (uint32_t)(TEST_P0 + off);
            uint32_t arg = (kind << 28) | va;

            // 1. Fault-precision checks across all 4 permission combinations.
            for (uint32_t ci = 0; ci < 4; ci++) {
                checks++;
                mem_fill(p0, 0xA5, 4096);
                mem_fill(p1, 0x5A, 4096);
                map4k(g_root, TEST_P0, g_pa0, perm_cases[ci][0]);
                map4k(g_root, TEST_P1, g_pa1, perm_cases[ci][1]);
                g_demand_replay = false;
                g_pf_count = 0;
                g_last_vec = 0;
                g_last_err = 0;
                g_last_cr2 = 0;
                enter_compat(UCODE, USTACK_TOP - 64, arg);

                uint32_t bad0 = check_all_byte(p0, 0xA5);
                uint32_t bad1 = check_all_byte(p1, 0x5A);
                uint16_t fsw = (uint16_t)fx_snap[2] | ((uint16_t)fx_snap[3] << 8);
                uint32_t top = (fsw >> 11) & 7u;
                uint8_t ftw = fx_snap[4];
                bool st0_ok = true;
                for (int b = 0; b < 10; b++)
                    if (fx_snap[32 + b] != want_st0[kind][b])
                        st0_ok = false;

                bool ok = (g_last_vec == 14) &&
                          ((g_last_cr2 & ~0xfffULL) == perm_cases[ci][2]) &&
                          (!perm_cases[ci][3] || (g_last_err & 2ULL) != 0) &&
                          (bad0 == 0) && (bad1 == 0) &&
                          (top == 7u) && (ftw == 0x80u) && st0_ok;
                if (!ok) {
                    fails++;
                    puts_("FAIL straddle-pf kind="); putu(kind);
                    puts_(" off=0x"); putx(off);
                    puts_(" case="); putu(ci);
                    puts_(" vec="); putu(g_last_vec);
                    puts_(" cr2=0x"); putx(g_last_cr2);
                    puts_(" err=0x"); putx(g_last_err);
                    puts_(" bad0="); putu(bad0);
                    puts_(" bad1="); putu(bad1);
                    puts_(" top="); putu(top);
                    puts_(" ftw=0x"); putx(ftw);
                    puts_(" st0_ok="); putu(st0_ok ? 1 : 0);
                    puts_("\n");
                }
            }

            // 2. Demand-paged replay: P0=RW, P1=NP -> #PF maps P1=RW -> replay writes exact 10B & pops ST(0).
            checks++;
            mem_fill(p0, 0xA5, 4096);
            mem_fill(p1, 0x5A, 4096);
            map4k(g_root, TEST_P0, g_pa0, P | W | U);
            map4k(g_root, TEST_P1, g_pa1, 0);
            g_demand_replay = true;
            g_pf_count = 0;
            g_last_vec = 0;
            enter_compat(UCODE, USTACK_TOP - 64, arg);

            uint16_t fsw = (uint16_t)fx_snap[2] | ((uint16_t)fx_snap[3] << 8);
            uint32_t top = (fsw >> 11) & 7u;
            uint8_t ftw = fx_snap[4];
            bool mem_ok = true;
            for (uint32_t b = 0; b < 10; b++) {
                uint32_t idx = off + b;
                uint8_t got = (idx < 4096) ? p0[idx] : p1[idx - 4096];
                if (got != want_mem[kind][b])
                    mem_ok = false;
            }
            if (g_last_vec != 128 || g_pf_count != 1 || !mem_ok || top != 0u || ftw != 0u) {
                fails++;
                puts_("FAIL straddle-replay kind="); putu(kind);
                puts_(" off=0x"); putx(off);
                puts_(" vec="); putu(g_last_vec);
                puts_(" pf="); putu(g_pf_count);
                puts_(" mem_ok="); putu(mem_ok ? 1 : 0);
                puts_(" top="); putu(top);
                puts_(" ftw=0x"); putx(ftw);
                puts_("\n");
            }
        }
    }

    if (fails == 0) {
        puts_("PASS fstp80-straddle-pf checks="); putu(checks); puts_("\n");
    } else {
        puts_("FAIL fstp80-straddle-pf fails="); putu(fails); puts_("\n");
    }
    kexit(fails ? 1 : 0);
}
"""


def run_fstp80_straddle_pf_regression(tmp: str) -> int:
    sub = os.path.join(tmp, "fstp80_pf")
    os.makedirs(sub, exist_ok=True)
    with open(os.path.join(sub, "user32_pf.s"), "w") as f:
        f.write(FSTP80_PF_USER32_S)
    with open(os.path.join(sub, "kstubs.s"), "w") as f:
        f.write(FSTP80_PF_KSTUBS_S)
    with open(os.path.join(sub, "kernel.c"), "w") as f:
        f.write(FSTP80_PF_KERNEL_C)

    run = lambda cmd: subprocess.run(cmd, check=True)
    run(["clang", "-target", "i386-unknown-none-elf", "-march=pentium4",
         "-c", os.path.join(sub, "user32_pf.s"), "-o", os.path.join(sub, "user32_pf.o")])
    user_bin = os.path.join(sub, "user32_pf.bin")
    run([sys.executable, os.path.join(COMPAT_DIR, "link32.py"), "0x100000", user_bin,
         os.path.join(sub, "user32_pf.o")])
    run(["clang", "-target", "x86_64-apple-macos10.9",
         "-c", os.path.join(X86_DIR, "kernel", "kentry.s"), "-o", os.path.join(sub, "kentry.o")])
    run(["clang", "-target", "x86_64-apple-macos10.9", f"-I{sub}",
         "-c", os.path.join(sub, "kstubs.s"), "-o", os.path.join(sub, "kstubs.o")])

    rc = 0
    for mode in ("accurate", "balanced", "fast"):
        kobj = os.path.join(sub, f"kernel_{mode}.o")
        img = os.path.join(sub, f"fstp80_pf_kernel_{mode}")
        run(["clang", "-target", "x86_64-apple-macos10.9", "-march=core2", "-O2",
             "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fno-unwind-tables",
             "-fno-asynchronous-unwind-tables", "-mno-red-zone", "-static",
             "-mno-implicit-float", "-fno-vectorize", "-fno-slp-vectorize",
             f"-DTEST_MODE_FAST={1 if mode == 'fast' else 0}",
             "-c", os.path.join(sub, "kernel.c"), "-o", kobj])
        run(["ld", "-arch", "x86_64", "-preload", "-e", "_kstart", "-no_uuid", "-pagezero_size", "0",
             "-segaddr", "__TEXT", "0xFFFF800000100000", "-segaddr", "__DATA", "0xFFFF800000800000",
             "-o", img, os.path.join(sub, "kentry.o"), kobj, os.path.join(sub, "kstubs.o")])
        env = os.environ.copy()
        env["VAG_X87_MODE"] = mode
        env["ENGINE_ALARM"] = "60"
        res = subprocess.run([ENGINE, "--kernel", img], env=env, capture_output=True, text=True, timeout=60)
        if res.returncode != 0 or "PASS fstp80-straddle-pf" not in res.stdout:
            print(f"FAIL fstp80-straddle-pf ({mode}): rc={res.returncode}\n{res.stdout}\n{res.stderr}")
            rc = 1
        else:
            line = [ln for ln in res.stdout.splitlines() if "PASS fstp80-straddle-pf" in ln][-1]
            print(f"{line} ({mode})")
    return rc


def main() -> int:
    ap = argparse.ArgumentParser(description="32-bit compatibility-mode x87 differential fuzz test")
    ap.add_argument("--no-qemu", action="store_true", help="Skip QEMU LC_HVDBT=1 comparison (engine-run self-checks only)")
    ap.add_argument("--qemu", default=None, help="Path to qemu-system-x86_64 binary")
    args = ap.parse_args()

    if not os.path.isfile(ENGINE):
        print(f"FAIL: missing {ENGINE}; run Source/HybridHypervisor/build.sh release first")
        return 2

    qemu = None if args.no_qemu else find_qemu(args.qemu)
    if not args.no_qemu and not qemu:
        print("FAIL: qemu-system-x86_64 not found (set QEMU=... or pass --qemu / --no-qemu)")
        return 2

    with tempfile.TemporaryDirectory(prefix="x87-compat32-") as tmp:
        compat_img, n_forms = build_compat_x87_image(tmp)
        print(f"Built standalone 32-bit x87 compat fuzz image ({n_forms} x87 forms x 256 rounds)")

        eng_acc = run_engine(compat_img, "accurate")
        eng_acc_capi = run_engine(compat_img, "accurate", capi=True)

        rc = 0
        rc |= compare("engine-run accurate vs engine-run --kernel-capi accurate", eng_acc, eng_acc_capi, n_forms)
        rc |= run_fstp80_straddle_pf_regression(tmp)
        if qemu:
            eng_bal = run_engine(compat_img, "balanced")
            hyb_acc = run_qemu_hybrid(qemu, compat_img, tmp, "accurate")
            hyb_bal = run_qemu_hybrid(qemu, compat_img, tmp, "balanced")
            rc |= compare("engine-run accurate vs QEMU_HYBRID accurate", eng_acc, hyb_acc, n_forms)
            rc |= compare("engine-run balanced vs QEMU_HYBRID balanced", eng_bal, hyb_bal, n_forms)
    return 1 if rc else 0


if __name__ == "__main__":
    sys.exit(main())
