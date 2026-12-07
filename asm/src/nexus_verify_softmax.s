.file "nexus_verify_softmax.s"
.intel_syntax noprefix
# Verification of softmax kernel K3 (attn_softmax.s), section 7 of
# docs/specs/nexus-phase1-attention.md. Linux x86-64 syscalls only; inputs
# come from a fixed-seed PRNG. Every output buffer is poisoned before each
# call, and bytes past the 16 x T result must stay poisoned.
#   1. LUT: every entry equals 2^22 * 2^(-r/256) from x87 F2XM1, rounded.
#   2. Contract: bad T, M or q0 returns 64 on each path and writes nothing.
#   3. Closed forms with literal expected values.
#   4. Exponent grid at M = 2^19 (v = t): every v in 0..5888.
#   5. Random rows at T = 16, 64, 256 and M = 2^14, 2^22, 2^30-1, some
#      causal: the scalar path must equal this file's reference model, and
#      its output must keep the stated properties (masked p = 0, sum near
#      65535, order, shift invariance, reversal) and lie within 0.001 of an
#      x87 softmax per element.
# The AVX2 path must equal the scalar path bit for bit on cases 3 to 5.
# Exit 0: every path ran and matched. 1: mismatch, oracle, property or
# contract failure. 74: stdout failure. 77: AVX2 unavailable; the scalar
# checks passed.
.equ T_MAX,256
.equ S_BYTES,16*T_MAX*4
.equ OUT_BYTES,16*T_MAX*2
.equ POISON,0xa5
.equ RANDOM_PER_T,4096
.equ GRID_M,0x80000
.equ GRID_LAST,5888
.equ GRID_CALLS,(GRID_LAST+16)/16
.equ CLOSED_WORDS,11
.equ CLOSED_BYTES,4*CLOSED_WORDS
.equ RANDOM_CASES,3*RANDOM_PER_T
.section .rodata
.balign 64
# (T, M, q0) outside the contract.
contract: .long 0,0x80000,-1, 8,0x80000,-1, 24,0x80000,-1, 255,0x80000,-1
 .long 272,0x80000,-1, 0x80000010,0x80000,-1
 .long 16,0,-1, 16,0x3fff,-1, 16,0x40000000,-1, 16,-1,-1
 .long 16,0x80000,1, 64,0x80000,49, 256,0x80000,241, 16,0x80000,-2
 .long 256,0x80000,0x80000000
.equ CONTRACT_CASES,(.-contract)/12
# T, M, q0, low score, high score, three keys that take the high score
# (-1: none), expected p at those keys, expected p elsewhere, rows checked.
closed:
 .long 16,0x4000,-1, -7,-7, -1,-1,-1, 0,4096, 16
 .long 64,0x400000,-1, 1048576,1048576, -1,-1,-1, 0,1024, 16
 .long 256,0x3fffffff,-1, -1040384,-1040384, -1,-1,-1, 0,256, 16
 .long 256,0x4000,-1, -1040384,1048576, 0,255,-1, 32768,0, 16
 .long 256,0x400000,-1, -1040384,1048576, 0,100,255, 21845,0, 16
 .long 256,0x3fffffff,-1, -1040384,1048576, 7,-1,-1, 65535,0, 16
 .long 16,0x4000,-1, 0x80000000,0x7fffffff, 3,-1,-1, 65535,0, 16
 .long 16,0x400000,0, 5,5, 0,-1,-1, 65535,0, 1
 .long 256,0x80000,240, 5,5, -1,-1,-1, 0,0, 0
