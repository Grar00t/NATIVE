/* Ring 3 test programs for user_self_test. GNU as syntax.
 * Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Each is a flat, position-independent image copied to USER_CODE. At entry
 * rdi = USER_DATA and rsi = pid (kernel/user_mode.h). Each ends in exit or
 * in the CPU exception it is written to cause. */
.code64
.section .rodata.user,"a",@progbits

.set SYS_EXIT, 0
.set SYS_WRITE, 1
.set SYS_YIELD, 2
.set SYS_GETPID, 3
.set SYS_UPTIME, 4
.set EFAULT, 14
.set EINVAL, 22
.set ENOSYS, 38
/* The kernel image is loaded here; it is supervisor-only memory. */
.set KERNEL_ADDRESS, 0x100000
/* USER_HOLE_OFFSET: never mapped above the data page. */
.set HOLE_OFFSET, 0x10000
/* How long a spinner keeps the CPU, in milliseconds. */
.set SPIN_MS, 300
.set SPIN_INNER, 100000
.set YIELDS, 5
.set ISOLATION_FACTOR, 0x1111

.macro PROGRAM name
.global user_prog_\name
user_prog_\name:
.endm
.macro END name
.global user_prog_\name\()_end
user_prog_\name\()_end:
.endm
.macro EXIT code
    movl $\code, %edi
    movl $SYS_EXIT, %eax
    syscall
.endm

/* Writes one line and exits 0. */
PROGRAM hello
    leaq 1f(%rip), %rdi
    movl $(2f - 1f), %esi
    movl $SYS_WRITE, %eax
    syscall
    EXIT 0
1:  .ascii "hello from ring 3\n"
2:
END hello

/* Spins without system calls for SPIN_MS, so only the timer can take the
 * CPU from it. */
PROGRAM spin
    movl $SYS_UPTIME, %eax
    syscall
    movq %rax, %rbx
1:  movl $SPIN_INNER, %ecx
2:  decl %ecx
    jnz 2b
    movl $SYS_UPTIME, %eax
    syscall
    subq %rbx, %rax
    cmpq $SPIN_MS, %rax
    jb 1b
    EXIT 0
END spin

/* Checks that its data page starts zeroed, stores a value only it knows,
 * yields so others run, and checks the value is still there. Exit 2: page
 * not zeroed; 1: value changed. */
PROGRAM isolation
    movq %rdi, %r12
    cmpq $0, (%r12)
    jne 3f
    imulq $ISOLATION_FACTOR, %rsi, %rbx
    movq %rbx, (%r12)
    movl $YIELDS, %r13d
1:  movl $SYS_YIELD, %eax
    syscall
    decl %r13d
    jnz 1b
    cmpq %rbx, (%r12)
    jne 2f
    EXIT 0
2:  EXIT 1
3:  EXIT 2
END isolation

/* YMM isolation: entry state zeroed, own pattern survives yields while a
 * sibling runs with a different pattern. Skips (exit 0) where the CPU or
 * kernel has no AVX/XSAVE. Exit 2: YMM not zero at entry; 1: pattern lost. */
PROGRAM ymm_isolation
    movq %rsi, %r12
    movl $1, %eax
    cpuid
    testl $(1 << 27), %ecx
    jz 4f
    testl $(1 << 28), %ecx
    jz 4f
    xorl %ecx, %ecx
    xgetbv
    andl $6, %eax
    cmpl $6, %eax
    jne 4f
    subq $64, %rsp
    vmovdqu %ymm0, 32(%rsp)
    cmpq $0, 32(%rsp)
    jne 3f
    cmpq $0, 40(%rsp)
    jne 3f
    cmpq $0, 48(%rsp)
    jne 3f
    cmpq $0, 56(%rsp)
    jne 3f
    movq %r12, %rax
    shlq $32, %rax
    orq %r12, %rax
    movq %rax, (%rsp)
    incq %rax
    movq %rax, 8(%rsp)
    incq %rax
    movq %rax, 16(%rsp)
    incq %rax
    movq %rax, 24(%rsp)
    vmovdqu (%rsp), %ymm0
    movl $YIELDS, %r13d
