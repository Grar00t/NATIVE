OUTPUT_FORMAT(elf64-x86-64)
ENTRY(kernel_entry)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0x00100000;
    .text : ALIGN(16) { KEEP(*(.text.entry)) *(.text*) } :text
    .rodata : ALIGN(16) { *(.rodata*) } :text
    .data : ALIGN(16) { *(.data*) } :data
    /* Last word of the loaded image; the kernel reads it back at start. */
    .tail : ALIGN(4) { KEEP(*(.tail)) } :data
    __kernel_file_end = .;
    /* stage1 moves it here 32 KiB at a time; desktop/Makefile has the same 8 MiB limit,
       well below stage1's 24-bit move_dest ceiling at 0x01000000 (16 MiB). */
    ASSERT(__kernel_file_end - 0x00100000 <= 8388608, "desktop kernel exceeds BIOS load limit")
    .bss (NOLOAD) : ALIGN(16) { __bss_start = .; *(COMMON) *(.bss*) } :data
    __bss_end = .;
    . = ALIGN(4096);
    .idt (NOLOAD) : ALIGN(16) { KEEP(*(.idt)) } :data
    . = ALIGN(4096);
    .m4meta (NOLOAD) : { KEEP(*(.m4meta*)) } :data
    . = ALIGN(4096);
    .m4pt (NOLOAD) : { KEEP(*(.m4pt*)) } :data
    __kernel_reserved_end = .;
    ASSERT(__kernel_reserved_end <= 0x01000000, "desktop kernel exceeds reserved identity mapping")
    /* Nothing would run a C++ constructor: everything is constant initialized. */
    .init_array : { KEEP(*(.init_array*)) KEEP(*(.ctors*)) }
    ASSERT(SIZEOF(.init_array) == 0, "a C++ object needs a constructor at start")
    /DISCARD/ : { *(.comment*) *(.note*) *(.eh_frame*) }
}
