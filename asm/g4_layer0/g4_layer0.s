# g4_layer0.s: Gemma 4 31B, embeddings + decoder layer 0, run straight from
# Google's model-00001-of-00002.safetensors. x86-64, AVX2/FMA + x87, Linux
# syscalls only: no libc, no BLAS, no Python.
#
#   g4_layer0 SHARD1 < tokens.u32 > hidden.f32
#
# stdin: 1..32 token ids (uint32 LE). stdout: tokens x 5376 FP32, the hidden
# state after layer 0. Weights stay BF16 in the mapped file; math is FP32.
# Layer 0 is a sliding-attention layer: 32 query heads, 16 KV heads, head
# dim 256, RoPE theta 10000, window 1024 (wider than TMAX, so causal only).
.intel_syntax noprefix
.include "g4_l0_equs.s"

.equ H,     5376
.equ NQ,    8192          # 32 heads x 256
.equ NKV,   4096          # 16 heads x 256
.equ FF,    21504
.equ HD,    256
.equ TMAX,  32
.equ VOCAB, 262144
.equ MAP_LEN, ((L0_MAP_END + 4095) / 4096) * 4096
.if TMAX > 1024
.error "sliding window not implemented beyond 1024 tokens"
.endif

.macro TPTR reg, off
    movabs \reg, \off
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
f_embscale: .float 73.32121111929359      # sqrt(5376)
i_256:      .long 256
i_4:        .long 4
i_exp_mask: .long 0x7F800000
MSG m_hello, "reading BF16 weights from model-00001-of-00002.safetensors"
MSG m_embed, "embedding    262144 x 5376"
MSG m_qkv,   "q k v        8192x5376  4096x5376  4096x5376"
MSG m_norm,  "head norms   RoPE theta 10000"
MSG m_attn,  "attention    32 query heads, 16 kv heads"
MSG m_oproj, "o_proj       5376x8192"
MSG m_mlp,   "mlp          21504x5376 x2, 5376x21504"
MSG m_done,  "layer 0 done"
MSG m_usage, "usage: g4_layer0 model-00001-of-00002.safetensors < tokens.u32 > hidden.f32"
MSG m_io,    "error: cannot open or map the shard (too short?)"
MSG m_tok,   "error: need 1..32 uint32 token ids < 262144 on stdin"

.section .bss
.balign 64
x:      .skip TMAX*H*4
hbuf:   .skip TMAX*H*4
tbuf:   .skip TMAX*H*4
q:      .skip TMAX*NQ*4
k:      .skip TMAX*NKV*4
v:      .skip TMAX*NKV*4
att:    .skip TMAX*NQ*4
g:      .skip TMAX*FF*4
u:      .skip TMAX*FF*4
row:    .skip FF*4
wvec:   .skip H*4
cosT:   .skip TMAX*128*4
sinT:   .skip TMAX*128*4
invf:   .skip 128*4
scores: .skip TMAX*4
tokens: .skip TMAX*4+4
statb:  .skip 144
ntok:   .skip 8
base:   .skip 8
scratch: .skip 16

.text
.global _start
_start:
    cmp qword ptr [rsp], 2
    jne usage
    SAY m_hello
    mov rdi, [rsp+16]
    mov eax, 2                      # open(path, O_RDONLY)
    xor esi, esi
    xor edx, edx
    syscall
    test rax, rax
    js io_fail
    mov r12, rax
    mov eax, 5                      # fstat: the file must hold every tensor we touch
    mov rdi, r12
    lea rsi, [rip+statb]
    syscall
    test rax, rax
    jnz io_fail
    movabs rax, L0_MAP_END
    cmp [rip+statb+48], rax
    jb io_fail
    mov eax, 9                      # mmap(0, len, PROT_READ, MAP_PRIVATE, fd, 0)
    xor edi, edi
    movabs rsi, MAP_LEN
    mov edx, 1
    mov r10d, 2
    mov r8, r12
    xor r9d, r9d
    syscall
    cmp rax, -4096
    ja io_fail
    mov [rip+base], rax

    xor ebx, ebx                    # read token ids