.equ CLOSED_CASES,(.-closed)/(4*CLOSED_WORDS)
t_values: .long 16,64,256
m_values: .long 0x4000,0x400000,0x3fffffff
# log2 of the widest score spread for each M: about 32 halvings of e.
spread_base: .long 18,10,2
.balign 8
c_2m27: .quad 0x3e40000000000000
c_65535: .quad 0x40efffe000000000
c_tol: .quad 0x4050623d70a3d70a
c_ppm: .quad 0x402e849e849e849f
c_m1_256: .quad 0xbf70000000000000
c_2p22: .quad 0x4150000000000000
s_lut_ok: .ascii "softmax LUT matched x87 F2XM1 entries: "
.equ s_lut_ok_len,.-s_lut_ok
s_contract: .ascii "softmax contract rejected (T, M, q0) triples: "
.equ s_contract_len,.-s_contract
s_closed_ok: .ascii "softmax-scalar matched closed-form cases: "
.equ s_closed_ok_len,.-s_closed_ok
s_grid_ok: .ascii "softmax-scalar matched exponent grid v = 0..5888 in calls: "
.equ s_grid_ok_len,.-s_grid_ok
s_random_ok: .ascii "softmax-scalar matched reference model and properties on cases: "
.equ s_random_ok_len,.-s_random_ok
s_error: .ascii "softmax max error against x87 softmax, parts per million: "
.equ s_error_len,.-s_error
s_scalar: .ascii "softmax-scalar "
.equ s_scalar_len,.-s_scalar
s_avx2: .ascii "softmax-avx2 "
.equ s_avx2_len,.-s_avx2
.equ s_avx2_name_len,s_avx2_len-1
s_matched: .ascii "bit-exact with softmax-scalar on cases: "
.equ s_matched_len,.-s_matched
s_no_avx2: .ascii "unavailable: CPUID or XCR0 lacks AVX2\n"
.equ s_no_avx2_len,.-s_no_avx2
s_lut: .ascii "softmax-lut-x87"
.equ s_lut_len,.-s_lut
s_closed: .ascii "softmax-scalar-closed-form"
.equ s_closed_len,.-s_closed
s_reference: .ascii "softmax-scalar-reference-model"
.equ s_reference_len,.-s_reference
s_masked: .ascii "softmax-scalar-masked-key"
.equ s_masked_len,.-s_masked
s_sum: .ascii "softmax-scalar-row-sum"
.equ s_sum_len,.-s_sum
s_order: .ascii "softmax-scalar-order"
.equ s_order_len,.-s_order
s_x87: .ascii "softmax-scalar-x87-accuracy"
.equ s_x87_len,.-s_x87
s_shift: .ascii "softmax-scalar-shift-invariance"
.equ s_shift_len,.-s_shift
s_reversal: .ascii "softmax-scalar-reversal"
.equ s_reversal_len,.-s_reversal
s_contract_fail: .ascii "CONTRACT FAILED case "
.equ s_contract_fail_len,.-s_contract_fail
s_overrun: .ascii "WROTE PAST RESULT case "
.equ s_overrun_len,.-s_overrun
s_path: .ascii " path "
.equ s_path_len,.-s_path
s_newline: .ascii "\n"
.section .bss
.balign 64
s_mat: .skip S_BYTES
s_alt: .skip S_BYTES
out_scalar: .skip OUT_BYTES
out_avx2: .skip OUT_BYTES
out_alt: .skip OUT_BYTES
out_ref: .skip OUT_BYTES
lut_ref: .skip 1024
e_buf: .skip 1024
w_buf: .skip 2048
w_sum: .skip 8
max_err: .skip 8
tmp_q: .skip 8
count_avx2: .skip 8
cur_t: .skip 4
cur_m: .skip 4
cur_q0: .skip 4
cur_tclamp: .skip 4
cur_k: .skip 4
cur_full: .skip 4
cur_order: .skip 4
.section .text
.balign 64
.global _start
.extern nx_detect,nx_softmax_lut,nx_softmax_scalar_p16,nx_softmax_avx2_p16
.extern nx_emit,nx_emit_prefixed,nx_emit_number,nx_emit_line_number,nx_exit,nx_report_mismatch
# Register state for the whole run: r12 PRNG state, r13 case number,
# r14d loop index of the current phase, r15d CPU feature bits. Every helper
# may change all other general registers.
_start:
 cld
 finit
 call nx_detect
 mov r15d,eax
 mov r12,0x9e3779b97f4a7c15
# 1. LUT against x87: round(2^22 * (F2XM1(-r/256) + 1)) must equal LUT[r].
 xor r13d,r13d
 xor ebx,ebx
.Llut:
 mov [rip+tmp_q],ebx
 fild dword ptr [rip+tmp_q]
 fmul qword ptr [rip+c_m1_256]
 f2xm1
 fld1
 faddp st(1),st
 fmul qword ptr [rip+c_2p22]
 fistp dword ptr [rip+tmp_q]
 mov eax,[rip+tmp_q]
 lea rdx,[rip+lut_ref]
 mov [rdx+rbx*4],eax
 lea rdx,[rip+nx_softmax_lut]
 cmp eax,[rdx+rbx*4]
 mov edx,ebx
 jne .Lfail_lut
 inc ebx
 cmp ebx,256
 jb .Llut
# 2. Contract, with garbage in the upper halves of RDX, RCX and R8.
 xor r13d,r13d
