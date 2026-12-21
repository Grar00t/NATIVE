/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 *
 * The UEFI loader's last steps, and the kernel image it carries. Built for
 * the x86_64-windows target (Microsoft x64 calls: first arguments in rcx,
 * rdx). KERNEL_BIN names the kernel.bin to embed. */
    .text
    .globl hadeed_switch_stack
/* hadeed_switch_stack(stack_top, finish): runs finish() on the new stack. */
hadeed_switch_stack:
    cli                         /* boot services are gone, and their IDT with them */
    movq %rcx, %rsp
    andq $-16, %rsp
    subq $32, %rsp              /* shadow space for the callee */
    callq *%rdx
1:  hlt
    jmp 1b

/* Copied to 0x8000 and called with rcx = the GDT descriptor. Position
 * independent; runs where the firmware's and the kernel's page tables both
 * map it to itself. */
    .globl hadeed_trampoline
    .globl hadeed_trampoline_end
hadeed_trampoline:
    cli
    /* White stage 5: the loader jump reached the trampoline. No stack or
     * firmware calls; identity-mapped GOP framebuffer, before lgdt/CR3. */
    movl 0x6600, %r8d
    movzwl 0x6604, %r9d
    testl %r8d, %r8d
    jz 9f
    testl %r9d, %r9d
    jz 9f
    /* r10 = base + 720 * pitch + 256 * 4 */
    movl $720, %r11d
    imulq %r9, %r11
    leaq 1024(%r8,%r11), %r10
    movl $32, %r11d
8:
    movl $32, %eax
    movq %r10, %rdx
7:
    movl $0x00ffffff, (%rdx)
    addq $4, %rdx
    decl %eax
    jnz 7b
    addq %r9, %r10
    decl %r11d
    jnz 8b
9:
    lgdt (%rcx)
    movq %cr4, %rax
    andq $~0x80, %rax           /* clear PGE: drop the firmware's global mappings */
    movq %rax, %cr4
    movq $0x9000, %rax          /* PML4 written by finish() */
    movq %rax, %cr3
    movq $0x80000, %rsp         /* the loader's stack may lie above the 1 GiB just mapped */
    pushq $0x18                 /* long mode code selector */
    leaq 2f(%rip), %rax
    pushq %rax
    lretq
2:  movw $0x20, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw %ax, %fs
    movw %ax, %gs
    movq $0x80000, %rsp
    movq $0x100000, %rax        /* kernel_entry */
    jmpq *%rax
hadeed_trampoline_end:

    .section .rdata,"dr"
    .balign 16
    .globl hadeed_kernel
    .globl hadeed_kernel_end
hadeed_kernel:
    .incbin KERNEL_BIN
hadeed_kernel_end:
