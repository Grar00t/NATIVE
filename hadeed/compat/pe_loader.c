#include "pe_loader.h"
#include "pe_page_permissions.h"

#ifndef PE_FREESTANDING
#include <string.h>
#endif

#define PE_OPT_HEADER_FIXED_SIZE 112U
#define PE_FILE_ALIGN_MIN        512U
#define PE_FILE_ALIGN_MAX        65536U
#define PE_PAGE_SIZE             4096U

static inline int bounds_check(size_t offset, size_t size, size_t limit) {
    return (offset <= limit) && (size <= (limit - offset));
}

static inline int is_pow2_u32(uint32_t v) {
    return (v != 0U) && ((v & (v - 1U)) == 0U);
}

static inline uint16_t read_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8U));
}

static inline uint32_t read_u32_le(const uint8_t *p) {
    return ((uint32_t)p[0])        |
           ((uint32_t)p[1] << 8U)  |
           ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static inline uint64_t read_u64_le(const uint8_t *p) {
    return ((uint64_t)p[0])        |
           ((uint64_t)p[1] << 8U)  |
           ((uint64_t)p[2] << 16U) |
           ((uint64_t)p[3] << 24U) |
           ((uint64_t)p[4] << 32U) |
           ((uint64_t)p[5] << 40U) |
           ((uint64_t)p[6] << 48U) |
           ((uint64_t)p[7] << 56U);
}

static inline void write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U)  & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)((v >> 24U) & 0xFFU);
}

static inline void write_u64_le(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U)  & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)((v >> 24U) & 0xFFU);
    p[4] = (uint8_t)((v >> 32U) & 0xFFU);
    p[5] = (uint8_t)((v >> 40U) & 0xFFU);
    p[6] = (uint8_t)((v >> 48U) & 0xFFU);
    p[7] = (uint8_t)((v >> 56U) & 0xFFU);
}

static void decode_file_header(const uint8_t *src, image_file_header_t *out) {
    out->machine                 = read_u16_le(src + 0U);
    out->number_of_sections      = read_u16_le(src + 2U);
    out->time_date_stamp         = read_u32_le(src + 4U);
    out->pointer_to_symbol_table = read_u32_le(src + 8U);
    out->number_of_symbols       = read_u32_le(src + 12U);
    out->size_of_optional_header = read_u16_le(src + 16U);
    out->characteristics         = read_u16_le(src + 18U);
}

static void decode_optional_header64(
    const uint8_t             *src,
    size_t                     opt_size,
    image_optional_header64_t *out
) {
    memset(out, 0, sizeof(*out));
    out->magic                       = read_u16_le(src + 0U);
    out->major_linker_version        = src[2U];
    out->minor_linker_version        = src[3U];
    out->size_of_code                = read_u32_le(src + 4U);
    out->size_of_initialized_data    = read_u32_le(src + 8U);
    out->size_of_uninitialized_data  = read_u32_le(src + 12U);
    out->address_of_entry_point      = read_u32_le(src + 16U);
    out->base_of_code                = read_u32_le(src + 20U);
    out->image_base                  = read_u64_le(src + 24U);
    out->section_alignment           = read_u32_le(src + 32U);
    out->file_alignment              = read_u32_le(src + 36U);
    out->major_os_version            = read_u16_le(src + 40U);
    out->minor_os_version            = read_u16_le(src + 42U);
    out->major_image_version         = read_u16_le(src + 44U);
    out->minor_image_version         = read_u16_le(src + 46U);
    out->major_subsystem_version     = read_u16_le(src + 48U);
    out->minor_subsystem_version     = read_u16_le(src + 50U);
    out->win32_version_value         = read_u32_le(src + 52U);
    out->size_of_image               = read_u32_le(src + 56U);
    out->size_of_headers             = read_u32_le(src + 60U);
    out->checksum                    = read_u32_le(src + 64U);
    out->subsystem                   = read_u16_le(src + 68U);
    out->dll_characteristics         = read_u16_le(src + 70U);
    out->size_of_stack_reserve       = read_u64_le(src + 72U);
    out->size_of_stack_commit        = read_u64_le(src + 80U);
    out->size_of_heap_reserve        = read_u64_le(src + 88U);
    out->size_of_heap_commit         = read_u64_le(src + 96U);
    out->loader_flags                = read_u32_le(src + 104U);
    out->number_of_rva_and_sizes     = read_u32_le(src + 108U);

    const size_t dir_bytes = opt_size - PE_OPT_HEADER_FIXED_SIZE;
    const size_t avail_dirs = dir_bytes / sizeof(image_data_directory_t);
    size_t count = (size_t)out->number_of_rva_and_sizes;
    if (count > avail_dirs) {
        count = avail_dirs;
    }
    if (count > PE_DATA_DIR_COUNT) {
        count = PE_DATA_DIR_COUNT;
    }
    for (size_t i = 0U; i < count; ++i) {
        const uint8_t *d = src + PE_OPT_HEADER_FIXED_SIZE + (i * sizeof(image_data_directory_t));
        out->data_directory[i].virtual_address = read_u32_le(d + 0U);
        out->data_directory[i].size            = read_u32_le(d + 4U);
    }
}

void pe_decode_section_header(const uint8_t *src, image_section_header_t *out) {
    for (size_t i = 0U; i < PE_SECTION_NAME_LEN; ++i) {
        out->name[i] = src[i];
    }
    out->virtual_size          = read_u32_le(src + 8U);
    out->virtual_address       = read_u32_le(src + 12U);
    out->size_of_raw_data      = read_u32_le(src + 16U);
    out->pointer_to_raw_data   = read_u32_le(src + 20U);
    out->pointer_to_relocations = read_u32_le(src + 24U);
    out->pointer_to_linenumbers = read_u32_le(src + 28U);
    out->number_of_relocations = read_u16_le(src + 32U);
    out->number_of_linenumbers = read_u16_le(src + 34U);
    out->characteristics       = read_u32_le(src + 36U);
}

static int ranges_overlap(size_t a_start, size_t a_len, size_t b_start, size_t b_len) {
    if (a_len == 0U || b_len == 0U) {
        return 0;
    }
    const size_t a_end = a_start + a_len;
    const size_t b_end = b_start + b_len;
    return (a_start < b_end) && (b_start < a_end);
}

static int pe_validate_cstr(
    const uint8_t *image,
    size_t         image_size,
    size_t         rva,
    const char   **out_str
) {
    if (rva == 0U || rva >= image_size) {
        return ERR_BAD_RVA;
    }
    for (size_t pos = rva; pos < image_size; ++pos) {
        if (image[pos] == 0U) {
            *out_str = (const char *)(image + rva);
            return ERR_OK;
        }
    }
    return ERR_MISSING_TERMINATOR;
}

int pe_rva_to_offset(
    uint32_t                      rva,
    size_t                        length,
    uint32_t                      size_of_headers,
    const image_section_header_t *sections,
    uint16_t                      section_count,
    size_t                        file_size,
    size_t                       *out_offset
) {
    if (out_offset == NULL || (sections == NULL && section_count > 0U)) {
        return ERR_INVALID_ARG;
    }
    /* An empty range still needs a valid first byte. */
    const uint64_t span = (length == 0U) ? 1ULL : (uint64_t)length;

    if (rva < size_of_headers) {
        if (span > (uint64_t)(size_of_headers - rva) ||
            (uint64_t)rva >= (uint64_t)file_size || span > (uint64_t)file_size - rva) {
            return ERR_BAD_RVA;
        }
        *out_offset = (size_t)rva;
        return ERR_OK;
    }

    for (uint16_t i = 0U; i < section_count; ++i) {
        const image_section_header_t *sec = &sections[i];
        if (rva < sec->virtual_address) {
            continue;
        }
        const uint32_t delta = rva - sec->virtual_address;
        /* Past the raw data there is only zero fill, which has no file offset. */
        if (delta >= sec->size_of_raw_data) {
            continue;
        }
        const uint64_t offset = (uint64_t)sec->pointer_to_raw_data + delta;
        if (span > (uint64_t)(sec->size_of_raw_data - delta) ||
            offset >= (uint64_t)file_size || span > (uint64_t)file_size - offset) {
            return ERR_BAD_RVA;
        }
        *out_offset = (size_t)offset;
        return ERR_OK;
    }
    return ERR_BAD_RVA;
}

