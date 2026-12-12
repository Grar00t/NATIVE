.file "attn_softmax.s"
.intel_syntax noprefix
# Integer softmax, kernel K3 of docs/specs/nexus-phase1-attention.md (v0.2).
# Linux x86-64 SysV, no libc.
#
# Shared contract of nx_softmax_scalar_p16 and nx_softmax_avx2_p16:
#   RDI  S, 16 x T int32 scores (kernel K2), row-major
#   RSI  P, 16 x T uint16 probabilities scaled to 65535, row-major (output)
#   EDX  T, a multiple of 16 in 16..256
#   ECX  M = round(beta * 2^19) in [2^14, 2^30), beta = alpha * log2(e) * 256
#   R8D  causal: position q0 of query row 0, row i sees keys j <= q0 + i,
#        and q0 + 16 <= T; or 0xFFFFFFFF for no mask
#   EAX  returns 0, or 64 when T, M or q0 is outside the contract; nothing
#        is written then
# Upper register halves are ignored. P must not overlap S.
#
# Per row, over visible keys (the definition both paths implement):
#   m = max s;  t = min(m - s, TCLAMP), TCLAMP = ceil(5888 * 2^19 / M)
#   v = (t*M + 2^18) >> 19      unsigned 32-bit; t*M + 2^18 < 2^32
#   e = LUT[v & 255] >> (v >> 8)  v <= 7936; e = 0 once v >= 5888
#   sum = sum of e in [2^22, 2^30];  R = floor(65535 * 2^37 / sum)
#   p = (e*R + 2^36) >> 37 <= 65535;  masked keys get p = 0
# Rule T1: commutative two-byte-VEX instructions name ymm8..ymm15 as the
# first source. LLVM swaps the sources otherwise to reach the shorter VEX
# prefix and GNU as does not, so the two binaries would differ.
.section .rodata
.balign 64
.global nx_softmax_lut
# LUT[r] = floor(2^22 * 2^(-r/256) + 1/2), r = 0..255.
nx_softmax_lut:
.long 4194304,4182963,4171652,4160372,4149123,4137904,4126715,4115557
.long 4104429,4093331,4082262,4071224,4060216,4049237,4038288,4027369
.long 4016479,4005619,3994788,3983986,3973214,3962470,3951756,3941071
.long 3930414,3919787,3909188,3898618,3888076,3877563,3867078,3856622
.long 3846194,3835794,3825422,3815078,3804763,3794475,3784215,3773982
.long 3763778,3753601,3743451,3733329,3723234,3713167,3703127,3693114
.long 3683128,3673169,3663237,3653332,3643453,3633601,3623776,3613978
.long 3604206,3594460,3584741,3575048,3565381,3555741,3546126,3536538
.long 3526975,3517438,3507927,3498442,3488983,3479549,3470140,3460757
.long 3451399,3442067,3432760,3423478,3414221,3404989,3395782,3386600
.long 3377443,3368311,3359203,3350120,3341061,3332027,3323018,3314032
.long 3305071,3296135,3287222,3278334,3269469,3260629,3251812,3243019
.long 3234251,3225505,3216784,3208086,3199411,3190760,3182133,3173528
.long 3164947,3156389,3147855,3139343,3130854,3122389,3113946,3105526
.long 3097129,3088754,3080403,3072073,3063767,3055482,3047221,3038981
.long 3030764,3022569,3014396,3006245,2998116,2990010,2981925,2973862
.long 2965821,2957801,2949804,2941828,2933873,2925940,2918028,2910138
.long 2902269,2894422,2886595,2878790,2871006,2863243,2855501,2847780
.long 2840080,2832400,2824742,2817104,2809486,2801890,2794314,2786758
.long 2779223,2771708,2764213,2756739,2749285,2741851,2734437,2727043
.long 2719670,2712316,2704982,2697668,2690373,2683099,2675844,2668609
.long 2661393,2654196,2647020,2639862,2632724,2625606,2618506,2611426
.long 2604365,2597323,2590300,2583295,2576310,2569344,2562397,2555468
.long 2548558,2541667,2534795,2527941,2521105,2514288,2507490,2500710
.long 2493948,2487205,2480479,2473772,2467083,2460412,2453760,2447125
.long 2440508,2433909,2427328,2420764,2414219,2407691,2401181,2394688
.long 2388213,2381755,2375315,2368892,2362487,2356099,2349728,2343375
.long 2337038,2330719,2324417,2318132,2311864,2305613,2299378,2293161
.long 2286960,2280777,2274610,2268459,2262325,2256208,2250108,2244023
.long 2237956,2231904,2225869,2219851,2213848,2207862,2201892,2195939
.long 2190001,2184079,2178174,2172284,2166410,2160552,2154710,2148884
.long 2143074,2137279,2131500,2125736,2119988,2114256,2108539,2102838
.balign 32
sm_iota: .long 0,1,2,3,4,5,6,7
sm_half: .quad 0x1000000000
sm_round: .long 0x40000
sm_255: .long 255
sm_8: .long 8
sm_intmin: .long 0x80000000
.section .text
.balign 64
.global nx_softmax_scalar_p16,nx_softmax_avx2_p16
# EDX T, ECX M, R8D q0. Returns EAX 0 or 64; other registers unchanged.
.Lsm_check:
 test edx,15
 jnz .Lsm_bad
 test edx,edx
 jz .Lsm_bad
 cmp edx,256
 ja .Lsm_bad
 cmp ecx,0x4000
 jb .Lsm_bad
 cmp ecx,0x40000000
 jae .Lsm_bad
 cmp r8d,-1
 je .Lsm_good
 mov eax,edx
 sub eax,16
 cmp r8d,eax
 ja .Lsm_bad
