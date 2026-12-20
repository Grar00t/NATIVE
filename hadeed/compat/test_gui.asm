; test_gui.asm — Real PE32+ (x86-64) Win32 GUI executable (user32 + gdi32 + kernel32).
; Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
; Build: nasm -f bin -Werror test_gui.asm -o test_gui.exe

bits 64
default rel
%include "pe64_macros.inc"

%define MEM_COMMIT        0x1000
%define MEM_RESERVE       0x2000
%define MEM_RELEASE       0x8000
%define PAGE_READWRITE    0x04
%define WS_VISIBLE_OVER   0x10CF0000
%define SW_SHOW           5
%define WM_PAINT          0x000F
%define SRCCOPY           0x00CC0020
%define TRANSPARENT       1

section .hdr start=0 vstart=0
    PE64_DOS_NT_OPT 3, entry, 0x4000, import_dir, (import_dir_end - import_dir), reloc_dir, (reloc_dir_end - reloc_dir)
    PE64_SEC_HDR ".text",   (text_end - text_start),     0x1000, 0x400, 0x200, 0x60000020
    PE64_SEC_HDR ".rdata",  (rdata_end - rdata_start),   0x2000, 0x600, 0x600, 0x40000040
    PE64_SEC_HDR ".reloc",  (reloc_end - reloc_start),   0x3000, 0x200, 0xC00, 0x42000040
    times (0x200 - ($ - $$)) db 0

section .text follows=.hdr align=0x200 vstart=0x1000
text_start:
entry:
    push    rbx
    push    rbp
    push    r12
    push    r13
    sub     rsp, 0xE8               ; RSP % 16 == 0
    ; [rsp+0x60..0xA7] = WNDCLASSA (72 bytes)
    ; [rsp+0xB0..0xDF] = MSG (48 bytes)

    xor     ecx, ecx
    call    [iat_GetModuleHandleA]
    mov     r12, rax                ; hInstance

    ; Zero WNDCLASSA
    lea     rdi, [rsp + 0x60]
    xor     eax, eax
    mov     ecx, 9
.zero_wc:
    mov     [rdi], rax
    add     rdi, 8
    dec     ecx
    jnz     .zero_wc

    lea     rax, [wndproc]
    mov     [rsp + 0x60 + 8], rax   ; lpfnWndProc
    mov     [rsp + 0x60 + 24], r12  ; hInstance
    lea     rax, [cls_name]
    mov     [rsp + 0x60 + 64], rax  ; lpszClassName

    lea     rcx, [rsp + 0x60]
    call    [iat_RegisterClassA]
    test    eax, eax
    jz      .fail1

    ; CreateWindowExA(0, cls_name, win_title, WS_VISIBLE_OVER, 100, 80, 480, 320, 0, 0, hInst, 0)
    xor     ecx, ecx
    lea     rdx, [cls_name]
    lea     r8, [win_title]
    mov     r9d, WS_VISIBLE_OVER
    mov     qword [rsp + 0x20], 100
    mov     qword [rsp + 0x28], 80
    mov     qword [rsp + 0x30], 480
    mov     qword [rsp + 0x38], 320
    mov     qword [rsp + 0x40], 0
    mov     qword [rsp + 0x48], 0
    mov     [rsp + 0x50], r12
    mov     qword [rsp + 0x58], 0
    call    [iat_CreateWindowExA]
    test    rax, rax
    jz      .fail2
    mov     r13, rax                ; hwnd

    mov     rcx, r13
    mov     edx, SW_SHOW
    call    [iat_ShowWindow]

    mov     rcx, r13
    call    [iat_UpdateWindow]

.msg_loop:
    lea     rcx, [rsp + 0xB0]
    xor     edx, edx
    xor     r8d, r8d
    xor     r9d, r9d
    call    [iat_GetMessageA]
    test    eax, eax
    jz      .done_ok
    cmp     eax, -1
    je      .fail3
    lea     rcx, [rsp + 0xB0]
    call    [iat_TranslateMessage]
    lea     rcx, [rsp + 0xB0]
    call    [iat_DispatchMessageA]
    jmp     .msg_loop

