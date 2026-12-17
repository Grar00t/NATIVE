; scrub_avx512.asm — Bare-metal x86-64 AVX-512 non-temporal memory scrub
;                    with runtime CPUID/XGETBV gating, 4x unrolled ZMM body,
;                    scalar fallback, and System V + Microsoft x64 ABI entry points.
;
; Build:
;   nasm -f elf64 -Werror scrub_avx512.asm -o scrub_avx512.o
;
; Prototypes:
;   int      cpu_has_avx512_f_bw(void);
;   void     scrub_avx512(void *dst, size_t len, uint8_t value);       ; System V AMD64
;   void     scrub_avx512_msabi(void *dst, size_t len, uint8_t value); ; Microsoft x64
;   uint32_t scrub_get_last_path(void);
;
; System V AMD64 ABI (scrub_avx512):
;   Inputs:    rdi = dst, rsi = len, dl = value
;   Preserved: rbx, rbp, rsp, r12, r13, r14, r15
;   Clobbered: rax, rcx, rdx, rdi, rsi, zmm0, rflags
;
; Microsoft x64 ABI (scrub_avx512_msabi):
;   Inputs:    rcx = dst, rdx = len, r8b = value
;   Preserved: rbx, rbp, rdi, rsi, rsp, r12, r13, r14, r15, xmm6..xmm15
;   Clobbered: rax, rcx, rdx, r8, zmm0, rflags

default rel

global cpu_has_avx512_f_bw
global scrub_avx512
global scrub_avx512_msabi
global scrub_get_last_path

%define CPUID_LEAF1_ECX_OSXSAVE     (1 << 27)
%define CPUID_LEAF1_ECX_AVX         (1 << 28)
%define CPUID_LEAF1_ECX_REQ         (CPUID_LEAF1_ECX_OSXSAVE | CPUID_LEAF1_ECX_AVX)

%define CPUID_LEAF7_EBX_AVX512F     (1 << 16)
%define CPUID_LEAF7_EBX_AVX512BW    (1 << 30)
%define CPUID_LEAF7_EBX_REQ         (CPUID_LEAF7_EBX_AVX512F | CPUID_LEAF7_EBX_AVX512BW)

%define XCR0_AVX512_MASK            0xE6    ; XMM(1)|YMM(2)|opmask(5)|ZMM_Hi256(6)|Hi16_ZMM(7)

%define STATE_UNKNOWN               0
%define STATE_SUPPORTED             1
%define STATE_UNSUPPORTED           2

section .bss
align 4
avx512_tristate:    resb 1
scrub_last_path:    resb 1

section .text
align 16

cpu_has_avx512_f_bw:
    movzx   eax, byte [rel avx512_tristate]
    cmp     eax, STATE_SUPPORTED
    je      .ret_yes
    cmp     eax, STATE_UNSUPPORTED
    je      .ret_no

    push    rbx

    xor     eax, eax
    cpuid
    cmp     eax, 7
    jb      .mark_unsupported

    mov     eax, 1
    xor     ecx, ecx
    cpuid
    and     ecx, CPUID_LEAF1_ECX_REQ
    cmp     ecx, CPUID_LEAF1_ECX_REQ
    jne     .mark_unsupported

    xor     ecx, ecx
    xgetbv
    and     eax, XCR0_AVX512_MASK
    cmp     eax, XCR0_AVX512_MASK
    jne     .mark_unsupported

    mov     eax, 7
    xor     ecx, ecx
    cpuid
    and     ebx, CPUID_LEAF7_EBX_REQ
    cmp     ebx, CPUID_LEAF7_EBX_REQ
    jne     .mark_unsupported

    mov     byte [rel avx512_tristate], STATE_SUPPORTED
    pop     rbx
.ret_yes:
    mov     eax, 1
    ret

.mark_unsupported:
    mov     byte [rel avx512_tristate], STATE_UNSUPPORTED
    pop     rbx
