; pe64_macros.inc — Minimal PE32+ (x86-64) flat binary generator helpers for NASM -f bin.
; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.

%define PE_IMAGE_BASE   0x140000000
%define PE_FILE_ALIGN   0x200
%define PE_SEC_ALIGN    0x1000

%macro PE64_DOS_NT_OPT 7
; %1=num_sections, %2=entry_rva, %3=size_of_image, %4=imp_rva, %5=imp_size, %6=reloc_rva, %7=reloc_size
dos_header:
    dw 0x5A4D                       ; e_magic = 'MZ'
    times 29 dw 0
    dd nt_headers - $$              ; e_lfanew = 0x40
nt_headers:
    dd 0x00004550                   ; 'PE\0\0'
    ; IMAGE_FILE_HEADER (20 bytes)
    dw 0x8664                       ; Machine = AMD64
    dw %1                           ; NumberOfSections
    dd 0                            ; TimeDateStamp
    dd 0                            ; PointerToSymbolTable
    dd 0                            ; NumberOfSymbols
    dw opt_end - opt_start          ; SizeOfOptionalHeader = 240
    dw 0x0022                       ; Characteristics = EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE
opt_start:
    dw 0x020B                       ; Magic = PE32+
    db 1, 0                         ; Linker version
    dd 0x1000                       ; SizeOfCode
    dd 0x1000                       ; SizeOfInitializedData
    dd 0                            ; SizeOfUninitializedData
    dd %2                           ; AddressOfEntryPoint
    dd 0x1000                       ; BaseOfCode
    dq PE_IMAGE_BASE                ; ImageBase
    dd PE_SEC_ALIGN                 ; SectionAlignment
    dd PE_FILE_ALIGN                ; FileAlignment
    dw 6, 0                         ; OS version
    dw 1, 0                         ; Image version
    dw 6, 0                         ; Subsystem version
    dd 0                            ; Win32VersionValue
    dd %3                           ; SizeOfImage
    dd PE_FILE_ALIGN                ; SizeOfHeaders
    dd 0                            ; Checksum
    dw 3                            ; Subsystem = WINDOWS_CUI
    dw 0x0160                       ; DllCharacteristics = HIGH_ENTROPY_VA | DYNAMIC_BASE | NX_COMPAT
    dq 0x100000                     ; SizeOfStackReserve
    dq 0x10000                      ; SizeOfStackCommit
    dq 0x100000                     ; SizeOfHeapReserve
    dq 0x10000                      ; SizeOfHeapCommit
    dd 0                            ; LoaderFlags
    dd 16                           ; NumberOfRvaAndSizes
    ; DataDirectory[0..15]
    dq 0                            ; 0: Export
    dd %4, %5                       ; 1: Import
    dq 0                            ; 2: Resource
    dq 0                            ; 3: Exception
    dq 0                            ; 4: Security
    dd %6, %7                       ; 5: BaseReloc
    times 10 dq 0                   ; 6..15
opt_end:
%endmacro

%macro PE64_SEC_HDR 6
; %1=name_str, %2=vsize, %3=rva, %4=raw_size, %5=raw_ptr, %6=characteristics
%%n:
    db %1
    times (8 - ($ - %%n)) db 0
    dd %2                           ; VirtualSize
    dd %3                           ; VirtualAddress
    dd %4                           ; SizeOfRawData
    dd %5                           ; PointerToRawData
    dd 0, 0                         ; Relocations, Linenumbers
    dw 0, 0
    dd %6                           ; Characteristics
%endmacro
