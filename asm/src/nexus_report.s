.file "nexus_report.s"
.intel_syntax noprefix
# Output and exit routines shared by the nexus verifiers. Linux x86-64
# syscalls only. Every line starts with "nexus-verify: ".
# Branches inside this file target local .L labels: LLVM keeps a relocated
# rel32 branch to a global symbol where GNU as relaxes it to rel8, which
# would make the two assemblers' binaries differ.
# Exit codes: 0 match, 1 mismatch, 64 contract, 74 stdout failure,
# 77 unavailable ISA.
.section .rodata
.balign 64
s_prefix: .ascii "nexus-verify: "
.equ s_prefix_len,.-s_prefix
s_mismatch: .ascii "MISMATCH case "
.equ s_mismatch_len,.-s_mismatch
s_output: .ascii " output "
.equ s_output_len,.-s_output
s_path: .ascii " path "
.equ s_path_len,.-s_path
s_newline: .ascii "\n"
.section .bss
.balign 64
digits: .skip 24
mismatch_output: .skip 8
mismatch_name: .skip 8
mismatch_name_len: .skip 8
.section .text
.balign 64
.global nx_emit,nx_emit_prefixed,nx_emit_number,nx_emit_line_number
.global nx_exit,nx_report_mismatch
# RSI bytes, RDX length: "nexus-verify: " then the bytes.
nx_emit_prefixed:
.Lemit_prefixed:
 push rsi
 push rdx
 lea rsi,[rip+s_prefix]
 mov edx,offset s_prefix_len
 call .Lemit
 pop rdx
 pop rsi
# RSI bytes, RDX length. Retries EINTR and short writes; exits 74 on failure.
nx_emit:
.Lemit:
 test rdx,rdx
 jz .Lemit_done
 mov eax,1
 mov edi,1
 syscall
 cmp rax,-4
 je .Lemit
 test rax,rax
 jle .Lwrite_failure
 add rsi,rax
 sub rdx,rax
 jmp .Lemit
.Lemit_done:
 ret
.Lwrite_failure:
 mov edi,74
 jmp .Lexit
# RAX unsigned value in decimal, then a newline.
nx_emit_line_number:
.Lemit_line_number:
 call .Lemit_number
 lea rsi,[rip+s_newline]
 mov edx,1
 jmp .Lemit
# RAX unsigned value in decimal.
nx_emit_number:
.Lemit_number:
 lea rsi,[rip+digits+24]
 mov ecx,10
.Ldigit:
 xor edx,edx
 div rcx
 add dl,48
 dec rsi
 mov [rsi],dl
 test rax,rax
 jnz .Ldigit
 lea rdx,[rip+digits+24]
 sub rdx,rsi
 jmp .Lemit
# EDI exit status. Does not return.
nx_exit:
.Lexit:
 mov eax,60
 syscall
# "MISMATCH case <EAX> output <EDX> path <RSI,RCX>", then exit 1.
# Does not return.
nx_report_mismatch:
 mov [rip+mismatch_output],rdx
 mov [rip+mismatch_name],rsi
 mov [rip+mismatch_name_len],rcx
 mov r8d,eax
 lea rsi,[rip+s_mismatch]
 mov edx,offset s_mismatch_len
 call .Lemit_prefixed
 mov eax,r8d
 call .Lemit_number
 lea rsi,[rip+s_output]
 mov edx,offset s_output_len
 call .Lemit
 mov rax,[rip+mismatch_output]
 call .Lemit_number
 lea rsi,[rip+s_path]
 mov edx,offset s_path_len
 call .Lemit
 mov rsi,[rip+mismatch_name]
 mov rdx,[rip+mismatch_name_len]
 call .Lemit
 lea rsi,[rip+s_newline]
 mov edx,1
 call .Lemit
 mov edi,1
 jmp .Lexit
.section .note.GNU-stack,"",@progbits
