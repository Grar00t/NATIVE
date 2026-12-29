#ifndef NATIVE_PE_LOADER_H
#define NATIVE_PE_LOADER_H

#include <stddef.h>
#include <stdint.h>
#include "err.h"
#include "mem_pool.h"

#define IMAGE_DOS_SIGNATURE            ((uint16_t)0x5A4DU)
#define IMAGE_NT_SIGNATURE             ((uint32_t)0x00004550U)
#define IMAGE_FILE_MACHINE_AMD64       ((uint16_t)0x8664U)
#define IMAGE_NT_OPTIONAL_HDR64_MAGIC  ((uint16_t)0x020BU)

#define PE_DATA_DIR_COUNT              16U
#define PE_SECTION_NAME_LEN            8U

#define IMAGE_DIRECTORY_ENTRY_EXPORT     0U
#define IMAGE_DIRECTORY_ENTRY_IMPORT     1U
#define IMAGE_DIRECTORY_ENTRY_EXCEPTION  3U
#define IMAGE_DIRECTORY_ENTRY_BASERELOC  5U
#define IMAGE_DIRECTORY_ENTRY_TLS        9U
#define IMAGE_FILE_RELOCS_STRIPPED    ((uint16_t)0x0001U)

/* PE/COFF section memory characteristics. */
#define IMAGE_SCN_MEM_EXECUTE 0x20000000U
#define IMAGE_SCN_MEM_READ    0x40000000U
#define IMAGE_SCN_MEM_WRITE   0x80000000U

/* Per-page permissions planned from section characteristics. 0 = no access. */
#define PE_PERM_PAGE_SIZE 4096U
#define PE_PERM_MAX_PAGES 512U
#define PE_PERM_READ  1U
#define PE_PERM_WRITE 2U
#define PE_PERM_EXEC  4U

typedef struct {
    uint8_t  flags[PE_PERM_MAX_PAGES];
    uint32_t count;
} pe_permission_plan_t;

#define IMAGE_FILE_DLL                 ((uint16_t)0x2000U)

#define IMAGE_REL_BASED_ABSOLUTE       ((uint16_t)0x0U)
#define IMAGE_REL_BASED_HIGHLOW        ((uint16_t)0x3U)
#define IMAGE_REL_BASED_DIR64          ((uint16_t)0xAU)

#define IMAGE_ORDINAL_FLAG64           ((uint64_t)0x8000000000000000ULL)

#pragma pack(push, 1)

typedef struct __attribute__((packed)) {
    uint16_t e_magic;
    uint16_t e_cblp;
    uint16_t e_cp;
    uint16_t e_crlc;
    uint16_t e_cparhdr;
    uint16_t e_minalloc;
    uint16_t e_maxalloc;
    uint16_t e_ss;
    uint16_t e_sp;
    uint16_t e_csum;
    uint16_t e_ip;
    uint16_t e_cs;
    uint16_t e_lfarlc;
    uint16_t e_ovno;
    uint16_t e_res[4];
    uint16_t e_oemid;
    uint16_t e_oeminfo;
    uint16_t e_res2[10];
    uint32_t e_lfanew;
} image_dos_header_t;

typedef struct __attribute__((packed)) {
    uint16_t machine;
    uint16_t number_of_sections;
    uint32_t time_date_stamp;
    uint32_t pointer_to_symbol_table;
    uint32_t number_of_symbols;
    uint16_t size_of_optional_header;
    uint16_t characteristics;
} image_file_header_t;

typedef struct __attribute__((packed)) {
    uint32_t virtual_address;
    uint32_t size;
} image_data_directory_t;

typedef struct __attribute__((packed)) {
    uint16_t               magic;
    uint8_t                major_linker_version;
    uint8_t                minor_linker_version;
    uint32_t               size_of_code;
    uint32_t               size_of_initialized_data;
    uint32_t               size_of_uninitialized_data;
    uint32_t               address_of_entry_point;
    uint32_t               base_of_code;
    uint64_t               image_base;
    uint32_t               section_alignment;
    uint32_t               file_alignment;
    uint16_t               major_os_version;
    uint16_t               minor_os_version;
    uint16_t               major_image_version;
    uint16_t               minor_image_version;
    uint16_t               major_subsystem_version;
    uint16_t               minor_subsystem_version;
    uint32_t               win32_version_value;
    uint32_t               size_of_image;
    uint32_t               size_of_headers;
    uint32_t               checksum;
    uint16_t               subsystem;
    uint16_t               dll_characteristics;
    uint64_t               size_of_stack_reserve;
    uint64_t               size_of_stack_commit;
    uint64_t               size_of_heap_reserve;
    uint64_t               size_of_heap_commit;
    uint32_t               loader_flags;
    uint32_t               number_of_rva_and_sizes;
    image_data_directory_t data_directory[PE_DATA_DIR_COUNT];
} image_optional_header64_t;

typedef struct __attribute__((packed)) {
    uint32_t                  signature;
    image_file_header_t       file_header;
    image_optional_header64_t optional_header;
} image_nt_headers64_t;

typedef struct __attribute__((packed)) {
    uint8_t  name[PE_SECTION_NAME_LEN];
    uint32_t virtual_size;
    uint32_t virtual_address;
    uint32_t size_of_raw_data;
    uint32_t pointer_to_raw_data;
    uint32_t pointer_to_relocations;
    uint32_t pointer_to_linenumbers;
    uint16_t number_of_relocations;
    uint16_t number_of_linenumbers;
    uint32_t characteristics;
} image_section_header_t;

typedef struct __attribute__((packed)) {
    uint32_t original_first_thunk;
    uint32_t time_date_stamp;
    uint32_t forwarder_chain;
    uint32_t name;
    uint32_t first_thunk;
} image_import_descriptor_t;