.ret_no:
    xor     eax, eax
    ret

align 16
scrub_get_last_path:
    movzx   eax, byte [rel scrub_last_path]
    ret

align 16
scrub_avx512_msabi:
    push    rdi
    push    rsi
    sub     rsp, 8              ; Re-align rsp to 16-byte boundary before call
    mov     rdi, rcx            ; dst
    mov     rsi, rdx            ; len
    mov     edx, r8d            ; value (dl)
    call    scrub_avx512
    add     rsp, 8
    pop     rsi
    pop     rdi
    ret

align 16
scrub_avx512:
    test    rsi, rsi
    jz      .done

    test    rdi, rdi
    jz      .null_trap

    ; Preserve arguments across runtime ISA check (CPUID/XGETBV clobber rcx, rdx).
    ; 3 pushes (24 bytes) align rsp to 16 bytes before call.
    push    rdi
    push    rsi
    push    rdx
    call    cpu_has_avx512_f_bw
    pop     rdx
    pop     rsi
    pop     rdi

    test    eax, eax
    jz      .scalar_fallback

    ; --- AVX-512F + AVX-512BW Non-Temporal Pipeline ---
    mov     byte [rel scrub_last_path], STATE_SUPPORTED

    ; Stage 1 (Scalar Head): byte stores until ((uintptr_t)dst & 63) == 0 or len == 0.
.avx_head_loop:
    test    rdi, 63
    jz      .avx_body_check
    mov     byte [rdi], dl
    inc     rdi
    dec     rsi
    jnz     .avx_head_loop
    jmp     .done

    ; Stage 2 (Aligned Vector Body): guaranteed 64-byte aligned dst, len >= 64.
.avx_body_check:
    cmp     rsi, 64
    jb      .avx_tail_check

    movzx   eax, dl
    vpbroadcastb zmm0, eax

    cmp     rsi, 256
    jb      .avx_body_64

    ; Unrolled 4x64-byte (256B) non-temporal cache-line stores.
.avx_body_unrolled:
    vmovntdq [rdi],       zmm0
    vmovntdq [rdi + 64],  zmm0
    vmovntdq [rdi + 128], zmm0
    vmovntdq [rdi + 192], zmm0
    add     rdi, 256
    sub     rsi, 256
    cmp     rsi, 256
    jae     .avx_body_unrolled

    cmp     rsi, 64
    jb      .avx_body_fence

    ; Remaining full 64-byte cache lines.
.avx_body_64:
    vmovntdq [rdi], zmm0
    add     rdi, 64
    sub     rsi, 64
    cmp     rsi, 64
    jae     .avx_body_64

.avx_body_fence:
    sfence                      ; Guarantee global visibility of non-temporal stores
    vzeroupper

    ; Stage 3 (Scalar Tail): remaining len < 64 bytes.
.avx_tail_check:
    test    rsi, rsi
    jz      .done

.avx_tail_loop:
    mov     byte [rdi], dl
    inc     rdi
    dec     rsi
    jnz     .avx_tail_loop
    jmp     .done

    ; --- Scalar Fallback Pipeline ---
.scalar_fallback:
    mov     byte [rel scrub_last_path], STATE_UNSUPPORTED

.fb_head_loop:
    test    rdi, 63
    jz      .fb_body_check
    mov     byte [rdi], dl
    inc     rdi
    dec     rsi
    jnz     .fb_head_loop
    jmp     .done

.fb_body_check:
    cmp     rsi, 64
    jb      .fb_tail_check
    movzx   eax, dl

.fb_body_loop:
    mov     rcx, 64
    rep     stosb
    sub     rsi, 64
    cmp     rsi, 64
    jae     .fb_body_loop

.fb_tail_check:
    test    rsi, rsi
    jz      .done
    movzx   eax, dl
    mov     rcx, rsi
    rep     stosb

.done:
    ret

.null_trap:
    ud2

section .note.GNU-stack noalloc noexec nowrite progbits
