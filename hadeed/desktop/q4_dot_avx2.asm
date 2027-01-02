/* Pure x86-64 AVX2 + FMA + F16C G4Q1 (Q4_G64 asymmetric) block dot product.
 * Block format (36 bytes = 64 weights):
 *   [0..1]  uint16_t scale (IEEE-754 binary16)
 *   [2..3]  uint16_t lo    (IEEE-754 binary16)
 *   [4..35] uint8_t  packed nibbles: low nibble = even idx, high nibble = odd idx
 *
 * Signature (System V AMD64 ABI, zero stack/red-zone, zero libc):
 *   void q4_g64_dot_row_avx2(const uint8_t *blocks, const float *x,
 *                            uint64_t groups, float *out_sum);
 *
 * Caller MUST verify CPUID(AVX2 + FMA + F16C) and OSXSAVE/XCR0[2:0]==7 first.
 * Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
.code64
.section .text,"ax",@progbits

.global q4_g64_dot_row_avx2
.type q4_g64_dot_row_avx2, @function
q4_g64_dot_row_avx2:
    vxorps  %ymm7, %ymm7, %ymm7
    vxorps  %ymm8, %ymm8, %ymm8
    testq   %rdx, %rdx
    jz      .Lstore_avx2

    movl    $0x0f0f0f0f, %eax
    vmovd   %eax, %xmm15
    vpbroadcastd %xmm15, %xmm15

.Lgroup_avx2:
    vmovd   0(%rdi), %xmm0          /* [scale16, lo16] */
    vcvtph2ps %xmm0, %xmm0          /* xmm0 = [scale, lo, ...] */
    vbroadcastss %xmm0, %ymm5       /* ymm5 = scale */
    vpermilps $0x55, %xmm0, %xmm1
    vbroadcastss %xmm1, %ymm6       /* ymm6 = lo */

    xorq    %r9, %r9
.Lchunk_avx2:
    vmovq   4(%rdi, %r9, 1), %xmm0  /* 8 bytes = 16 nibbles */
    vpand   %xmm15, %xmm0, %xmm1    /* even nibbles */
    vpsrlw  $4, %xmm0, %xmm2
    vpand   %xmm15, %xmm2, %xmm2    /* odd nibbles */
    vpunpcklbw %xmm2, %xmm1, %xmm0  /* interleaved 16 bytes [n0..n15] */

    vpmovzxbd %xmm0, %ymm1          /* n0..n7 as int32x8 */
    vcvtdq2ps %ymm1, %ymm1          /* float32x8 */
    vfmadd213ps %ymm6, %ymm5, %ymm1 /* w0..7 = scale * q + lo */
    vfmadd231ps 0(%rsi), %ymm1, %ymm7

    vpsrldq $8, %xmm0, %xmm0        /* shift n8..n15 into low 8 bytes */
    vpmovzxbd %xmm0, %ymm2
    vcvtdq2ps %ymm2, %ymm2
    vfmadd213ps %ymm6, %ymm5, %ymm2 /* w8..15 = scale * q + lo */
    vfmadd231ps 32(%rsi), %ymm2, %ymm8

    addq    $64, %rsi
    addq    $8, %r9
    cmpq    $32, %r9
    jne     .Lchunk_avx2

    addq    $36, %rdi
    decq    %rdx
    jnz     .Lgroup_avx2

    /* Horizontal sum of ymm7 + ymm8 into xmm7[0]. */
    vaddps  %ymm8, %ymm7, %ymm7
    vextractf128 $1, %ymm7, %xmm0
    vaddps  %xmm0, %xmm7, %xmm7
    vhaddps %xmm7, %xmm7, %xmm7
    vhaddps %xmm7, %xmm7, %xmm7

.Lstore_avx2:
    vmovss  %xmm7, (%rcx)
    vzeroupper
    ret
.size q4_g64_dot_row_avx2, . - q4_g64_dot_row_avx2

.section .note.GNU-stack,"",@progbits