.Lsm_good:
 xor eax,eax
 ret
.Lsm_bad:
 mov eax,64
 ret
# Scalar oracle. Each e is computed twice: once for the sum, once for p.
# r12d T, r13d M, r14d TCLAMP, r15d q0, ebp row, ebx visible keys,
# r8d row max, r11 sum then R, r9 LUT.
nx_softmax_scalar_p16:
 call .Lsm_check
 test eax,eax
 jz .Lsms_start
 ret
.Lsms_start:
 push rbx
 push rbp
 push r12
 push r13
 push r14
 push r15
 mov r12d,edx
 mov r13d,ecx
 mov r15d,r8d
 mov eax,0xb8000000
 lea eax,[rax+r13-1]
 xor edx,edx
 div r13d
 mov r14d,eax
 lea r9,[rip+nx_softmax_lut]
 xor ebp,ebp
.Lsms_row:
 mov ebx,r12d
 cmp r15d,-1
 je .Lsms_max_start
 lea ebx,[r15+rbp+1]
.Lsms_max_start:
 mov r8d,[rdi]
 mov r10d,1
.Lsms_max:
 cmp r10d,ebx
 jae .Lsms_sum_start
 mov eax,[rdi+r10*4]
 cmp eax,r8d
 cmovg r8d,eax
 inc r10d
 jmp .Lsms_max
.Lsms_sum_start:
 xor r11d,r11d
 xor r10d,r10d
.Lsms_sum:
 mov edx,[rdi+r10*4]
 call .Lsms_e
 add r11d,eax
 inc r10d
 cmp r10d,ebx
 jb .Lsms_sum
 movabs rax,0x1fffe000000000
 xor edx,edx
 div r11
 mov r11,rax
 xor r10d,r10d
.Lsms_p:
 xor eax,eax
 cmp r10d,ebx
 jae .Lsms_store
 mov edx,[rdi+r10*4]
 call .Lsms_e
 imul rax,r11
 movabs rdx,0x1000000000
 add rax,rdx
 shr rax,37
.Lsms_store:
 mov [rsi+r10*2],ax
 inc r10d
 cmp r10d,r12d
 jb .Lsms_p
 lea rdi,[rdi+r12*4]
 lea rsi,[rsi+r12*2]
 inc ebp
 cmp ebp,16
 jb .Lsms_row
 pop r15
 pop r14
 pop r13
 pop r12
 pop rbp
 pop rbx
 xor eax,eax
 ret
# EDX score s; returns EAX = e (upper half of RAX zero). Uses ECX.
.Lsms_e:
 mov eax,r8d
 sub eax,edx
 cmp eax,r14d
 cmova eax,r14d
 imul eax,r13d
 add eax,0x40000
 shr eax,19
 mov ecx,eax
 shr ecx,8
 and eax,255
 mov eax,[r9+rax*4]
 shr eax,cl
 ret
# AVX2 path. The caller checks AVX2 first (nx_detect bit 0).
# Eight keys per vector. Keys past the visible prefix take INT_MIN in the
# max and e = 0 in the sum; chunks wholly past it are written as zero.
# ymm15 M, ymm14 TCLAMP, ymm13 2^18, ymm12 255, ymm11 8, ymm10 visible
# count, ymm9 row max, ymm8 sum then R, ymm7 2^36 per qword, ymm6 key
# indices, ymm5 INT_MIN. r10d T, r11d visible count, ebx row, r9 LUT.
nx_softmax_avx2_p16:
 call .Lsm_check
 test eax,eax
 jz .Lsma_start
 ret
.Lsma_start:
 push rbx
 mov r10d,edx
 mov r11d,ecx
 mov eax,0xb8000000
 lea eax,[rax+r11-1]
 xor edx,edx
 div r11d
 vmovd xmm14,eax
 vpbroadcastd ymm14,xmm14
 vmovd xmm15,r11d
 vpbroadcastd ymm15,xmm15
 vpbroadcastd ymm13,dword ptr [rip+sm_round]
 vpbroadcastd ymm12,dword ptr [rip+sm_255]
 vpbroadcastd ymm11,dword ptr [rip+sm_8]
 vpbroadcastq ymm7,qword ptr [rip+sm_half]
 vpbroadcastd ymm5,dword ptr [rip+sm_intmin]
 lea r9,[rip+nx_softmax_lut]
 xor ebx,ebx
