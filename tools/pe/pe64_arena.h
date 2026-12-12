#ifndef PE64_ARENA_H
#define PE64_ARENA_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define PE64_ALIGN 64u

typedef enum {
    PE64_OK = 0,
    PE64_ERR_NULL_ARG,
    PE64_ERR_BOUNDS,
    PE64_ERR_BAD_DOS_MAGIC,
    PE64_ERR_BAD_NT_MAGIC,
    PE64_ERR_NOT_PE64,
    PE64_ERR_ALIGNMENT,
    PE64_ERR_SECTION_OVERLAP,
    PE64_ERR_ARENA_OOM
} pe64_status_t;

typedef struct {
    uint8_t *base;
    size_t   capacity;
    size_t   offset;
} pe64_arena_t;

typedef struct {
    char     name[9];
    uint32_t virtual_address;
    uint32_t virtual_size;
    uint32_t raw_offset;
    uint32_t raw_size;
    uint32_t characteristics;
} pe64_section_info_t;

typedef struct {
    uint8_t            *mapped_image;
    size_t              mapped_size;
    uint64_t            image_base;
    uint32_t            entry_point_rva;
    uint32_t            section_alignment;
    uint32_t            file_alignment;
    uint16_t            section_count;
    pe64_section_info_t *sections;
} pe64_image_t;

typedef struct {
    const char *dll_name;
    const char *func_name;
    uint64_t    stub_addr;
} pe64_import_binding_t;

pe64_status_t pe64_arena_init(pe64_arena_t *arena, void *backing_buf, size_t capacity);
void         *pe64_arena_alloc_aligned(pe64_arena_t *arena, size_t size, size_t align);
pe64_status_t pe64_map_image(const uint8_t *raw_pe, size_t raw_len, pe64_arena_t *arena, pe64_image_t *out_img);
pe64_status_t pe64_apply_relocations(pe64_image_t *img, uint64_t target_base);
pe64_status_t pe64_bind_imports(pe64_image_t *img, const pe64_import_binding_t *bindings, size_t binding_count);

#endif /* PE64_ARENA_H */