.Lread:
    xor eax, eax
    xor edi, edi
    lea rsi, [rip+tokens]
    add rsi, rbx
    mov edx, TMAX*4+4
    sub edx, ebx
    jz bad_tokens
    syscall
    cmp rax, -4
    je .Lread
    test rax, rax
    js bad_tokens
    jz .Lread_done
    add rbx, rax
    jmp .Lread
.Lread_done:
    test ebx, 3
    jnz bad_tokens
    shr ebx, 2
    jz bad_tokens
    cmp ebx, TMAX
    ja bad_tokens
    mov [rip+ntok], rbx

    # ---- embeddings: x[t] = E[id] * sqrt(hidden) ----
    SAY m_embed
    xor r13d, r13d
.Lemb:
    lea rax, [rip+tokens]
    mov eax, [rax+r13*4]
    cmp eax, VOCAB
    jae bad_tokens
    imul rax, rax, H*2
    movabs rsi, L0_EMBED_OFF
    add rsi, rax
    add rsi, [rip+base]
    imul rdi, r13, H*4
    lea rcx, [rip+x]
    add rdi, rcx
    mov ecx, H
    call bf16_to_f32
    imul rdi, r13, H*4
    lea rcx, [rip+x]
    add rdi, rcx
    vbroadcastss ymm1, [rip+f_embscale]
    mov ecx, H
    call scale_vec
    inc r13
    cmp r13, [rip+ntok]
    jb .Lemb

    # ---- attention block ----
    SAY m_qkv
    lea rsi, [rip+x]
    lea rdi, [rip+hbuf]
    TPTR rdx, L0_INPUT_LAYERNORM_OFF
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    TPTR rdi, L0_Q_PROJ_OFF
    lea rsi, [rip+hbuf]
    lea rdx, [rip+q]
    mov ecx, H
    mov r8d, NQ
    call matmul
    TPTR rdi, L0_K_PROJ_OFF
    lea rsi, [rip+hbuf]
    lea rdx, [rip+k]
    mov ecx, H
    mov r8d, NKV
    call matmul
    TPTR rdi, L0_V_PROJ_OFF
    lea rsi, [rip+hbuf]
    lea rdx, [rip+v]
    mov ecx, H
    mov r8d, NKV
    call matmul

    SAY m_norm
    lea rsi, [rip+q]
    mov rdi, rsi
    TPTR rdx, L0_Q_NORM_OFF
    mov ecx, HD
    mov r8, [rip+ntok]
    shl r8, 5
    call rmsnorm_rows
    lea rsi, [rip+k]
    mov rdi, rsi
    TPTR rdx, L0_K_NORM_OFF
    mov ecx, HD
    mov r8, [rip+ntok]
    shl r8, 4
    call rmsnorm_rows
    lea rsi, [rip+v]                # v_norm has no learned scale
    mov rdi, rsi
    xor edx, edx
    mov ecx, HD
    mov r8, [rip+ntok]
    shl r8, 4
    call rmsnorm_rows
    call rope_tables
    lea rdi, [rip+q]
    mov esi, 32
    call rope_apply
    lea rdi, [rip+k]
    mov esi, 16
    call rope_apply

    SAY m_attn
    call attention

    SAY m_oproj
    TPTR rdi, L0_O_PROJ_OFF
    lea rsi, [rip+att]
    lea rdx, [rip+tbuf]
    mov ecx, NQ
    mov r8d, H
    call matmul
    lea rsi, [rip+tbuf]
    mov rdi, rsi
    TPTR rdx, L0_POST_ATTENTION_LAYERNORM_OFF
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    call add_residual

    # ---- MLP block ----
    SAY m_mlp
    lea rsi, [rip+x]
    lea rdi, [rip+hbuf]
    TPTR rdx, L0_PRE_FEEDFORWARD_LAYERNORM_OFF
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    TPTR rdi, L0_GATE_PROJ_OFF
    lea rsi, [rip+hbuf]
    lea rdx, [rip+g]
    mov ecx, H
    mov r8d, FF
    call matmul
    TPTR rdi, L0_UP_PROJ_OFF
    lea rsi, [rip+hbuf]
    lea rdx, [rip+u]
    mov ecx, H
    mov r8d, FF
    call matmul
    call geglu
    TPTR rdi, L0_DOWN_PROJ_OFF
    lea rsi, [rip+g]
    lea rdx, [rip+tbuf]
    mov ecx, FF
    mov r8d, H
    call matmul
    lea rsi, [rip+tbuf]
    mov rdi, rsi
    TPTR rdx, L0_POST_FEEDFORWARD_LAYERNORM_OFF
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    call add_residual

    SAY m_done                      # x *= layer_scalar (one BF16 value)
    TPTR rax, L0_LAYER_SCALAR_OFF
    movzx eax, word ptr [rax]
    shl eax, 16
    vmovd xmm1, eax
    vbroadcastss ymm1, xmm1
    lea rdi, [rip+x]
    imul rcx, [rip+ntok], H
    call scale_vec

    lea rsi, [rip+x]                # stdout: the hidden state
    imul rdx, [rip+ntok], H*4
