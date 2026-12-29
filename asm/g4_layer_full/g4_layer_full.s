# g4_layer_full.s: Gemma 4 31B full-attention decoder layer (L5 or L59), run
# straight from model-00002-of-00002.safetensors. x86-64, AVX2/FMA + x87,
# raw Linux syscalls only: no libc, no BLAS, no Python.
#
#   g4_layer_full SHARD2 [5|59] < hidden_in.f32 > hidden_out.f32
#
# stdin:  1..32 x 5376 FP32 hidden states.
# stdout: T x 5376 FP32 hidden states after the selected full_attention layer.
#
# Full-attention geometry:
#   32 query heads x 512, 4 KV heads x 512 (8:1 GQA), attention_k_eq_v=true
#   (v is a separate copy of raw k_proj -> unweighted rmsnorm, no RoPE;
#    k gets k_norm + proportional RoPE),
#   proportional RoPE: theta=1e6, denom=512 (HD_FULL), j=0..63 rotated against
#   indices 256..319 (+1024 bytes), remaining pairs 64..255 unrotated.
.intel_syntax noprefix
.include "g4_full_equs.s"

.equ ROW_BYTES, H * 4

.macro LPTR reg, idx
    mov rax, [rip+ltbl]
    mov \reg, [rax+\idx*8]
    add \reg, [rip+base]
.endm
.macro SAY m
    lea rsi, [rip+\m]
    mov edx, \m\()_len
    call say
.endm
.macro MSG name, text
\name: .ascii "\text\n"
.equ \name\()_len, . - \name
.endm

.section .rodata
.balign 8
k_gelu_c:   .double 0.7978845608028654    # sqrt(2/pi)
k_gelu_a:   .double 0.044715
k_half:     .double 0.5
k_two:      .double 2.0
f_one:      .float 1.0
f_eps:      .float 0.000001
i_512:      .long 512
i_6:        .long 6
i_exp_mask: .long 0x7F800000

.balign 8
# Layer offset table indices:
# 0:input_ln 1:layer_scalar 2:down_proj 3:gate_proj 4:up_proj
# 5:post_attn_ln 6:post_ff_ln 7:pre_ff_ln 8:k_norm 9:k_proj
# 10:o_proj 11:q_norm 12:q_proj 13:map_end
tbl_l5:
    .quad L5_INPUT_LAYERNORM_OFF
    .quad L5_LAYER_SCALAR_OFF
    .quad L5_DOWN_PROJ_OFF
    .quad L5_GATE_PROJ_OFF
    .quad L5_UP_PROJ_OFF
    .quad L5_POST_ATTENTION_LAYERNORM_OFF
    .quad L5_POST_FEEDFORWARD_LAYERNORM_OFF
    .quad L5_PRE_FEEDFORWARD_LAYERNORM_OFF
    .quad L5_K_NORM_OFF
    .quad L5_K_PROJ_OFF
    .quad L5_O_PROJ_OFF
    .quad L5_Q_NORM_OFF
    .quad L5_Q_PROJ_OFF
    .quad L5_MAP_END

tbl_l59:
    .quad L59_INPUT_LAYERNORM_OFF
    .quad L59_LAYER_SCALAR_OFF
    .quad L59_DOWN_PROJ_OFF
    .quad L59_GATE_PROJ_OFF
    .quad L59_UP_PROJ_OFF
    .quad L59_POST_ATTENTION_LAYERNORM_OFF
    .quad L59_POST_FEEDFORWARD_LAYERNORM_OFF
    .quad L59_PRE_FEEDFORWARD_LAYERNORM_OFF
    .quad L59_K_NORM_OFF
    .quad L59_K_PROJ_OFF
    .quad L59_O_PROJ_OFF
    .quad L59_Q_NORM_OFF
    .quad L59_Q_PROJ_OFF
    .quad L59_MAP_END

MSG m_l5,    "g4_layer_full: layer 5 (full_attention, 32q/4kv, hd=512, k=v, prop RoPE 1e6/512)"
MSG m_l59,   "g4_layer_full: layer 59 (full_attention, 32q/4kv, hd=512, k=v, prop RoPE 1e6/512)"
MSG m_done,  "g4_layer_full: done"
MSG m_usage, "usage: g4_layer_full model-00002-of-00002.safetensors [5|59] < hidden_in.f32 > hidden_out.f32"
MSG m_io,    "error: cannot open or map S2 shard (too short?)"
MSG m_in,    "error: need 1..32 x 5376 FP32 hidden rows on stdin"

