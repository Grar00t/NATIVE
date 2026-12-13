.file "test_g4_plan.s"
.intel_syntax noprefix

.section .text
.global _start
.extern g4_text_plan, g4_text_plan_count

_start:
    mov rcx, [rip+g4_text_plan_count]   # rcx = 60
    lea rsi, [rip+g4_text_plan]         # rsi = entry ptr
    xor r8d, r8d                        # r8d = full_attention count
    xor r9d, r9d                        # r9d = sliding_attention count
    xor r10d, r10d                      # r10d = expected layer index

.Lloop:
    test rcx, rcx
    jz .Ldone
    mov rax, [rsi]                      # flags word (+0)
    movzx edx, ax
    cmp edx, r10d
    jne .Lfail
    bt rax, 16
    jc .Lfull
    inc r9d
    jmp .Lnext
.Lfull:
    inc r8d
.Lnext:
    add rsi, 32
    inc r10d
    dec rcx
    jmp .Lloop

.Ldone:
    cmp r8d, 10
    jne .Lfail
    cmp r9d, 50
    jne .Lfail
    xor edi, edi
    mov eax, 60
    syscall

.Lfail:
    mov edi, 1
    mov eax, 60
    syscall