.Lwrite:
    mov edi, 1
    mov eax, 1
    syscall
    cmp rax, -4
    je .Lwrite
    test rax, rax
    jle io_fail
    add rsi, rax
    sub rdx, rax
    jnz .Lwrite
    xor edi, edi
    jmp exit

usage:
    SAY m_usage
    mov edi, 64
    jmp exit
io_fail:
    SAY m_io
    mov edi, 74
    jmp exit
bad_tokens:
    SAY m_tok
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

# matmul(rdi=W bf16 [out][in], rsi=X [T][in], rdx=Y [T][out], rcx=in, r8=out)
# Each weight row is widened once, then dotted with every token.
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
# y = x * (mean(x^2) + eps)^-0.5 [* w], as Gemma4RMSNorm does in FP32.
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

# inv_freq[j] = 10000^(-2j/256); cos/sin of position * inv_freq, j < 128.
rope_tables:
    xor ecx, ecx
.Lrt_freq:
    lea eax, [rcx+rcx]
    mov [rip+scratch], eax
    fild dword ptr [rip+scratch]
    fidiv dword ptr [rip+i_256]
    fldl2t
    fmulp
    fimul dword ptr [rip+i_4]
    fchs
    call x87_pow2
    lea rax, [rip+invf]
    fstp dword ptr [rax+rcx*4]
    inc ecx
    cmp ecx, 128
    jb .Lrt_freq
    xor r8d, r8d
.Lrt_pos:
    xor ecx, ecx
.Lrt_j:
    vcvtsi2ss xmm0, xmm0, r8d
    lea rax, [rip+invf]
    vmulss xmm0, xmm0, [rax+rcx*4]
    vmovss [rip+scratch], xmm0
    fld dword ptr [rip+scratch]
    fsincos
    mov rax, r8
    shl rax, 7
    add rax, rcx
    lea rdx, [rip+cosT]
    fstp dword ptr [rdx+rax*4]
    lea rdx, [rip+sinT]
    fstp dword ptr [rdx+rax*4]
    inc ecx
    cmp ecx, 128
    jb .Lrt_j
    inc r8
    cmp r8, [rip+ntok]
    jb .Lrt_pos
    ret

# rope_apply(rdi=tensor [T][heads][256], esi=heads)
# x1' = x1*cos - x2*sin, x2' = x2*cos + x1*sin  (rotate_half form)
rope_apply:
    xor r8d, r8d
.Lra_pos:
    mov rax, r8
    shl rax, 9
    lea r10, [rip+cosT]
    add r10, rax
    lea r11, [rip+sinT]
    add r11, rax
    mov r9d, esi
.Lra_head:
    xor ecx, ecx
