; test_cli.asm — Real PE32+ (x86-64) CLI executable for Phase 2 Win32 ABI verification.
; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
; Build: nasm -f bin -Werror test_cli.asm -o test_cli.exe

bits 64
default rel
%include "pe64_macros.inc"

%define STD_OUTPUT_HANDLE 0xFFFFFFF5
%define MEM_COMMIT        0x1000
%define MEM_RESERVE       0x2000
%define MEM_RELEASE       0x8000
%define PAGE_READWRITE    0x04
%define HEAP_ZERO_MEMORY  0x08

section .hdr start=0 vstart=0
    PE64_DOS_NT_OPT 3, entry, 0x4000, import_dir, (import_dir_end - import_dir), reloc_dir, (reloc_dir_end - reloc_dir)
    PE64_SEC_HDR ".text",   (text_end - text_start),     0x1000, 0x200, 0x200, 0x60000020
    PE64_SEC_HDR ".rdata",  (rdata_end - rdata_start),   0x2000, 0x400, 0x400, 0x40000040
    PE64_SEC_HDR ".reloc",  (reloc_end - reloc_start),   0x3000, 0x200, 0x800, 0x42000040
    times (0x200 - ($ - $$)) db 0

section .text follows=.hdr align=0x200 vstart=0x1000
text_start:
entry:
    push    rbx
    push    rbp
    push    r12
    push    r13
    sub     rsp, 0x48               ; RSP % 16 == 0; [rsp+0..0x20)=shadow, [rsp+0x20]=arg5, [rsp+0x30]=written

    ; 1. Verify GS:[0x30] == TEB, GS:[0x60] == PEB, GetModuleHandleA(NULL) == PEB->ImageBaseAddress
    mov     rax, [gs:0x30]
    test    rax, rax
    jz      .fail_teb
    mov     rbx, [gs:0x60]
    test    rbx, rbx
    jz      .fail_teb
    mov     r12, [rbx + 0x10]       ; PEB->ImageBaseAddress
    xor     ecx, ecx
    call    [iat_GetModuleHandleA]
    cmp     rax, r12
    jne     .fail_mod

    ; 2. Verify GetCommandLineA() returns non-NULL
    call    [iat_GetCommandLineA]
    test    rax, rax
    jz      .fail_cmd

    ; 3. VirtualAlloc(NULL, 4096, MEM_COMMIT|MEM_RESERVE, PAGE_READWRITE)
    xor     ecx, ecx
    mov     edx, 4096
    mov     r8d, (MEM_COMMIT | MEM_RESERVE)
    mov     r9d, PAGE_READWRITE
    call    [iat_VirtualAlloc]
    test    rax, rax
    jz      .fail_valloc
    mov     r12, rax
    cmp     qword [r12], 0
    jne     .fail_valloc
    mov     rax, 0xCAFEBABE12345678
    mov     [r12], rax
    cmp     [r12], rax
    jne     .fail_valloc
    mov     rcx, r12
    xor     edx, edx
    mov     r8d, MEM_RELEASE
    call    [iat_VirtualFree]
    test    eax, eax
    jz      .fail_valloc

    ; 4. GetProcessHeap() + HeapAlloc(HEAP_ZERO_MEMORY, 128) + HeapFree
    call    [iat_GetProcessHeap]
    test    rax, rax
    jz      .fail_heap
    mov     r13, rax
    mov     rcx, r13
    mov     edx, HEAP_ZERO_MEMORY
    mov     r8d, 128
    call    [iat_HeapAlloc]
    test    rax, rax
    jz      .fail_heap
    mov     r12, rax
    cmp     qword [r12], 0
    jne     .fail_heap
    mov     dword [r12], 0x4B4F5048 ; "HPOK"
    mov     rcx, r13
    xor     edx, edx
    mov     r8, r12
    call    [iat_HeapFree]
    test    eax, eax
    jz      .fail_heap

    ; 5. GetStdHandle(STD_OUTPUT_HANDLE) + WriteFile(hOut, msg, len, &written, NULL)
    mov     ecx, STD_OUTPUT_HANDLE
    call    [iat_GetStdHandle]
    cmp     rax, -1
    je      .fail_io
    mov     rcx, rax
    lea     rdx, [msg_ok]
    mov     r8d, msg_ok_len
    lea     r9, [rsp + 0x30]
    mov     qword [rsp + 0x20], 0
    call    [iat_WriteFile]
    test    eax, eax
    jz      .fail_io
    cmp     dword [rsp + 0x30], msg_ok_len
    jne     .fail_io

    ; 6. ExitProcess(42)
    mov     ecx, 42
    call    [iat_ExitProcess]
    jmp     .hang