static int pe_apply_relocations(
    uint8_t                         *mapped_base,
    size_t                           image_size,
    const image_optional_header64_t *opt,
    uint32_t                         effective_dirs,
    uint64_t                         actual_base,
    uint16_t                         file_characteristics
) {
    const uint64_t delta = actual_base - opt->image_base;
    if (delta == 0ULL) {
        return ERR_OK;
    }
    /* As Windows does: an image whose relocations were stripped cannot move; one with no
     * relocation table otherwise simply has nothing to fix up. */
    if ((file_characteristics & IMAGE_FILE_RELOCS_STRIPPED) != 0U) {
        return ERR_MISSING_DIRECTORY;
    }
    if (effective_dirs <= IMAGE_DIRECTORY_ENTRY_BASERELOC) {
        return ERR_OK;
    }

    const image_data_directory_t reloc_dir = opt->data_directory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (reloc_dir.virtual_address == 0U || reloc_dir.size == 0U) {
        return ERR_OK;
    }

    const size_t dir_rva = (size_t)reloc_dir.virtual_address;
    const size_t dir_size = (size_t)reloc_dir.size;
    if (dir_rva < (size_t)opt->size_of_headers || !bounds_check(dir_rva, dir_size, image_size)) {
        return ERR_BAD_RVA;
    }

    size_t off = 0U;
    while (off < dir_size) {
        if ((dir_size - off) < sizeof(image_base_relocation_t)) {
            return ERR_BAD_RVA;
        }

        const uint8_t *blk_ptr = mapped_base + dir_rva + off;
        const uint32_t blk_va   = read_u32_le(blk_ptr + 0U);
        const uint32_t blk_size = read_u32_le(blk_ptr + 4U);

        if (blk_size < sizeof(image_base_relocation_t) ||
            (blk_size & 1U) != 0U ||
            (size_t)blk_size > (dir_size - off)) {
            return ERR_BAD_RVA;
        }

        const size_t entries_bytes = (size_t)blk_size - sizeof(image_base_relocation_t);
        const size_t entry_count = entries_bytes / sizeof(uint16_t);
        const size_t entries_base = dir_rva + off + sizeof(image_base_relocation_t);

        for (size_t i = 0U; i < entry_count; ++i) {
            const uint16_t entry = read_u16_le(mapped_base + entries_base + (i * sizeof(uint16_t)));
            const uint16_t type = (uint16_t)(entry >> 12U);
            const uint32_t rel_off = (uint32_t)(entry & 0x0FFFU);

            if (type == IMAGE_REL_BASED_ABSOLUTE) {
                continue;
            }
            if (type != IMAGE_REL_BASED_DIR64 && type != IMAGE_REL_BASED_HIGHLOW) {
                return ERR_UNSUPPORTED_RELOC_TYPE;
            }
            if (blk_va > (UINT32_MAX - rel_off)) {
                return ERR_BAD_RVA;
            }

            const size_t width = (type == IMAGE_REL_BASED_HIGHLOW) ? sizeof(uint32_t)
                                                                   : sizeof(uint64_t);
            const size_t target_rva = (size_t)(blk_va + rel_off);
            if (target_rva < (size_t)opt->size_of_headers ||
                !bounds_check(target_rva, width, image_size)) {
                return ERR_BAD_RVA;
            }
            if (type == IMAGE_REL_BASED_HIGHLOW) {
                /* The delta must fit INT32 and the moved address 32 bits; neither is
                 * truncated. HIGHLOW fields may be unaligned. */
                const int64_t signed_delta = (int64_t)delta;
                if (signed_delta > (int64_t)INT32_MAX || signed_delta < (int64_t)INT32_MIN) {
                    return ERR_DELTA_OVERFLOW;
                }
                const int64_t moved =
                    (int64_t)read_u32_le(mapped_base + target_rva) + signed_delta;
                if (moved < 0 || moved > (int64_t)UINT32_MAX) {
                    return ERR_DELTA_OVERFLOW;
                }
                write_u32_le(mapped_base + target_rva, (uint32_t)moved);
                continue;
            }
            if ((target_rva & (sizeof(uint64_t) - 1U)) != 0U) {
                return ERR_MISALIGNED;
            }

            const uint64_t orig = read_u64_le(mapped_base + target_rva);
            write_u64_le(mapped_base + target_rva, orig + delta);
        }

        off += (size_t)blk_size;
    }

    return ERR_OK;
}