.Lra_j:
    vmovups ymm0, [rdi+rcx*4]
    vmovups ymm1, [rdi+rcx*4+512]
    vmovups ymm2, [r10+rcx*4]
    vmovups ymm3, [r11+rcx*4]
    vmulps ymm4, ymm0, ymm2
    vmulps ymm5, ymm1, ymm3
    vsubps ymm4, ymm4, ymm5
    vmulps ymm5, ymm1, ymm2
    vmulps ymm6, ymm0, ymm3
    vaddps ymm5, ymm5, ymm6
    vmovups [rdi+rcx*4], ymm4
    vmovups [rdi+rcx*4+512], ymm5
    add ecx, 8
    cmp ecx, 128
    jb .Lra_j
    add rdi, HD*4
    dec r9d
    jnz .Lra_head
    inc r8
    cmp r8, [rip+ntok]
    jb .Lra_pos
    ret

# Causal softmax attention, scaling 1.0 (q/k are RMS-normed). Query head h
# reads KV head h/2.
attention:
    push rbx
    push r12
    push r13
    push r14
    push r15
    xor r12d, r12d                  # t
.Lat_t:
    xor r13d, r13d                  # h
.Lat_h:
    mov rax, r12
    shl rax, 5
    add rax, r13
    shl rax, 10
    lea rbx, [rip+q]
    add rbx, rax                    # rbx = q[t][h]
    mov r14, r13
    shr r14, 1
    shl r14, 10                     # KV head byte offset in a token row
    xor r15d, r15d                  # j
.Lat_score:
    mov rax, r15
    shl rax, 14                     # j * 16 heads * 256 * 4
    lea rdi, [rip+k]
    add rdi, rax
    add rdi, r14
    mov rsi, rbx
    mov ecx, HD
    call dot
    lea rax, [rip+scores]
    vmovss [rax+r15*4], xmm0
    inc r15
    cmp r15, r12
    jbe .Lat_score
    lea rax, [rip+scores]           # max
    vmovss xmm1, [rax]
    xor ecx, ecx
.Lat_max:
    vmaxss xmm1, xmm1, [rax+rcx*4]
    inc rcx
    cmp rcx, r12
    jbe .Lat_max
    vxorps xmm2, xmm2, xmm2         # p = exp(s - max), sum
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
    mov rax, r12                    # out = sum_j (p_j / sum) v[j]
    shl rax, 5
    add rax, r13
    shl rax, 10
    lea rdi, [rip+att]
    add rdi, rax
    vxorps ymm0, ymm0, ymm0
    xor ecx, ecx
.Lat_zero:
    vmovups [rdi+rcx*4], ymm0
    add ecx, 8
    cmp ecx, HD
    jb .Lat_zero
    xor r15d, r15d
.Lat_v:
    lea rax, [rip+scores]
    vmovss xmm0, [rax+r15*4]
    vdivss xmm0, xmm0, xmm2
    vbroadcastss ymm0, xmm0
    mov rax, r15
    shl rax, 14
    lea rsi, [rip+v]
    add rsi, rax
    add rsi, r14
    xor ecx, ecx
.Lat_acc:
    vmovups ymm1, [rdi+rcx*4]
    vfmadd231ps ymm1, ymm0, [rsi+rcx*4]
    vmovups [rdi+rcx*4], ymm1
    add ecx, 8
    cmp ecx, HD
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

# g = gelu_tanh(g) * u over T x 21504; GELU in x87 double, rounded to FP32
# before the product, as torch does.
geglu:
    lea rdi, [rip+g]
    lea rsi, [rip+u]
    imul rcx, [rip+ntok], FF
.Lgg:
    fld dword ptr [rdi]             # x
    fld st(0)
    fmul st(0), st(0)
    fmul st(0), st(1)               # x^3, x
    fmul qword ptr [rip+k_gelu_a]
    fadd st(0), st(1)               # x + a x^3, x
    fmul qword ptr [rip+k_gelu_c]
    fadd st(0), st(0)               # 2z, x
    call x87_exp                    # e^(2z), x
    fld1
    faddp                           # e^(2z)+1, x
    fld qword ptr [rip+k_two]
    fdiv st(0), st(1)               # 2/(e^(2z)+1), d, x
    fstp st(1)
    fld1
    fsub st(0), st(1)               # tanh z = 1 - 2/(e^(2z)+1)
    fstp st(1)
    fld1
    faddp                           # 1 + tanh, x
    fmulp                           # x (1 + tanh)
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
