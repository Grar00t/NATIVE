# g4_forward.s: Gemma 4 31B forward pass in x86-64 assembly (AVX2/FMA, x87,
# raw Linux syscalls). BF16 weights are read in place from Google's two
# safetensors shards; the math is FP32.
#
#   g4_forward SHARD1 SHARD2 LAYERS < tokens.u32 > out.f32
#
# stdin: 1..32 token ids (uint32 LE). LAYERS is 1..60.
# LAYERS < 60: stdout gets the hidden state after that many layers, T x 5376.
# LAYERS = 60: stdout gets the last token's 262144 logits (final norm, tied
# embedding head, softcap 30) and stderr names the top token id.
#
# Sliding layers: head dim 256, 16 KV heads, RoPE theta 1e4 on all 128 pairs.
# Full layers (every 6th): head dim 512, 4 KV heads, V = raw K projection,
# RoPE theta 1e6 on the first 64 of 256 pairs. The 1024-token window is
# wider than TMAX, so attention is plain causal here.
.intel_syntax noprefix
.include "g4_table.s"

.equ H,      5376
.equ FF,     21504
.equ TMAX,   32
.equ VOCAB,  262144
.equ QMAX,   16384        # 32 heads x 512
.equ KVMAX,  4096         # 16 x 256 or 4 x 512
.equ REC,    160          # layer record bytes
.equ LOW60,  0x0fffffffffffffff
.if TMAX > 1024
.error "sliding window not implemented beyond 1024 tokens"
.endif

.macro SAY m
    lea rsi, [rip+\m]
    mov edx, \m\()_len
    call say
.endm
.macro MSG name, text
\name: .ascii "\text"
.equ \name\()_len, . - \name
.endm
# reg = pointer for encoded tensor field \idx of the current layer record (r12)
.macro FIELD reg, idx
    mov rax, [r12+\idx*8]
    call decode
    mov \reg, rax
.endm

.section .rodata
.balign 8
k_gelu_c:   .double 0.7978845608028654
k_gelu_a:   .double 0.044715
k_half:     .double 0.5
k_two:      .double 2.0
k_cap:      .double 30.0
f_one:      .float 1.0
f_eps:      .float 0.000001
f_embscale: .float 73.32121111929359      # sqrt(5376)
i_4:        .long 4
i_6:        .long 6
i_exp_mask: .long 0x7F800000
MSG m_hello, "reading BF16 weights from both safetensors shards\n"
MSG m_embed, "embedding    262144 x 5376\n"
MSG m_layer, "layer "
MSG m_slide, "  sliding  head 256, 16 kv heads\n"
MSG m_full,  "  full     head 512,  4 kv heads, k = v\n"
MSG m_head,  "final norm, logits 262144 x 5376, softcap 30\n"
MSG m_top,   "next token id: "
MSG m_nl,    "\n"
MSG m_usage, "usage: g4_forward SHARD1 SHARD2 LAYERS(1-60) < tokens.u32 > out.f32\n"
MSG m_io,    "error: cannot open or map a shard, or it is too short\n"
MSG m_tok,   "error: need 1..32 uint32 token ids < 262144 on stdin\n"

.section .bss
.balign 64
x:      .skip TMAX*H*4
hbuf:   .skip TMAX*H*4
tbuf:   .skip TMAX*H*4
q:      .skip TMAX*QMAX*4
k:      .skip TMAX*KVMAX*4
v:      .skip TMAX*KVMAX*4
att:    .skip TMAX*QMAX*4
g:      .skip TMAX*FF*4
u:      .skip TMAX*FF*4
row:    .skip FF*4
wvec:   .skip H*4
logits: .skip VOCAB*4
cosS:   .skip TMAX*128*4
sinS:   .skip TMAX*128*4
cosF:   .skip TMAX*256*4
sinF:   .skip TMAX*256*4
invf:   .skip 256*4
scores: .skip TMAX*4
tokens: .skip TMAX*4+4
statb:  .skip 144
numbuf: .skip 16
ntok:   .skip 8
nlayers: .skip 8
base:   .skip 16            # mapped address of shard 1, shard 2
size:   .skip 16            # file sizes
scratch: .skip 16
# current layer geometry
c_hd:    .skip 8            # head dim
c_nkvh:  .skip 8            # KV heads
c_nq:    .skip 8            # 32 * head dim
c_nkv:   .skip 8            # KV heads * head dim
c_gsh:   .skip 8            # log2(32 / KV heads)
c_half:  .skip 8            # head dim / 2
c_cos:   .skip 8
c_sin:   .skip 8

