/* Real mode, DS=ES=0. Scratch lies between the E820 entries and the boot stack. */
.set VBE_CONTROLLER, 0x6000
.set VBE_MODE_INFO,  0x6200
.set VBE_MODE_LIST,  0x6400
.set VBE_HANDOFF,    0x6600

vbe_select_framebuffer:
    movw $VBE_CONTROLLER, %di
    movl $0x32454256, (%di)           /* request VBE2 information */
    movw $0x4f00, %ax
    int $0x10
    cmpw $0x004f, %ax
    jne vbe_failed
    cmpl $0x41534556, VBE_CONTROLLER  /* VESA */
    jne vbe_failed
    cmpw $0x0200, VBE_CONTROLLER + 4
    jb vbe_failed

    /* A BIOS may return a pointer into its own temporary storage. Copy the
       list before issuing the first mode-info call. Allow up to 255 modes. */
    movw VBE_CONTROLLER + 14, %si
    movw VBE_CONTROLLER + 16, %ax
    movw %ax, %fs
    movw $VBE_MODE_LIST, %di
    movw $256, %cx
    cld
vbe_copy:
    movw %fs:(%si), %ax
    stosw
    cmpw $0xffff, %ax
    je vbe_copied
    addw $2, %si
    jc vbe_failed
    loop vbe_copy
    jmp vbe_failed
vbe_copied:
    movw $VBE_MODE_LIST, vbe_cursor
vbe_next:
    movw vbe_cursor, %si
    movw (%si), %cx
    cmpw $0xffff, %cx
    je vbe_failed
    addw $2, vbe_cursor
    movw %cx, vbe_mode
    movw $VBE_MODE_INFO, %di
    movw $0x4f01, %ax
    int $0x10
    cmpw $0x004f, %ax
    jne vbe_next
    movw VBE_MODE_INFO, %ax
    andw $0x0099, %ax               /* supported, colour, graphics, linear */
    cmpw $0x0099, %ax
    jne vbe_next
    cmpw $1024, VBE_MODE_INFO + 18
    jne vbe_next
    cmpw $768, VBE_MODE_INFO + 20
    jne vbe_next
    cmpb $32, VBE_MODE_INFO + 25
    jne vbe_next
    cmpb $6, VBE_MODE_INFO + 27     /* direct colour */
    jne vbe_next

    movw $VBE_MODE_INFO + 31, %si   /* VBE 2.x */
    movw VBE_MODE_INFO + 16, %ax
    cmpw $0x0300, VBE_CONTROLLER + 4
    jb vbe_format
    movw $VBE_MODE_INFO + 54, %si   /* VBE 3.0 linear mode fields */
    movw VBE_MODE_INFO + 50, %ax
vbe_format:
    cmpw $4096, %ax
    jb vbe_next
    testw $3, %ax
    jnz vbe_next
    cmpw $0x1008, (%si)             /* red: width 8, shift 16 */
    jne vbe_next
    cmpw $0x0808, 2(%si)            /* green: width 8, shift 8 */
    jne vbe_next
    cmpw $0x0008, 4(%si)            /* blue: width 8, shift 0 */
    jne vbe_next
    movw %ax, VBE_HANDOFF + 4
    movl VBE_MODE_INFO + 40, %eax   /* PhysBasePtr */
    testl %eax, %eax
    jz vbe_next
    movl %eax, VBE_HANDOFF
    movw VBE_MODE_INFO + 18, %ax
    movw %ax, VBE_HANDOFF + 6
    movw VBE_MODE_INFO + 20, %ax
    movw %ax, VBE_HANDOFF + 8

    movw vbe_mode, %bx
    orw $0x4000, %bx                /* request the linear framebuffer */
    movw $0x4f02, %ax
    int $0x10
    cmpw $0x004f, %ax
    jne vbe_next
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    cld
    ret

vbe_failed:
    movw $vbe_failure_text, %si
    cld
1:  lodsb
    testb %al, %al
    jz 2f
    outb %al, $0xe9
    jmp 1b
2:  movw $0xf4, %dx
    movl $17, %eax                  /* exit 35 if QEMU debug-exit is present */
    outl %eax, %dx
    cli
3:  hlt
    jmp 3b

vbe_failure_text: .asciz "VBE FAIL\n"
vbe_cursor: .word 0
vbe_mode: .word 0
