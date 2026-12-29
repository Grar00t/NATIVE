/* Hadeed desktop stage1: E820, BIOS VBE, flat-kernel load and IA-32e. */
.code16
.section .text
.global stage1

.set E820_INFO,      0x5000
.set E820_ENTRIES,   0x5010
.set E820_ENTRY_SIZE, 24
.set E820_MAX,       128
.set E820_SMAP,      0x534d4150
.set PML4_ADDR,      0x9000
.set PDPT_ADDR,      0xa000
.set PD_ADDR,        0xb000
.set KERNEL_BOUNCE,  0x10000
.set KERNEL_PHYS,    0x100000
.set KERNEL_LBA,     9
/* One BIOS read per 32 KiB, so no transfer crosses a segment limit. */
.set CHUNK_SECTORS,  64

stage1:
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0x7c00, %sp
    cld
    movb %dl, boot_drive

    /* BIOS E820: write fixed-size 24-byte entries at 0000:5010. */
    movl $0, E820_INFO
    movl $E820_ENTRY_SIZE, E820_INFO + 4
    movl $0, E820_INFO + 8
    movl $0, E820_INFO + 12
    xorl %ebx, %ebx
    movw $E820_ENTRIES, %di

e820_next:
    movl $1, 20(%di)
    movl $0xe820, %eax
    movl $E820_SMAP, %edx
    movl $E820_ENTRY_SIZE, %ecx
    int $0x15
    jc e820_done_or_error
    cmpl $E820_SMAP, %eax
    jne e820_error
    cmpl $20, %ecx
    je e820_legacy
    cmpl $E820_ENTRY_SIZE, %ecx
    jne e820_error
    jmp e820_store
e820_legacy:
    movl $1, 20(%di)
e820_store:
    /* The slot after the array is scratch for a final continuation call.
       Carry there terminates a full map. A returned descriptor means overflow. */
    cmpl $E820_MAX, E820_INFO
    jae e820_error
    incl E820_INFO
    addw $E820_ENTRY_SIZE, %di
    testl %ebx, %ebx
    jne e820_next

e820_done:
    cmpl $0, E820_INFO
    je e820_error
    jmp e820_ready

e820_done_or_error:
    cmpl $0, E820_INFO
    je e820_error
    jmp e820_done

e820_error:
    movb $'E', %al
    outb %al, $0xe9
    movb $'\n', %al
    outb %al, $0xe9
1:
    hlt
    jmp 1b

e820_ready:
    /* Fail closed if conventional memory does not cover the bounce buffer. */
    movzwl 0x413, %eax
    shll $10, %eax
    cmpl $(KERNEL_BOUNCE + CHUNK_SECTORS * 512), %eax
    jb mem_error
    movw $KERNEL_SECTORS, kernel_remaining
load_chunk:
    movw kernel_remaining, %ax
    cmpw $CHUNK_SECTORS, %ax
    jbe 1f
    movw $CHUNK_SECTORS, %ax
1:
    movw %ax, kernel_chunk
    movw %ax, kernel_dap + 2
    movb boot_drive, %dl
    movw $kernel_dap, %si
    movb $0x42, %ah
    int $0x13
    jc disk_error
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    cld
    /* BIOS block move to its place above 1 MiB: the kernel may be larger
       than all of conventional memory. */
    movw kernel_chunk, %cx
    shlw $8, %cx                                 /* sectors to 16-bit words */
    movw $move_gdt, %si
    movb $0x87, %ah
    int $0x15
    jc move_error
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    cld
    addl $(CHUNK_SECTORS * 512), move_dest + 2   /* base bits 0 to 23 */
    addl $CHUNK_SECTORS, kernel_dap + 8
    movw kernel_chunk, %ax
    subw %ax, kernel_remaining
    jnz load_chunk

    call vbe_select_framebuffer

    /* Fast A20 gate. QEMU pc chipset implements port 0x92. */
    inb $0x92, %al
    orb $0x02, %al
    andb $0xfe, %al
    outb %al, $0x92

    /* Clear PML4, PDPT, PD. */
    xorw %ax, %ax
    movw %ax, %es
    movw $PML4_ADDR, %di
    movw $6144, %cx
    cld
    rep stosw

    /* Identity-map 0..1 GiB using 512 x 2 MiB pages in PD_ADDR. */
    movl $(PDPT_ADDR | 0x003), PML4_ADDR
    movl $0, PML4_ADDR + 4
    movl $(PD_ADDR | 0x003), PDPT_ADDR
    movl $0, PDPT_ADDR + 4
    movw $PD_ADDR, %di
    movl $0x00000083, %eax
    movw $512, %cx
1:
    movl %eax, (%di)
    movl $0, 4(%di)
    addl $0x00200000, %eax
    addw $8, %di
    decw %cx
    jnz 1b

    lgdt gdt_descriptor

    /* PAE, and SSE for guest code (OSFXSR, OSXMMEXCPT): Win32 programs a
     * compiler built use XMM registers. The kernel itself never does. */
    movl %cr4, %eax
    orl $0x620, %eax
    movl %eax, %cr4

    movl $PML4_ADDR, %eax
    movl %eax, %cr3

    movl $0xc0000080, %ecx
    rdmsr
    orl $0x00000100, %eax
    wrmsr

    movl %cr0, %eax
    andl $0xfffffffb, %eax /* EM off: x87 and SSE run, not trap */
    orl $0x80000003, %eax  /* PG, MP, PE */
    movl %eax, %cr0

    ljmpl $0x18, $long_mode

mem_error:
    movb $'M', %al
    outb %al, $0xe9
    movb $'\n', %al
    outb %al, $0xe9
4:
    hlt
    jmp 4b

move_error:
    movb $'H', %al
    outb %al, $0xe9
    movb $'\n', %al
    outb %al, $0xe9
3:
    hlt
    jmp 3b

disk_error:
    movb $'D', %al
    outb %al, $0xe9
    movb $'\n', %al
    outb %al, $0xe9
2:
    hlt
    jmp 2b

.align 8
gdt:
    .quad 0x0000000000000000
    .quad 0x00cf9a000000ffff
    .quad 0x00cf92000000ffff
    .quad 0x00af9a000000ffff
    .quad 0x00cf92000000ffff
gdt_end:

gdt_descriptor:
    .word gdt_end - gdt - 1
    .long gdt

.align 4
kernel_dap:
    .byte 0x10, 0x00
    .word KERNEL_SECTORS
    .word 0x0000
    .word 0x1000
    .quad KERNEL_LBA

/* INT 15h AH=87h: two empty descriptors, source, destination, two for the
   BIOS. The access byte follows the 24-bit base, so adding to the base as a
   long leaves it alone while the kernel ends below 16 MiB. */
.align 8
move_gdt:
    .quad 0, 0
    .word 0xffff
    .long KERNEL_BOUNCE | 0x93000000
    .word 0
move_dest:
    .word 0xffff
    .long KERNEL_PHYS | 0x93000000
    .word 0
    .quad 0, 0

boot_drive:
    .byte 0
.align 2
kernel_remaining:
    .word 0
kernel_chunk:
    .word 0

.include "desktop/vbe.inc"

.code64
long_mode:
    movw $0x20, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movq $0x7c00, %rsp
    xorq %rbp, %rbp
    cld

    movq $KERNEL_PHYS, %rax
    jmp *%rax