.done_ok:
    xor     ecx, ecx
    call    [iat_ExitProcess]
    jmp     .hang

.fail1:
    mov     ecx, 1
    jmp     .fail_exit
.fail2:
    mov     ecx, 2
    jmp     .fail_exit
.fail3:
    mov     ecx, 3
.fail_exit:
    call    [iat_ExitProcess]
.hang:
    jmp     .hang

align 16
wndproc:
    cmp     edx, WM_PAINT
    je      .on_paint
    jmp     [iat_DefWindowProcA]

.on_paint:
    push    rbx
    push    rbp
    push    r12
    push    r13
    push    r14
    push    r15
    sub     rsp, 0xB8               ; RSP % 16 == 0
    mov     rbx, rcx                ; hwnd

    ; hdc = BeginPaint(hwnd, &ps)
    mov     rcx, rbx
    lea     rdx, [rsp + 0x50]
    call    [iat_BeginPaint]
    mov     r12, rax                ; hdc

    ; GetClientRect(hwnd, &rc)
    mov     rcx, rbx
    lea     rdx, [rsp + 0x98]
    call    [iat_GetClientRect]

    ; Fill client background (0x00F0EAE6)
    mov     ecx, 0x00F0EAE6
    call    [iat_CreateSolidBrush]
    mov     r13, rax
    mov     rcx, r12
    lea     rdx, [rsp + 0x98]
    mov     r8, r13
    call    [iat_FillRect]
    mov     rcx, r13
    call    [iat_DeleteObject]

    ; Fill clipped rect (-10, 10, 110, 70) -> clipped left to x=0
    mov     dword [rsp + 0x98 + 0], -10
    mov     dword [rsp + 0x98 + 4], 10
    mov     dword [rsp + 0x98 + 8], 110
    mov     dword [rsp + 0x98 + 12], 70
    mov     ecx, 0x002030C0
    call    [iat_CreateSolidBrush]
    mov     r13, rax
    mov     rcx, r12
    lea     rdx, [rsp + 0x98]
    mov     r8, r13
    call    [iat_FillRect]
    mov     rcx, r13
    call    [iat_DeleteObject]

    ; Allocate 64x48x4 = 12288 bytes for 4-quadrant BGRA sprite
    xor     ecx, ecx
    mov     edx, 12288
    mov     r8d, (MEM_COMMIT | MEM_RESERVE)
    mov     r9d, PAGE_READWRITE
    call    [iat_VirtualAlloc]
    mov     r13, rax                ; pixels
    test    r13, r13
    jz      .skip_blit

    xor     esi, esi                ; y = 0..47
.row_loop:
    cmp     esi, 48
    jae     .rows_done
    xor     edi, edi                ; x = 0..63
.col_loop:
    cmp     edi, 64
    jae     .cols_done
    ; Select quadrant BGRA color matching gen_app_fixture.c
    cmp     esi, 24
    jae     .bottom_half
    cmp     edi, 32
    jae     .q1
    mov     eax, 0xFFC81E1E         ; top-left: R=200, G=30, B=30
    jmp     .store_px
.q1:
    mov     eax, 0xFF1EA03C         ; top-right: R=30, G=160, B=60
    jmp     .store_px
.bottom_half:
    cmp     edi, 32
    jae     .q3
    mov     eax, 0xFF2846C8         ; bottom-left: R=40, G=70, B=200
    jmp     .store_px
.q3:
    mov     eax, 0xFFF0C828         ; bottom-right: R=240, G=200, B=40
.store_px:
    imul    edx, esi, 64
    add     edx, edi
    mov     [r13 + rdx * 4], eax
    inc     edi
    jmp     .col_loop
.cols_done:
    inc     esi
    jmp     .row_loop
