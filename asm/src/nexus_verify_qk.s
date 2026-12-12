.file "nexus_verify_qk.s"
.intel_syntax noprefix
# Verification of attention-score kernel K2 (attn_qk.s): scalar oracle, AVX2
# and AMX paths over the dword-transposed K cache. Linux x86-64 syscalls
# only; inputs come from a fixed-seed PRNG. Every output buffer is poisoned
# before each call, and bytes past the 16 x T result must stay poisoned.
# Exit 0: every path ran and matched. 1: mismatch, oracle or contract
# failure. 74: stdout failure. 77: AVX2 or AMX unavailable; the paths that
# ran matched.
.equ RANDOM_CASES,4096
.equ POISON,0xa5
.equ T_MAX,256
.equ OUT_BYTES,16*T_MAX*4
.equ KEY_BYTES,T_MAX*64
.equ FILL_BYTES,1024+KEY_BYTES
.equ FILL_QWORDS,FILL_BYTES/8
.equ OUT_ELEMS,16*T_MAX
.section .rodata
.balign 64
# (Q byte, K byte): every score must equal 64*q*k.
edge_pairs: .byte 0x80,0x80, 0x7f,0x80, 0x7f,0x7f, 0x00,0x80, 0x80,0x7f, 0xff,0x80, 0x01,0xff
.equ EDGE_CASES,(.-edge_pairs)/2
.equ PROBE_CASES,4
.equ CLOSED_CASES,EDGE_CASES+PROBE_CASES
.equ TOTAL_CASES,CLOSED_CASES+RANDOM_CASES
# T values outside the contract: zero, not a multiple of 16, above 256.
bad_t: .long 0,8,24,255,272,0x80000010
.equ BAD_T_CASES,(.-bad_t)/4
s_contract: .ascii "qk contract rejected T values: "
.equ s_contract_len,.-s_contract
s_oracle: .ascii "qk-scalar matched closed-form and probe cases: "
.equ s_oracle_len,.-s_oracle
s_scalar: .ascii "qk-scalar "
.equ s_scalar_len,.-s_scalar
.equ s_scalar_name_len,s_scalar_len-1
s_avx2: .ascii "qk-avx2 "
.equ s_avx2_len,.-s_avx2
.equ s_avx2_name_len,s_avx2_len-1
s_amx: .ascii "qk-amx "
.equ s_amx_len,.-s_amx
.equ s_amx_name_len,s_amx_len-1
s_closed: .ascii "qk-scalar-closed-form"
.equ s_closed_len,.-s_closed
s_matched: .ascii "bit-exact with qk-scalar on cases: "
.equ s_matched_len,.-s_matched
s_no_avx2: .ascii "unavailable: CPUID or XCR0 lacks AVX2\n"
.equ s_no_avx2_len,.-s_no_avx2
s_no_amx: .ascii "unavailable: CPUID, XCR0 or Linux XTILEDATA permission\n"
.equ s_no_amx_len,.-s_no_amx
s_contract_fail: .ascii "CONTRACT FAILED case "
.equ s_contract_fail_len,.-s_contract_fail
s_overrun: .ascii "WROTE PAST RESULT case "
.equ s_overrun_len,.-s_overrun
s_path: .ascii " path "
.equ s_path_len,.-s_path
s_put: .ascii "kcache-put"
.equ s_put_len,.-s_put
s_newline: .ascii "\n"
.section .bss
.balign 64
# The PRNG fill writes Q and the key rows as one block.
q_mat: .skip 1024
k_rows: .skip KEY_BYTES
k_cache: .skip KEY_BYTES
out_scalar: .skip OUT_BYTES
out_avx2: .skip OUT_BYTES
out_amx: .skip OUT_BYTES
count_avx2: .skip 8
count_amx: .skip 8
.section .text
.balign 64
.global _start
.extern nx_detect,nx_amx_enable
.extern nx_kcache_put_i8,nx_qk_scalar_i8,nx_qk_avx2_i8,nx_qk_amx_i8
.extern nx_emit,nx_emit_prefixed,nx_emit_number,nx_emit_line_number,nx_exit,nx_report_mismatch
# Register state for the whole run: r12 PRNG state, r13 case number,
# r14d 1 when AMX is usable, r15d CPU feature bits, ebx current T.
_start:
 cld
 call nx_detect
 mov r15d,eax
 xor r14d,r14d
 call nx_amx_enable
 test eax,eax
 jnz .Lcontract
 mov r14d,1
