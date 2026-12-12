.file "attn_qk.s"
.intel_syntax noprefix
# Attention scores, kernel K2 of docs/specs/nexus-phase1-attention.md.
# S[i][n] = sum over d of Q[i][d]*K[n][d], signed INT8 inputs, int32 output.
# Linux x86-64 SysV, no libc.
#
# Shared contract of nx_qk_scalar_i8, nx_qk_avx2_i8 and nx_qk_amx_i8:
#   RDI  Q, 16 x 64 int8, row-major (1 KiB)
#   RSI  K cache, T/16 blocks of 1 KiB (layout below)
#   RDX  S, 16 x T int32, row-major (row stride 4*T bytes)
#   ECX  T, a multiple of 16 in 16..256; the upper half of RCX is ignored
#   EAX  returns 0, or 64 when T is outside the contract; nothing is
#        written then
# S must not overlap Q or the K cache.
# Every S element is written on success. |S| <= 64*128*128 = 1,048,576, so
# int32 sums are exact in any order and the three paths agree bit for bit.
#
# K cache layout: block b holds keys 16b..16b+15 as a dword transpose,
#   Kt[b][g][4n + l] = K[16b + n][4g + l],  g, n in 0..15, l in 0..3,
# i.e. 16 rows of 64 bytes, the B operand TDPBSSD reads without repacking.
.section .rodata
.balign 64
# Palette 1, all eight tiles 16 rows x 64 bytes.
nx_qk_tilecfg:
.byte 1,0
.zero 14
.word 64,64,64,64,64,64,64,64
.zero 16
.byte 16,16,16,16,16,16,16,16
.zero 8
.section .text
.balign 64
.global nx_kcache_put_i8,nx_qk_scalar_i8,nx_qk_avx2_i8,nx_qk_amx_i8
# RDI K cache, RSI one key row (64 int8), EDX key index n in 0..255.
# Writes the row's 16 dwords to Kt[n/16][g][4(n%16)..4(n%16)+3].
# Returns 0, or 64 when n > 255 (nothing written).
nx_kcache_put_i8:
 cmp edx,255
 ja .Lput_contract
 mov eax,edx
 shr eax,4
 shl eax,10
 and edx,15
 lea rdi,[rdi+rax]
 lea rdi,[rdi+rdx*4]
 xor ecx,ecx
.Lput_dword:
 mov eax,[rsi+rcx*4]
 mov r8d,ecx
 shl r8d,6
 mov [rdi+r8],eax
 inc ecx
 cmp ecx,16
 jb .Lput_dword
 xor eax,eax
 ret
.Lput_contract:
 mov eax,64
 ret
# Scalar oracle: one output at a time, K read through the layout formula.
nx_qk_scalar_i8:
 test ecx,15
 jnz .Lqk_contract
 test ecx,ecx
 jz .Lqk_contract
 cmp ecx,256
 ja .Lqk_contract
 push rbx
 push r12
 mov r12d,ecx
 xor r8d,r8d
.Lqks_i:
 xor r9d,r9d
.Lqks_n:
 xor eax,eax
 xor r10d,r10d
.Lqks_d:
 mov r11d,r8d
 shl r11d,6
 add r11d,r10d
 movsx ecx,byte ptr [rdi+r11]
 # Kt offset: (n/16)*1024 + (d/4)*64 + (n%16)*4 + d%4
 mov r11d,r9d
 shr r11d,4
 shl r11d,10
 mov ebx,r10d
 shr ebx,2
 shl ebx,6
 add r11d,ebx
 mov ebx,r9d
 and ebx,15
 lea r11d,[r11+rbx*4]
 mov ebx,r10d
 and ebx,3
 add r11d,ebx
 movsx r11d,byte ptr [rsi+r11]
 imul ecx,r11d
 add eax,ecx
 inc r10d
 cmp r10d,64
 jb .Lqks_d
 mov r11d,r8d
 imul r11d,r12d
 add r11d,r9d
 mov [rdx+r11*4],eax
 inc r9d
 cmp r9d,r12d
 jb .Lqks_n
 inc r8d
 cmp r8d,16
 jb .Lqks_i
 pop r12
 pop rbx
 xor eax,eax
 ret
.Lqk_contract:
 mov eax,64
 ret
# AVX2 path. The caller checks AVX2 first (nx_detect bit 0).
# For one query row and one key block: each Kt row g is 16 keys x 4 lanes.
# vpmovsxbw widens 4 keys (16 bytes) to int16; vpmaddwd against the four
# Q[i][4g..4g+3] values leaves two partial sums per key. Partials stay
# exact (16*2*16384 per accumulator) and vphaddd adds each pair at the end.
nx_qk_avx2_i8:
 test ecx,15
 jnz .Lqk_contract
 test ecx,ecx
 jz .Lqk_contract
 cmp ecx,256
 ja .Lqk_contract
 push rbx
 # r8 S row stride in bytes, r9d key blocks left, rsi current Kt block,
 # rdx S column of the current block.
 mov r8d,ecx
 shl r8d,2
 mov r9d,ecx
 shr r9d,4
