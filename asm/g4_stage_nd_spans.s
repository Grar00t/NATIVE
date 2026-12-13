.intel_syntax noprefix
# Reusable 1 MiB chunked ND span stager (System V AMD64):
#   rdi = shard_path, rsi = dst_buf, rdx = base_offset, rcx = full_chunks,
#   r8  = chunk_counter_ptr (or 0), r9 = tail_len (or 0),
#   [rsp+8] (before push rbp) = tail_offset
# Returns rax = 0 on success, non-zero on read failure.
.global g4_stage_nd_span
.type g4_stage_nd_span, @function
g4_stage_nd_span:
        push rbp
        mov rbp, rsp
        push rbx
        push r12
        push r13
        push r14
        push r15

        mov r12, rdi            # shard_path
        mov r13, rsi            # dst_buf
        mov r14, rdx            # cur_offset
        mov r15, rcx            # remaining_full_chunks
        mov rbx, r8             # counter_ptr (or 0)
                                # r9 = tail_len, [rbp+16] = tail_offset
        push r9

.Lstage_span_full_loop:
        test r15, r15
        jz .Lstage_span_tail

        mov rdi, r12
        mov rsi, r13
        mov rdx, 1048576
        mov rcx, r14
        call g4_read_exact_at
        test rax, rax
        jnz .Lstage_span_fail

        test rbx, rbx
        jz .Lstage_span_no_inc
        inc qword ptr [rbx]
.Lstage_span_no_inc:
        add r14, 1048576
        dec r15
        jmp .Lstage_span_full_loop

.Lstage_span_tail:
        pop r9
        test r9, r9
        jz .Lstage_span_ok

        mov rdi, r12
        mov rsi, r13
        mov rdx, r9
        mov rcx, [rbp + 16]
        call g4_read_exact_at
        test rax, rax
        jnz .Lstage_span_fail_popped

.Lstage_span_ok:
        xor eax, eax
        jmp .Lstage_span_epilogue

.Lstage_span_fail:
        add rsp, 8
.Lstage_span_fail_popped:
        # rax already non-zero

.Lstage_span_epilogue:
        pop r15
        pop r14
        pop r13
        pop r12
        pop rbx
        pop rbp
        ret
.size g4_stage_nd_span, .-g4_stage_nd_span
