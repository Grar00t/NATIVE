# Constitution

1. No stubs: no TODO, FIXME, or placeholder functions returning dummy constants.
2. Hadeed and compat C code builds with `-Werror -Wpedantic`; only vendored sources are exempt.
3. `kernel.bin` stays within the limit set in `hadeed/desktop/linker.ld`.
4. Back up `BOOTX64.EFI` to `BOOTX64.PREV` and verify with `cmp` before every install.
5. No dynamic heap in kernel core paths (`input.c`, `native_object.c`, `terminal.c`).