.Lsma_row:
 mov r11d,r10d
 cmp r8d,-1
 je .Lsma_max_start
 lea r11d,[r8+rbx+1]
.Lsma_max_start:
 vmovd xmm10,r11d
 vpbroadcastd ymm10,xmm10
 vmovdqu ymm6,ymmword ptr [rip+sm_iota]
 vmovdqa ymm0,ymm5
 xor ecx,ecx
.Lsma_max:
 vpcmpgtd ymm2,ymm10,ymm6
 vmovdqu ymm1,ymmword ptr [rdi+rcx*4]
 vpblendvb ymm1,ymm5,ymm1,ymm2
 vpmaxsd ymm0,ymm0,ymm1
 vpaddd ymm6,ymm11,ymm6
 add ecx,8
 cmp ecx,r11d
 jb .Lsma_max
 vextracti128 xmm1,ymm0,1
 vpmaxsd xmm0,xmm0,xmm1
 vpshufd xmm1,xmm0,0x4e
 vpmaxsd xmm0,xmm0,xmm1
 vpshufd xmm1,xmm0,0xb1
 vpmaxsd xmm0,xmm0,xmm1
 vpbroadcastd ymm9,xmm0
 vmovdqu ymm6,ymmword ptr [rip+sm_iota]
 vpxor ymm8,ymm8,ymm8
 xor ecx,ecx
.Lsma_sum:
 vmovdqu ymm0,ymmword ptr [rdi+rcx*4]
 call .Lsma_e
 vpaddd ymm8,ymm8,ymm4
 vpaddd ymm6,ymm11,ymm6
 add ecx,8
 cmp ecx,r11d
 jb .Lsma_sum
 vextracti128 xmm1,ymm8,1
 vpaddd xmm0,xmm8,xmm1
 vpshufd xmm1,xmm0,0x4e
 vpaddd xmm0,xmm0,xmm1
 vpshufd xmm1,xmm0,0xb1
 vpaddd xmm0,xmm0,xmm1
 vmovd ecx,xmm0
 movabs rax,0x1fffe000000000
 xor edx,edx
 div rcx
 vmovd xmm8,eax
 vpbroadcastd ymm8,xmm8
 vmovdqu ymm6,ymmword ptr [rip+sm_iota]
 xor ecx,ecx
.Lsma_out:
 cmp ecx,r11d
 jae .Lsma_zero
 vmovdqu ymm0,ymmword ptr [rdi+rcx*4]
 call .Lsma_e
 # p = (e*R + 2^36) >> 37: even lanes, then odd lanes shifted down.
 vpmuludq ymm0,ymm8,ymm4
 vpsrlq ymm1,ymm4,32
 vpmuludq ymm1,ymm8,ymm1
 vpaddq ymm0,ymm0,ymm7
 vpaddq ymm1,ymm1,ymm7
 vpsrlq ymm0,ymm0,37
 vpsrlq ymm1,ymm1,37
 vpsllq ymm1,ymm1,32
 vpor ymm0,ymm0,ymm1
 vextracti128 xmm1,ymm0,1
 vpackusdw xmm0,xmm0,xmm1
 vmovdqu xmmword ptr [rsi+rcx*2],xmm0
 jmp .Lsma_next
.Lsma_zero:
 vpxor xmm0,xmm0,xmm0
 vmovdqu xmmword ptr [rsi+rcx*2],xmm0
.Lsma_next:
 vpaddd ymm6,ymm11,ymm6
 add ecx,8
 cmp ecx,r10d
 jb .Lsma_out
 lea rdi,[rdi+r10*4]
 lea rsi,[rsi+r10*2]
 inc ebx
 cmp ebx,16
 jb .Lsma_row
 vzeroupper
 pop rbx
 xor eax,eax
 ret
# YMM0 eight scores; returns YMM4 = e, zero for keys at or past the visible
# count. Uses YMM1..YMM3. vpgatherdd needs distinct destination, index and
# mask registers.
.Lsma_e:
 vpsubd ymm1,ymm9,ymm0
 vpminud ymm1,ymm1,ymm14
 vpmulld ymm1,ymm1,ymm15
 vpaddd ymm1,ymm13,ymm1
 vpsrld ymm1,ymm1,19
 vpsrld ymm2,ymm1,8
 vpand ymm1,ymm12,ymm1
 vpcmpeqd ymm3,ymm3,ymm3
 vpxor ymm4,ymm4,ymm4
 vpgatherdd ymm4,[r9+ymm1*4],ymm3
 vpsrlvd ymm4,ymm4,ymm2
 vpcmpgtd ymm3,ymm10,ymm6
 vpand ymm4,ymm4,ymm3
 ret
.section .note.GNU-stack,"",@progbits