static int pe_resolve_imports(
    uint8_t                         *mapped_base,
    size_t                           image_size,
    const image_optional_header64_t *opt,
    uint32_t                         effective_dirs,
    pe_import_resolver_fn            resolver,
    void                            *resolver_ctx
) {
    if (effective_dirs <= IMAGE_DIRECTORY_ENTRY_IMPORT) {
        return ERR_OK;
    }

    const image_data_directory_t imp_dir = opt->data_directory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (imp_dir.virtual_address == 0U || imp_dir.size == 0U) {
        return ERR_OK;
    }

    const size_t dir_rva = (size_t)imp_dir.virtual_address;
    const size_t dir_size = (size_t)imp_dir.size;
    if (dir_rva < (size_t)opt->size_of_headers || !bounds_check(dir_rva, dir_size, image_size)) {
        return ERR_BAD_RVA;
    }

    size_t desc_off = 0U;
    for (;;) {
        if ((dir_size - desc_off) < sizeof(image_import_descriptor_t)) {
            return ERR_MISSING_TERMINATOR;
        }

        const uint8_t *d = mapped_base + dir_rva + desc_off;
        const uint32_t oft   = read_u32_le(d + 0U);
        const uint32_t ts    = read_u32_le(d + 4U);
        const uint32_t fwd   = read_u32_le(d + 8U);
        const uint32_t name  = read_u32_le(d + 12U);
        const uint32_t ft    = read_u32_le(d + 16U);

        if (oft == 0U && ts == 0U && fwd == 0U && name == 0U && ft == 0U) {
            return ERR_OK;
        }

        if (resolver == NULL) {
            return ERR_IMPORT_UNRESOLVED;
        }

        if (name < opt->size_of_headers) {
            return ERR_BAD_RVA;
        }
        const char *dll_name = NULL;
        int rc = pe_validate_cstr(mapped_base, image_size, (size_t)name, &dll_name);
        if (rc != ERR_OK) {
            return rc;
        }

        if (ft < opt->size_of_headers) {
            return ERR_BAD_RVA;
        }

        const size_t ilt_rva = (oft != 0U) ? (size_t)oft : (size_t)ft;
        const size_t iat_rva = (size_t)ft;
        if (ilt_rva < (size_t)opt->size_of_headers) {
            return ERR_BAD_RVA;
        }

        size_t thunk_off = 0U;
        for (;;) {
            if (!bounds_check(ilt_rva, thunk_off, image_size) ||
                !bounds_check(ilt_rva + thunk_off, sizeof(uint64_t), image_size)) {
                return ERR_BAD_RVA;
            }
            if (!bounds_check(iat_rva, thunk_off, image_size) ||
                !bounds_check(iat_rva + thunk_off, sizeof(uint64_t), image_size)) {
                return ERR_BAD_RVA;
            }
            if (((iat_rva + thunk_off) & (sizeof(uint64_t) - 1U)) != 0U) {
                return ERR_MISALIGNED;
            }

            const uint64_t ilt_entry = read_u64_le(mapped_base + ilt_rva + thunk_off);
            if (ilt_entry == 0ULL) {
                break;
            }

            int cb_err = 0;
            void *resolved = NULL;

            if ((ilt_entry & IMAGE_ORDINAL_FLAG64) != 0ULL) {
                if ((ilt_entry & ~(IMAGE_ORDINAL_FLAG64 | 0xFFFFULL)) != 0ULL) {
                    return ERR_BAD_RVA;
                }
                const uint64_t ordinal = ilt_entry & 0xFFFFULL;
                resolved = resolver(resolver_ctx, dll_name, NULL, 0U, ordinal, &cb_err);
            } else {
                if (ilt_entry < (uint64_t)opt->size_of_headers || ilt_entry > (uint64_t)image_size) {
                    return ERR_BAD_RVA;
                }
                const size_t ibn_rva = (size_t)ilt_entry;
                if (!bounds_check(ibn_rva, sizeof(uint16_t) + 1U, image_size)) {
                    return ERR_BAD_RVA;
                }

                const uint16_t hint = read_u16_le(mapped_base + ibn_rva);
                const char *func_name = NULL;
                rc = pe_validate_cstr(mapped_base, image_size, ibn_rva + sizeof(uint16_t), &func_name);
                if (rc != ERR_OK) {
                    return rc;
                }

                resolved = resolver(resolver_ctx, dll_name, func_name, hint, 0ULL, &cb_err);
            }

            if (cb_err != 0 || resolved == NULL) {
                return ERR_IMPORT_UNRESOLVED;
            }

            write_u64_le(mapped_base + iat_rva + thunk_off, (uint64_t)(uintptr_t)resolved);

            if (thunk_off > SIZE_MAX - sizeof(uint64_t)) {
                return ERR_BAD_RVA;
            }
            thunk_off += sizeof(uint64_t);
        }

        desc_off += sizeof(image_import_descriptor_t);
    }
}

