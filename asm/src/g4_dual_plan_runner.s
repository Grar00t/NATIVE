.file "g4_dual_plan_runner.s"
.intel_syntax noprefix

.section .text
.global nx_run_plan_table, nx_run_g4_all_plans
.extern g4_text_plan, g4_text_plan_count
.extern g4_vision_plan, g4_vision_plan_count
.extern nx_cpu, nx_vector_program, nx_amx_program
.weak g4_layer_weight_hook

nx_run_plan_table:
    push rbp
    mov rbp, rsp
    push rbx
    push r12
    push r13
    push r14
    push r15

    mov r12, rdi
    mov r13, rsi
    xor r14, r14

.Lplan_loop:
    cmp r14, r13
    jae .Lplan_done

    mov rdx, [r12 + 0]
    mov rcx, [r12 + 8]
    mov r8,  [r12 + 16]
    lea rax, [rip+g4_layer_weight_hook]
    test rax, rax
    jz .Lskip_weight_hook
    mov rdi, r12
    mov rsi, r14
    call rax
.Lskip_weight_hook:
    mov rdx, [r12 + 0]
    mov rcx, [r12 + 8]
    mov r8,  [r12 + 16]
    mov rdi, r12
    mov rsi, r14

    cmp qword ptr [rip+nx_cpu+48], 3
    je .Lcall_amx
    call nx_vector_program
    jmp .Lplan_next

.Lcall_amx:
    call nx_amx_program

.Lplan_next:
    add r12, 32
    inc r14
    jmp .Lplan_loop

.Lplan_done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    xor eax, eax
    ret

nx_run_g4_all_plans:
    push rbx
    lea rdi, [rip+g4_text_plan]
    mov rsi, [rip+g4_text_plan_count]
    call nx_run_plan_table
    test eax, eax
    jnz .Lall_fail

    lea rdi, [rip+g4_vision_plan]
    mov rsi, [rip+g4_vision_plan_count]
    call nx_run_plan_table
    pop rbx
    ret

.Lall_fail:
    pop rbx
    mov eax, 1
    ret

.section .note.GNU-stack,"",@progbits
