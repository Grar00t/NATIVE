/* PS/2 interrupt entry points for the HADEED desktop. GNU as syntax.
 * Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
.code64
.section .text,"ax",@progbits
.extern desktop_input_irq

.macro PS2_IRQ name, line
.global \name
.type \name, @function
\name:
    pushq %rax
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %rbx
    movl $\line, %edi
    movq %rsp, %rbx
    andq $-16, %rsp
    cld
    call desktop_input_irq
    movq %rbx, %rsp
    popq %rbx
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rax
    iretq
.size \name, . - \name
.endm

PS2_IRQ desktop_irq1, 1
PS2_IRQ desktop_irq12, 12

.section .note.GNU-stack,"",@progbits