.rows_done:

    ; CreateBitmap(64, 48, 1, 32, r13)
    mov     ecx, 64
    mov     edx, 48
    mov     r8d, 1
    mov     r9d, 32
    mov     [rsp + 0x20], r13
    call    [iat_CreateBitmap]
    mov     r14, rax                ; hbmp

    mov     rcx, r12
    call    [iat_CreateCompatibleDC]
    mov     r15, rax                ; memdc

    mov     rcx, r15
    mov     rdx, r14
    call    [iat_SelectObject]

    ; BitBlt(hdc, 200, 40, 64, 48, memdc, 0, 0, SRCCOPY)
    mov     rcx, r12
    mov     edx, 200
    mov     r8d, 40
    mov     r9d, 64
    mov     qword [rsp + 0x20], 48
    mov     [rsp + 0x28], r15
    mov     qword [rsp + 0x30], 0
    mov     qword [rsp + 0x38], 0
    mov     dword [rsp + 0x40], SRCCOPY
    call    [iat_BitBlt]

    mov     rcx, r15
    call    [iat_DeleteDC]
    mov     rcx, r14
    call    [iat_DeleteObject]
    mov     rcx, r13
    xor     edx, edx
    mov     r8d, MEM_RELEASE
    call    [iat_VirtualFree]

.skip_blit:
    mov     rcx, r12
    mov     edx, TRANSPARENT
    call    [iat_SetBkMode]

    mov     rcx, r12
    mov     edx, 0x00101010
    call    [iat_SetTextColor]

    ; TextOutA(hdc, 24, 140, bidi_str, bidi_str_len)
    mov     rcx, r12
    mov     edx, 24
    mov     r8d, 140
    lea     r9, [bidi_str]
    mov     dword [rsp + 0x20], bidi_str_len
    call    [iat_TextOutA]

    mov     rcx, rbx
    lea     rdx, [rsp + 0x50]
    call    [iat_EndPaint]

    xor     ecx, ecx
    call    [iat_PostQuitMessage]

    xor     eax, eax
    add     rsp, 0xB8
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbp
    pop     rbx
    ret
text_end:
    times (0x400 - ($ - $$)) db 0

section .rdata follows=.text align=0x200 vstart=0x2000
rdata_start:
import_dir:
    dd ilt_k32, 0, 0, dll_k32, iat_k32
    dd ilt_u32, 0, 0, dll_u32, iat_u32
    dd ilt_g32, 0, 0, dll_g32, iat_g32
    times 5 dd 0
import_dir_end:

align 8
ilt_k32:
    dq ibn_GetModuleHandleA
    dq ibn_VirtualAlloc
    dq ibn_VirtualFree
    dq ibn_ExitProcess
    dq 0
ilt_u32:
    dq ibn_RegisterClassA
    dq ibn_CreateWindowExA
    dq ibn_ShowWindow
    dq ibn_UpdateWindow
    dq ibn_GetMessageA
    dq ibn_TranslateMessage
    dq ibn_DispatchMessageA
    dq ibn_DefWindowProcA
    dq ibn_BeginPaint
    dq ibn_EndPaint
    dq ibn_FillRect
    dq ibn_GetClientRect
    dq ibn_PostQuitMessage
    dq 0
ilt_g32:
    dq ibn_CreateSolidBrush
    dq ibn_CreateCompatibleDC
    dq ibn_CreateBitmap
    dq ibn_SelectObject
    dq ibn_BitBlt
    dq ibn_SetTextColor
    dq ibn_SetBkMode
    dq ibn_TextOutA
    dq ibn_DeleteObject
    dq ibn_DeleteDC
    dq 0

align 8
iat_k32:
iat_GetModuleHandleA: dq ibn_GetModuleHandleA
iat_VirtualAlloc:     dq ibn_VirtualAlloc
iat_VirtualFree:      dq ibn_VirtualFree
iat_ExitProcess:      dq ibn_ExitProcess
                      dq 0
iat_u32:
iat_RegisterClassA:   dq ibn_RegisterClassA
iat_CreateWindowExA:  dq ibn_CreateWindowExA
iat_ShowWindow:       dq ibn_ShowWindow
iat_UpdateWindow:     dq ibn_UpdateWindow
iat_GetMessageA:      dq ibn_GetMessageA
iat_TranslateMessage: dq ibn_TranslateMessage
iat_DispatchMessageA: dq ibn_DispatchMessageA
iat_DefWindowProcA:   dq ibn_DefWindowProcA
iat_BeginPaint:       dq ibn_BeginPaint
iat_EndPaint:         dq ibn_EndPaint
iat_FillRect:         dq ibn_FillRect
iat_GetClientRect:    dq ibn_GetClientRect
iat_PostQuitMessage:  dq ibn_PostQuitMessage
                      dq 0
