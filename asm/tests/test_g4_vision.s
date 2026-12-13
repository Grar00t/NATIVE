.file "test_g4_vision.s"
.intel_syntax noprefix

.section .text
.global _start
.extern g4_vision_plan, g4_vision_plan_count

_start:
    mov rcx, [rip+g4_vision_plan_count]
    cmp rcx, 27
    jne .Lfail
    lea rsi, [rip+g4_vision_plan]
    xor r8d, r8d                        # expected layer index 0..26

.Lv_loop:
    test rcx, rcx
    jz .Lv_ok
    mov rax, [rsi + 0]                  # flags
    movzx edx, ax
    cmp edx, r8d
    jne .Lfail
    bt rax, 18                          # is_vision
    jnc .Lfail
    mov r9, rax
    shr r9, 20
    and r9d, 0xF
    cmp r9d, 1                          # shard 00001-of-00002
    jne .Lfail
    mov rdx, [rsi + 8]                  # geom: [31:0]=head_dim, [63:32]=kv_heads
    mov eax, edx
    cmp eax, 72
    jne .Lfail
    shr rdx, 32
    cmp edx, 16
    jne .Lfail
    add rsi, 32
    inc r8d
    dec rcx
    jmp .Lv_loop

.Lv_ok:
    xor edi, edi
    mov eax, 60
    syscall

.Lfail:
    mov edi, 1
    mov eax, 60
    syscall

.section .note.GNU-stack,"",@progbits