.text
.global _start
_start:
    cmp qword ptr [rsp], 4
    jne usage
    mov rsi, [rsp+32]               # LAYERS, 1..60
    xor eax, eax
    xor ecx, ecx
.Lnum:
    movzx edx, byte ptr [rsi+rcx]
    test edx, edx
    jz .Lnum_done
    sub edx, '0'
    cmp edx, 9
    ja usage
    imul eax, eax, 10
    add eax, edx
    inc ecx
    cmp ecx, 2
    ja usage
    jmp .Lnum
.Lnum_done:
    test eax, eax
    jz usage
    cmp eax, 60
    ja usage
    mov [rip+nlayers], rax
    SAY m_hello
    xor ebx, ebx
.Lmap:
    mov rdi, [rsp+16+rbx*8]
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
    mov rsi, [rip+statb+48]
    test rsi, rsi
    jz io_fail
    lea rax, [rip+size]
    mov [rax+rbx*8], rsi
    mov eax, 9                      # mmap(0, size, PROT_READ, MAP_PRIVATE, fd, 0)
    xor edi, edi
    mov edx, 1
    mov r10d, 2
    mov r8, r12
    xor r9d, r9d
    syscall
    cmp rax, -4096
    ja io_fail
    lea rcx, [rip+base]
    mov [rcx+rbx*8], rax
    inc ebx
    cmp ebx, 2
    jb .Lmap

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

    SAY m_embed
    xor r13d, r13d
.Lemb:
    lea rax, [rip+tokens]
    mov eax, [rax+r13*4]
    cmp eax, VOCAB
    jae bad_tokens
    imul rax, rax, H*2
    mov r14, rax
    movabs rax, EMBED_ENC
    call decode
    lea rsi, [rax+r14]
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
    call rope_tables

    xor r15d, r15d                  # layer loop
.Llayer:
    imul r12, r15, REC
    lea rax, [rip+layer_table]
    add r12, rax
    mov rax, [r12+15*8]             # each shard must hold this layer's bytes
    cmp rax, [rip+size]
    ja io_fail
    mov rax, [r12+16*8]
    cmp rax, [rip+size+8]
    ja io_fail
    call layer
    inc r15
    cmp r15, [rip+nlayers]
    jb .Llayer

    cmp qword ptr [rip+nlayers], 60
    je head
    lea rsi, [rip+x]
    imul rdx, [rip+ntok], H*4
    call write_out
    xor edi, edi
    jmp exit

# ---- final norm, tied head, softcap, argmax for the last token ----
head:
    SAY m_head
    mov rax, [rip+size+FINAL_NEED_SHARD*8]
    movabs rcx, FINAL_NEED_END
    cmp rcx, rax
    ja io_fail
    imul rsi, [rip+ntok], H*4
    sub rsi, H*4
    lea rax, [rip+x]
    add rsi, rax
    lea rdi, [rip+hbuf]
    movabs rax, FINAL_NORM_ENC
    call decode
    mov rdx, rax
    mov ecx, H
    mov r8d, 1
    call rmsnorm_rows
    movabs rax, EMBED_ENC
    call decode
    mov r12, rax
    xor ebx, ebx
    xor r13d, r13d                  # argmax id
.Lhead:
    mov rsi, r12
    lea rdi, [rip+row]
    mov ecx, H
    call bf16_to_f32
    lea rsi, [rip+row]
    lea rdi, [rip+hbuf]
    mov ecx, H
    call dot
    vmovss [rip+scratch], xmm0      # 30 * tanh(logit / 30)
    fld dword ptr [rip+scratch]
    fdiv qword ptr [rip+k_cap]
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
    fmul qword ptr [rip+k_cap]
    lea rax, [rip+logits]
    fstp dword ptr [rax+rbx*4]
    vmovss xmm0, [rax+rbx*4]
    vucomiss xmm0, [rax+r13*4]
    jbe .Lhead_next
    mov r13, rbx
