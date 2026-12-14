/* 32-bit Legacy Protected Mode Ring-3 user test payload linked at 0x00100000. */
.code32
.text

.globl _start
_start:
    /* Verify Ring-3 CS/SS/FS TEB access */
    mov %cs, %ax
    cmp $0x1B, %ax
    jne user_fail
    mov %fs:0x18, %eax
    cmp $0x55667788, %eax
    jne user_fail

    /* Test Ring-3 -> Ring-0 INT 0x2E -> Ring-3 IRETD */
    mov $1, %eax
    int $0x2E
    cmp $0x2E001234, %eax
    jne user_fail
    /* Verify FS TEB survived intact */
    mov %fs:0x18, %eax
    cmp $0x55667788, %eax
    jne user_fail

    /* Test Ring-3 -> Ring-0 SYSENTER -> Ring-3 SYSEXIT */
    mov $0x1000, %eax
    mov %esp, %ecx
    mov $after_sysenter, %edx
    sysenter
after_sysenter:
    cmp $0x6555, %eax
    jne user_fail
    mov %cs, %ax
    cmp $0x1B, %ax
    jne user_fail
    mov %ss, %ax
    cmp $0x23, %ax
    jne user_fail
    mov %fs:0x18, %eax
    cmp $0x55667788, %eax
    jne user_fail

    /* Test Ring-0 -> Ring-3 IRETD clearing DPL-0 FS=0x30 selector */
    mov $2, %eax
    int $0x2E
    cmp $0x2E005678, %eax
    jne user_fail
    xor %eax, %eax
    mov %fs, %ax
    test %ax, %ax              /* FS must have been nulled by IRETD! */
    jnz user_fail
    mov $0x3B, %ax
    mov %ax, %fs               /* reload valid user TEB selector */
    mov %fs:0x18, %eax
    cmp $0x55667788, %eax
    jne user_fail

    /* Ring-3 MOV DR0 must fault #GP(0); kernel gp_handler skips these 3 bytes */
    .byte 0x0F, 0x21, 0xC0

    /* Regression: 32-bit Ring-3 [base + index] where base=-4 (0xFFFFFFFC) and index=ptr+4 wraps mod 2^32 */
    sub $16, %esp
    movl $0x12345678, (%esp)
    mov $0xFFFFFFFC, %edi
    lea 4(%esp), %esi
    mov $1000, %ecx
1:
    mov (%edi,%esi,1), %edx
    cmp $0x12345678, %edx
    jne user_fail
    dec %ecx
    jnz 1b
    add $16, %esp

    /* Iteration 17: 32-bit inner loop with internal diamond + invariant [esp+4..12] reads + disjoint [esp+0] store */
    sub $16, %esp
    movl $0, 0(%esp)
    movl $0x00000123, 4(%esp)
    movl $0x00000456, 8(%esp)
    movl $0x00000789, 12(%esp)
    xor %esi, %esi
    mov $10, %ecx
2:
    mov 4(%esp), %eax
    add 8(%esp), %eax
    test $1, %ecx
    jz 3f
    add 12(%esp), %eax
    jmp 4f
3:
    sub 4(%esp), %eax
4:
    mov %eax, 0(%esp)
    add 0(%esp), %esi
    add 8(%esp), %esi
    dec %ecx
    jnz 2b
    add $16, %esp
    /* Expected sum: 5*(0x123+0x456+0x789) + 5*(0x456) + 10*(0x456) = 5*0xd02 + 15*0x456 = 0x410a + 0x410a = 0x8214 */
    cmp $0x8214, %esi
    jne user_fail

    /* Iteration 17: 32-bit loop where non-stack store mutates [esp+4] via %edi alias (must NOT hoist!) */
    sub $16, %esp
    movl $10, 4(%esp)
    lea 4(%esp), %edi
    xor %esi, %esi
    mov $6, %ecx