typedef struct __attribute__((packed)) {
    uint16_t hint;
    uint8_t  name[1];
} image_import_by_name_t;

typedef struct __attribute__((packed)) {
    uint32_t virtual_address;
    uint32_t size_of_block;
} image_base_relocation_t;

#pragma pack(pop)

_Static_assert(sizeof(image_dos_header_t) == 64U, "image_dos_header_t layout mismatch");
_Static_assert(sizeof(image_file_header_t) == 20U, "image_file_header_t layout mismatch");
_Static_assert(sizeof(image_data_directory_t) == 8U, "image_data_directory_t layout mismatch");
_Static_assert(sizeof(image_optional_header64_t) == 240U, "image_optional_header64_t layout mismatch");
_Static_assert(sizeof(image_nt_headers64_t) == 264U, "image_nt_headers64_t layout mismatch");
_Static_assert(sizeof(image_section_header_t) == 40U, "image_section_header_t layout mismatch");
_Static_assert(sizeof(image_import_descriptor_t) == 20U, "image_import_descriptor_t layout mismatch");
_Static_assert(sizeof(image_base_relocation_t) == 8U, "image_base_relocation_t layout mismatch");

typedef struct {
    uint8_t                  *image_base;
    size_t                    image_size;
    uint64_t                  preferred_base;
    uint64_t                  actual_base;
    uint32_t                  entry_point_rva;
    image_file_header_t       coff;
    image_optional_header64_t opt;
    image_section_header_t   *sections;
    uint16_t                  section_count;
    pe_permission_plan_t      permissions;
} pe_loaded_image_t;

/*
 * Import resolution callback. ctx is the resolver_ctx given to pe_load_image.
 * When imported by ordinal, func_name is NULL and ordinal holds the 16-bit ordinal.
 * Set *error to non-zero, or return NULL, on resolution failure.
 */
typedef void *(*pe_import_resolver_fn)(
    void       *ctx,
    const char *dll_name,
    const char *func_name,
    uint16_t    hint,
    uint64_t    ordinal,
    int        *error
);

/* Decodes one 40-byte section header from src with byte reads. */
void pe_decode_section_header(const uint8_t *src, image_section_header_t *out);

/*
 * Translate the range [rva, rva + length) to a raw file offset. The whole range must lie in
 * the headers or in the raw data of one section, and inside file_size; otherwise the result
 * is ERR_BAD_RVA. *out_offset is written only on success.
 */
int pe_rva_to_offset(
    uint32_t                      rva,
    size_t                        length,
    uint32_t                      size_of_headers,
    const image_section_header_t *sections,
    uint16_t                      section_count,
    size_t                        file_size,
    size_t                       *out_offset
);

/*
 * Parse, map and relocate a PE32+ image into the caller's pool, leaving its imports
 * unbound. On failure the pool offset is restored, *out_image is all zero, and the result
 * is a pe_err_t.
 */
int pe_map_image(
    const uint8_t     *pe_image,
    size_t             file_size,
    mem_pool_t        *pool,
    pe_loaded_image_t *out_image
);

/*
 * Bind the import address table of a mapped image through resolver. Stops at the first
 * failure; the IAT may then be partly written.
 */
int pe_bind_imports(
    const pe_loaded_image_t *image,
    pe_import_resolver_fn    resolver,
    void                    *resolver_ctx
);

/* The data directory entry index of a mapped image, or an empty entry when the optional
 * header does not have it. */
image_data_directory_t pe_data_directory(const pe_loaded_image_t *image, uint32_t index);

/*
 * Look up an export of a mapped image by name (ordinal ignored) or, when name is NULL, by
 * ordinal. hint, when not 0xFFFF, is tried first as an index into the name table. On
 * success exactly one of *out_address and *out_forwarder is set: a forwarder is a
 * "DLL.Name" or "DLL.#Ordinal" string inside the image. ERR_EXPORT_NOT_FOUND when the
 * image has no such export, ERR_BAD_RVA when its export directory is malformed.
 */
int pe_find_export(
    const pe_loaded_image_t *image,
    const char              *name,
    uint16_t                 hint,
    uint32_t                 ordinal,
    void                   **out_address,
    const char             **out_forwarder
);

/*
 * Parse, map, relocate, and bind imports for a PE32+ image into the caller's pool.
 * Relocations target the address of the mapped image in the pool. On failure the pool
 * offset is restored, *out_image is all zero, and the result is a pe_err_t.
 */
int pe_load_image(
    const uint8_t         *pe_image,
    size_t                 file_size,
    mem_pool_t            *pool,
    pe_import_resolver_fn  resolver,
    void                  *resolver_ctx,
    pe_loaded_image_t     *out_image
);

/* On-disk DLL byte reader callback: reads dll_name into buf (up to cap bytes),
 * setting *out_size and returning ERR_OK, or non-zero on failure. */
typedef int (*pe_disk_read_fn)(
    void       *ctx,
    const char *dll_name,
    uint8_t    *buf,
    size_t      cap,
    size_t     *out_size
);

/* Loads a PE32+ DLL directly from disk via read_fn, relocates it in pool,
 * verifies IMAGE_FILE_DLL, and binds its imports through resolver. */
int pe_load_dll_on_disk(
    const char            *dll_name,
    pe_disk_read_fn        read_fn,
    void                  *read_ctx,
    mem_pool_t            *pool,
    pe_import_resolver_fn  resolver,
    void                  *resolver_ctx,
    pe_loaded_image_t     *out_image
);

#endif /* NATIVE_PE_LOADER_H */