# Contract: each path returns 64 for a bad T and writes nothing.
.Lcontract:
 xor r13d,r13d
.Lcontract_case:
 lea rax,[rip+bad_t]
 mov ebx,[rax+r13*4]
 lea rdi,[rip+out_scalar]
 lea rax,[rip+nx_qk_scalar_i8]
 lea rbp,[rip+s_scalar]
 call expect_contract
 test r15d,1
 jz .Lcontract_amx
 lea rdi,[rip+out_avx2]
 lea rax,[rip+nx_qk_avx2_i8]
 lea rbp,[rip+s_avx2]
 call expect_contract
.Lcontract_amx:
 test r14d,r14d
 jz .Lcontract_next
 lea rdi,[rip+out_amx]
 lea rax,[rip+nx_qk_amx_i8]
 lea rbp,[rip+s_amx]
 call expect_contract
.Lcontract_next:
 inc r13d
 cmp r13d,offset BAD_T_CASES
 jb .Lcontract_case
 # Key index 256 is outside the cache and must not be written.
 call poison_cache
 lea rdi,[rip+k_cache]
 lea rsi,[rip+k_rows]
 mov rdx,0x5a5a5a5a00000100
 call nx_kcache_put_i8
 cmp eax,64
 jne .Lput_contract_failure
 lea rdi,[rip+k_cache]
 mov ecx,offset KEY_BYTES
 mov eax,offset POISON
 repe scasb
 jne .Lput_contract_failure
# Closed form: constant Q and K at T = 256.
 xor r13d,r13d
 mov ebx,offset T_MAX
.Ledge_case:
 lea rax,[rip+edge_pairs]
 movzx eax,byte ptr [rax+r13*2]
 lea rdi,[rip+q_mat]
 mov ecx,1024
 rep stosb
 lea rax,[rip+edge_pairs]
 movzx eax,byte ptr [rax+r13*2+1]
 lea rdi,[rip+k_rows]
 mov ecx,offset KEY_BYTES
 rep stosb
 call build_cache
 call run_scalar
 # Expected value from the pair alone, independent of every kernel.
 lea rax,[rip+edge_pairs]
 movsx ecx,byte ptr [rax+r13*2]
 movsx edx,byte ptr [rax+r13*2+1]
 imul ecx,edx
 shl ecx,6
 lea rsi,[rip+out_scalar]
 xor edx,edx
.Ledge_expect:
 cmp [rsi+rdx*4],ecx
 jne closed_form_failure
 inc edx
 cmp edx,offset OUT_ELEMS
 jb .Ledge_expect
 call compare_paths
 inc r13d
 cmp r13d,offset EDGE_CASES
 jb .Ledge_case
# Probes: Q[i][d] = 1 when d = i + 16c, else 0, so S[i][n] = K[n][i + 16c].
# Together the four probes read all 64 dimensions of all 256 keys. The
# probe number c is r13 - EDGE_CASES.
 mov r12,0x9e3779b97f4a7c15
 call fill_random
 call build_cache
.Lprobe_case:
 lea rdi,[rip+q_mat]
 xor eax,eax
 mov ecx,1024
 rep stosb
 lea rdi,[rip+q_mat]
 mov eax,r13d
 sub eax,offset EDGE_CASES
 shl eax,4
 xor ecx,ecx
.Lprobe_q:
 lea edx,[rax+rcx]
 mov byte ptr [rdi+rdx],1
 add rdi,64
 inc ecx
 cmp ecx,16
 jb .Lprobe_q
 call run_scalar
 # Expected S[i][n] = K[n][i + 16c], read from the row-major keys.
 lea rsi,[rip+out_scalar]
 lea r8,[rip+k_rows]
 xor ecx,ecx
.Lprobe_i:
 xor edx,edx