.Lhead_next:
    add r12, H*2
    inc rbx
    cmp rbx, VOCAB
    jb .Lhead
    SAY m_top
    mov rax, r13
    call say_num
    SAY m_nl
    lea rsi, [rip+logits]
    mov edx, VOCAB*4
    call write_out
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

# decode(rax = (shard << 60) | offset) -> rax = mapped address
decode:
    mov rcx, rax
    shr rcx, 60
    movabs rdx, LOW60
    and rax, rdx
    lea rdx, [rip+base]
    add rax, [rdx+rcx*8]
    ret

# write_out(rsi=buf, rdx=bytes) to stdout
write_out:
    mov edi, 1
    mov eax, 1
    syscall
    cmp rax, -4
    je write_out
    test rax, rax
    jle io_fail
    add rsi, rax
    sub rdx, rax
    jnz write_out
    ret

say:
    mov edi, 2
    mov eax, 1
    syscall
    ret

# say_num(rax) in decimal to stderr
say_num:
    lea rsi, [rip+numbuf+16]
    mov ecx, 10
.Lsn:
    xor edx, edx
    div rcx
    add dl, '0'
    dec rsi
    mov [rsi], dl
    test rax, rax
    jnz .Lsn
    lea rdx, [rip+numbuf+16]
    sub rdx, rsi
    jmp say

# ---- one decoder layer; r12 = layer record, r15 = layer index ----
layer:
    push r12
    push r15
    SAY m_layer
    mov rax, r15
    call say_num
    cmp qword ptr [r12], 0
    jne .Lgeom_full
    SAY m_slide
    mov qword ptr [rip+c_hd], 256
    mov qword ptr [rip+c_nkvh], 16
    mov qword ptr [rip+c_gsh], 1
    lea rax, [rip+cosS]
    mov [rip+c_cos], rax
    lea rax, [rip+sinS]
    mov [rip+c_sin], rax
    jmp .Lgeom_done
.Lgeom_full:
    SAY m_full
    mov qword ptr [rip+c_hd], 512
    mov qword ptr [rip+c_nkvh], 4
    mov qword ptr [rip+c_gsh], 3
    lea rax, [rip+cosF]
    mov [rip+c_cos], rax
    lea rax, [rip+sinF]
    mov [rip+c_sin], rax
.Lgeom_done:
    mov rax, [rip+c_hd]
    shr rax, 1
    mov [rip+c_half], rax
    mov rax, [rip+c_hd]
    shl rax, 5
    mov [rip+c_nq], rax
    mov rax, [rip+c_hd]
    imul rax, [rip+c_nkvh]
    mov [rip+c_nkv], rax

    lea rsi, [rip+x]                # attention block
    lea rdi, [rip+hbuf]
    FIELD rdx, 1
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    FIELD rdi, 6
    lea rsi, [rip+hbuf]
    lea rdx, [rip+q]
    mov ecx, H
    mov r8, [rip+c_nq]
    call matmul
    FIELD rdi, 7
    lea rsi, [rip+hbuf]
    lea rdx, [rip+k]
    mov ecx, H
    mov r8, [rip+c_nkv]
    call matmul
    cmp qword ptr [r12+8*8], 0
    je .Lv_from_k
    FIELD rdi, 8
    lea rsi, [rip+hbuf]
    lea rdx, [rip+v]
    mov ecx, H
    mov r8, [rip+c_nkv]
    call matmul
    jmp .Lv_done
.Lv_from_k:                         # attention_k_eq_v: V is the raw K projection
    lea rsi, [rip+k]
    lea rdi, [rip+v]
    mov rcx, [rip+ntok]
    imul rcx, [rip+c_nkv]
    rep movsd