int pe_map_image(
    const uint8_t     *pe_image,
    size_t             file_size,
    mem_pool_t        *pool,
    pe_loaded_image_t *out_image
) {
    if (out_image != NULL) {
        memset(out_image, 0, sizeof(*out_image));
    }
    if (pe_image == NULL || pool == NULL || out_image == NULL) {
        return ERR_INVALID_ARG;
    }

    /* 1. Validate DOS header via explicit little-endian reads. */
    if (file_size < sizeof(image_dos_header_t)) {
        return ERR_TOO_SMALL;
    }
    if (read_u16_le(pe_image) != IMAGE_DOS_SIGNATURE) {
        return ERR_BAD_DOS_MAGIC;
    }

    const size_t nt_off = (size_t)read_u32_le(pe_image + 0x3CU);
    const size_t sig_and_coff = sizeof(uint32_t) + sizeof(image_file_header_t);
    if (!bounds_check(nt_off, sig_and_coff, file_size)) {
        return ERR_TOO_SMALL;
    }

    /* 2. Validate NT signature and COFF header. */
    if (read_u32_le(pe_image + nt_off) != IMAGE_NT_SIGNATURE) {
        return ERR_BAD_PE_SIG;
    }

    image_file_header_t coff;
    decode_file_header(pe_image + nt_off + sizeof(uint32_t), &coff);
    if (coff.machine != IMAGE_FILE_MACHINE_AMD64) {
        return ERR_UNSUPPORTED_MACHINE;
    }

    const size_t opt_off = nt_off + sig_and_coff;
    const size_t opt_size = (size_t)coff.size_of_optional_header;
    if (opt_size < PE_OPT_HEADER_FIXED_SIZE || !bounds_check(opt_off, opt_size, file_size)) {
        return ERR_TOO_SMALL;
    }

    /* 3. Decode and validate PE32+ Optional Header. */
    image_optional_header64_t opt;
    decode_optional_header64(pe_image + opt_off, opt_size, &opt);

    if (opt.magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return ERR_NOT_PE32PLUS;
    }

    const uint32_t avail_dirs = (uint32_t)((opt_size - PE_OPT_HEADER_FIXED_SIZE) / sizeof(image_data_directory_t));
    uint32_t effective_dirs = opt.number_of_rva_and_sizes;
    if (effective_dirs > avail_dirs) {
        effective_dirs = avail_dirs;
    }
    if (effective_dirs > PE_DATA_DIR_COUNT) {
        effective_dirs = PE_DATA_DIR_COUNT;
    }

    if (opt.size_of_image == 0U || opt.size_of_headers == 0U) {
        return ERR_BAD_SECTION;
    }
    if (opt.size_of_headers >= opt.size_of_image) {
        return ERR_BAD_SECTION;
    }
    if ((size_t)opt.size_of_headers > file_size) {
        return ERR_TOO_SMALL;
    }
    if (!is_pow2_u32(opt.file_alignment) ||
        opt.file_alignment < PE_FILE_ALIGN_MIN ||
        opt.file_alignment > PE_FILE_ALIGN_MAX) {
        return ERR_BAD_SECTION;
    }
    if (!is_pow2_u32(opt.section_alignment)) {
        return ERR_BAD_SECTION;
    }
    if (opt.section_alignment < PE_PAGE_SIZE) {
        if (opt.section_alignment != opt.file_alignment) {
            return ERR_BAD_SECTION;
        }
    } else if (opt.section_alignment < opt.file_alignment) {
        return ERR_BAD_SECTION;
    }
    if ((size_t)opt.section_alignment > MEM_POOL_MAX_ALIGN) {
        return ERR_MISALIGNED;
    }
    if (opt.address_of_entry_point >= opt.size_of_image) {
        return ERR_BAD_RVA;
    }
    /* Zero means "no entry point"; any other value must not land in the headers. */
    if (opt.address_of_entry_point != 0U && opt.address_of_entry_point < opt.size_of_headers) {
        return ERR_BAD_RVA;
    }

    /* 4. Validate Section Table bounds. */
    const size_t sec_table_off = opt_off + opt_size;
    const size_t sec_table_bytes = (size_t)coff.number_of_sections * sizeof(image_section_header_t);
    if (!bounds_check(sec_table_off, sec_table_bytes, file_size)) {
        return ERR_TOO_SMALL;
    }
    if (!bounds_check(sec_table_off, sec_table_bytes, (size_t)opt.size_of_headers)) {
        return ERR_BAD_SECTION;
    }

    /* 5. Copy the section table and reserve the mapped image in the pool. */
    const size_t rollback_mark = mem_pool_mark(pool);
    void *block = NULL;
    int rc = ERR_OK;

    image_section_header_t *sections = NULL;
    if (coff.number_of_sections > 0U) {
        rc = mem_pool_alloc(pool, sec_table_bytes, _Alignof(image_section_header_t), &block);
        if (rc != ERR_OK) {
            return rc;
        }
        sections = (image_section_header_t *)block;
        for (uint16_t i = 0U; i < coff.number_of_sections; ++i) {
            pe_decode_section_header(
                pe_image + sec_table_off + ((size_t)i * sizeof(image_section_header_t)),
                &sections[i]
            );
        }
    }

    const size_t image_size = (size_t)opt.size_of_image;
    const size_t sec_align = (size_t)opt.section_alignment;
    for (uint16_t i = 0U; i < coff.number_of_sections; ++i) {
        const image_section_header_t *sec = &sections[i];
        const size_t vaddr = (size_t)sec->virtual_address;
        const size_t vsize = (size_t)sec->virtual_size;
        const size_t raw_size = (size_t)sec->size_of_raw_data;
        const size_t raw_ptr = (size_t)sec->pointer_to_raw_data;
        const size_t map_span = (vsize > raw_size) ? vsize : raw_size;

        if (vaddr < (size_t)opt.size_of_headers || (vaddr & (sec_align - 1U)) != 0U) {
            mem_pool_rollback(pool, rollback_mark);
            return ERR_BAD_SECTION;
        }
        if (!bounds_check(vaddr, map_span, image_size)) {
            mem_pool_rollback(pool, rollback_mark);
            return ERR_BAD_SECTION;
        }
        if (raw_size > 0U) {
            if (raw_ptr == 0U || (raw_ptr & ((size_t)opt.file_alignment - 1U)) != 0U) {
                mem_pool_rollback(pool, rollback_mark);
                return ERR_BAD_SECTION;
            }
            if (!bounds_check(raw_ptr, raw_size, file_size)) {
                mem_pool_rollback(pool, rollback_mark);
                return ERR_TOO_SMALL;
            }
        }
        for (uint16_t j = 0U; j < i; ++j) {
            const image_section_header_t *prev = &sections[j];
            const size_t p_span = ((size_t)prev->virtual_size > (size_t)prev->size_of_raw_data)
                                      ? (size_t)prev->virtual_size
                                      : (size_t)prev->size_of_raw_data;
            if (ranges_overlap(vaddr, map_span, (size_t)prev->virtual_address, p_span)) {
                mem_pool_rollback(pool, rollback_mark);
                return ERR_BAD_SECTION;
            }
            if (raw_size > 0U && prev->size_of_raw_data > 0U &&
                ranges_overlap(raw_ptr, raw_size, (size_t)prev->pointer_to_raw_data,
                               (size_t)prev->size_of_raw_data)) {
                mem_pool_rollback(pool, rollback_mark);
                return ERR_BAD_SECTION;
            }
        }
    }

    pe_permission_plan_t permissions;
    rc = pe_plan_permissions(sections, coff.number_of_sections, opt.size_of_image,
                             opt.size_of_headers, opt.address_of_entry_point,
                             &permissions);
    if (rc != ERR_OK) {
        mem_pool_rollback(pool, rollback_mark);
        return rc;
    }

    rc = mem_pool_alloc_zero(pool, image_size, MEM_POOL_MAX_ALIGN, &block);
    if (rc != ERR_OK) {
        mem_pool_rollback(pool, rollback_mark);
        return rc;
    }
    uint8_t *mapped_base = (uint8_t *)block;

    /* 6. Map PE headers and validated sections. */
    memcpy(mapped_base, pe_image, (size_t)opt.size_of_headers);

    for (uint16_t i = 0U; i < coff.number_of_sections; ++i) {
        const image_section_header_t *sec = &sections[i];
        if (sec->size_of_raw_data > 0U) {
            const size_t vsize = (size_t)sec->virtual_size;
            const size_t raw_size = (size_t)sec->size_of_raw_data;
            const size_t copy_len = (vsize > 0U && vsize < raw_size) ? vsize : raw_size;
            memcpy(mapped_base + (size_t)sec->virtual_address,
                   pe_image + (size_t)sec->pointer_to_raw_data,
                   copy_len);
        }
    }

    /* 7. Apply Base Relocations (Directory Index 5). */
    const uint64_t actual_base = (uint64_t)(uintptr_t)mapped_base;
    rc = pe_apply_relocations(mapped_base, image_size, &opt, effective_dirs, actual_base,
                              coff.characteristics);
    if (rc != ERR_OK) {
        mem_pool_rollback(pool, rollback_mark);
        return rc;
    }

    out_image->image_base = mapped_base;
    out_image->image_size = image_size;
    out_image->preferred_base = opt.image_base;
    out_image->actual_base = actual_base;
    out_image->entry_point_rva = opt.address_of_entry_point;
    out_image->coff = coff;
    out_image->opt = opt;
    out_image->sections = sections;
    out_image->section_count = coff.number_of_sections;
    out_image->permissions = permissions;
    return ERR_OK;
}