.Lprobe_n:
 mov eax,edx
 shl eax,6
 add eax,ecx
 mov r9d,r13d
 sub r9d,offset EDGE_CASES
 shl r9d,4
 add eax,r9d
 movsx eax,byte ptr [r8+rax]
 mov r9d,ecx
 shl r9d,8
 add r9d,edx
 cmp [rsi+r9*4],eax
 jne .Lprobe_failure
 inc edx
 cmp edx,offset T_MAX
 jb .Lprobe_n
 inc ecx
 cmp ecx,16
 jb .Lprobe_i
 call compare_paths
 inc r13d
 cmp r13d,offset CLOSED_CASES
 jb .Lprobe_case
# Random cases: T cycles through all sixteen valid values.
.Lrandom_case:
 call fill_random
 # Odd cases keep only -128 and 127: large magnitudes with mixed signs.
 test r13d,1
 jz .Lrandom_t
 lea rdi,[rip+q_mat]
 xor ecx,ecx
.Lextreme:
 mov al,[rdi+rcx]
 and al,1
 neg al
 xor al,0x80
 mov [rdi+rcx],al
 inc ecx
 cmp ecx,offset FILL_BYTES
 jb .Lextreme
.Lrandom_t:
 mov ebx,r13d
 and ebx,15
 inc ebx
 shl ebx,4
 call build_cache
 call run_scalar
 call compare_paths
 inc r13d
 cmp r13d,offset TOTAL_CASES
 jb .Lrandom_case
# Report.
 lea rsi,[rip+s_contract]
 mov edx,offset s_contract_len
 call nx_emit_prefixed
 mov eax,offset BAD_T_CASES
 call nx_emit_line_number
 lea rsi,[rip+s_oracle]
 mov edx,offset s_oracle_len
 call nx_emit_prefixed
 mov eax,offset CLOSED_CASES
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
 jmp .Lreport_amx
.Lreport_no_avx2:
 lea rsi,[rip+s_no_avx2]
 mov edx,offset s_no_avx2_len
 call nx_emit
.Lreport_amx:
 lea rsi,[rip+s_amx]
 mov edx,offset s_amx_len
 call nx_emit_prefixed
 test r14d,r14d
 jz .Lreport_no_amx
 lea rsi,[rip+s_matched]
 mov edx,offset s_matched_len
 call nx_emit
 mov rax,[rip+count_amx]
 call nx_emit_line_number
 test r15d,1
 jz .Lexit_unavailable
 xor edi,edi
 jmp nx_exit
.Lreport_no_amx:
 lea rsi,[rip+s_no_amx]
 mov edx,offset s_no_amx_len
 call nx_emit
.Lexit_unavailable:
 mov edi,77
 jmp nx_exit
.Lprobe_failure:
 mov edx,r9d
 jmp .Lclosed_report
# EDX output index of the first wrong scalar score.
closed_form_failure:
.Lclosed_report:
 mov eax,r13d
 lea rsi,[rip+s_closed]
 mov ecx,offset s_closed_len
 jmp nx_report_mismatch
.Lput_contract_failure:
 lea rbp,[rip+s_put]
 mov r12d,offset s_put_len
 lea r8,[rip+s_contract_fail]
 mov r9d,offset s_contract_fail_len
 jmp .Lfailure_named
# Fills Q and every key row from the PRNG in r12.
fill_random:
 lea rdi,[rip+q_mat]
 mov ecx,offset FILL_QWORDS
.Lfill:
 mov rax,r12
 shl rax,13
 xor r12,rax
 mov rax,r12
 shr rax,7
 xor r12,rax
 mov rax,r12
 shl rax,17
 xor r12,rax
 mov [rdi],r12
 add rdi,8
 dec ecx
 jnz .Lfill
 ret
poison_cache:
 lea rdi,[rip+k_cache]
 mov eax,offset POISON
 mov ecx,offset KEY_BYTES
 rep stosb
 ret
# Writes keys 0..T-1 (EBX) into a poisoned cache with nx_kcache_put_i8.
build_cache:
 call poison_cache
 xor ebp,ebp
