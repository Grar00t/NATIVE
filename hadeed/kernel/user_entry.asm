/* Ring 3 entry and exit paths. GNU as syntax.
 * Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Every user to kernel entry builds a struct user_regs (kernel/user_mode.h):
 * fifteen general registers, then rip, cs, rflags, rsp, ss. */
.code64
.section .text,"ax",@progbits
.extern user_syscall
.extern user_trap
.extern user_percpu

/* struct user_percpu, reached through GS after swapgs. */
.set PERCPU_KERNEL_RSP, 0
.set PERCPU_USER_RSP, 8
.set PERCPU_USER_CS, 16
.set PERCPU_USER_SS, 24

/* Offsets in the hardware interrupt frame from ring 3, as the stub sees it. */
.set FRAME_CS_NOERR, 8
.set FRAME_CS_ERR, 16

/* struct user_regs word offsets after the general registers. */
.set REGS_RIP, 120
.set REGS_RFLAGS, 136
.set REGS_RSP, 144

.macro PUSH_GPRS
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
.endm

.macro POP_GPRS
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
.endm

/* LSTAR target. The CPU has put the user rip in rcx and rflags in r11,
 * loaded the kernel CS and SS, and cleared the SFMASK flags (IF among them);
 * rsp is still the user's. */
.global syscall_entry
.type syscall_entry, @function
syscall_entry:
    swapgs
    movq %rsp, %gs:PERCPU_USER_RSP
    movq %gs:PERCPU_KERNEL_RSP, %rsp
    pushq %gs:PERCPU_USER_SS
    pushq %gs:PERCPU_USER_RSP
    pushq %r11
    pushq %gs:PERCPU_USER_CS
    pushq %rcx
    PUSH_GPRS
    movq %rsp, %rdi
    call user_syscall
    /* Back here only to return to the same process; any switch leaves
     * through user_resume. rax carries the result. */
    POP_GPRS
    movq REGS_RIP - 120(%rsp), %rcx
    movq REGS_RFLAGS - 120(%rsp), %r11
    movq REGS_RSP - 120(%rsp), %rsp
    swapgs
    sysretq
.size syscall_entry, . - syscall_entry

/* user_resume(const struct user_regs *regs): loads regs and enters ring 3.
 * The caller has set CR3, the GS bases and the TSS stack. */
.global user_resume
.type user_resume, @function
user_resume:
    movq %rdi, %rsp
    POP_GPRS
    iretq
.size user_resume, . - user_resume

/* int user_context_save(struct user_kernel_context *ctx): returns 0, and 1
 * again later when user_context_resume(ctx) is called. */
.global user_context_save
.type user_context_save, @function
user_context_save:
    movq %rbx, 0(%rdi)
    movq %rbp, 8(%rdi)
    movq %r12, 16(%rdi)
    movq %r13, 24(%rdi)
    movq %r14, 32(%rdi)
    movq %r15, 40(%rdi)
    leaq 8(%rsp), %rax
    movq %rax, 48(%rdi)
    movq (%rsp), %rax
    movq %rax, 56(%rdi)
    xorl %eax, %eax
    ret
.size user_context_save, . - user_context_save

.global user_context_resume
.type user_context_resume, @function
user_context_resume:
    movq 0(%rdi), %rbx
    movq 8(%rdi), %rbp
    movq 16(%rdi), %r12
    movq 24(%rdi), %r13
    movq 32(%rdi), %r14
    movq 40(%rdi), %r15
    movq 48(%rdi), %rsp
    movl $1, %eax
    jmpq *56(%rdi)
.size user_context_resume, . - user_context_resume

/* Exception and timer gates. From ring 0 each jumps to the kernel's own
 * stub with the frame untouched, so kernel faults behave as before; from
 * ring 3 it builds a struct user_trap_frame and calls user_trap, which does
 * not return. */
.macro USER_GATE n, cs_offset, push_zero
.global user_gate\n
.type user_gate\n, @function
user_gate\n:
    testb $3, \cs_offset(%rsp)
    jz isr\n
    .if \push_zero
    pushq $0
    .endif
    pushq $\n
    jmp user_trap_common
.size user_gate\n, . - user_gate\n
.endm

.macro GATE_NOERR n
USER_GATE \n, FRAME_CS_NOERR, 1
.endm
.macro GATE_ERR n
USER_GATE \n, FRAME_CS_ERR, 0
.endm

GATE_NOERR 0
GATE_NOERR 1
GATE_NOERR 2
GATE_NOERR 3
GATE_NOERR 4
GATE_NOERR 5
GATE_NOERR 6
GATE_NOERR 7
GATE_ERR   8
GATE_NOERR 9
GATE_ERR   10
GATE_ERR   11
GATE_ERR   12
GATE_ERR   13
GATE_ERR   14
GATE_NOERR 15
GATE_NOERR 16
GATE_ERR   17
GATE_NOERR 18
GATE_NOERR 19
GATE_NOERR 20
GATE_ERR   21
GATE_NOERR 22
GATE_NOERR 23
GATE_NOERR 24
GATE_NOERR 25
GATE_NOERR 26
GATE_NOERR 27
GATE_NOERR 28
GATE_ERR   29
GATE_ERR   30
GATE_NOERR 31
GATE_NOERR 32

.type user_trap_common, @function
user_trap_common:
    cli
    PUSH_GPRS
    movq %rsp, %rdi
    cld
    call user_trap
1:
    hlt
    jmp 1b
.size user_trap_common, . - user_trap_common

.section .rodata,"a",@progbits
.align 8
.global user_gate_table
.type user_gate_table, @object
user_gate_table:
    .quad user_gate0, user_gate1, user_gate2, user_gate3
    .quad user_gate4, user_gate5, user_gate6, user_gate7
    .quad user_gate8, user_gate9, user_gate10, user_gate11
    .quad user_gate12, user_gate13, user_gate14, user_gate15
    .quad user_gate16, user_gate17, user_gate18, user_gate19
    .quad user_gate20, user_gate21, user_gate22, user_gate23
    .quad user_gate24, user_gate25, user_gate26, user_gate27
    .quad user_gate28, user_gate29, user_gate30, user_gate31
    .quad user_gate32
.size user_gate_table, . - user_gate_table

.section .note.GNU-stack,"",@progbits