int pe_bind_imports(
    const pe_loaded_image_t *image,
    pe_import_resolver_fn    resolver,
    void                    *resolver_ctx
) {
    if (image == NULL || image->image_base == NULL) {
        return ERR_INVALID_ARG;
    }
    /* decode_optional_header64 leaves directories past the effective count zero. */
    return pe_resolve_imports(image->image_base, image->image_size, &image->opt,
                              PE_DATA_DIR_COUNT, resolver, resolver_ctx);
}

int pe_load_image(
    const uint8_t         *pe_image,
    size_t                 file_size,
    mem_pool_t            *pool,
    pe_import_resolver_fn  resolver,
    void                  *resolver_ctx,
    pe_loaded_image_t     *out_image
) {
    if (out_image != NULL) {
        memset(out_image, 0, sizeof(*out_image));
    }
    if (pe_image == NULL || pool == NULL || out_image == NULL) {
        return ERR_INVALID_ARG;
    }
    const size_t mark = mem_pool_mark(pool);
    int rc = pe_map_image(pe_image, file_size, pool, out_image);
    if (rc != ERR_OK) {
        return rc;
    }
    /* 8. Resolve Import Address Table (Directory Index 1). */
    rc = pe_bind_imports(out_image, resolver, resolver_ctx);
    if (rc != ERR_OK) {
        mem_pool_rollback(pool, mark);
        memset(out_image, 0, sizeof(*out_image));
    }
    return rc;
}