.section .bss
.balign 64
x:      .skip TMAX*H*4
hbuf:   .skip TMAX*H*4
tbuf:   .skip TMAX*H*4
q:      .skip TMAX*NQ_FULL*4
k:      .skip TMAX*NKV_FULL*4
v:      .skip TMAX*NKV_FULL*4      # separate V buffer (raw k_proj -> weightless rmsnorm, no RoPE)
att:    .skip TMAX*NQ_FULL*4
g:      .skip TMAX*FF*4
u:      .skip TMAX*FF*4
row:    .skip FF*4
wvec:   .skip H*4
cosT:   .skip TMAX*HALF_ROT*4
sinT:   .skip TMAX*HALF_ROT*4
invf:   .skip HALF_ROT*8           # float64 inv_freq[0..63]
scores: .skip TMAX*4
statb:  .skip 144
ntok:   .skip 8
base:   .skip 8
ltbl:   .skip 8
scratch:.skip 16

.text
.global _start
_start:
    mov rax, [rsp]                  # argc
    cmp rax, 2
    je .Lpick_l5
    cmp rax, 3
    jne usage
    mov rsi, [rsp+24]               # argv[2]
    cmp byte ptr [rsi], '5'
    jne usage
    cmp byte ptr [rsi+1], 0
    je .Lpick_l5
    cmp byte ptr [rsi+1], '9'
    jne usage
    cmp byte ptr [rsi+2], 0
    jne usage
    lea rax, [rip+tbl_l59]
    mov [rip+ltbl], rax
    SAY m_l59
    jmp .Lopen_shard
.Lpick_l5:
    lea rax, [rip+tbl_l5]
    mov [rip+ltbl], rax
    SAY m_l5

.Lopen_shard:
    mov rdi, [rsp+16]               # argv[1] = SHARD2
    mov eax, 2                      # open(path, O_RDONLY)
    xor esi, esi
    xor edx, edx
    syscall
    test rax, rax
    js io_fail
    mov r12, rax
    mov eax, 5                      # fstat
    mov rdi, r12
    lea rsi, [rip+statb]
    syscall
    test rax, rax
    jnz io_fail
    mov rax, [rip+ltbl]
    mov r13, [rax+13*8]             # required map_end
    cmp [rip+statb+48], r13
    jb io_fail
    lea rsi, [r13+4095]             # page-aligned map_len
    and rsi, -4096
    mov eax, 9                      # mmap(0, map_len, PROT_READ, MAP_PRIVATE, fd, 0)
    xor edi, edi
    mov edx, 1
    mov r10d, 2
    mov r8, r12
    xor r9d, r9d
    syscall
    cmp rax, -4096
    ja io_fail
    mov [rip+base], rax

    # Read 1..TMAX rows of H FP32 elements from stdin into x
    xor ebx, ebx
.Lrd:
    xor eax, eax                    # read(0, x + ebx, TMAX*ROW_BYTES + 4 - ebx)
    xor edi, edi
    lea rsi, [rip+x]
    add rsi, rbx
    mov edx, TMAX*ROW_BYTES + 4
    sub edx, ebx
    jle bad_input
    syscall
    test rax, rax
    js io_fail
    jz .Lrd_done
    add rbx, rax
    cmp rbx, TMAX*ROW_BYTES
    ja bad_input
    jmp .Lrd
