OUTPUT_FORMAT(elf64-x86-64)
ENTRY(kernel_entry)
PHDRS {
    text   PT_LOAD FLAGS(5);
    data   PT_LOAD FLAGS(6);
    hwdrv  PT_LOAD FLAGS(5);
    m4data PT_LOAD FLAGS(6);
}
SECTIONS
{
    . = 0x00100000;
    .text : ALIGN(16) {
        KEEP(*(.text.entry))
        EXCLUDE_FILE(*kernel_apic.o *kernel_memory.o *kernel_xhci_hid.o *kernel_nvme_ahci.o) *(.text*)
    } :text
    .rodata : ALIGN(16) {
        EXCLUDE_FILE(*kernel_apic.o *kernel_memory.o *kernel_xhci_hid.o *kernel_nvme_ahci.o) *(.rodata*)
    } :text
    .data : ALIGN(16) { *(.data*) } :data
    .bss (NOLOAD) : ALIGN(16) { __bss_start = .; *(COMMON) *(.bss*) } :data
    __bss_end = .;
    ASSERT(. <= 0x00102000, "kernel loadable sections overlap fixed IDT address")
    . = 0x00102000;
    .idt (NOLOAD) : ALIGN(16) { KEEP(*(.idt)) } :data
    . = ALIGN(4096);
    /* Hardware drivers live outside the boot-critical 8 KiB window. */
    .hwdrivers : ALIGN(16) {
        *kernel_apic.o(.text* .rodata*)
        *kernel_memory.o(.text*)
        KEEP(*kernel_memory.o(.rodata.m4))
        *kernel_memory.o(.rodata*)
        *kernel_xhci_hid.o(.text* .rodata*)
        *kernel_nvme_ahci.o(.text* .rodata*)
    } :hwdrv
    . = ALIGN(4096);
    .m4meta (NOLOAD) : { *(.m4meta*) } :m4data
    . = ALIGN(4096);
    .m4pt (NOLOAD) : { *(.m4pt*) } :m4data
    __kernel_reserved_end = .;
    ASSERT(__kernel_reserved_end <= 0x00200000, "M4 metadata exceeds identity-mapped low 2 MiB")
    /DISCARD/ : { *(.comment*) *(.note*) *(.eh_frame*) }
}