#define PE_DISK_DLL_SCRATCH_CAP (2U * 1024U * 1024U)

int pe_load_dll_on_disk(
    const char            *dll_name,
    pe_disk_read_fn        read_fn,
    void                  *read_ctx,
    mem_pool_t            *pool,
    pe_import_resolver_fn  resolver,
    void                  *resolver_ctx,
    pe_loaded_image_t     *out_image
) {
    if (out_image != NULL) {
        memset(out_image, 0, sizeof(*out_image));
    }
    if (dll_name == NULL || dll_name[0] == '\0' || read_fn == NULL ||
        pool == NULL || out_image == NULL) {
        return ERR_INVALID_ARG;
    }
    const size_t mark = mem_pool_mark(pool);
    const size_t avail = (pool->capacity > mark) ? (pool->capacity - mark) : 0U;
    size_t scratch_cap = PE_DISK_DLL_SCRATCH_CAP;
    if (scratch_cap > avail / 2U) {
        scratch_cap = avail / 2U;
    }
    if (scratch_cap < 4096U) {
        return ERR_POOL_EXHAUSTED;
    }
    void *raw_mem = NULL;
    int rc = mem_pool_alloc(pool, scratch_cap, 16U, &raw_mem);
    if (rc != ERR_OK) {
        return rc;
    }
    size_t file_size = 0U;
    rc = read_fn(read_ctx, dll_name, (uint8_t *)raw_mem, scratch_cap, &file_size);
    if (rc != ERR_OK || file_size == 0U || file_size > scratch_cap) {
        mem_pool_rollback(pool, mark);
        return (rc != ERR_OK) ? rc : ERR_TOO_SMALL;
    }
    rc = pe_load_image((const uint8_t *)raw_mem, file_size, pool, resolver, resolver_ctx, out_image);
    if (rc != ERR_OK) {
        mem_pool_rollback(pool, mark);
        return rc;
    }
    if ((out_image->coff.characteristics & IMAGE_FILE_DLL) == 0U) {
        mem_pool_rollback(pool, mark);
        memset(out_image, 0, sizeof(*out_image));
        return ERR_BAD_PE_SIG;
    }
    return ERR_OK;
}

image_data_directory_t pe_data_directory(const pe_loaded_image_t *image, uint32_t index) {
    image_data_directory_t none = { 0U, 0U };
    if (image == NULL || index >= PE_DATA_DIR_COUNT) {
        return none;
    }
    return image->opt.data_directory[index];
}

/* ---------------------------------------------------------------- exports */

#define PE_EXPORT_DIR_SIZE 40U

/* Byte comparison of a NUL-terminated name in the image with name; the image string is
 * known to be terminated inside the image. */
static int export_name_cmp(const char *image_str, const char *name) {
    size_t i = 0U;
    while (image_str[i] != '\0' && image_str[i] == name[i]) {
        ++i;
    }
    return (int)(uint8_t)image_str[i] - (int)(uint8_t)name[i];
}