.Lrd_done:
    test rbx, rbx
    jz bad_input
    mov rax, rbx
    xor edx, edx
    mov ecx, ROW_BYTES
    div rcx
    test rdx, rdx
    jnz bad_input
    test rax, rax
    jz bad_input
    cmp rax, TMAX
    ja bad_input
    mov [rip+ntok], rax

    # ---- attention block ----
    lea rsi, [rip+x]
    lea rdi, [rip+hbuf]
    LPTR rdx, 0                     # input_layernorm
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows

    LPTR rdi, 12                    # q_proj: [16384, 5376]
    lea rsi, [rip+hbuf]
    lea rdx, [rip+q]
    mov ecx, H
    mov r8d, NQ_FULL
    call matmul

    LPTR rdi, 9                     # k_proj: [2048, 5376]
    lea rsi, [rip+hbuf]
    lea rdx, [rip+k]
    mov ecx, H
    mov r8d, NKV_FULL
    call matmul

    # attention_k_eq_v=true: V is a separate copy of raw k_proj BEFORE k_norm & RoPE
    lea rsi, [rip+k]
    lea rdi, [rip+v]
    imul rcx, [rip+ntok], NKV_FULL
    rep movsd

    # head RMS norms: Q (q_norm), K (k_norm), V (weightless)
    lea rsi, [rip+q]
    mov rdi, rsi
    LPTR rdx, 11                    # q_norm [512]
    mov ecx, HD_FULL
    mov r8, [rip+ntok]
    shl r8, 5                       # ntok * 32 Q heads
    call rmsnorm_rows

    lea rsi, [rip+k]
    mov rdi, rsi
    LPTR rdx, 8                     # k_norm [512]
    mov ecx, HD_FULL
    mov r8, [rip+ntok]
    shl r8, 2                       # ntok * 4 KV heads
    call rmsnorm_rows

    lea rsi, [rip+v]
    mov rdi, rsi
    xor edx, edx                    # weightless rmsnorm on V, no RoPE
    mov ecx, HD_FULL
    mov r8, [rip+ntok]
    shl r8, 2                       # ntok * 4 KV heads
    call rmsnorm_rows

    # proportional RoPE (theta=1e6, denom=512, j=0..63) on Q and K only
    call rope_tables
    lea rdi, [rip+q]
    mov esi, 32
    call rope_apply
    lea rdi, [rip+k]
    mov esi, 4
    call rope_apply

    call attention

    LPTR rdi, 10                    # o_proj: [5376, 16384]
    lea rsi, [rip+att]
    lea rdx, [rip+tbuf]
    mov ecx, NQ_FULL
    mov r8d, H
    call matmul

    lea rsi, [rip+tbuf]
    mov rdi, rsi
    LPTR rdx, 5                     # post_attention_layernorm
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    call add_residual

    # ---- MLP block ----
    lea rsi, [rip+x]
    lea rdi, [rip+hbuf]
    LPTR rdx, 7                     # pre_feedforward_layernorm
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows

    LPTR rdi, 3                     # gate_proj: [21504, 5376]
    lea rsi, [rip+hbuf]
    lea rdx, [rip+g]
    mov ecx, H
    mov r8d, FF
    call matmul

    LPTR rdi, 4                     # up_proj: [21504, 5376]
    lea rsi, [rip+hbuf]
    lea rdx, [rip+u]
    mov ecx, H
    mov r8d, FF
    call matmul

    call geglu

    LPTR rdi, 2                     # down_proj: [5376, 21504]
    lea rsi, [rip+g]
    lea rdx, [rip+tbuf]
    mov ecx, FF
    mov r8d, H
    call matmul

    lea rsi, [rip+tbuf]
    mov rdi, rsi
    LPTR rdx, 6                     # post_feedforward_layernorm
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    call add_residual

    # ---- layer_scalar (scalar BF16 with exp==0 flush) ----
    LPTR rax, 1
    movzx eax, word ptr [rax]
    shl eax, 16
    test eax, 0x7F800000
    jnz .Lscalar_ok
    xor eax, eax
.Lscalar_ok:
    vmovd xmm1, eax
    vbroadcastss ymm1, xmm1
    lea rdi, [rip+x]
    imul rcx, [rip+ntok], H
    call scale_vec

    # ---- write ntok * H FP32 to stdout ----
    lea rsi, [rip+x]
    imul rdx, [rip+ntok], ROW_BYTES
.Lwr:
    mov eax, 1                      # write(1, rsi, rdx)
    mov edi, 1
    syscall
    test rax, rax
    jle io_fail
    add rsi, rax
    sub rdx, rax
    jnz .Lwr

    SAY m_done
    xor edi, edi
    jmp exit

usage:
    SAY m_usage
    mov edi, 64
    jmp exit
io_fail:
    SAY m_io
    mov edi, 66
    jmp exit
bad_input:
    SAY m_in
    mov edi, 65
exit:
    mov eax, 60
    syscall

# say(rsi=msg, edx=len) to stderr
say:
    mov edi, 2
    mov eax, 1
    syscall
    ret