.Lv_done:
    lea rsi, [rip+q]
    mov rdi, rsi
    FIELD rdx, 10
    mov rcx, [rip+c_hd]
    mov r8, [rip+ntok]
    shl r8, 5
    call rmsnorm_rows
    lea rsi, [rip+k]
    mov rdi, rsi
    FIELD rdx, 11
    mov rcx, [rip+c_hd]
    mov r8, [rip+ntok]
    imul r8, [rip+c_nkvh]
    call rmsnorm_rows
    lea rsi, [rip+v]
    mov rdi, rsi
    xor edx, edx
    mov rcx, [rip+c_hd]
    mov r8, [rip+ntok]
    imul r8, [rip+c_nkvh]
    call rmsnorm_rows
    lea rdi, [rip+q]
    mov esi, 32
    call rope_apply
    lea rdi, [rip+k]
    mov rsi, [rip+c_nkvh]
    call rope_apply
    call attention
    FIELD rdi, 9
    lea rsi, [rip+att]
    lea rdx, [rip+tbuf]
    mov rcx, [rip+c_nq]
    mov r8d, H
    call matmul
    lea rsi, [rip+tbuf]
    mov rdi, rsi
    FIELD rdx, 2
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    call add_residual

    lea rsi, [rip+x]                # MLP block
    lea rdi, [rip+hbuf]
    FIELD rdx, 3
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    FIELD rdi, 12
    lea rsi, [rip+hbuf]
    lea rdx, [rip+g]
    mov ecx, H
    mov r8d, FF
    call matmul
    FIELD rdi, 13
    lea rsi, [rip+hbuf]
    lea rdx, [rip+u]
    mov ecx, H
    mov r8d, FF
    call matmul
    call geglu
    FIELD rdi, 14
    lea rsi, [rip+g]
    lea rdx, [rip+tbuf]
    mov ecx, FF
    mov r8d, H
    call matmul
    lea rsi, [rip+tbuf]
    mov rdi, rsi
    FIELD rdx, 4
    mov ecx, H
    mov r8, [rip+ntok]
    call rmsnorm_rows
    call add_residual

    FIELD rax, 5                    # x *= layer_scalar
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
    pop r15
    pop r12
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

# scale_vec(rdi=ptr, rcx=n, ymm1=factor), n % 8 == 0
scale_vec:
    vmulps ymm0, ymm1, [rdi]
    vmovups [rdi], ymm0
    add rdi, 32
    sub rcx, 8
    jnz scale_vec
    ret

# dot(rsi=a, rdi=b, rcx=n, n % 32 == 0) -> xmm0. Touches rsi, rdi, rcx, ymm0-4.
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
x87_exp:
    fldl2e
    fmulp
    jmp x87_pow2

# freq_table(ecx=pairs, r8d=head dim, r9d=log10(theta)): invf[j] = theta^(-2j/hd)
freq_table:
    xor r10d, r10d
.Lft:
    lea eax, [r10+r10]
    mov [rip+scratch], eax
    mov [rip+scratch+4], r8d
    mov [rip+scratch+8], r9d
    fild dword ptr [rip+scratch]
    fidiv dword ptr [rip+scratch+4]
    fldl2t
    fmulp
    fimul dword ptr [rip+scratch+8]
    fchs
    call x87_pow2
    lea rax, [rip+invf]
    fstp dword ptr [rax+r10*4]
    inc r10d
    cmp r10d, ecx
    jb .Lft
    ret

# angle_table(rdi=cos, rsi=sin, ecx=pairs used, edx=row width): rows of width
# edx per position; pairs past ecx get cos 1, sin 0 (proportional RoPE).
angle_table:
    xor r8d, r8d
.Lat_pos:
    xor r9d, r9d
.Lat_j:
    cmp r9d, ecx
    jae .Lat_nope
    vcvtsi2ss xmm0, xmm0, r8d
    lea rax, [rip+invf]
    vmulss xmm0, xmm0, [rax+r9*4]
    vmovss [rip+scratch], xmm0
    fld dword ptr [rip+scratch]
    fsincos
    fstp dword ptr [rdi+r9*4]
    fstp dword ptr [rsi+r9*4]
    jmp .Lat_next
.Lat_nope:
    mov dword ptr [rdi+r9*4], 0x3f800000
    mov dword ptr [rsi+r9*4], 0
.Lat_next:
    inc r9d
    cmp r9d, edx
    jb .Lat_j
    lea rdi, [rdi+rdx*4]
    lea rsi, [rsi+rdx*4]
    inc r8
    cmp r8, [rip+ntok]
    jb .Lat_pos
    ret

