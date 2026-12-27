; win32_trampoline.asm — MS x64 <-> System V AMD64 ABI bridge & import/trap thunks.
; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
;
; Build: nasm -f elf64 -Werror win32_trampoline.asm -o win32_trampoline.o

default rel

extern win32_dispatch_invoke
extern win32_unresolved_trap

global win32_trampoline_sse
global win32_trampoline_xmm
global win32_guest_stack_top
global win32_call_guest
global win32_guest_exit
global win32_get_thunk_ptr
global win32_get_unresolved_ptr

%define MAX_IMPORT_SLOTS     768
%define MAX_UNRESOLVED_SLOTS 256

section .bss
alignb 8
win32_trampoline_sse:  resd 1
alignb 8
win32_trampoline_xmm:  resq 4   ; xmm0..xmm3 low 64 bits captured on entry (SSE on)
alignb 8
win32_root_unwind_rsp: resq 1
win32_guest_stack_top: resq 1   ; the first call into the guest switches to it, unless 0

section .text
align 16

; uint64_t win32_call_guest(const void *entry, uint64_t rcx, uint64_t rdx,
;                           uint64_t r8, uint64_t r9)
; SysV inputs: rdi=entry, rsi=rcx, rdx=rdx, rcx=r8, r8=r9
win32_call_guest:
    push    rbx
    push    rbp
    push    r12
    push    r13
    push    r14
    push    r15

    xor     r12d, r12d
    cmp     qword [rel win32_root_unwind_rsp], 0
    jne     .nested
    mov     qword [rel win32_root_unwind_rsp], rsp
    mov     r12d, 1
    mov     r13, rsp                ; the guest keeps r13 (MS x64), so the return finds this stack
    cmp     qword [rel win32_guest_stack_top], 0
    je      .nested
    mov     rsp, qword [rel win32_guest_stack_top]
    sub     rsp, 8                  ; as after a call: RSP % 16 == 8
.nested:
    sub     rsp, 40                 ; 32-byte shadow space + 8-byte 16B alignment

    mov     rax, rdi                ; guest entry
    mov     r9, r8                  ; arg4 -> MS r9
    mov     r8, rcx                 ; arg3 -> MS r8
    mov     rcx, rsi                ; arg1 -> MS rcx (rdx already arg2)
    call    rax

    add     rsp, 40
    test    r12d, r12d
    jz      .done
    mov     rsp, r13
    mov     qword [rel win32_root_unwind_rsp], 0
.done:
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbp
    pop     rbx
    ret

align 16
; __attribute__((noreturn)) void win32_guest_exit(uint32_t exit_code)
win32_guest_exit:
    mov     eax, edi
    mov     rdx, qword [rel win32_root_unwind_rsp]
    test    rdx, rdx
    jz      .no_root
    mov     qword [rel win32_root_unwind_rsp], 0
    mov     rsp, rdx
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbp
    pop     rbx
    ret
.no_root:
    ud2

align 16
; MS x64 -> SysV AMD64 import dispatch bridge.
; On entry: eax = slot index, [rsp] = return address, [rsp+0x28..] = stack args 5..16.
win32_thunk_common:
    push    rbp
    mov     rbp, rsp                ; RSP % 16 == 0, [rbp+0x30] = arg5
    push    rdi
    push    rsi
    push    rbx
    sub     rsp, 296                ; 128B args[16] + 160B xmm6..15 + 8B pad -> RSP % 16 == 0

    mov     qword [rsp + 0],  rcx
    mov     qword [rsp + 8],  rdx
    mov     qword [rsp + 16], r8
    mov     qword [rsp + 24], r9
    mov     r10, qword [rbp + 0x30]
    mov     qword [rsp + 32], r10
    mov     r10, qword [rbp + 0x38]
    mov     qword [rsp + 40], r10
    mov     r10, qword [rbp + 0x40]
    mov     qword [rsp + 48], r10
    mov     r10, qword [rbp + 0x48]
    mov     qword [rsp + 56], r10
    mov     r10, qword [rbp + 0x50]
    mov     qword [rsp + 64], r10
    mov     r10, qword [rbp + 0x58]
    mov     qword [rsp + 72], r10
    mov     r10, qword [rbp + 0x60]
    mov     qword [rsp + 80], r10
    mov     r10, qword [rbp + 0x68]
    mov     qword [rsp + 88], r10
    mov     r10, qword [rbp + 0x70]
    mov     qword [rsp + 96], r10
    mov     r10, qword [rbp + 0x78]
    mov     qword [rsp + 104], r10
    mov     r10, qword [rbp + 0x80]
    mov     qword [rsp + 112], r10
    mov     r10, qword [rbp + 0x88]
    mov     qword [rsp + 120], r10

    cmp     dword [rel win32_trampoline_sse], 0
    je      .skip_xmm_save
    movq    qword [rel win32_trampoline_xmm + 0],  xmm0
    movq    qword [rel win32_trampoline_xmm + 8],  xmm1
    movq    qword [rel win32_trampoline_xmm + 16], xmm2
    movq    qword [rel win32_trampoline_xmm + 24], xmm3
    movdqu  [rsp + 128],  xmm6
    movdqu  [rsp + 144], xmm7
    movdqu  [rsp + 160], xmm8
    movdqu  [rsp + 176], xmm9
    movdqu  [rsp + 192], xmm10
    movdqu  [rsp + 208], xmm11
    movdqu  [rsp + 224], xmm12
    movdqu  [rsp + 240], xmm13
    movdqu  [rsp + 256], xmm14
    movdqu  [rsp + 272], xmm15
