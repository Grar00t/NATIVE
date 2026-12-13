.file "test_g4_all.s"
.intel_syntax noprefix

.section .bss
.balign 64
.global nx_cpu
nx_cpu: .skip 64
.global g4_visit_count
g4_visit_count: .skip 8

.section .text
.global _start, nx_vector_program, nx_amx_program
.extern nx_run_g4_all_plans

nx_vector_program:
nx_amx_program:
    inc qword ptr [rip+g4_visit_count]
    xor eax, eax
    ret

_start:
    call nx_run_g4_all_plans
    test eax, eax
    jnz .Lfail
    cmp qword ptr [rip+g4_visit_count], 87
    jne .Lfail
    xor edi, edi
    mov eax, 60
    syscall

.Lfail:
    mov edi, 1
    mov eax, 60
    syscall

.section .note.GNU-stack,"",@progbits
