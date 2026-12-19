.intel_syntax noprefix
.section .bss
.balign 64
snapshot: .skip 64
saved_caps: .skip 8
.section .text
.global _start
.extern nx_detect,nx_cpu_record,nx_decode_caps,nx_policy,nx_cpu
poison:
 mov ecx,8
.Lpoison_loop:
 mov [rdi],rax
 add rdi,8
 dec ecx
 jnz .Lpoison_loop
 ret
_start:
 lea rdi,[rip+nx_cpu_record]
 mov rax,-1
 call poison
 call nx_detect
 mov [rip+saved_caps],rax
 test eax,0xfffffff8
 jnz .Lfail1
 cmp qword ptr [rip+nx_cpu_record+56],0
 jne .Lfail2
 lea rsi,[rip+nx_cpu_record]
 lea rdi,[rip+snapshot]
 mov ecx,8
.Lcopy_loop:
 mov rax,[rsi]
 mov [rdi],rax
 add rsi,8
 add rdi,8
 dec ecx
 jnz .Lcopy_loop
 lea rdi,[rip+nx_cpu_record]
 mov rax,-1
 call poison
 call nx_detect
 cmp rax,[rip+saved_caps]
 jne .Lfail3
 lea rsi,[rip+nx_cpu_record]
 lea rdi,[rip+snapshot]
 mov ecx,8
.Lcmp_loop:
 mov rax,[rsi]
 cmp rax,[rdi]
 jne .Lfail4
 add rsi,8
 add rdi,8
 dec ecx
 jnz .Lcmp_loop
 lea r12,[rip+decode_cases]
 mov r13,9
 mov r14,10
.Ldecode_loop:
 mov rax,[r12]
 mov [rip+nx_cpu+16],rax
 mov rax,[r12+8]
 mov [rip+nx_cpu+24],rax
 mov rax,[r12+16]
 mov [rip+nx_cpu+32],rax
 mov rax,[r12+24]
 mov [rip+nx_cpu+40],rax
 mov qword ptr [rip+nx_cpu+8],-1
 call nx_decode_caps
 cmp rax,[r12+32]
 jne .Lfail_r14
 add r12,40
 inc r14
 dec r13
 jnz .Ldecode_loop
 lea r12,[rip+policy_cases]
 mov r13,10
 mov r14,30
.Lpolicy_loop:
 mov edi,[r12]
 mov esi,[r12+8]
 call nx_policy
 cmp rax,[r12+16]
 jne .Lfail_r14
 add r12,24
 inc r14
 dec r13
 jnz .Lpolicy_loop
 xor edi,edi
 jmp .Lexit
.Lfail1:
 mov edi,1
 jmp .Lexit
.Lfail2:
 mov edi,2
 jmp .Lexit
.Lfail3:
 mov edi,3
 jmp .Lexit
.Lfail4:
 mov edi,4
 jmp .Lexit
.Lfail_r14:
 mov rdi,r14
.Lexit:
 mov eax,60
 syscall
.section .rodata
# xcr0, leaf1_ecx, leaf7_ebx, leaf7_edx, expected_caps
decode_cases:
 .quad 0,0,0,0,0
 .quad 6,0x18000000,0x20,0,1
 .quad 0xe6,0x18000000,0x10020,0,3
 .quad 0x60000,0x08000000,0,0x02400000,4
 .quad 0x60000,0x08000000,0,0x03000000,0
 .quad 2,0x18000000,0x20,0,0
 .quad 6,0x18000000,0x10020,0,1
 .quad 0x600e6,0x18000000,0x10020,0x02400000,7
 .quad 0x600e6,0x10000000,0x10020,0x02400000,0
# caps, amx_permission, expected_policy
policy_cases:
 .quad 7,1,3
 .quad 7,0,2
 .quad 7,2,2
 .quad 3,1,2
 .quad 1,0,1
 .quad 0,1,0
 .quad 4,1,3
 .quad 4,0,0
 .quad 2,1,2
 .quad 5,0,1
.section .note.GNU-stack,"",@progbits
