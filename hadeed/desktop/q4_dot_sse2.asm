/* Pure x86-64 SSE2 G4Q1 (Q4_G64 asymmetric) block dot product for Hadeed.
 * Block format (36 bytes = 64 weights):
 *   [0..1]  uint16_t scale (IEEE-754 binary16)
 *   [2..3]  uint16_t lo    (IEEE-754 binary16)
 *   [4..35] uint8_t  packed nibbles: low nibble = even idx, high nibble = odd idx
 *   w[2*k]   = lo + scale * (float)(nib[k] & 0x0f)
 *   w[2*k+1] = lo + scale * (float)(nib[k] >> 4)
 *
 * Signature (System V AMD64 ABI, zero stack/red-zone, zero libc):
 *   void q4_g64_dot_row_sse2(const uint8_t *blocks, const float *x,
 *                            uint64_t groups, float *out_sum);
 *
 * Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
.code64
.section .text,"ax",@progbits

/* Convert IEEE-754 binary16 in %r8d (0..65535) to binary32 in %eax,
 * then broadcast into all 4 lanes of \xmm_out. Clobbers %eax, %r10d, %r11d. */
.macro FP16_TO_F32_BCAST xmm_out
    movl    %r8d, %eax
    andl    $0x8000, %eax
    shll    $16, %eax               /* eax = sign32 */
    movl    %r8d, %r10d
    shrl    $10, %r10d
    andl    $0x1f, %r10d            /* r10d = exp16 */
    movl    %r8d, %r11d
    andl    $0x03ff, %r11d          /* r11d = frac16 */
    testl   %r10d, %r10d
    jz      1f                      /* zero or subnormal */
    cmpl    $31, %r10d
    je      2f                      /* inf or nan */
    addl    $112, %r10d
    shll    $23, %r10d
    shll    $13, %r11d
    orl     %r10d, %eax
    orl     %r11d, %eax
    jmp     3f
1:
    testl   %r11d, %r11d
    jz      3f                      /* signed zero: eax already holds sign32 */
    bsrl    %r11d, %r10d            /* r10d = msb index in 0..9 */
    movl    $10, %r8d
    subl    %r10d, %r8d             /* r8d = shift = 10 - msb */
    pushq   %rcx
    movl    %r8d, %ecx
    shll    %cl, %r11d
    popq    %rcx
    andl    $0x03ff, %r11d
    shll    $13, %r11d
    addl    $103, %r10d
    shll    $23, %r10d
    orl     %r10d, %eax
    orl     %r11d, %eax
    jmp     3f
2:
    shll    $13, %r11d
    orl     $0x7f800000, %eax
    orl     %r11d, %eax
3:
    movd    %eax, \xmm_out
    shufps  $0x00, \xmm_out, \xmm_out
.endm

.global q4_g64_dot_row_sse2
.type q4_g64_dot_row_sse2, @function
q4_g64_dot_row_sse2:
    pxor    %xmm7, %xmm7
    testq   %rdx, %rdx
    jz      .Lstore

.Lgroup:
    movzwl  0(%rdi), %r8d
    FP16_TO_F32_BCAST %xmm5         /* xmm5 = [scale, scale, scale, scale] */
    movzwl  2(%rdi), %r8d
    FP16_TO_F32_BCAST %xmm6         /* xmm6 = [lo, lo, lo, lo] */

    xorq    %r9, %r9
.Lchunk:
    movzwl  4(%rdi, %r9, 1), %eax   /* al = b0, ah = b1 */

    movl    %eax, %r10d
    andl    $0x0f, %r10d            /* n0 = b0 & 15 */
    movl    %eax, %r11d
    shrl    $4, %r11d
    andl    $0x0f, %r11d            /* n1 = b0 >> 4 */
    shlq    $32, %r11
    orq     %r11, %r10
    movq    %r10, %xmm0

    shrl    $8, %eax                /* eax = b1 */
    movl    %eax, %r10d
    andl    $0x0f, %r10d            /* n2 = b1 & 15 */
    shrl    $4, %eax                /* eax = n3 */
    shlq    $32, %rax
    orq     %rax, %r10
    movq    %r10, %xmm1
    punpcklqdq %xmm1, %xmm0         /* xmm0 = [n0, n1, n2, n3] (int32x4) */

    cvtdq2ps %xmm0, %xmm0           /* float32x4 */
    mulps   %xmm5, %xmm0            /* scale * q */
    addps   %xmm6, %xmm0            /* lo + scale * q */
    movups  (%rsi), %xmm2           /* x[0..3] */
    mulps   %xmm2, %xmm0            /* w * x */
    addps   %xmm0, %xmm7

    addq    $16, %rsi
    addq    $2, %r9
    cmpq    $32, %r9
    jne     .Lchunk

    addq    $36, %rdi
    decq    %rdx
    jnz     .Lgroup

    /* Horizontal sum of xmm7 = [a0, a1, a2, a3] using pure SSE2. */
    movaps  %xmm7, %xmm0
    shufps  $0x4e, %xmm0, %xmm0     /* [a2, a3, a0, a1] */
    addps   %xmm0, %xmm7            /* [a0+a2, a1+a3, ...] */
    movaps  %xmm7, %xmm0
    shufps  $0x11, %xmm0, %xmm0     /* [a1+a3, a0+a2, ...] */
    addss   %xmm0, %xmm7

.Lstore:
    movss   %xmm7, (%rcx)
    ret
.size q4_g64_dot_row_sse2, . - q4_g64_dot_row_sse2

.section .note.GNU-stack,"",@progbits