# bf16_to_f32(rsi=src, rdi=dst, rcx=n, n % 8 == 0). Clobbers rsi, rdi, rcx, ymm0, ymm2-4.
# Flushes BF16 subnormals and -0.0 (exp == 0) to +0.0 before downstream FMA/x87 math.
bf16_to_f32:
    vpbroadcastd ymm2, dword ptr [rip+i_exp_mask]
    vpxor ymm4, ymm4, ymm4
.Lbf16:
    vpmovzxwd ymm0, [rsi]
    vpslld ymm0, ymm0, 16
    vpand ymm3, ymm0, ymm2
    vpcmpeqd ymm3, ymm3, ymm4
    vpandn ymm0, ymm3, ymm0
    vmovups [rdi], ymm0
    add rsi, 16
    add rdi, 32
    sub rcx, 8
    jnz .Lbf16
    ret

# scale_vec(rdi=ptr, rcx=n, ymm1=factor), n % 8 == 0.
scale_vec:
    vmulps ymm0, ymm1, [rdi]
    vmovups [rdi], ymm0
    add rdi, 32
    sub rcx, 8
    jnz scale_vec
    ret

# dot(rsi=a, rdi=b, rcx=n, n % 32 == 0) -> xmm0. Touches only rsi, rdi, rcx, ymm0-4.
dot:
    vxorps ymm0, ymm0, ymm0
    vxorps ymm1, ymm1, ymm1
    vxorps ymm2, ymm2, ymm2
    vxorps ymm3, ymm3, ymm3
.Ldot:
    vmovups ymm4, [rsi]
    vfmadd231ps ymm0, ymm4, [rdi]
    vmovups ymm4, [rsi+32]
    vfmadd231ps ymm1, ymm4, [rdi+32]
    vmovups ymm4, [rsi+64]
    vfmadd231ps ymm2, ymm4, [rdi+64]
    vmovups ymm4, [rsi+96]
    vfmadd231ps ymm3, ymm4, [rdi+96]
    add rsi, 128
    add rdi, 128
    sub rcx, 32
    jnz .Ldot
    vaddps ymm0, ymm0, ymm1
    vaddps ymm2, ymm2, ymm3
    vaddps ymm0, ymm0, ymm2
    vextractf128 xmm1, ymm0, 1
    vaddps xmm0, xmm0, xmm1
    vhaddps xmm0, xmm0, xmm0
    vhaddps xmm0, xmm0, xmm0
    ret

# matmul(rdi=W bf16 [out][in], rsi=X f32 [T][in], rdx=Y f32 [T][out], rcx=in, r8=out)
matmul:
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    mov r12, rdi
    mov r13, rsi
    mov r14, rdx
    mov r15, rcx
    mov rbp, r8
    xor ebx, ebx
.Lmm_row:
    mov rsi, r12
    lea rdi, [rip+row]
    mov rcx, r15
    call bf16_to_f32
    xor r9d, r9d
    mov r10, r13
    lea r11, [r14+rbx*4]
.Lmm_tok:
    lea rsi, [rip+row]
    mov rdi, r10
    mov rcx, r15
    call dot
    vmovss [r11], xmm0
    lea r10, [r10+r15*4]
    lea r11, [r11+rbp*4]
    inc r9
    cmp r9, [rip+ntok]
    jb .Lmm_tok
    lea r12, [r12+r15*2]
    inc rbx
    cmp rbx, rbp
    jb .Lmm_row
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
    ret

# rmsnorm_rows(rsi=src, rdi=dst, rdx=weight bf16 or 0, rcx=n, r8=rows)
rmsnorm_rows:
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov r12, rsi
    mov r13, rdi
    mov r14, rcx
    mov r15, r8
    mov rbx, rdx
    test rdx, rdx
    jz .Lrn_row
    mov rsi, rdx
    lea rdi, [rip+wvec]
    call bf16_to_f32
.Lrn_row:
    mov rsi, r12
    mov rdi, r12
    mov rcx, r14
    call dot
    vcvtsi2ss xmm1, xmm1, r14
    vdivss xmm0, xmm0, xmm1
    vaddss xmm0, xmm0, [rip+f_eps]
    vsqrtss xmm0, xmm0, xmm0
    vmovss xmm1, [rip+f_one]
    vdivss xmm1, xmm1, xmm0
    vbroadcastss ymm1, xmm1
    xor ecx, ecx
    lea rdx, [rip+wvec]