.Lqka_block:
 mov rax,rdx
 mov r10,rdi
 xor ecx,ecx
.Lqka_row:
 vpxor ymm0,ymm0,ymm0
 vpxor ymm1,ymm1,ymm1
 vpxor ymm2,ymm2,ymm2
 vpxor ymm3,ymm3,ymm3
 # r10 walks Q row i four bytes per g and ends at row i+1.
 mov r11,rsi
 mov ebx,16
.Lqka_g:
 # Q[i][4g..4g+3] as int16, repeated for four keys.
 vpbroadcastd xmm4,dword ptr [r10]
 vpmovsxbw ymm4,xmm4
 vpmovsxbw ymm5,xmmword ptr [r11]
 vpmaddwd ymm5,ymm5,ymm4
 vpaddd ymm0,ymm0,ymm5
 vpmovsxbw ymm5,xmmword ptr [r11+16]
 vpmaddwd ymm5,ymm5,ymm4
 vpaddd ymm1,ymm1,ymm5
 vpmovsxbw ymm5,xmmword ptr [r11+32]
 vpmaddwd ymm5,ymm5,ymm4
 vpaddd ymm2,ymm2,ymm5
 vpmovsxbw ymm5,xmmword ptr [r11+48]
 vpmaddwd ymm5,ymm5,ymm4
 vpaddd ymm3,ymm3,ymm5
 add r10,4
 add r11,64
 dec ebx
 jnz .Lqka_g
 # ymm0 = [k0a k0b k1a k1b | k2a k2b k3a k3b], ymm1 the same for k4..k7.
 # vphaddd gives [k0 k1 k4 k5 | k2 k3 k6 k7]; vpermq 0xd8 orders it.
 vphaddd ymm0,ymm0,ymm1
 vphaddd ymm2,ymm2,ymm3
 vpermq ymm0,ymm0,0xd8
 vpermq ymm2,ymm2,0xd8
 vmovdqu ymmword ptr [rax],ymm0
 vmovdqu ymmword ptr [rax+32],ymm2
 add rax,r8
 inc ecx
 cmp ecx,16
 jb .Lqka_row
 add rsi,1024
 add rdx,64
 dec r9d
 jnz .Lqka_block
 vzeroupper
 pop rbx
 xor eax,eax
 ret
# AMX path. The caller must have had nx_amx_enable succeed in this process.
# Tiles: tmm4 = Q (loaded once); tmm5, tmm6 = Kt blocks; tmm0..tmm3 = S for
# four consecutive key blocks. One TDPBSSD per block: head dimension 64 is
# exactly one K step. S tiles are stored with row stride 4*T.
nx_qk_amx_i8:
 test ecx,15
 jnz .Lqk_contract
 test ecx,ecx
 jz .Lqk_contract
 cmp ecx,256
 ja .Lqk_contract
 mov r8d,ecx
 shl r8d,2
 mov r9d,ecx
 shr r9d,4
 ldtilecfg [rip+nx_qk_tilecfg]
 mov eax,64
 tileloadd tmm4,[rdi+rax*1]
.Lqkx_four:
 cmp r9d,4
 jb .Lqkx_one
 tilezero tmm0
 tilezero tmm1
 tilezero tmm2
 tilezero tmm3
 tileloadd tmm5,[rsi+rax*1]
 tdpbssd tmm0,tmm4,tmm5
 tileloadd tmm6,[rsi+rax*1+1024]
 tdpbssd tmm1,tmm4,tmm6
 tileloadd tmm5,[rsi+rax*1+2048]
 tdpbssd tmm2,tmm4,tmm5
 tileloadd tmm6,[rsi+rax*1+3072]
 tdpbssd tmm3,tmm4,tmm6
 tilestored [rdx+r8*1],tmm0
 tilestored [rdx+r8*1+64],tmm1
 tilestored [rdx+r8*1+128],tmm2
 tilestored [rdx+r8*1+192],tmm3
 add rsi,4096
 add rdx,256
 sub r9d,4
 jmp .Lqkx_four
.Lqkx_one:
 test r9d,r9d
 jz .Lqkx_done
 tilezero tmm0
 tileloadd tmm5,[rsi+rax*1]
 tdpbssd tmm0,tmm4,tmm5
 tilestored [rdx+r8*1],tmm0
 add rsi,1024
 add rdx,64
 dec r9d
 jmp .Lqkx_one
.Lqkx_done:
 tilerelease
 xor eax,eax
 ret
.section .note.GNU-stack,"",@progbits
