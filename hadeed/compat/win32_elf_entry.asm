; win32_elf_entry.asm — Freestanding QEMU PVH/Multiboot2 entry & PE32+ fixture incbin.
; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.

default rel

extern win32_elf_self_test
global _start
global win32_fixture_cli
global win32_fixture_cli_end
global win32_fixture_gui
global win32_fixture_gui_end
global win32_fixture_trap
global win32_fixture_trap_end

%define COM1        0x3f8
%define DEBUG_EXIT  0xf4
%define EXIT_PASS   0x10            ; QEMU exits with (0x10 << 1) | 1 = 33
%define EXIT_FAIL   0x11            ; 35

section .multiboot2 progbits alloc noexec nowrite align=8
mb2_start:
    dd 0xe85250d6
    dd 0
    dd mb2_end - mb2_start
    dd -(0xe85250d6 + 0 + (mb2_end - mb2_start)) & 0xffffffff
    dw 0, 0
    dd 8
mb2_end:

section .note.pvh note alloc noexec nowrite align=4
    dd 4, 8, 18
    db "Xen", 0
    dq _start

section .rodata progbits alloc noexec nowrite align=8
gdt:
    dq 0
    dq 0x00af9a000000ffff
    dq 0x00cf92000000ffff
gdt_pointer:
    dw gdt_pointer - gdt - 1
    dd gdt
msg_fail:
    db "WIN32_ELF_TEST=FAIL", 10, 0

align 16
win32_fixture_cli:
    incbin "test_cli.exe"
win32_fixture_cli_end:

align 16
win32_fixture_gui:
    incbin "test_gui.exe"
win32_fixture_gui_end:

align 16
win32_fixture_trap:
    incbin "test_unresolved.exe"
win32_fixture_trap_end:

section .bss nobits alloc noexec write align=4096
pml4:       resb 4096
pdpt:       resb 4096
page_dir:   resb 4096
stack:      resb 65536
stack_top:

section .text progbits alloc exec nowrite align=16
bits 32
_start:
    cli
    cld
    mov     esp, stack_top

    mov     dword [abs pml4], pdpt
    or      dword [abs pml4], 3
    mov     dword [abs pdpt], page_dir
    or      dword [abs pdpt], 3
    mov     edi, page_dir
    mov     eax, 0x83
    mov     ecx, 512
.map:
    mov     [edi], eax
    mov     dword [edi + 4], 0
    add     eax, 0x200000
    add     edi, 8
    dec     ecx
    jnz     .map

    mov     eax, cr4
    or      eax, 1 << 5
    mov     cr4, eax
    mov     eax, pml4
    mov     cr3, eax
    mov     ecx, 0xc0000080
    rdmsr
    or      eax, 1 << 8
    wrmsr
    mov     eax, cr0
    or      eax, (1 << 31) | 1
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
    call    win32_elf_self_test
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