rope_tables:
    mov ecx, 128                    # sliding: theta 1e4, head 256, all pairs
    mov r8d, 256
    mov r9d, 4
    call freq_table
    lea rdi, [rip+cosS]
    lea rsi, [rip+sinS]
    mov ecx, 128
    mov edx, 128
    call angle_table
    mov ecx, 64                     # full: theta 1e6, head 512, 64 of 256 pairs
    mov r8d, 512
    mov r9d, 6
    call freq_table
    lea rdi, [rip+cosF]
    lea rsi, [rip+sinF]
    mov ecx, 64
    mov edx, 256
    call angle_table
    ret

# rope_apply(rdi=tensor [T][heads][hd], rsi=heads); x1' = x1 c - x2 s, x2' = x2 c + x1 s
rope_apply:
    push rbx
    mov rbx, [rip+c_half]
    xor r8d, r8d
.Lra_pos:
    mov rax, r8
    imul rax, rbx
    shl rax, 2
    mov r10, [rip+c_cos]
    add r10, rax
    mov r11, [rip+c_sin]
    add r11, rax
    mov r9, rsi
.Lra_head:
    xor ecx, ecx
    lea rdx, [rdi+rbx*4]            # second half
.Lra_j:
    vmovups ymm0, [rdi+rcx*4]
    vmovups ymm1, [rdx+rcx*4]
    vmovups ymm2, [r10+rcx*4]
    vmovups ymm3, [r11+rcx*4]
    vmulps ymm4, ymm0, ymm2
    vmulps ymm5, ymm1, ymm3
    vsubps ymm4, ymm4, ymm5
    vmulps ymm5, ymm1, ymm2
    vmulps ymm6, ymm0, ymm3
    vaddps ymm5, ymm5, ymm6
    vmovups [rdi+rcx*4], ymm4
    vmovups [rdx+rcx*4], ymm5
    add rcx, 8
    cmp rcx, rbx
    jb .Lra_j
    lea rdi, [rdi+rbx*8]            # next head: 2 * half * 4 bytes
    dec r9
    jnz .Lra_head
    inc r8
    cmp r8, [rip+ntok]
    jb .Lra_pos
    pop rbx
    ret

# Causal softmax attention, scaling 1.0. Query head h reads KV head h >> c_gsh.
attention:
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    mov rbp, [rip+c_hd]
    shl rbp, 2                      # head bytes
    xor r12d, r12d                  # t
.Lat_t:
    xor r13d, r13d                  # h
.Lat_h:
    mov rax, r12
    shl rax, 5
    add rax, r13
    imul rax, rbp
    lea rbx, [rip+q]
    add rbx, rax                    # q[t][h]
    mov r14, r13
    mov rcx, [rip+c_gsh]
    shr r14, cl
    imul r14, rbp                   # KV head offset within a token row
    xor r15d, r15d                  # j
.Lat_score:
    mov rax, r15
    imul rax, [rip+c_nkv]
    shl rax, 2
    lea rdi, [rip+k]
    add rdi, rax
    add rdi, r14
    mov rsi, rbx
    mov rcx, [rip+c_hd]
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
    imul rax, rbp
    lea rdi, [rip+att]
    add rdi, rax
    vxorps ymm0, ymm0, ymm0
    xor ecx, ecx
.Lat_zero:
    vmovups [rdi+rcx*4], ymm0
    add rcx, 8
    cmp rcx, [rip+c_hd]
    jb .Lat_zero
    xor r15d, r15d
.Lat_v:
    lea rax, [rip+scores]
    vmovss xmm0, [rax+r15*4]
    vdivss xmm0, xmm0, xmm2
    vbroadcastss ymm0, xmm0
    mov rax, r15
    imul rax, [rip+c_nkv]
    shl rax, 2
    lea rsi, [rip+v]
    add rsi, rax
    add rsi, r14
    xor ecx, ecx
.Lat_acc:
    vmovups ymm1, [rdi+rcx*4]
    vfmadd231ps ymm1, ymm0, [rsi+rcx*4]
    vmovups [rdi+rcx*4], ymm1
    add rcx, 8
    cmp rcx, [rip+c_hd]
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
    pop rbp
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
