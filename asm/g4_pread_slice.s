# /tmp/g4_pread_slice.s — Freestanding Linux x86-64 pread64 helper
# rdi = const char *path
# rsi = void *dst_buf
# rdx = uint64_t count
# rcx = uint64_t file_offset
# Returns: rax = bytes read (0 on success for exact read, <0 on syscall error)

.file "g4_pread_slice.s"
.intel_syntax noprefix

.section .text
.global g4_read_exact_at

g4_read_exact_at:
	push rbx
	push r12
	push r13
	push r14
	push r15

	mov r12, rsi        # dst_buf
	mov r13, rdx        # remaining bytes
	mov r14, rcx        # current file offset

	# sys_openat(AT_FDCWD=-100, path=rdi, flags=O_RDONLY=0, mode=0) -> nr 257
	mov rsi, rdi
	mov rdi, -100
	xor edx, edx
	xor r10d, r10d
	mov eax, 257
	syscall
	test rax, rax
	js .Lopen_fail
	mov r15, rax        # fd

.Lpread_loop:
	test r13, r13
	jz .Lpread_ok

	# sys_pread64(fd=r15, buf=r12, count=r13, offset=r14) -> nr 17
	mov rdi, r15
	mov rsi, r12
	mov rdx, r13
	mov r10, r14
	mov eax, 17
	syscall
	cmp rax, -4         # -EINTR
	je .Lpread_loop
	test rax, rax
	jle .Lio_fail

	add r12, rax
	add r14, rax
	sub r13, rax
	jmp .Lpread_loop

.Lpread_ok:
	mov rdi, r15
	mov eax, 3          # sys_close
	syscall
	xor eax, eax
	jmp .Ldone

.Lio_fail:
	test rax, rax
	jnz .Lio_keep
	mov rax, -5         # -EIO on unexpected EOF / short read
.Lio_keep:
	mov rbx, rax
	mov rdi, r15
	mov eax, 3          # sys_close
	syscall
	mov rax, rbx
	jmp .Ldone

.Lopen_fail:
.Ldone:
	pop r15
	pop r14
	pop r13
	pop r12
	pop rbx
	ret

.section .note.GNU-stack,"",@progbits