.Lcontract_case:
 lea rax,[r13+r13*2]
 lea rdx,[rip+contract]
 lea rax,[rdx+rax*4]
 mov ecx,[rax]
 mov [rip+cur_t],ecx
 mov ecx,[rax+4]
 mov [rip+cur_m],ecx
 mov ecx,[rax+8]
 mov [rip+cur_q0],ecx
 lea rdi,[rip+out_scalar]
 lea rax,[rip+nx_softmax_scalar_p16]
 lea rbp,[rip+s_scalar]
 call expect_contract
 test r15d,1
 jz .Lcontract_next
 lea rdi,[rip+out_avx2]
 lea rax,[rip+nx_softmax_avx2_p16]
 lea rbp,[rip+s_avx2]
 call expect_contract
.Lcontract_next:
 inc r13d
 cmp r13d,offset CONTRACT_CASES
 jb .Lcontract_case
# 3. Closed forms.
 xor r13d,r13d
.Lclosed_case:
 mov eax,r13d
 imul eax,eax,offset CLOSED_BYTES
 lea rbx,[rip+closed]
 add rbx,rax
 mov eax,[rbx]
 mov [rip+cur_t],eax
 mov eax,[rbx+4]
 mov [rip+cur_m],eax
 mov eax,[rbx+8]
 mov [rip+cur_q0],eax
 lea rdi,[rip+s_mat]
 mov eax,[rbx+12]
 mov ecx,[rip+cur_t]
 shl ecx,4
 rep stosd
 # The listed keys take the high score in every row.
 xor ecx,ecx
.Lclosed_keys:
 mov edx,[rbx+20+rcx*4]
 test edx,edx
 js .Lclosed_key_next
 mov eax,[rbx+16]
 lea rdi,[rip+s_mat]
 lea rdi,[rdi+rdx*4]
 mov esi,[rip+cur_t]
 shl esi,2
 mov r8d,16
.Lclosed_key_row:
 mov [rdi],eax
 add rdi,rsi
 dec r8d
 jnz .Lclosed_key_row
.Lclosed_key_next:
 inc ecx
 cmp ecx,3
 jb .Lclosed_keys
 call run_scalar
 # Literal expectation for the first rows: the key value or the rest value.
 lea rsi,[rip+out_scalar]
 xor r8d,r8d
.Lclosed_row:
 cmp r8d,[rbx+40]
 jae .Lclosed_literal_done
 xor r9d,r9d
.Lclosed_elem:
 mov eax,[rbx+36]
 cmp r9d,[rbx+20]
 je .Lclosed_key
 cmp r9d,[rbx+24]
 je .Lclosed_key
 cmp r9d,[rbx+28]
 jne .Lclosed_compare
.Lclosed_key:
 mov eax,[rbx+32]
.Lclosed_compare:
 mov edx,r8d
 imul edx,[rip+cur_t]
 add edx,r9d
 movzx ecx,word ptr [rsi+rdx*2]
 cmp ecx,eax
 jne .Lfail_closed
 inc r9d
 cmp r9d,[rip+cur_t]
 jb .Lclosed_elem
 inc r8d
 jmp .Lclosed_row
.Lclosed_literal_done:
 call check_reference
 call compare_avx2
 inc r13d
 cmp r13d,offset CLOSED_CASES
 jb .Lclosed_case
# 4. Exponent grid: at M = 2^19, v = t. Row i of grid call c has scores
# (0, -v, -2^20 ...) with v = min(16c + i, 5888); keys 2..15 are clamped.
# Expected e: LUT[0], LUT[v & 255] >> (v >> 8), then zeros.
 mov dword ptr [rip+cur_t],16
 mov dword ptr [rip+cur_m],offset GRID_M
 mov dword ptr [rip+cur_q0],-1
 xor r14d,r14d
.Lgrid_case:
 lea rdi,[rip+s_mat]
 xor ebx,ebx
.Lgrid_row:
 call grid_v
 mov dword ptr [rdi],0
 neg eax
 mov [rdi+4],eax
 mov eax,-0x100000
 mov ecx,14
 add rdi,8
 rep stosd
 inc ebx
 cmp ebx,16
 jb .Lgrid_row
 call run_scalar
 xor ebx,ebx