.Lrn_col:
    vmulps ymm0, ymm1, [r12+rcx*4]
    test rbx, rbx
    jz .Lrn_store
    vmulps ymm0, ymm0, [rdx+rcx*4]
.Lrn_store:
    vmovups [r13+rcx*4], ymm0
    add rcx, 8
    cmp rcx, r14
    jb .Lrn_col
    lea r12, [r12+r14*4]
    lea r13, [r13+r14*4]
    dec r15
    jnz .Lrn_row
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

# x87: st0 = 2^st0, by integer and fraction parts.
x87_pow2:
    fld st(0)
    frndint
    fxch
    fsub st(0), st(1)
    f2xm1
    fld1
    faddp
    fscale
    fstp st(1)
    ret

# x87: st0 = e^st0
x87_exp:
    fldl2e
    fmulp
    jmp x87_pow2

# Proportional RoPE tables: inv_freq[j] = 1e6^(-2j / 512) for j = 0..63 (HALF_ROT).
# cosT/sinT store 64 floats per position; pairs 64..255 are unrotated (cos=1, sin=0).
rope_tables:
    xor ecx, ecx
.Lrt_freq:
    lea eax, [rcx+rcx]
    mov [rip+scratch], eax
    fild dword ptr [rip+scratch]
    fidiv dword ptr [rip+i_512]
    fldl2t
    fmulp
    fimul dword ptr [rip+i_6]
    fchs
    call x87_pow2
    lea rax, [rip+invf]
    fstp qword ptr [rax+rcx*8]
    inc ecx
    cmp ecx, HALF_ROT
    jb .Lrt_freq
    xor r8d, r8d
.Lrt_pos:
    mov [rip+scratch], r8d
    xor ecx, ecx
.Lrt_j:
    fild dword ptr [rip+scratch]
    lea rax, [rip+invf]
    fmul qword ptr [rax+rcx*8]
    fsincos
    mov rax, r8
    shl rax, 6                      # pos * 64
    add rax, rcx
    lea rdx, [rip+cosT]
    fstp dword ptr [rdx+rax*4]
    lea rdx, [rip+sinT]
    fstp dword ptr [rdx+rax*4]
    inc ecx
    cmp ecx, HALF_ROT
    jb .Lrt_j
    inc r8
    cmp r8, [rip+ntok]
    jb .Lrt_pos
    ret

# rope_apply(rdi=tensor [T][heads][512], esi=heads)
# Rotates pairs (j, 256+j) for j = 0..63; indices 64..255 and 320..511 untouched.
rope_apply:
    xor r8d, r8d
.Lra_pos:
    mov rax, r8
    shl rax, 8                      # pos * 64 * 4 bytes
    lea r10, [rip+cosT]
    add r10, rax
    lea r11, [rip+sinT]
    add r11, rax
    mov r9d, esi
.Lra_head:
    xor ecx, ecx
.Lra_j:
    vmovups ymm0, [rdi+rcx*4]
    vmovups ymm1, [rdi+rcx*4+1024]  # +256 floats = +1024 bytes
    vmovups ymm2, [r10+rcx*4]
    vmovups ymm3, [r11+rcx*4]
    vmulps ymm4, ymm0, ymm2
    vmulps ymm5, ymm1, ymm3
    vsubps ymm4, ymm4, ymm5
    vmulps ymm5, ymm1, ymm2
    vmulps ymm6, ymm0, ymm3
    vaddps ymm5, ymm5, ymm6
    vmovups [rdi+rcx*4], ymm4
    vmovups [rdi+rcx*4+1024], ymm5
    add ecx, 8
    cmp ecx, HALF_ROT
    jb .Lra_j
    add rdi, HD_FULL*4              # next head (+2048 bytes)
    dec r9d
    jnz .Lra_head
    inc r8
    cmp r8, [rip+ntok]
    jb .Lra_pos
    ret

# Causal softmax attention, scaling 1.0 (q/k are RMS-normed).
# 32 Q heads, 4 KV heads (8:1 GQA: kv_head = q_head >> 3), HD_FULL = 512.
attention:
    push rbx
    push r12
    push r13
    push r14
    push r15
    xor r12d, r12d                  # t
.Lat_t:
    xor r13d, r13d                  # h (0..31)
