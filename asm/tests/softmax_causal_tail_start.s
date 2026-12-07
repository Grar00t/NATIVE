 .file "softmax_causal_tail_start.s"
 .intel_syntax noprefix
 .section .text
 .balign 64
 .global _start
 .extern main
_start:
 cld
 call main
 mov edi,eax
 mov eax,60
 syscall
 ud2
 .section .note.GNU-stack,"",@progbits