.Lgrid_expect:
 call grid_v
 mov ecx,eax
 shr ecx,8
 and eax,255
 lea rdx,[rip+lut_ref]
 mov eax,[rdx+rax*4]
 shr eax,cl
 lea rdi,[rip+e_buf]
 mov [rdi+4],eax
 mov eax,[rdx]
 mov [rdi],eax
 add rdi,8
 xor eax,eax
 mov ecx,14
 rep stosd
 lea rdi,[rip+out_ref]
 mov eax,ebx
 shl eax,5
 add rdi,rax
 mov ecx,16
 call ref_p_row
 inc ebx
 cmp ebx,16
 jb .Lgrid_expect
 lea rdi,[rip+out_scalar]
 lea rsi,[rip+out_ref]
 mov ecx,256
 lea rbp,[rip+s_reference]
 mov r8d,offset s_reference_len
 call same_words
 call compare_avx2
 inc r13d
 inc r14d
 cmp r14d,offset GRID_CALLS
 jb .Lgrid_case
# 5. Random cases: RANDOM_PER_T per T. Case k uses M = m_values[k % 3];
# k % 4 = 3 is causal; k % 8 = 5 draws every score from all of int32;
# k % 8 = 1 checks shift invariance, k % 4 = 2 checks reversal.
 xor r14d,r14d
.Lrandom_t:
 lea rax,[rip+t_values]
 mov eax,[rax+r14*4]
 mov [rip+cur_t],eax
 mov dword ptr [rip+cur_k],0
.Lrandom_case:
 call fill_random
 call run_scalar
 call check_reference
 call check_properties
 mov eax,[rip+cur_k]
 and eax,7
 cmp eax,1
 jne .Lrandom_reverse
 call check_shift
.Lrandom_reverse:
 mov eax,[rip+cur_k]
 and eax,3
 cmp eax,2
 jne .Lrandom_avx2
 call check_reversal
.Lrandom_avx2:
 call compare_avx2
 inc r13d
 inc dword ptr [rip+cur_k]
 cmp dword ptr [rip+cur_k],offset RANDOM_PER_T
 jb .Lrandom_case
 inc r14d
 cmp r14d,3
 jb .Lrandom_t
# Report.
 lea rsi,[rip+s_lut_ok]
 mov edx,offset s_lut_ok_len
 call nx_emit_prefixed
 mov eax,256
 call nx_emit_line_number
 lea rsi,[rip+s_contract]
 mov edx,offset s_contract_len
 call nx_emit_prefixed
 mov eax,offset CONTRACT_CASES
 call nx_emit_line_number
 lea rsi,[rip+s_closed_ok]
 mov edx,offset s_closed_ok_len
 call nx_emit_prefixed
 mov eax,offset CLOSED_CASES
 call nx_emit_line_number
 lea rsi,[rip+s_grid_ok]
 mov edx,offset s_grid_ok_len
 call nx_emit_prefixed
 mov eax,offset GRID_CALLS
 call nx_emit_line_number
 lea rsi,[rip+s_random_ok]
 mov edx,offset s_random_ok_len
 call nx_emit_prefixed
 mov eax,offset RANDOM_CASES
 call nx_emit_line_number
 lea rsi,[rip+s_error]
 mov edx,offset s_error_len
 call nx_emit_prefixed
 fld qword ptr [rip+max_err]
 fmul qword ptr [rip+c_ppm]
 fistp qword ptr [rip+tmp_q]
 mov rax,[rip+tmp_q]
 call nx_emit_line_number
 lea rsi,[rip+s_avx2]
 mov edx,offset s_avx2_len
 call nx_emit_prefixed
 test r15d,1
 jz .Lreport_no_avx2
 lea rsi,[rip+s_matched]
 mov edx,offset s_matched_len
 call nx_emit
 mov rax,[rip+count_avx2]
 call nx_emit_line_number
 xor edi,edi
 jmp nx_exit
.Lreport_no_avx2:
 lea rsi,[rip+s_no_avx2]
 mov edx,offset s_no_avx2_len
 call nx_emit
 mov edi,77
 jmp nx_exit
# Failures with an element or row index in EDX: "MISMATCH case <r13>
# output <EDX> path <check>", exit 1.
.Lfail_lut:
 lea rsi,[rip+s_lut]
 mov ecx,offset s_lut_len
 jmp .Lfail
.Lfail_closed:
 lea rsi,[rip+s_closed]
 mov ecx,offset s_closed_len
 jmp .Lfail
.Lfail_masked:
 lea rsi,[rip+s_masked]
 mov ecx,offset s_masked_len
 jmp .Lfail
.Lfail_sum:
 lea rsi,[rip+s_sum]
 mov ecx,offset s_sum_len
 jmp .Lfail
.Lfail_order:
 lea rsi,[rip+s_order]
 mov ecx,offset s_order_len
 jmp .Lfail
.Lfail_x87:
 lea rsi,[rip+s_x87]
 mov ecx,offset s_x87_len
 jmp .Lfail
