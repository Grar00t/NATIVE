# Architecture (hadeed subtree)

- `hadeed/kernel/`: freestanding C11 kernel (memory, FAT32, PCI, ATA, USB, net).
- `hadeed/desktop/`: compositor, apps, build (`desktop/Makefile`), BIOS image and checks.
- `hadeed/compat/`: Win32 PE loader and API layers (kernel32, user32, gdi32, msvcrt, extra DLL tables). Each DLL registers a `win32_export_entry_t` table looked up in `win32_dispatch.c`.
- `hadeed/boot/uefi/`: UEFI loader producing `BOOTX64.EFI`.
- `hadeed/vendor/`: miniz, nuklear, stb, lexbor (third party, warnings relaxed).

Build flags: `-std=c11 -ffreestanding -nostdlib -mno-red-zone -Wall -Wextra -Wpedantic -Werror`.