5:
    mov 4(%esp), %eax
    add %eax, %esi
    addl $3, (%edi)
    dec %ecx
    jnz 5b
    add $16, %esp
    /* Expected: 10+13+16+19+22+25 = 105 */
    cmp $105, %esi
    jne user_fail

    /* Iteration 18: peel_stk v2 — top-tested 32-bit loop with non-aliasing [edi] buffer store */
    sub $64, %esp
    movl $0x11, 4(%esp)
    movl $0x22, 8(%esp)
    movl $0x33, 12(%esp)
    lea 32(%esp), %edi
    xor %esi, %esi
    mov $5, %ecx
6:
    test %ecx, %ecx
    jz 7f
    mov 4(%esp), %eax
    add 8(%esp), %eax
    add 12(%esp), %eax
    mov %eax, (%edi)
    add (%edi), %esi
    add $4, %edi
    dec %ecx
    jmp 6b
7:
    /* Expected: 5 * (0x11+0x22+0x33) = 5 * 0x66 = 0x1fe */
    cmp $0x1fe, %esi
    jne user_fail

    /* Iteration 18: peel_stk v2 — aliasing [edi] mutates [esp+8] mid-loop -> cold_reload */
    movl $2, 4(%esp)
    movl $5, 8(%esp)
    movl $7, 12(%esp)
    lea 8(%esp), %edi
    xor %esi, %esi
    mov $4, %ecx
8:
    mov 4(%esp), %eax
    add 8(%esp), %eax
    add 12(%esp), %eax
    add %eax, %esi
    addl $10, (%edi)
    dec %ecx
    jnz 8b
    /* Iterations: (2+5+7)=14, 24, 34, 44 -> sum = 116 */
    cmp $116, %esi
    jne user_fail

    /* Iteration 18: peel_stk v2 — partial-overlap 4-byte store at [esp+8-3] overlapping [esp+8] -> cold_reload */
    movl $0x100, 4(%esp)
    movl $0x00010002, 8(%esp)
    movl $0x200, 12(%esp)
    lea 5(%esp), %edi          /* 5 == 8 - 3 */
    xor %esi, %esi
    mov $2, %ecx
9:
    mov 4(%esp), %eax
    add 8(%esp), %eax
    add 12(%esp), %eax
    add %eax, %esi
    movl $0x00000000, (%edi)   /* zeroes bytes [esp+5..8], mutating low byte of [esp+8] to 0 */
    dec %ecx
    jnz 9b
    add $64, %esp
    /* Iter 0: 0x100 + 0x00010002 + 0x200 = 0x10302; movl $0,5(%esp) zeroes [5..8], mutating BOTH 4(%esp)->0 and 8(%esp)->0x10000; Iter 1: 0 + 0x10000 + 0x200 = 0x10200 -> sum = 0x20502 */
    cmp $0x20502, %esi
    jne user_fail

    /* Iteration 18: 32-bit Ring-3 x87 folded span + fistpl under tr_precise_flags */
    fninit
    sub $32, %esp
    movl $0x3fc00000, 0(%esp)  /* 1.5f */
    movl $0x40200000, 4(%esp)  /* 2.5f */
    movl $0x40800000, 8(%esp)  /* 4.0f */
    flds 0(%esp)
    fadds 4(%esp)              /* 4.0 */
    fmuls 8(%esp)              /* 16.0 */
    fistpl 12(%esp)            /* 16 */
    flds 4(%esp)
    fadds 0(%esp)
    fstps 16(%esp)             /* 4.0f == 0x40800000 */
    mov 12(%esp), %eax
    mov 16(%esp), %edx
    add $32, %esp
    cmp $16, %eax
    jne user_fail
    cmp $0x40800000, %edx
    jne user_fail

    /* Notify kernel of full Ring-3 pass */
    mov $0xDEAD0001, %eax
    mov $0x1337BEEF, %ebx
    int $0x2E
    jmp .

user_fail:
    mov $0xDEAD0001, %eax
    mov $0xBAD0BAD0, %ebx
    int $0x2E
    jmp .