.Lfail_reversal:
 lea rsi,[rip+s_reversal]
 mov ecx,offset s_reversal_len
.Lfail:
 mov eax,r13d
 jmp nx_report_mismatch
# EBX grid row; returns EAX = min(16 * r14 + EBX, 5888).
grid_v:
 mov eax,r14d
 shl eax,4
 add eax,ebx
 mov ecx,offset GRID_LAST
 cmp eax,ecx
 cmova eax,ecx
 ret
# xorshift64 step of r12; returns the new state in RAX.
rand:
 mov rax,r12
 shl rax,13
 xor r12,rax
 mov rax,r12
 shr rax,7
 xor r12,rax
 mov rax,r12
 shl rax,17
 xor r12,rax
 mov rax,r12
 ret
# Scores for random case cur_k at T = cur_t; sets cur_m, cur_q0, cur_full
# and cur_order (1: check the order of every pair in every row).
fill_random:
 mov eax,[rip+cur_k]
 xor edx,edx
 mov ecx,3
 div ecx
 lea rax,[rip+m_values]
 mov eax,[rax+rdx*4]
 mov [rip+cur_m],eax
 lea rax,[rip+spread_base]
 mov r11d,[rax+rdx*4]
 mov dword ptr [rip+cur_q0],-1
 mov eax,[rip+cur_k]
 and eax,3
 cmp eax,3
 jne .Lfr_full
 call rand
 mov ecx,[rip+cur_t]
 sub ecx,15
 xor edx,edx
 div rcx
 mov [rip+cur_q0],edx
.Lfr_full:
 mov eax,[rip+cur_k]
 and eax,7
 cmp eax,5
 sete al
 movzx eax,al
 mov [rip+cur_full],eax
 # Pairwise order on every case at T = 16 and 64, every 16th at T = 256.
 mov dword ptr [rip+cur_order],1
 cmp dword ptr [rip+cur_t],256
 jne .Lfr_rows
 test dword ptr [rip+cur_k],15
 jz .Lfr_rows
 mov dword ptr [rip+cur_order],0
.Lfr_rows:
 lea rdi,[rip+s_mat]
 xor ebx,ebx
.Lfr_row:
 # Row base in +-2^24 and spread 2^sh, sh = spread_base - (0..7), sh >= 0.
 call rand
 sar eax,7
 mov r8d,eax
 call rand
 and eax,7
 mov ecx,r11d
 sub ecx,eax
 mov eax,0
 cmovs ecx,eax
 mov r9d,1
 shl r9d,cl
 dec r9d
 xor r10d,r10d
.Lfr_elem:
 call rand
 cmp dword ptr [rip+cur_full],0
 jne .Lfr_store
 and eax,r9d
 add eax,r8d
.Lfr_store:
 mov [rdi],eax
 add rdi,4
 inc r10d
 cmp r10d,[rip+cur_t]
 jb .Lfr_elem
 inc ebx
 cmp ebx,16
 jb .Lfr_row
 ret
# EBX row; returns ECX = number of keys row EBX sees.
visible_count:
 mov ecx,[rip+cur_q0]
 cmp ecx,-1
 je .Lvis_all
 lea ecx,[rcx+rbx+1]
 ret
.Lvis_all:
 mov ecx,[rip+cur_t]
 ret
# TCLAMP = ceil(5888 * 2^19 / M), from cur_m in 64-bit arithmetic.
set_tclamp:
 mov ecx,[rip+cur_m]
 mov eax,0xb8000000
 lea rax,[rax+rcx-1]
 xor edx,edx
 div rcx
 mov [rip+cur_tclamp],eax
 ret
# Reference model, steps 1-3, for the row at RSI with ECX visible keys:
# writes e to e_buf and leaves the row maximum in R8D. Step 2 runs in
# 64-bit arithmetic, so a 32-bit overflow in a kernel would show up as a
# difference here.
ref_e_row:
 mov r8d,[rsi]
 mov edx,1
.Lre_max:
 cmp edx,ecx
 jae .Lre_max_done
 mov eax,[rsi+rdx*4]
 cmp eax,r8d
 jle .Lre_max_next
 mov r8d,eax
.Lre_max_next:
 inc edx
 jmp .Lre_max
.Lre_max_done:
 lea r9,[rip+lut_ref]
 lea r10,[rip+e_buf]
 mov r11d,[rip+cur_m]
 push rcx
 mov edi,ecx
 xor edx,edx
.Lre_e:
 mov eax,r8d
 sub eax,[rsi+rdx*4]
 cmp eax,[rip+cur_tclamp]
 jbe .Lre_t
 mov eax,[rip+cur_tclamp]
