; test_unresolved.asm — Negative PE32+ executable calling an unimplemented Win32 API.
; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
; Build: nasm -f bin -Werror test_unresolved.asm -o test_unresolved.exe

bits 64
default rel
%include "pe64_macros.inc"

section .hdr start=0 vstart=0
    PE64_DOS_NT_OPT 3, entry, 0x4000, import_dir, (import_dir_end - import_dir), reloc_dir, (reloc_dir_end - reloc_dir)
    PE64_SEC_HDR ".text",   (text_end - text_start),     0x1000, 0x200, 0x200, 0x60000020
    PE64_SEC_HDR ".rdata",  (rdata_end - rdata_start),   0x2000, 0x200, 0x400, 0x40000040
    PE64_SEC_HDR ".reloc",  (reloc_end - reloc_start),   0x3000, 0x200, 0x600, 0x42000040
    times (0x200 - ($ - $$)) db 0

section .text follows=.hdr align=0x200 vstart=0x1000
text_start:
entry:
    sub     rsp, 0x28               ; RSP % 16 == 0
    call    [iat_FakeApi]
    xor     ecx, ecx                ; Must never be reached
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
    dq ibn_FakeApi
    dq ibn_ExitProcess
    dq 0

align 8
iat_k32:
iat_FakeApi:     dq ibn_FakeApi
iat_ExitProcess: dq ibn_ExitProcess
                 dq 0

dll_k32:       db "kernel32.dll", 0
ibn_FakeApi:   dw 0
               db "TotallyFakeApiThatDoesNotExist", 0
ibn_ExitProcess: dw 0
               db "ExitProcess", 0

align 8
reloc_ptr_entry: dq PE_IMAGE_BASE + entry
rdata_end:
    times (0x200 - ($ - $$)) db 0

section .reloc follows=.rdata align=0x200 vstart=0x3000
reloc_start:
reloc_dir:
    dd 0x2000
    dd 12
    dw (0xA << 12) | (reloc_ptr_entry - rdata_start)
    dw 0
reloc_dir_end:
reloc_end:
    times (0x200 - ($ - $$)) db 0