.Lbuild_key:
 lea rdi,[rip+k_cache]
 mov esi,ebp
 shl esi,6
 lea rax,[rip+k_rows]
 add rsi,rax
 mov edx,ebp
 call nx_kcache_put_i8
 test eax,eax
 jnz .Lput_contract_failure
 inc ebp
 cmp ebp,ebx
 jb .Lbuild_key
 ret
run_scalar:
 lea rdi,[rip+out_scalar]
 lea rax,[rip+nx_qk_scalar_i8]
 lea rbp,[rip+s_scalar]
 jmp run_path
# RDI output buffer, RAX kernel, RBP path name, EBX T. Poisons the whole
# buffer, calls with garbage in the upper half of RCX, then requires a zero
# return and untouched poison past the 16 x T scores.
run_path:
 push rdi
 push rax
 mov eax,offset POISON
 mov ecx,offset OUT_BYTES
 rep stosb
 pop rax
 pop rdx
 push rdx
 lea rdi,[rip+q_mat]
 lea rsi,[rip+k_cache]
 mov rcx,0x5a5a5a5a00000000
 or rcx,rbx
 call rax
 pop rdi
 test eax,eax
 jnz contract_failure
 mov eax,ebx
 shl eax,6
 add rdi,rax
 mov ecx,offset OUT_BYTES
 sub ecx,eax
 jz .Lrun_done
 mov eax,offset POISON
 repe scasb
 jne overrun_failure
.Lrun_done:
 ret
# RDI output buffer, RAX kernel, RBP path name, EBX bad T: requires 64 and
# a fully poisoned buffer.
expect_contract:
 push rdi
 push rax
 mov eax,offset POISON
 mov ecx,offset OUT_BYTES
 rep stosb
 pop rax
 pop rdx
 push rdx
 lea rdi,[rip+q_mat]
 lea rsi,[rip+k_cache]
 mov ecx,ebx
 call rax
 pop rdi
 cmp eax,64
 jne contract_failure
 mov ecx,offset OUT_BYTES
 mov eax,offset POISON
 repe scasb
 jne contract_failure
 ret
# "<message> <r13> path <name at RBP>", exit 1. Path names end in a space;
# the length is the distance to it, or R12 at .Lfailure_named.
contract_failure:
 lea r8,[rip+s_contract_fail]
 mov r9d,offset s_contract_fail_len
 jmp .Lfailure
overrun_failure:
 lea r8,[rip+s_overrun]
 mov r9d,offset s_overrun_len
.Lfailure:
 mov rdi,rbp
 mov al,' '
 mov ecx,32
 repne scasb
 mov r12,rdi
 sub r12,rbp
 dec r12
.Lfailure_named:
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
# Runs each available path on a poisoned buffer and compares its 16 x T
# scores with out_scalar.
compare_paths:
 test r15d,1
 jz .Lcompare_amx
 lea rdi,[rip+out_avx2]
 lea rax,[rip+nx_qk_avx2_i8]
 lea rbp,[rip+s_avx2]
 call run_path
 lea rdi,[rip+out_avx2]
 lea rbp,[rip+s_avx2]
 mov r8d,offset s_avx2_name_len
 call same_as_scalar
 inc qword ptr [rip+count_avx2]
.Lcompare_amx:
 test r14d,r14d
 jz .Lcompare_done
 lea rdi,[rip+out_amx]
 lea rax,[rip+nx_qk_amx_i8]
 lea rbp,[rip+s_amx]
 call run_path
 lea rdi,[rip+out_amx]
 lea rbp,[rip+s_amx]
 mov r8d,offset s_amx_name_len
 call same_as_scalar
 inc qword ptr [rip+count_amx]
.Lcompare_done:
 ret
# RDI output buffer, RBP/R8 path name, EBX T. Returns only on a match.
same_as_scalar:
 lea rsi,[rip+out_scalar]
 mov ecx,ebx
 shl ecx,6
 mov r9d,ecx
 repe cmpsb
 jne .Lmismatch
 ret
.Lmismatch:
 # RCX counts the bytes after the first differing byte.
 mov edx,r9d
 dec edx
 sub edx,ecx
 shr edx,2
 mov eax,r13d
 mov rsi,rbp
 mov ecx,r8d
 jmp nx_report_mismatch
.section .note.GNU-stack,"",@progbits
