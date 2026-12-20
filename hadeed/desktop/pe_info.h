/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Reads the headers of a PE32+ file for the terminal's peinfo command. Every
 * field is read with bounds-checked little-endian byte helpers, never through
 * a cast of the file bytes. The entry point is checked with pe_rva_to_offset
 * from compat/pe_loader.h, the same rule the loader applies. */
#ifndef HADEED_PE_INFO_H
#define HADEED_PE_INFO_H

#include <stddef.h>
#include <stdint.h>

/* Microsoft PE/COFF specification constants. */
#define PE_INFO_MACHINE_AMD64 0x8664U
#define PE_INFO_MAGIC_PE32_PLUS 0x20bU
#define PE_INFO_MAX_SECTIONS 96U /* the Windows loader limit the specification gives */

enum pe_info_status {
    PE_INFO_OK = 0,
    PE_INFO_TOO_SMALL,      /* shorter than a DOS header */
    PE_INFO_NO_MZ,          /* no "MZ" at offset 0 */
    PE_INFO_BAD_NT_OFFSET,  /* e_lfanew points outside the file */
    PE_INFO_NO_PE,          /* no "PE\0\0" signature */
    PE_INFO_NOT_PE32_PLUS,  /* optional header magic is not 0x20b */
    PE_INFO_BAD_SECTIONS    /* section table empty, too long or truncated */
};

struct pe_info {
    uint16_t machine;
    uint16_t section_count;
    uint16_t subsystem;
    uint32_t entry_rva;
    uint32_t image_size;
    uint32_t headers_size;
    uint64_t image_base;
    int entry_in_file;      /* entry RVA maps to bytes present in the file */
};

int pe_info_read(const uint8_t *bytes, size_t size, struct pe_info *out);
const char *pe_info_status_text(int status);
/* "x86-64" for AMD64, else NULL. */
const char *pe_info_machine_name(uint16_t machine);
/* "console", "windows gui", "efi application", else "other". */
const char *pe_info_subsystem_name(uint16_t subsystem);

#endif