static int export_name_at(
    const pe_loaded_image_t *image,
    uint32_t                 names_rva,
    uint32_t                 index,
    const char             **out
) {
    const size_t at = (size_t)names_rva + (size_t)index * sizeof(uint32_t);
    if (!bounds_check(at, sizeof(uint32_t), image->image_size)) {
        return ERR_BAD_RVA;
    }
    const uint32_t rva = read_u32_le(image->image_base + at);
    if (rva < image->opt.size_of_headers) {
        return ERR_BAD_RVA;
    }
    return pe_validate_cstr(image->image_base, image->image_size, (size_t)rva, out);
}

int pe_find_export(
    const pe_loaded_image_t *image,
    const char              *name,
    uint16_t                 hint,
    uint32_t                 ordinal,
    void                   **out_address,
    const char             **out_forwarder
) {
    if (out_address != NULL) {
        *out_address = NULL;
    }
    if (out_forwarder != NULL) {
        *out_forwarder = NULL;
    }
    if (image == NULL || image->image_base == NULL || out_address == NULL || out_forwarder == NULL) {
        return ERR_INVALID_ARG;
    }
    const image_data_directory_t dir = image->opt.data_directory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (dir.virtual_address == 0U || dir.size == 0U) {
        return ERR_EXPORT_NOT_FOUND;
    }
    const size_t dir_rva = (size_t)dir.virtual_address;
    if (dir_rva < (size_t)image->opt.size_of_headers ||
        !bounds_check(dir_rva, (size_t)dir.size, image->image_size) || dir.size < PE_EXPORT_DIR_SIZE) {
        return ERR_BAD_RVA;
    }
    const uint8_t *d = image->image_base + dir_rva;
    const uint32_t base       = read_u32_le(d + 16U);
    const uint32_t func_count = read_u32_le(d + 20U);
    const uint32_t name_count = read_u32_le(d + 24U);
    const uint32_t funcs_rva  = read_u32_le(d + 28U);
    const uint32_t names_rva  = read_u32_le(d + 32U);
    const uint32_t ords_rva   = read_u32_le(d + 36U);
    if (!bounds_check((size_t)funcs_rva, (size_t)func_count * sizeof(uint32_t), image->image_size) ||
        (name_count > 0U &&
         (!bounds_check((size_t)names_rva, (size_t)name_count * sizeof(uint32_t), image->image_size) ||
          !bounds_check((size_t)ords_rva, (size_t)name_count * sizeof(uint16_t), image->image_size)))) {
        return ERR_BAD_RVA;
    }

    uint32_t index = 0U;   /* into the function table */
    if (name != NULL) {
        int found = 0;
        uint32_t name_index = 0U;
        const char *candidate = NULL;
        if (hint < name_count) {
            int rc = export_name_at(image, names_rva, hint, &candidate);
            if (rc != ERR_OK) {
                return rc;
            }
            if (export_name_cmp(candidate, name) == 0) {
                found = 1;
                name_index = hint;
            }
        }
        /* The name table is sorted by byte value. */
        uint32_t lo = 0U;
        uint32_t hi = name_count;
        while (!found && lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2U;
            int rc = export_name_at(image, names_rva, mid, &candidate);
            if (rc != ERR_OK) {
                return rc;
            }
            const int cmp = export_name_cmp(candidate, name);
            if (cmp == 0) {
                found = 1;
                name_index = mid;
            } else if (cmp < 0) {
                lo = mid + 1U;
            } else {
                hi = mid;
            }
        }
        if (!found) {
            return ERR_EXPORT_NOT_FOUND;
        }
        index = read_u16_le(image->image_base + ords_rva + (size_t)name_index * sizeof(uint16_t));
    } else {
        if (ordinal < base) {
            return ERR_EXPORT_NOT_FOUND;
        }
        index = ordinal - base;
    }
    if (index >= func_count) {
        return name != NULL ? ERR_BAD_RVA : ERR_EXPORT_NOT_FOUND;
    }
    const uint32_t rva = read_u32_le(image->image_base + funcs_rva + (size_t)index * sizeof(uint32_t));
    if (rva == 0U) {
        return ERR_EXPORT_NOT_FOUND;   /* a gap in the ordinal range */
    }
    if (rva >= image->image_size) {
        return ERR_BAD_RVA;
    }
    /* An address inside the export directory is a forwarder string. */
    if ((size_t)rva >= dir_rva && (size_t)rva < dir_rva + (size_t)dir.size) {
        return pe_validate_cstr(image->image_base, image->image_size, (size_t)rva, out_forwarder);
    }
    if (rva < image->opt.size_of_headers) {
        return ERR_BAD_RVA;
    }
    *out_address = image->image_base + rva;
    return ERR_OK;
}