.skip_xmm_save:

    mov     edi, eax                ; SysV arg0: slot
    mov     rsi, rsp                ; SysV arg1: args
    call    win32_dispatch_invoke
    cmp     dword [rel win32_trampoline_sse], 0
    je      .skip_xmm0_mirror
    movq    xmm0, rax               ; double-returning shims (atof) return bits in rax;
                                    ; mirror to xmm0 per MS x64, integer callers ignore it.
                                    ; Skipped when SSE disabled: movq would #UD.
.skip_xmm0_mirror:

    cmp     dword [rel win32_trampoline_sse], 0
    je      .skip_xmm_rest
    movdqu  xmm6,  [rsp + 128]
    movdqu  xmm7,  [rsp + 144]
    movdqu  xmm8,  [rsp + 160]
    movdqu  xmm9,  [rsp + 176]
    movdqu  xmm10, [rsp + 192]
    movdqu  xmm11, [rsp + 208]
    movdqu  xmm12, [rsp + 224]
    movdqu  xmm13, [rsp + 240]
    movdqu  xmm14, [rsp + 256]
    movdqu  xmm15, [rsp + 272]
.skip_xmm_rest:

    add     rsp, 296
    pop     rbx
    pop     rsi
    pop     rdi
    pop     rbp
    ret

align 16
; MS x64 -> SysV AMD64 unresolved-API trap bridge.
win32_unresolved_common:
    push    rbp
    mov     rbp, rsp
    push    rdi
    push    rsi
    push    rbx
    sub     rsp, 168                ; 160B xmm6..15 + 8B pad -> RSP % 16 == 0

    cmp     dword [rel win32_trampoline_sse], 0
    je      .skip_uxmm_save
    movdqu  [rsp + 0],   xmm6
    movdqu  [rsp + 16],  xmm7
    movdqu  [rsp + 32],  xmm8
    movdqu  [rsp + 48],  xmm9
    movdqu  [rsp + 64],  xmm10
    movdqu  [rsp + 80],  xmm11
    movdqu  [rsp + 96],  xmm12
    movdqu  [rsp + 112], xmm13
    movdqu  [rsp + 128], xmm14
    movdqu  [rsp + 144], xmm15
.skip_uxmm_save:

    mov     edi, eax
    call    win32_unresolved_trap

    cmp     dword [rel win32_trampoline_sse], 0
    je      .skip_uxmm_rest
    movdqu  xmm6,  [rsp + 0]
    movdqu  xmm7,  [rsp + 16]
    movdqu  xmm8,  [rsp + 32]
    movdqu  xmm9,  [rsp + 48]
    movdqu  xmm10, [rsp + 64]
    movdqu  xmm11, [rsp + 80]
    movdqu  xmm12, [rsp + 96]
    movdqu  xmm13, [rsp + 112]
    movdqu  xmm14, [rsp + 128]
    movdqu  xmm15, [rsp + 144]
.skip_uxmm_rest:

    xor     eax, eax
    add     rsp, 168
    pop     rbx
    pop     rsi
    pop     rdi
    pop     rbp
    ret

; Per-slot import thunks (16-byte stride)
align 16
win32_thunk_stubs:
%assign idx 0
%rep MAX_IMPORT_SLOTS
    align 16
    mov     eax, idx
    jmp     win32_thunk_common
%assign idx idx + 1
%endrep

; Per-slot unresolved trap thunks (16-byte stride)
align 16
win32_unresolved_stubs:
%assign idx 0
%rep MAX_UNRESOLVED_SLOTS
    align 16
    mov     eax, idx
    jmp     win32_unresolved_common