iat_g32:
iat_CreateSolidBrush:   dq ibn_CreateSolidBrush
iat_CreateCompatibleDC: dq ibn_CreateCompatibleDC
iat_CreateBitmap:       dq ibn_CreateBitmap
iat_SelectObject:       dq ibn_SelectObject
iat_BitBlt:             dq ibn_BitBlt
iat_SetTextColor:       dq ibn_SetTextColor
iat_SetBkMode:          dq ibn_SetBkMode
iat_TextOutA:           dq ibn_TextOutA
iat_DeleteObject:       dq ibn_DeleteObject
iat_DeleteDC:           dq ibn_DeleteDC
                        dq 0

dll_k32: db "kernel32.dll", 0
dll_u32: db "user32.dll", 0
dll_g32: db "gdi32.dll", 0

ibn_GetModuleHandleA:   dw 0
                        db "GetModuleHandleA", 0
ibn_VirtualAlloc:       dw 0
                        db "VirtualAlloc", 0
ibn_VirtualFree:        dw 0
                        db "VirtualFree", 0
ibn_ExitProcess:        dw 0
                        db "ExitProcess", 0
ibn_RegisterClassA:     dw 0
                        db "RegisterClassA", 0
ibn_CreateWindowExA:    dw 0
                        db "CreateWindowExA", 0
ibn_ShowWindow:         dw 0
                        db "ShowWindow", 0
ibn_UpdateWindow:       dw 0
                        db "UpdateWindow", 0
ibn_GetMessageA:        dw 0
                        db "GetMessageA", 0
ibn_TranslateMessage:   dw 0
                        db "TranslateMessage", 0
ibn_DispatchMessageA:   dw 0
                        db "DispatchMessageA", 0
ibn_DefWindowProcA:     dw 0
                        db "DefWindowProcA", 0
ibn_BeginPaint:         dw 0
                        db "BeginPaint", 0
ibn_EndPaint:           dw 0
                        db "EndPaint", 0
ibn_FillRect:           dw 0
                        db "FillRect", 0
ibn_GetClientRect:      dw 0
                        db "GetClientRect", 0
ibn_PostQuitMessage:    dw 0
                        db "PostQuitMessage", 0
ibn_CreateSolidBrush:   dw 0
                        db "CreateSolidBrush", 0
ibn_CreateCompatibleDC: dw 0
                        db "CreateCompatibleDC", 0
ibn_CreateBitmap:       dw 0
                        db "CreateBitmap", 0
ibn_SelectObject:       dw 0
                        db "SelectObject", 0
ibn_BitBlt:             dw 0
                        db "BitBlt", 0
ibn_SetTextColor:       dw 0
                        db "SetTextColor", 0
ibn_SetBkMode:          dw 0
                        db "SetBkMode", 0
ibn_TextOutA:           dw 0
                        db "TextOutA", 0
ibn_DeleteObject:       dw 0
                        db "DeleteObject", 0
ibn_DeleteDC:           dw 0
                        db "DeleteDC", 0

cls_name:  db "HadeedWin32Test", 0
win_title: db "Hadeed Win32 GUI", 0
; Mixed English + Arabic + lam-alef ligature + digits
bidi_str:  db "Hadeed ", 0xD9, 0x86, 0xD8, 0xB8, 0xD8, 0xA7, 0xD9, 0x85, " 2026 ", 0xD8, 0xB3, 0xD9, 0x84, 0xD8, 0xA7, 0xD9, 0x85
bidi_str_len equ $ - bidi_str

align 8
reloc_ptr_wndproc: dq PE_IMAGE_BASE + wndproc
rdata_end:
    times (0x600 - ($ - $$)) db 0

section .reloc follows=.rdata align=0x200 vstart=0x3000
reloc_start:
reloc_dir:
    dd 0x2000
    dd 12
    dw (0xA << 12) | (reloc_ptr_wndproc - rdata_start)
    dw 0
reloc_dir_end:
reloc_end:
    times (0x200 - ($ - $$)) db 0
