/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "pe_info.h"
#include "pe_loader.h"

/* Offsets from the PE/COFF specification. */
#define DOS_HEADER_SIZE 64U
#define DOS_E_LFANEW 0x3cU
#define PE_SIGNATURE_SIZE 4U
#define COFF_HEADER_SIZE 20U
#define COFF_MACHINE 0U
#define COFF_SECTIONS 2U
#define COFF_OPTIONAL_SIZE 16U
#define OPT_MAGIC 0U
#define OPT_ENTRY 16U
#define OPT_IMAGE_BASE 24U
#define OPT_IMAGE_SIZE 56U
#define OPT_HEADERS_SIZE 60U
#define OPT_SUBSYSTEM 68U
#define OPT_PE32_PLUS_FIXED 112U /* fields before the data directories */
#define SECTION_HEADER_SIZE 40U

_Static_assert(sizeof(image_section_header_t) == SECTION_HEADER_SIZE, "section header size");

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (unsigned)p[1] << 8); }
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

/* [offset, offset + length) lies inside size, without overflow. */
static int inside(size_t offset, size_t length, size_t size)
{
    return offset <= size && length <= size - offset;
}

int pe_info_read(const uint8_t *bytes, size_t size, struct pe_info *out)
{
    /* Copied byte by byte so pe_rva_to_offset sees aligned headers. */
    static image_section_header_t sections[PE_INFO_MAX_SECTIONS];
    if (!bytes || !out) return PE_INFO_TOO_SMALL;
    *out = (struct pe_info){0};
    if (size < DOS_HEADER_SIZE) return PE_INFO_TOO_SMALL;
    if (bytes[0] != 'M' || bytes[1] != 'Z') return PE_INFO_NO_MZ;
    const size_t nt = le32(bytes + DOS_E_LFANEW);
    if (nt < DOS_HEADER_SIZE || !inside(nt, PE_SIGNATURE_SIZE + COFF_HEADER_SIZE, size))
        return PE_INFO_BAD_NT_OFFSET;
    if (bytes[nt] != 'P' || bytes[nt + 1] != 'E' || bytes[nt + 2] || bytes[nt + 3])
        return PE_INFO_NO_PE;
    const uint8_t *coff = bytes + nt + PE_SIGNATURE_SIZE;
    const size_t opt = nt + PE_SIGNATURE_SIZE + COFF_HEADER_SIZE;
    const size_t opt_size = le16(coff + COFF_OPTIONAL_SIZE);
    if (opt_size < OPT_PE32_PLUS_FIXED || !inside(opt, opt_size, size) ||
        le16(bytes + opt + OPT_MAGIC) != PE_INFO_MAGIC_PE32_PLUS)
        return PE_INFO_NOT_PE32_PLUS;
    const unsigned count = le16(coff + COFF_SECTIONS);
    const size_t table = opt + opt_size;
    if (count == 0U || count > PE_INFO_MAX_SECTIONS ||
        !inside(table, (size_t)count * SECTION_HEADER_SIZE, size))
        return PE_INFO_BAD_SECTIONS;
    for (unsigned i = 0; i < count; ++i) {
        uint8_t *to = (uint8_t *)&sections[i];
        const uint8_t *from = bytes + table + (size_t)i * SECTION_HEADER_SIZE;
        for (unsigned b = 0; b < SECTION_HEADER_SIZE; ++b) to[b] = from[b];
    }
    out->machine = le16(coff + COFF_MACHINE);
    out->section_count = (uint16_t)count;
    out->entry_rva = le32(bytes + opt + OPT_ENTRY);
    out->image_base = le64(bytes + opt + OPT_IMAGE_BASE);
    out->image_size = le32(bytes + opt + OPT_IMAGE_SIZE);
    out->headers_size = le32(bytes + opt + OPT_HEADERS_SIZE);
    out->subsystem = le16(bytes + opt + OPT_SUBSYSTEM);
    size_t entry_offset = 0;
    out->entry_in_file = out->entry_rva != 0U &&
        pe_rva_to_offset(out->entry_rva, 1U, out->headers_size, sections, (uint16_t)count,
                         size, &entry_offset) == ERR_OK;
    return PE_INFO_OK;
}

const char *pe_info_status_text(int status)
{
    switch (status) {
    case PE_INFO_OK: return "ok";
    case PE_INFO_TOO_SMALL: return "file is shorter than a DOS header";
    case PE_INFO_NO_MZ: return "no MZ signature";
    case PE_INFO_BAD_NT_OFFSET: return "PE header offset is outside the file";
    case PE_INFO_NO_PE: return "no PE signature";
    case PE_INFO_NOT_PE32_PLUS: return "not a PE32+ image";
    case PE_INFO_BAD_SECTIONS: return "section table is empty or truncated";
    default: return "unknown error";
    }
}

const char *pe_info_machine_name(uint16_t machine)
{
    return machine == PE_INFO_MACHINE_AMD64 ? "x86-64" : (const char *)0;
}

const char *pe_info_subsystem_name(uint16_t subsystem)
{
    switch (subsystem) {
    case 2: return "windows gui";      /* IMAGE_SUBSYSTEM_WINDOWS_GUI */
    case 3: return "console";          /* IMAGE_SUBSYSTEM_WINDOWS_CUI */
    case 10: return "efi application"; /* IMAGE_SUBSYSTEM_EFI_APPLICATION */
    default: return "other";
    }
}