%assign idx idx + 1
%endrep

align 16
; void *win32_get_thunk_ptr(uint32_t slot)
win32_get_thunk_ptr:
    cmp     edi, MAX_IMPORT_SLOTS
    jae     .null_ret
    mov     eax, edi
    shl     rax, 4
    lea     rdx, [rel win32_thunk_stubs]
    add     rax, rdx
    ret
.null_ret:
    xor     eax, eax
    ret

align 16
; void *win32_get_unresolved_ptr(uint32_t slot)
win32_get_unresolved_ptr:
    cmp     edi, MAX_UNRESOLVED_SLOTS
    jae     .null_ret
    mov     eax, edi
    shl     rax, 4
    lea     rdx, [rel win32_unresolved_stubs]
    add     rax, rdx
    ret
.null_ret:
    xor     eax, eax
    ret

; ---- msvcrt functions the guest calls without the bridge (MS x64 ABI) ----
%macro native 1
global win32_native_%1
align 16
win32_native_%1:
%endmacro
%macro x87_begin 0
    movsd   [rsp + 8], xmm0         ; the caller's shadow space
    fld     qword [rsp + 8]
%endmacro
%macro x87_end 0
    fstp    qword [rsp + 8]
    movsd   xmm0, [rsp + 8]
    ret
%endmacro

; int _setjmp(jmp_buf, void *frame): _JUMP_BUFFER of the x64 Windows headers
native setjmp
    mov     [rcx + 0x00], rdx
    mov     [rcx + 0x08], rbx
    lea     rax, [rsp + 8]
    mov     [rcx + 0x10], rax
    mov     [rcx + 0x18], rbp
    mov     [rcx + 0x20], rsi
    mov     [rcx + 0x28], rdi
    mov     [rcx + 0x30], r12
    mov     [rcx + 0x38], r13
    mov     [rcx + 0x40], r14
    mov     [rcx + 0x48], r15
    mov     rax, [rsp]
    mov     [rcx + 0x50], rax
    stmxcsr [rcx + 0x58]
    fnstcw  [rcx + 0x5c]
%assign r 6
%rep 10
    movups  [rcx + 0x60 + (r - 6) * 16], xmm %+ r
%assign r r + 1
%endrep
    xor     eax, eax
    ret

; void longjmp(jmp_buf, int): no __finally blocks are run on the way
native longjmp
    mov     eax, edx
    test    eax, eax
    jnz     .value
    inc     eax
.value:
    mov     rbx, [rcx + 0x08]
    mov     rbp, [rcx + 0x18]
    mov     rsi, [rcx + 0x20]
    mov     rdi, [rcx + 0x28]
    mov     r12, [rcx + 0x30]
    mov     r13, [rcx + 0x38]
    mov     r14, [rcx + 0x40]
    mov     r15, [rcx + 0x48]
    ldmxcsr [rcx + 0x58]
    fldcw   [rcx + 0x5c]
%assign r 6
%rep 10
    movups  xmm %+ r, [rcx + 0x60 + (r - 6) * 16]
%assign r r + 1
%endrep
    mov     rsp, [rcx + 0x10]
    jmp     [rcx + 0x50]

%macro x87_round 1                  ; rounding control bits
    fnstcw  [rsp + 16]
    mov     ax, [rsp + 16]
    and     ax, 0xf3ff
    or      ax, %1
    mov     [rsp + 18], ax
    fldcw   [rsp + 18]
    frndint
    fldcw   [rsp + 16]
%endmacro
native ceil
    x87_begin
    x87_round 0x0800
    x87_end
native floor
    x87_begin
    x87_round 0x0400
    x87_end
native sqrt
    sqrtsd  xmm0, xmm0
    ret
native fabs
    x87_begin
    fabs
    x87_end
native sin
    x87_begin
    fsin
    x87_end
native cos
    x87_begin
    fcos
    x87_end
native tan
    x87_begin
    fptan
    fstp    st0
    x87_end
native atan
    x87_begin
    fld1
    fpatan
    x87_end
native atan2
    x87_begin
    movsd   [rsp + 16], xmm1
    fld     qword [rsp + 16]
    fpatan
    x87_end
native log
    fldln2
    x87_begin
    fyl2x
    x87_end
native log10
    fldlg2
    x87_begin
    fyl2x
    x87_end
native fmod
    movsd   [rsp + 16], xmm1
    fld     qword [rsp + 16]
    x87_begin
.more:
    fprem
    fnstsw  ax
    test    ah, 4
    jnz     .more
    fstp    st1
    x87_end

section .note.GNU-stack noalloc noexec nowrite progbits
