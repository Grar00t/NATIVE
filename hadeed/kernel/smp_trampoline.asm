/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Real-mode -> Protected-mode -> 64-bit Long-mode AP startup trampoline.
 * Copied to physical 0x7000 (SIPI vector 0x07). Mailbox lives at 0x7F00:
 *   0x7F00: uint64_t cr3      (physical PML4 address, < 4 GiB)
 *   0x7F08: uint64_t stack    (64-bit AP stack top)
 *   0x7F10: uint64_t entry    (64-bit C entry point: smp_ap_entry)
 *   0x7F18: uint32_t efer_lo  (LME | optional NXE)
 *   0x7F1C: uint32_t apic_id  (target APIC ID for diagnostics)
 *   0x7F20: uint32_t ready    (AP sets to 1 when online in 64-bit C)
 *   0x7F24: uint32_t hold     (test only: the AP waits while it is not 0)
 *   0x7F28: uint32_t cr0      (AP reports its CR0)
 *   0x7F2C: uint32_t arrived  (APs that reached 64-bit C)
 */

.set TRAMP_BASE, 0x7000
.set MAILBOX,    0x7F00
.set MB_CR3,     (MAILBOX + 0x00)
.set MB_STACK,   (MAILBOX + 0x08)
.set MB_ENTRY,   (MAILBOX + 0x10)
.set MB_EFER_LO, (MAILBOX + 0x18)
.set MB_HOLD,    (MAILBOX + 0x24)

.section .rodata.smp,"a",@progbits
.align 16
.global smp_trampoline_start
.global smp_trampoline_end

smp_trampoline_start:
.code16
    cli
    cld
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss

    lgdt (TRAMP_BASE + (tramp_gdtr - smp_trampoline_start))

    movl %cr0, %eax
    orl  $0x00000001, %eax    /* CR0.PE */
    movl %eax, %cr0

    ljmpl $0x08, $(TRAMP_BASE + (tramp_pm32 - smp_trampoline_start))

.code32
tramp_pm32:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    movl %cr4, %eax
    orl  $0x00000620, %eax    /* CR4.OSXMMEXCPT | CR4.OSFXSR | CR4.PAE */
    movl %eax, %cr4

    movl MB_CR3, %eax
    movl %eax, %cr3

    movl $0xC0000080, %ecx    /* IA32_EFER */
    rdmsr
    orl  MB_EFER_LO, %eax     /* LME (+ NXE if BSP has it) */
    wrmsr

    movl %cr0, %eax
    andl $0x9ffffff3, %eax    /* caches on (CD/NW=0), FPU/SSE active (TS/EM=0) */
    orl  $0x80000003, %eax    /* CR0.PG | CR0.MP | CR0.PE */
    movl %eax, %cr0

    ljmpl $0x18, $(TRAMP_BASE + (tramp_lm64 - smp_trampoline_start))

.code64
tramp_lm64:
    movw $0x20, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

2:
    pause
    cmpl $0, MB_HOLD
    jne  2b

    movq MB_STACK, %rsp
    xorq %rbp, %rbp
    movq MB_ENTRY, %rax
    call *%rax
1:
    cli
    hlt
    jmp  1b

.align 8
tramp_gdt:
    .quad 0x0000000000000000  /* 0x00: null */
    .quad 0x00cf9a000000ffff  /* 0x08: 32-bit code */
    .quad 0x00cf92000000ffff  /* 0x10: 32-bit data */
    .quad 0x00af9a000000ffff  /* 0x18: 64-bit code (matches KERNEL_CS) */
    .quad 0x00cf92000000ffff  /* 0x20: 64-bit data */
tramp_gdt_end:

tramp_gdtr:
    .word tramp_gdt_end - tramp_gdt - 1
    .long TRAMP_BASE + (tramp_gdt - smp_trampoline_start)

smp_trampoline_end:

.section .note.GNU-stack,"",@progbits
