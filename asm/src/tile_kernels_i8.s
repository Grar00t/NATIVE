.file "tile_kernels_i8.s"
.intel_syntax noprefix
# Verification paths for nx_gemm_amx_i8 in tile_kernels.s. Both share its
# contract: signed INT8 C16x16=A16x64 * B64x16, A and B row-major, C
# row-major int32. Every sum is at most 64*16384 in magnitude, so int32
# accumulation is exact in any order. Linux x86-64, no libc.
.section .bss
.balign 64
nx_avx2_packed: .skip 2048
.section .text
.balign 64
.global nx_gemm_scalar_i8,nx_gemm_avx2_i8
# Scalar oracle: movsx, imul and add, one output at a time.
nx_gemm_scalar_i8:
 xor r8d,r8d
.Lsi8_i:
 xor r9d,r9d
.Lsi8_j:
 xor eax,eax
 xor r10d,r10d
.Lsi8_k:
 mov r11d,r8d
 shl r11d,6
 add r11d,r10d
 movsx ecx,byte ptr [rdi+r11]
 mov r11d,r10d
 shl r11d,4
 add r11d,r9d
 movsx r11d,byte ptr [rsi+r11]
 imul ecx,r11d
 add eax,ecx
 inc r10d
 cmp r10d,64
 jb .Lsi8_k
 mov r11d,r8d
 shl r11d,4
 add r11d,r9d
 mov [rdx+r11*4],eax
 inc r9d
 cmp r9d,16
 jb .Lsi8_j
 inc r8d
 cmp r8d,16
 jb .Lsi8_i
 ret
# AVX2 path. The caller checks AVX2 first (nx_detect bit 0). B rows 2g and
# 2g+1 are widened to one int16 pair per column; vpmaddwd then adds
# A[i,2g]*B[2g,n] and A[i,2g+1]*B[2g+1,n]. A pair sum is at most 32768, so
# vpmaddwd never saturates. nx_avx2_packed is single-threaded scratch.
nx_gemm_avx2_i8:
 push rbx
 lea rbx,[rip+nx_avx2_packed]
 xor r8d,r8d
.Lpk2_group:
 xor r9d,r9d
.Lpk2_col:
 mov eax,r8d
 shl eax,5
 add eax,r9d
 movsx ecx,byte ptr [rsi+rax]
 movsx r10d,byte ptr [rsi+rax+16]
 shl r10d,16
 movzx ecx,cx
 or ecx,r10d
 mov eax,r8d
 shl eax,6
 lea eax,[rax+r9*4]
 mov [rbx+rax],ecx
 inc r9d
 cmp r9d,16
 jb .Lpk2_col
 inc r8d
 cmp r8d,32
 jb .Lpk2_group
 xor r8d,r8d
.Lavx2i8_row:
 vpxor ymm0,ymm0,ymm0
 vpxor ymm1,ymm1,ymm1
 xor r9d,r9d
.Lavx2i8_group:
 mov eax,r8d
 shl eax,6
 lea eax,[rax+r9*2]
 movsx ecx,byte ptr [rdi+rax]
 movsx r10d,byte ptr [rdi+rax+1]
 shl r10d,16
 movzx ecx,cx
 or ecx,r10d
 vmovd xmm2,ecx
 vpbroadcastd ymm2,xmm2
 mov eax,r9d
 shl eax,6
 vpmaddwd ymm3,ymm2,ymmword ptr [rbx+rax]
 vpaddd ymm0,ymm0,ymm3
 vpmaddwd ymm3,ymm2,ymmword ptr [rbx+rax+32]
 vpaddd ymm1,ymm1,ymm3
 inc r9d
 cmp r9d,32
 jb .Lavx2i8_group
 mov eax,r8d
 shl eax,6
 vmovdqu ymmword ptr [rdx+rax],ymm0
 vmovdqu ymmword ptr [rdx+rax+32],ymm1
 inc r8d
 cmp r8d,16
 jb .Lavx2i8_row
 vzeroupper
 pop rbx
 ret
.section .note.GNU-stack,"",@progbits