1:  movl $SYS_YIELD, %eax
    syscall
    decl %r13d
    jnz 1b
    vmovdqu %ymm0, 32(%rsp)
    movq (%rsp), %rax
    cmpq %rax, 32(%rsp)
    jne 2f
    movq 8(%rsp), %rax
    cmpq %rax, 40(%rsp)
    jne 2f
    movq 16(%rsp), %rax
    cmpq %rax, 48(%rsp)
    jne 2f
    movq 24(%rsp), %rax
    cmpq %rax, 56(%rsp)
    jne 2f
    EXIT 0
2:  EXIT 1
3:  EXIT 2
4:  EXIT 0
END ymm_isolation

/* System call argument checks. Exit N names the first that failed. */
PROGRAM syscall_checks
    movq %rdi, %r13
    movq %rsi, %r12
    /* A kernel pointer is refused. */
    movl $SYS_WRITE, %eax
    movl $KERNEL_ADDRESS, %edi
    movl $16, %esi
    syscall
    cmpq $-EFAULT, %rax
    jne 1f
    /* An unmapped user page is refused. */
    movl $SYS_WRITE, %eax
    leaq HOLE_OFFSET(%r13), %rdi
    movl $1, %esi
    syscall
    cmpq $-EFAULT, %rax
    jne 2f
    /* A length past the limit is refused. */
    movl $SYS_WRITE, %eax
    movq %r13, %rdi
    movq $-1, %rsi
    syscall
    cmpq $-EINVAL, %rax
    jne 3f
    /* An unknown number is refused. */
    movl $999, %eax
    syscall
    cmpq $-ENOSYS, %rax
    jne 4f
    /* getpid agrees with the pid given at entry. */
    movl $SYS_GETPID, %eax
    syscall
    cmpq %r12, %rax
    jne 5f
    EXIT 0
1:  EXIT 1
2:  EXIT 2
3:  EXIT 3
4:  EXIT 4
5:  EXIT 5
END syscall_checks

/* Each of these must be ended by the CPU exception named. */

PROGRAM kernel_write          /* #PF, user write to a supervisor page */
    movl $KERNEL_ADDRESS, %eax
    movq $1, (%rax)
    EXIT 0
END kernel_write

PROGRAM kernel_read           /* #PF, user read of a supervisor page */
    movl $KERNEL_ADDRESS, %eax
    movq (%rax), %rbx
    EXIT 0
END kernel_read

PROGRAM null_read             /* #PF at address 0 */
    xorl %eax, %eax
    movq (%rax), %rbx
    EXIT 0
END null_read

PROGRAM code_write            /* #PF, its own code is read-only */
    leaq user_prog_code_write(%rip), %rax
    movb $0x90, (%rax)
    EXIT 0
END code_write

PROGRAM privileged            /* #GP, cli at CPL 3 */
    cli
    EXIT 0
END privileged

PROGRAM port_io               /* #GP, IOPL 0 and no I/O bitmap */
    movb $'X', %al
    outb %al, $0xe9
    EXIT 0
END port_io

PROGRAM breakpoint            /* #GP, the gate's DPL is 0 */
    int3
    EXIT 0
END breakpoint

/* Puts ud2 on its stack and jumps there: #PF on an instruction fetch where
 * the CPU has NX, #UD where it does not. */
PROGRAM stack_exec
    subq $16, %rsp
    movw $0x0b0f, (%rsp)
    jmpq *%rsp
END stack_exec

PROGRAM stack_overflow        /* #PF in the guard page under the stack */
1:  pushq $0
    jmp 1b
END stack_overflow

.section .note.GNU-stack,"",@progbits
