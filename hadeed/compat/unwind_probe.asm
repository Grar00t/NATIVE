; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
;
; Host side of the unwinder test. probe_call enters PE code with a known value in every
; Microsoft x64 nonvolatile register; the PE code calls probe_capture, which records the
; registers, the return address and RSP at that point, then calls probe_hook while the PE
; frames are still on the stack, so the hook can unwind from there back to probe_ret_site.

default rel
bits 64

global probe_call
global probe_capture
global probe_ret_site
global probe_rsp_at_call
global probe_captured
global probe_hook

%define SENT_RBX 0x1111111111111103
%define SENT_RBP 0x5555555555555505
%define SENT_RSI 0x6666666666666606
%define SENT_RDI 0x7777777777777707
%define SENT_R12 0xCCCCCCCCCCCCCC0C
%define SENT_R13 0xDDDDDDDDDDDDDD0D
%define SENT_R14 0xEEEEEEEEEEEEEE0E
%define SENT_R15 0xFFFFFFFFFFFFFF0F
%define SENT_X6  0x6060606060606006
%define SENT_X7  0x7070707070707007

section .bss
align 16
probe_rsp_at_call: resq 1
; rbx rbp rsi rdi r12 r13 r14 r15, rip, rsp, xmm6 (16 bytes), xmm7 (16 bytes)
probe_captured:    resq 14
probe_hook:        resq 1     ; void (*)(void), System V; may be zero

section .text

; uint64_t probe_call(const void *entry, uint64_t arg1, uint64_t arg2)   (System V)
; Calls entry(arg1, arg2) with the Microsoft convention.
probe_call:
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    sub rsp, 40                 ; 32 bytes of shadow space; RSP is 16-aligned at the call
    mov rax, rdi
    mov rcx, rsi
    mov rbx, SENT_RBX
    mov rbp, SENT_RBP
    mov rsi, SENT_RSI
    mov rdi, SENT_RDI
    mov r12, SENT_R12
    mov r13, SENT_R13
    mov r14, SENT_R14
    mov r15, SENT_R15
    mov r11, SENT_X6
    movq xmm6, r11
    pinsrq xmm6, r11, 1
    mov r11, SENT_X7
    movq xmm7, r11
    pinsrq xmm7, r11, 1
    mov [probe_rsp_at_call], rsp
    call rax
probe_ret_site:
    add rsp, 40
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
    ret

; void probe_capture(void)   (called from PE code)
; Keeps every Microsoft x64 nonvolatile register, including RSI, RDI and XMM6-XMM15,
; which the System V hook may change.
probe_capture:
    mov [probe_captured + 0], rbx
    mov [probe_captured + 8], rbp
    mov [probe_captured + 16], rsi
    mov [probe_captured + 24], rdi
    mov [probe_captured + 32], r12
    mov [probe_captured + 40], r13
    mov [probe_captured + 48], r14
    mov [probe_captured + 56], r15
    mov rax, [rsp]
    mov [probe_captured + 64], rax
    lea rax, [rsp + 8]
    mov [probe_captured + 72], rax
    movdqu [probe_captured + 80], xmm6
    movdqu [probe_captured + 96], xmm7
    mov rax, [probe_hook]
    test rax, rax
    jz .done
    push rsi
    push rdi
    sub rsp, 168                ; ten XMM registers; RSP is 16-aligned at the call
    movdqu [rsp + 0], xmm6
    movdqu [rsp + 16], xmm7
    movdqu [rsp + 32], xmm8
    movdqu [rsp + 48], xmm9
    movdqu [rsp + 64], xmm10
    movdqu [rsp + 80], xmm11
    movdqu [rsp + 96], xmm12
    movdqu [rsp + 112], xmm13
    movdqu [rsp + 128], xmm14
    movdqu [rsp + 144], xmm15
    call rax
    movdqu xmm6, [rsp + 0]
    movdqu xmm7, [rsp + 16]
    movdqu xmm8, [rsp + 32]
    movdqu xmm9, [rsp + 48]
    movdqu xmm10, [rsp + 64]
    movdqu xmm11, [rsp + 80]
    movdqu xmm12, [rsp + 96]
    movdqu xmm13, [rsp + 112]
    movdqu xmm14, [rsp + 128]
    movdqu xmm15, [rsp + 144]
    add rsp, 168
    pop rdi
    pop rsi
.done:
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
