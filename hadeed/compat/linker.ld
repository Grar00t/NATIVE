/* Links the loader tests as a kernel at 1 MiB. See entry.asm. */
ENTRY(_start)

PHDRS
{
    headers PT_LOAD FLAGS(4);
    text    PT_LOAD FLAGS(5);
    data    PT_LOAD FLAGS(6);
    note    PT_NOTE FLAGS(4);
}

SECTIONS
{
    . = 1M;
    .multiboot2 : { KEEP(*(.multiboot2)) } :headers
    .note.pvh : { KEEP(*(.note.pvh)) } :headers :note
    .rodata : { *(.rodata .rodata.*) } :headers
    . = ALIGN(4096);
    .text : { *(.text .text.*) } :text
    . = ALIGN(4096);
    .data : { *(.data .data.*) } :data
    .bss : { *(.bss .bss.*) *(COMMON) } :data
    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.note.gnu.property) *(.eh_frame) }
}