.Lre_t:
 imul rax,r11
 add rax,0x40000
 shr rax,19
 mov rcx,rax
 shr rcx,8
 and eax,255
 mov eax,[r9+rax*4]
 shr rax,cl
 mov [r10+rdx*4],eax
 inc edx
 cmp edx,edi
 jb .Lre_e
 pop rcx
 ret
# Reference model, steps 4-6: p from e_buf for ECX visible keys into the
# row at RDI (cur_t words; masked keys 0).
ref_p_row:
 lea r10,[rip+e_buf]
 xor r8d,r8d
 xor edx,edx
.Lrp_sum:
 mov eax,[r10+rdx*4]
 add r8,rax
 inc edx
 cmp edx,ecx
 jb .Lrp_sum
 mov r9d,ecx
 movabs rax,0x1fffe000000000
 xor edx,edx
 div r8
 mov r11,rax
 xor ecx,ecx
.Lrp_p:
 xor eax,eax
 cmp ecx,r9d
 jae .Lrp_store
 mov eax,[r10+rcx*4]
 imul rax,r11
 movabs rdx,0x1000000000
 add rax,rdx
 shr rax,37
.Lrp_store:
 mov [rdi+rcx*2],ax
 inc ecx
 cmp ecx,[rip+cur_t]
 jb .Lrp_p
 ret
# Reference model for all 16 rows of s_mat into out_ref; out_scalar must
# equal it.
check_reference:
 xor ebx,ebx
.Lref_row:
 mov eax,ebx
 imul eax,[rip+cur_t]
 lea rsi,[rip+s_mat]
 lea rsi,[rsi+rax*4]
 lea rdi,[rip+out_ref]
 lea rdi,[rdi+rax*2]
 push rdi
 call visible_count
 call ref_e_row
 pop rdi
 call ref_p_row
 inc ebx
 cmp ebx,16
 jb .Lref_row
 lea rdi,[rip+out_scalar]
 lea rsi,[rip+out_ref]
 mov ecx,[rip+cur_t]
 shl ecx,4
 lea rbp,[rip+s_reference]
 mov r8d,offset s_reference_len
 jmp same_words
# Properties of out_scalar, row by row: masked p = 0; |sum p - 65535| <=
# T/2 + 1; s_j >= s_k implies p_j >= p_k (when cur_order); and
# |p/65535 - softmax| <= 0.001 per element against an x87 softmax with
# weights 2^(-(m - s_j) * M / 2^27).
check_properties:
 xor ebx,ebx
.Lcp_row:
 mov eax,ebx
 imul eax,[rip+cur_t]
 mov r11d,eax
 lea rsi,[rip+s_mat]
 lea rsi,[rsi+rax*4]
 lea rdi,[rip+out_scalar]
 lea rdi,[rdi+rax*2]
 call visible_count
 # Masked keys.
 mov edx,ecx
.Lcp_masked:
 cmp edx,[rip+cur_t]
 jae .Lcp_sum
 cmp word ptr [rdi+rdx*2],0
 jne .Lcp_masked_fail
 inc edx
 jmp .Lcp_masked
.Lcp_masked_fail:
 add edx,r11d
 jmp .Lfail_masked
.Lcp_sum:
 xor eax,eax
 xor edx,edx
.Lcp_sum_elem:
 movzx r8d,word ptr [rdi+rdx*2]
 add eax,r8d
 inc edx
 cmp edx,[rip+cur_t]
 jb .Lcp_sum_elem
 sub eax,65535
 mov edx,eax
 neg edx
 cmovs edx,eax
 mov eax,[rip+cur_t]
 shr eax,1
 inc eax
 cmp edx,eax
 mov edx,ebx
 ja .Lfail_sum
 # Pairwise order over visible keys.
 cmp dword ptr [rip+cur_order],0
 je .Lcp_x87
 xor r8d,r8d
.Lcp_order_j:
 xor r9d,r9d
 mov eax,[rsi+r8*4]
 movzx r10d,word ptr [rdi+r8*2]
.Lcp_order_k:
 cmp eax,[rsi+r9*4]
 jl .Lcp_order_next
 cmp r10w,[rdi+r9*2]
 jb .Lcp_order_fail
.Lcp_order_next:
 inc r9d
 cmp r9d,ecx
 jb .Lcp_order_k
 inc r8d
 cmp r8d,ecx
 jb .Lcp_order_j
 jmp .Lcp_x87
.Lcp_order_fail:
 lea edx,[r11+r8]
 jmp .Lfail_order
