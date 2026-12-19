.file "test_g4_all.s"
.intel_syntax noprefix

.section .bss
.balign 64
.global g4_hook_count, g4_program_count
g4_hook_count: .skip 8
g4_program_count: .skip 8

.section .text
.global _start, nx_vector_program, nx_amx_program, g4_layer_weight_hook
.extern nx_run_g4_all_plans

g4_layer_weight_hook:
    inc qword ptr [rip+g4_hook_count]
    xor eax, eax
    ret

nx_vector_program:
nx_amx_program:
    inc qword ptr [rip+g4_program_count]
    xor eax, eax
    ret

_start:
    call nx_run_g4_all_plans
    test eax, eax
    jnz .Lfail
    cmp qword ptr [rip+g4_hook_count], 87
    jne .Lfail
    cmp qword ptr [rip+g4_program_count], 0
    jne .Lfail
    xor edi, edi
    mov eax, 60
    syscall

.Lfail:
    mov edi, 1
    mov eax, 60
    syscall

.section .note.GNU-stack,"",@progbits
