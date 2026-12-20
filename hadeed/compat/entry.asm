; entry.asm — Boots the loader tests without an operating system. NASM, elf64.
; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
;
; The Multiboot2 header serves boot loaders such as GRUB. QEMU's -kernel option
; does not read Multiboot2; it starts a 64-bit ELF through the PVH note below.
; Both enter _start in 32-bit protected mode with paging off.

default rel

extern compat_self_test
global _start

%define COM1        0x3f8
%define DEBUG_EXIT  0xf4
%define EXIT_PASS   0x10            ; QEMU exits with (0x10 << 1) | 1 = 33
%define EXIT_FAIL   0x11            ; 35

section .multiboot2 progbits alloc noexec nowrite align=8
mb2_start:
    dd 0xe85250d6
    dd 0                            ; i386 protected mode
    dd mb2_end - mb2_start
    dd -(0xe85250d6 + 0 + (mb2_end - mb2_start)) & 0xffffffff
    dw 0, 0                         ; end tag
    dd 8
mb2_end:

section .note.pvh note alloc noexec nowrite align=4
    dd 4, 8, 18                     ; name size, value size, XEN_ELFNOTE_PHYS32_ENTRY
    db "Xen", 0
    dq _start

section .rodata progbits alloc noexec nowrite align=8
gdt:
    dq 0
    dq 0x00af9a000000ffff           ; 0x08: 64-bit code
    dq 0x00cf92000000ffff           ; 0x10: data
gdt_pointer:
    dw gdt_pointer - gdt - 1
    dd gdt
msg_fail:
    db "COMPAT_PE_TEST=FAIL", 10, 0

section .bss nobits alloc noexec write align=4096
pml4:       resb 4096
pdpt:       resb 4096
page_dir:   resb 4096
stack:      resb 32768
stack_top:

section .text progbits alloc exec nowrite align=16
bits 32
_start:
    cli
    cld
    mov     esp, stack_top

    ; Identity map the first GiB with 2 MiB pages.
    mov     dword [abs pml4], pdpt
    or      dword [abs pml4], 3
    mov     dword [abs pdpt], page_dir
    or      dword [abs pdpt], 3
    mov     edi, page_dir
    mov     eax, 0x83               ; present, writable, 2 MiB
    mov     ecx, 512
.map:
    mov     [edi], eax
    mov     dword [edi + 4], 0
    add     eax, 0x200000
    add     edi, 8
    dec     ecx
    jnz     .map

    mov     eax, cr4
    or      eax, 1 << 5             ; PAE
    mov     cr4, eax
    mov     eax, pml4
    mov     cr3, eax
    mov     ecx, 0xc0000080         ; EFER
    rdmsr
    or      eax, 1 << 8             ; LME
    wrmsr
    mov     eax, cr0
    or      eax, (1 << 31) | 1      ; PG, PE
    mov     cr0, eax
    lgdt    [abs gdt_pointer]
    jmp     0x08:long_mode

bits 64
long_mode:
    mov     eax, 0x10
    mov     ds, eax
    mov     es, eax
    mov     ss, eax
    mov     rsp, stack_top

    ; COM1: 115200 baud, 8N1, polled.
    mov     dx, COM1 + 1
    xor     eax, eax
    out     dx, al
    mov     dx, COM1 + 3
    mov     al, 0x80
    out     dx, al
    mov     dx, COM1
    mov     al, 1
    out     dx, al
    mov     dx, COM1 + 1
    xor     eax, eax
    out     dx, al
    mov     dx, COM1 + 3
    mov     al, 3
    out     dx, al

    lea     rdi, [serial_log]
    call    compat_self_test
    mov     ebx, EXIT_PASS
    test    eax, eax
    jz      .exit
    mov     ebx, EXIT_FAIL
    lea     rdi, [msg_fail]
    call    serial_log
.exit:
    mov     eax, ebx
    mov     dx, DEBUG_EXIT
    out     dx, eax
.halt:
    hlt
    jmp     .halt

; void serial_log(const char *text)
serial_log:
    mov     cl, [rdi]
    test    cl, cl
    jz      .done
    mov     dx, COM1 + 5
.wait:
    in      al, dx
    test    al, 0x20
    jz      .wait
    mov     dx, COM1
    mov     al, cl
    out     dx, al
    inc     rdi
    jmp     serial_log
.done:
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