.Lcp_x87:
 # Row maximum over visible keys.
 mov r8d,[rsi]
 mov edx,1
.Lcp_max:
 cmp edx,ecx
 jae .Lcp_weights
 mov eax,[rsi+rdx*4]
 cmp eax,r8d
 cmovg r8d,eax
 inc edx
 jmp .Lcp_max
.Lcp_weights:
 # w_j = 2^(-y), y = (m - s_j) * M / 2^27, as 2^f * 2^n with n = round(-y).
 lea r9,[rip+w_buf]
 fldz
 xor edx,edx
.Lcp_w:
 mov eax,r8d
 sub eax,[rsi+rdx*4]
 mov [rip+tmp_q],rax
 fild qword ptr [rip+tmp_q]
 fimul dword ptr [rip+cur_m]
 fmul qword ptr [rip+c_2m27]
 fchs
 fld st(0)
 frndint
 fxch st(1)
 fsub st,st(1)
 f2xm1
 fld1
 faddp st(1),st
 fscale
 fstp st(1)
 fst qword ptr [r9+rdx*8]
 faddp st(1),st
 inc edx
 cmp edx,ecx
 jb .Lcp_w
 fstp qword ptr [rip+w_sum]
 xor edx,edx
.Lcp_p:
 movzx eax,word ptr [rdi+rdx*2]
 mov [rip+tmp_q],rax
 fild qword ptr [rip+tmp_q]
 fld qword ptr [r9+rdx*8]
 fmul qword ptr [rip+c_65535]
 fdiv qword ptr [rip+w_sum]
 fsub st,st(1)
 fabs
 fstp st(1)
 fld qword ptr [rip+max_err]
 fcomip st,st(1)
 jae .Lcp_max_kept
 fst qword ptr [rip+max_err]
.Lcp_max_kept:
 fld qword ptr [rip+c_tol]
 fcomip st,st(1)
 fstp st(0)
 jb .Lcp_x87_fail
 inc edx
 cmp edx,ecx
 jb .Lcp_p
 inc ebx
 cmp ebx,16
 jb .Lcp_row
 ret
.Lcp_x87_fail:
 add edx,r11d
 jmp .Lfail_x87
# Shift invariance: the scalar path on s + c must give out_scalar exactly.
# Scores from fill_random lie within 2^24 + 2^18 of zero, so s + c with
# |c| <= 2^27 does not wrap.
check_shift:
 call rand
 sar eax,4
 lea rsi,[rip+s_mat]
 lea rdi,[rip+s_alt]
 mov ecx,[rip+cur_t]
 shl ecx,4
.Lshift:
 mov edx,[rsi]
 add edx,eax
 mov [rdi],edx
 add rsi,4
 add rdi,4
 dec ecx
 jnz .Lshift
 call run_alt
 lea rdi,[rip+out_alt]
 lea rsi,[rip+out_scalar]
 mov ecx,[rip+cur_t]
 shl ecx,4
 lea rbp,[rip+s_shift]
 mov r8d,offset s_shift_len
 jmp same_words
# Reversal: the scalar path on each row reversed must give each row of
# out_scalar reversed. Only for rows without a causal mask.
check_reversal:
 mov r8d,[rip+cur_t]
 xor ebx,ebx
.Lrev_row:
 mov eax,ebx
 imul eax,r8d
 lea rsi,[rip+s_mat]
 lea rsi,[rsi+rax*4]
 lea rdi,[rip+s_alt]
 lea rdi,[rdi+rax*4]
 xor ecx,ecx
 mov edx,r8d
.Lrev_elem:
 dec edx
 mov eax,[rsi+rdx*4]
 mov [rdi+rcx*4],eax
 inc ecx
 test edx,edx
 jnz .Lrev_elem
 inc ebx
 cmp ebx,16
 jb .Lrev_row
 call run_alt
 mov r8d,[rip+cur_t]
 lea rsi,[rip+out_scalar]
 lea rdi,[rip+out_alt]
 xor ebx,ebx
.Lrev_check_row:
 mov eax,ebx
 imul eax,r8d
 xor ecx,ecx
 lea edx,[rax+r8-1]
.Lrev_check:
 movzx r9d,word ptr [rsi+rdx*2]
 lea r10d,[rax+rcx]
 cmp r9w,[rdi+r10*2]
 jne .Lrev_fail
 dec edx
 inc ecx
 cmp ecx,r8d
 jb .Lrev_check
 inc ebx
 cmp ebx,16
 jb .Lrev_check_row
 ret