.fail_teb:
    mov     ecx, 10
    jmp     .exit_fail
.fail_mod:
    mov     ecx, 11
    jmp     .exit_fail
.fail_cmd:
    mov     ecx, 12
    jmp     .exit_fail
.fail_valloc:
    mov     ecx, 13
    jmp     .exit_fail
.fail_heap:
    mov     ecx, 14
    jmp     .exit_fail
.fail_io:
    mov     ecx, 15
.exit_fail:
    call    [iat_ExitProcess]
.hang:
    jmp     .hang
text_end:
    times (0x200 - ($ - $$)) db 0

section .rdata follows=.text align=0x200 vstart=0x2000
rdata_start:
import_dir:
    dd ilt_k32, 0, 0, dll_k32, iat_k32
    times 5 dd 0
import_dir_end:

align 8
ilt_k32:
    dq ibn_GetCommandLineA
    dq ibn_GetModuleHandleA
    dq ibn_GetStdHandle
    dq ibn_WriteFile
    dq ibn_VirtualAlloc
    dq ibn_VirtualFree
    dq ibn_GetProcessHeap
    dq ibn_HeapAlloc
    dq ibn_HeapFree
    dq ibn_ExitProcess
    dq 0

align 8
iat_k32:
iat_GetCommandLineA:  dq ibn_GetCommandLineA
iat_GetModuleHandleA: dq ibn_GetModuleHandleA
iat_GetStdHandle:     dq ibn_GetStdHandle
iat_WriteFile:        dq ibn_WriteFile
iat_VirtualAlloc:     dq ibn_VirtualAlloc
iat_VirtualFree:      dq ibn_VirtualFree
iat_GetProcessHeap:   dq ibn_GetProcessHeap
iat_HeapAlloc:        dq ibn_HeapAlloc
iat_HeapFree:         dq ibn_HeapFree
iat_ExitProcess:      dq ibn_ExitProcess
                      dq 0

dll_k32:              db "kernel32.dll", 0
ibn_GetCommandLineA:  dw 0
                      db "GetCommandLineA", 0
ibn_GetModuleHandleA: dw 0
                      db "GetModuleHandleA", 0
ibn_GetStdHandle:     dw 0
                      db "GetStdHandle", 0
ibn_WriteFile:        dw 0
                      db "WriteFile", 0
ibn_VirtualAlloc:     dw 0
                      db "VirtualAlloc", 0
ibn_VirtualFree:      dw 0
                      db "VirtualFree", 0
ibn_GetProcessHeap:   dw 0
                      db "GetProcessHeap", 0
ibn_HeapAlloc:        dw 0
                      db "HeapAlloc", 0
ibn_HeapFree:         dw 0
                      db "HeapFree", 0
ibn_ExitProcess:      dw 0
                      db "ExitProcess", 0

msg_ok:               db "WIN32_PE64_CLI_HELLO", 10
msg_ok_len            equ $ - msg_ok

align 8
reloc_ptr_test:       dq PE_IMAGE_BASE + entry
rdata_end:
    times (0x400 - ($ - $$)) db 0

section .reloc follows=.rdata align=0x200 vstart=0x3000
reloc_start:
reloc_dir:
    dd 0x2000                       ; PageRVA (.rdata)
    dd 12                           ; BlockSize (8 + 2*2)
    dw (0xA << 12) | (reloc_ptr_test - rdata_start)
    dw 0                            ; IMAGE_REL_BASED_ABSOLUTE pad
reloc_dir_end:
reloc_end:
    times (0x200 - ($ - $$)) db 0
