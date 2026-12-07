.file "nexus_verify.s"
.intel_syntax noprefix
# Dual-path INT8 GEMM verification: scalar oracle and AVX2 path
# (tile_kernels_i8.s) against the AMX target (tile_kernels.s).
# Linux x86-64 syscalls only; inputs come from a fixed-seed PRNG.
# Exit 0: every path ran and matched. 1: mismatch or oracle failure.
# 74: stdout failure. 77: AVX2 or AMX unavailable; the paths that ran matched.
.equ RANDOM_CASES,4096
.equ POISON,0xa5
.section .rodata
.balign 64
# (A byte, B byte): every output must equal 64*A*B.
edge_pairs: .byte 0x80,0x80, 0x80,0x7f, 0x7f,0x80, 0x7f,0x7f, 0xff,0x80, 0x00,0x80, 0x01,0xff
.equ EDGE_CASES,(.-edge_pairs)/2
.equ TOTAL_CASES,EDGE_CASES+RANDOM_CASES
s_oracle: .ascii "scalar-int8 matched closed-form cases: "
.equ s_oracle_len,.-s_oracle
s_avx2: .ascii "avx2-int8 "
.equ s_avx2_len,.-s_avx2
.equ s_avx2_name_len,s_avx2_len-1
s_amx: .ascii "amx-int8 "
.equ s_amx_len,.-s_amx
.equ s_amx_name_len,s_amx_len-1
s_matched: .ascii "bit-exact with scalar-int8 on cases: "
.equ s_matched_len,.-s_matched
s_no_avx2: .ascii "unavailable: CPUID or XCR0 lacks AVX2\n"
.equ s_no_avx2_len,.-s_no_avx2
s_no_amx: .ascii "unavailable: CPUID, XCR0 or Linux XTILEDATA permission\n"
.equ s_no_amx_len,.-s_no_amx
s_bad_oracle: .ascii "scalar-int8 FAILED closed-form case "
.equ s_bad_oracle_len,.-s_bad_oracle
.section .bss
.balign 64
# The PRNG fill writes A and B as one 2048-byte block.
mat_a: .skip 2048
.set mat_b,mat_a+1024
out_scalar: .skip 1024
out_avx2: .skip 1024
out_amx: .skip 1024
count_avx2: .skip 8
count_amx: .skip 8
.section .text
.balign 64
.global _start
.extern nx_detect,nx_amx_enable,nx_gemm_scalar_i8,nx_gemm_avx2_i8,nx_gemm_amx_i8
.extern nx_emit,nx_emit_prefixed,nx_emit_line_number,nx_exit,nx_report_mismatch
# Register state for the whole run:
# r12 PRNG state, r13 case number, r14d 1 when AMX is usable, r15d CPU feature bits.
_start:
 cld
 call nx_detect
 mov r15d,eax
 xor r14d,r14d
 call nx_amx_enable
 test eax,eax
 jnz .Ledge_start
 mov r14d,1
.Ledge_start:
 xor r13d,r13d
.Ledge_case:
 lea rax,[rip+edge_pairs]
 movzx eax,byte ptr [rax+r13*2]
 lea rdi,[rip+mat_a]
 mov ecx,1024
 rep stosb
 lea rax,[rip+edge_pairs]
 movzx eax,byte ptr [rax+r13*2+1]
 lea rdi,[rip+mat_b]
 mov ecx,1024
 rep stosb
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
 jne oracle_failure
 inc edx
 cmp edx,256
 jb .Ledge_expect
 call compare_paths
 inc r13d
 cmp r13d,offset EDGE_CASES
 jb .Ledge_case
 mov r12,0x9e3779b97f4a7c15
.Lrandom_case:
 lea rdi,[rip+mat_a]
 mov ecx,256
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
 # Odd cases keep only -128 and 127: large magnitudes with mixed signs.
 test r13d,1
 jz .Lrandom_run
 lea rdi,[rip+mat_a]
 xor ecx,ecx
.Lextreme:
 mov al,[rdi+rcx]
 and al,1
 neg al
 xor al,0x80
 mov [rdi+rcx],al
 inc ecx
 cmp ecx,2048
 jb .Lextreme
.Lrandom_run:
 call run_scalar
 call compare_paths
 inc r13d
 cmp r13d,offset TOTAL_CASES
 jb .Lrandom_case
 # Report.
 lea rsi,[rip+s_oracle]
 mov edx,offset s_oracle_len
 call nx_emit_prefixed
 mov eax,offset EDGE_CASES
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
 jz exit_unavailable
 xor edi,edi
 jmp nx_exit
.Lreport_no_amx:
 lea rsi,[rip+s_no_amx]
 mov edx,offset s_no_amx_len
 call nx_emit
exit_unavailable:
 mov edi,77
 jmp nx_exit
oracle_failure:
 lea rsi,[rip+s_bad_oracle]
 mov edx,offset s_bad_oracle_len
 call nx_emit_prefixed
 mov eax,r13d
 call nx_emit_line_number
 mov edi,1
 jmp nx_exit
run_scalar:
 lea rdi,[rip+out_scalar]
 mov eax,offset POISON
 mov ecx,1024
 rep stosb
 lea rdi,[rip+mat_a]
 lea rsi,[rip+mat_b]
 lea rdx,[rip+out_scalar]
 jmp nx_gemm_scalar_i8
# Run each available path on a poisoned output and compare it with out_scalar.
compare_paths:
 test r15d,1
 jz .Lcompare_amx
 lea rdi,[rip+out_avx2]
 mov eax,offset POISON
 mov ecx,1024
 rep stosb
 lea rdi,[rip+mat_a]
 lea rsi,[rip+mat_b]
 lea rdx,[rip+out_avx2]
 call nx_gemm_avx2_i8
 lea rdi,[rip+out_avx2]
 lea rbx,[rip+s_avx2]
 mov ebp,offset s_avx2_name_len
 call same_as_scalar
 inc qword ptr [rip+count_avx2]
.Lcompare_amx:
 test r14d,r14d
 jz .Lcompare_done
 lea rdi,[rip+out_amx]
 mov eax,offset POISON
 mov ecx,1024
 rep stosb
 lea rdi,[rip+mat_a]
 lea rsi,[rip+mat_b]
 lea rdx,[rip+out_amx]
 call nx_gemm_amx_i8
 lea rdi,[rip+out_amx]
 lea rbx,[rip+s_amx]
 mov ebp,offset s_amx_name_len
 call same_as_scalar
 inc qword ptr [rip+count_amx]
.Lcompare_done:
 ret
# RDI output buffer, RBX/RBP path name. Returns only when RDI equals out_scalar.
same_as_scalar:
 lea rsi,[rip+out_scalar]
 mov ecx,1024
 repe cmpsb
 jne .Lmismatch
 ret
.Lmismatch:
 # RCX counts the bytes after the first differing byte.
 mov edx,1023
 sub edx,ecx
 shr edx,2
 mov eax,r13d
 mov rsi,rbx
 mov ecx,ebp
 jmp nx_report_mismatch
.section .note.GNU-stack,"",@progbits