.Lrev_fail:
 mov edx,r10d
 jmp .Lfail_reversal
run_scalar:
 call set_tclamp
 lea rdi,[rip+out_scalar]
 lea rsi,[rip+s_mat]
 lea rax,[rip+nx_softmax_scalar_p16]
 lea rbp,[rip+s_scalar]
 jmp run_kernel
run_alt:
 lea rdi,[rip+out_alt]
 lea rsi,[rip+s_alt]
 lea rax,[rip+nx_softmax_scalar_p16]
 lea rbp,[rip+s_scalar]
 jmp run_kernel
# Runs the AVX2 path on s_mat and compares its 16 x T result with
# out_scalar.
compare_avx2:
 test r15d,1
 jz .Lcompare_done
 lea rdi,[rip+out_avx2]
 lea rsi,[rip+s_mat]
 lea rax,[rip+nx_softmax_avx2_p16]
 lea rbp,[rip+s_avx2]
 call run_kernel
 lea rdi,[rip+out_avx2]
 lea rsi,[rip+out_scalar]
 mov ecx,[rip+cur_t]
 shl ecx,4
 lea rbp,[rip+s_avx2]
 mov r8d,offset s_avx2_name_len
 call same_words
 inc qword ptr [rip+count_avx2]
.Lcompare_done:
 ret
# RDI output buffer, RSI scores, RAX kernel. Poisons the whole buffer and
# calls with cur_t, cur_m and cur_q0, each with garbage in its upper half.
# Returns the kernel's EAX and RDI = the buffer.
call_kernel:
 push rdi
 push rsi
 push rax
 mov eax,offset POISON
 mov ecx,offset OUT_BYTES
 rep stosb
 pop rax
 pop rdi
 mov rsi,[rsp]
 mov r9,0x5a5a5a5a00000000
 mov edx,[rip+cur_t]
 or rdx,r9
 mov ecx,[rip+cur_m]
 or rcx,r9
 mov r8d,[rip+cur_q0]
 or r8,r9
 call rax
 pop rdi
 ret
# RDI output buffer, RSI scores, RAX kernel, RBP path name: requires a zero
# return and untouched poison past the 16 x T result.
run_kernel:
 call call_kernel
 test eax,eax
 jnz contract_failure
 mov eax,[rip+cur_t]
 shl eax,5
 add rdi,rax
 mov ecx,offset OUT_BYTES
 sub ecx,eax
 jz .Lrun_done
 mov eax,offset POISON
 repe scasb
 jne overrun_failure
.Lrun_done:
 ret
# RDI output buffer, RAX kernel, RBP path name, with cur_t, cur_m and
# cur_q0 outside the contract: requires 64 and a fully poisoned buffer.
expect_contract:
 lea rsi,[rip+s_mat]
 call call_kernel
 cmp eax,64
 jne contract_failure
 mov ecx,offset OUT_BYTES
 mov eax,offset POISON
 repe scasb
 jne contract_failure
 ret
# RDI and RSI word arrays, ECX words, RBP/R8D name of the path or check.
# Returns only when equal; otherwise reports the first differing index.
# Compares bytes: GNU as and LLVM order the prefixes of repe cmpsw
# differently.
same_words:
 add ecx,ecx
 mov r9d,ecx
 repe cmpsb
 jne .Lsw_mismatch
 ret
.Lsw_mismatch:
 # RCX counts the bytes after the first differing byte.
 mov edx,r9d
 dec edx
 sub edx,ecx
 shr edx,1
 mov eax,r13d
 mov rsi,rbp
 mov ecx,r8d
 jmp nx_report_mismatch
# "<message> <r13> path <name at RBP>", exit 1. Path names end in a space.
contract_failure:
 lea r8,[rip+s_contract_fail]
 mov r9d,offset s_contract_fail_len
 jmp .Lnamed_failure
overrun_failure:
 lea r8,[rip+s_overrun]
 mov r9d,offset s_overrun_len
.Lnamed_failure:
 mov rdi,rbp
 mov al,' '
 mov ecx,32
 repne scasb
 mov r12,rdi
 sub r12,rbp
 dec r12
 mov rsi,r8
 mov edx,r9d
 call nx_emit_prefixed
 mov eax,r13d
 call nx_emit_number
 lea rsi,[rip+s_path]
 mov edx,offset s_path_len
 call nx_emit
 mov rsi,rbp
 mov rdx,r12
 call nx_emit
 lea rsi,[rip+s_newline]
 mov edx,1
 call nx_emit
 mov edi,1
 jmp nx_exit
.section .note.GNU-stack,"",@progbits