.Lat_h:
    mov rax, r12
    shl rax, 5
    add rax, r13
    shl rax, 11                     # * (512 * 4 = 2048 bytes)
    lea rbx, [rip+q]
    add rbx, rax                    # rbx = q[t][h]
    mov r14, r13
    shr r14, 3                      # GQA 8:1 -> KV head 0..3
    shl r14, 11                     # KV head byte offset in a token row
    xor r15d, r15d                  # j (0..t)
.Lat_score:
    mov rax, r15
    shl rax, 13                     # j * (4 heads * 512 * 4 = 8192 bytes)
    lea rdi, [rip+k]
    add rdi, rax
    add rdi, r14
    mov rsi, rbx
    mov ecx, HD_FULL
    call dot
    lea rax, [rip+scores]
    vmovss [rax+r15*4], xmm0
    inc r15
    cmp r15, r12
    jbe .Lat_score
    lea rax, [rip+scores]
    vmovss xmm1, [rax]
    xor ecx, ecx
.Lat_max:
    vmaxss xmm1, xmm1, [rax+rcx*4]
    inc rcx
    cmp rcx, r12
    jbe .Lat_max
    vxorps xmm2, xmm2, xmm2
    xor ecx, ecx
.Lat_exp:
    vmovss xmm0, [rax+rcx*4]
    vsubss xmm0, xmm0, xmm1
    vmovss [rip+scratch], xmm0
    fld dword ptr [rip+scratch]
    call x87_exp
    fstp dword ptr [rax+rcx*4]
    vaddss xmm2, xmm2, [rax+rcx*4]
    inc rcx
    cmp rcx, r12
    jbe .Lat_exp
    mov rax, r12
    shl rax, 5
    add rax, r13
    shl rax, 11
    lea rdi, [rip+att]
    add rdi, rax
    vxorps ymm0, ymm0, ymm0
    xor ecx, ecx
.Lat_zero:
    vmovups [rdi+rcx*4], ymm0
    add ecx, 8
    cmp ecx, HD_FULL
    jb .Lat_zero
    xor r15d, r15d
.Lat_v:
    lea rax, [rip+scores]
    vmovss xmm0, [rax+r15*4]
    vdivss xmm0, xmm0, xmm2
    vbroadcastss ymm0, xmm0
    mov rax, r15
    shl rax, 13
    lea rsi, [rip+v]
    add rsi, rax
    add rsi, r14
    xor ecx, ecx
.Lat_acc:
    vmovups ymm1, [rdi+rcx*4]
    vfmadd231ps ymm1, ymm0, [rsi+rcx*4]
    vmovups [rdi+rcx*4], ymm1
    add ecx, 8
    cmp ecx, HD_FULL
    jb .Lat_acc
    inc r15
    cmp r15, r12
    jbe .Lat_v
    inc r13
    cmp r13, 32
    jb .Lat_h
    inc r12
    cmp r12, [rip+ntok]
    jb .Lat_t
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    ret

# g = gelu_tanh(g) * u over T x 21504
geglu:
    lea rdi, [rip+g]
    lea rsi, [rip+u]
    imul rcx, [rip+ntok], FF
.Lgg:
    fld dword ptr [rdi]
    fld st(0)
    fmul st(0), st(0)
    fmul st(0), st(1)
    fmul qword ptr [rip+k_gelu_a]
    fadd st(0), st(1)
    fmul qword ptr [rip+k_gelu_c]
    fadd st(0), st(0)
    call x87_exp
    fld1
    faddp
    fld qword ptr [rip+k_two]
    fdiv st(0), st(1)
    fstp st(1)
    fld1
    fsub st(0), st(1)
    fstp st(1)
    fld1
    faddp
    fmulp
    fmul qword ptr [rip+k_half]
    fstp dword ptr [rdi]
    vmovss xmm0, [rdi]
    vmulss xmm0, xmm0, [rsi]
    vmovss [rdi], xmm0
    add rdi, 4
    add rsi, 4
    dec rcx
    jnz .Lgg
    ret

# x += tbuf over T x 5376
add_residual:
    lea rdi, [rip+x]
    lea rsi, [rip+tbuf]
    imul rcx, [rip+ntok], H
.Lres:
    vmovups ymm0, [rdi]
    vaddps ymm0, ymm0, [rsi]
    vmovups [rdi], ymm0
    add rdi, 32
    add rsi, 32
    sub rcx, 8
    jnz .Lres
    ret
.section .note.GNU-stack,"",@progbits
