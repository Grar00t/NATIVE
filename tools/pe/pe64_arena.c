#include "pe64_arena.h"
#include <string.h>

#define DOS_SIGNATURE         0x5A4Du
#define NT_SIGNATURE          0x00004550u
#define PE32PLUS_MAGIC        0x020Bu
#define DIR_IMPORT            1u
#define DIR_BASERELOC         5u
#define IMAGE_REL_BASED_DIR64 10u

static inline uint16_t read_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static inline uint64_t read_u64_le(const uint8_t *p) {
    return (uint64_t)read_u32_le(p) | ((uint64_t)read_u32_le(p + 4) << 32);
}

static inline void write_u64_le_at(uint8_t *p, uint64_t v) {
    for (size_t b = 0; b < 8u; ++b) {
        p[b] = (uint8_t)(v >> (b * 8u));
    }
}

static inline bool is_pow2(size_t v) {
    return v != 0 && (v & (v - 1u)) == 0;
}

static inline size_t align_up(size_t val, size_t align) {
    return (val + (align - 1u)) & ~(align - 1u);
}

static int ascii_icmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
        ++a; ++b;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

pe64_status_t pe64_arena_init(pe64_arena_t *arena, void *backing_buf, size_t capacity) {
    if (!arena || !backing_buf || capacity < PE64_ALIGN) {
        return PE64_ERR_NULL_ARG;
    }
    uintptr_t raw_addr = (uintptr_t)backing_buf;
    uintptr_t aligned_addr = (raw_addr + (PE64_ALIGN - 1u)) & ~(uintptr_t)(PE64_ALIGN - 1u);
    size_t shift = (size_t)(aligned_addr - raw_addr);
    if (shift >= capacity) {
        return PE64_ERR_ALIGNMENT;
    }
    arena->base = (uint8_t *)aligned_addr;
    arena->capacity = capacity - shift;
    arena->offset = 0;
    return PE64_OK;
}

void *pe64_arena_alloc_aligned(pe64_arena_t *arena, size_t size, size_t align) {
    if (!arena || !is_pow2(align) || size == 0) {
        return NULL;
    }
    size_t start = align_up(arena->offset, align);
    if (start > arena->capacity || size > arena->capacity - start) {
        return NULL;
    }
    void *ptr = arena->base + start;
    arena->offset = start + size;
    return ptr;
}

pe64_status_t pe64_map_image(const uint8_t *raw_pe, size_t raw_len, pe64_arena_t *arena, pe64_image_t *out_img) {
    if (!raw_pe || !arena || !out_img) {
        return PE64_ERR_NULL_ARG;
    }
    memset(out_img, 0, sizeof(*out_img));

    if (raw_len < 64u) {
        return PE64_ERR_BOUNDS;
    }
    if (read_u16_le(raw_pe) != DOS_SIGNATURE) {
        return PE64_ERR_BAD_DOS_MAGIC;
    }
    uint32_t e_lfanew = read_u32_le(raw_pe + 60u);
    if ((size_t)e_lfanew > raw_len || raw_len - (size_t)e_lfanew < 24u + 112u) {
        return PE64_ERR_BOUNDS;
    }

    const uint8_t *nt = raw_pe + e_lfanew;
    if (read_u32_le(nt) != NT_SIGNATURE) {
        return PE64_ERR_BAD_NT_MAGIC;
    }
    const uint8_t *coff = nt + 4u;
    uint16_t num_sections = read_u16_le(coff + 2u);
    uint16_t opt_hdr_size = read_u16_le(coff + 16u);

    if (num_sections == 0 || num_sections > 96u || opt_hdr_size < 112u) {
        return PE64_ERR_BOUNDS;
    }

    const uint8_t *opt = coff + 20u;
    size_t headers_end = (size_t)e_lfanew + 24u + (size_t)opt_hdr_size + ((size_t)num_sections * 40u);
    if (headers_end > raw_len) {
        return PE64_ERR_BOUNDS;
    }
    if (read_u16_le(opt) != PE32PLUS_MAGIC) {
        return PE64_ERR_NOT_PE64;
    }

    uint32_t entry_rva     = read_u32_le(opt + 16u);
    uint64_t image_base    = read_u64_le(opt + 24u);
    uint32_t sec_align     = read_u32_le(opt + 32u);
    uint32_t file_align    = read_u32_le(opt + 36u);
    uint32_t size_of_image = read_u32_le(opt + 56u);
    uint32_t size_of_hdrs  = read_u32_le(opt + 60u);

    if (!is_pow2(sec_align) || !is_pow2(file_align) || size_of_hdrs > raw_len || size_of_hdrs > size_of_image) {
        return PE64_ERR_ALIGNMENT;
    }

    size_t aligned_image_size = align_up((size_t)size_of_image, PE64_ALIGN);
    uint8_t *mapped = (uint8_t *)pe64_arena_alloc_aligned(arena, aligned_image_size, PE64_ALIGN);
    pe64_section_info_t *sec_table = (pe64_section_info_t *)pe64_arena_alloc_aligned(
        arena, (size_t)num_sections * sizeof(pe64_section_info_t), PE64_ALIGN
    );
    if (!mapped || !sec_table) {
        return PE64_ERR_ARENA_OOM;
    }
    memset(mapped, 0, aligned_image_size);
    memcpy(mapped, raw_pe, size_of_hdrs);

    const uint8_t *sec_ptr = opt + opt_hdr_size;
    uint32_t prev_end_rva = size_of_hdrs;

    for (uint16_t i = 0; i < num_sections; ++i) {
        const uint8_t *s = sec_ptr + ((size_t)i * 40u);
        memcpy(sec_table[i].name, s, 8u);
        sec_table[i].name[8] = '\0';

        uint32_t v_size = read_u32_le(s + 8u);
        uint32_t v_addr = read_u32_le(s + 12u);
        uint32_t r_size = read_u32_le(s + 16u);
        uint32_t r_off  = read_u32_le(s + 20u);
        uint32_t chars  = read_u32_le(s + 36u);

        uint32_t span = (v_size > r_size) ? v_size : r_size;
        if (v_addr < prev_end_rva || (size_t)v_addr + (size_t)span > (size_t)size_of_image) {
            return PE64_ERR_SECTION_OVERLAP;
        }
        if (r_size > 0) {
            if ((size_t)r_off > raw_len || (size_t)r_size > raw_len - (size_t)r_off) {
                return PE64_ERR_BOUNDS;
            }
            memcpy(mapped + v_addr, raw_pe + r_off, r_size);
        }

        sec_table[i].virtual_address = v_addr;
        sec_table[i].virtual_size    = v_size;
        sec_table[i].raw_offset      = r_off;
        sec_table[i].raw_size        = r_size;
        sec_table[i].characteristics = chars;

        prev_end_rva = (uint32_t)align_up((size_t)v_addr + (size_t)span, sec_align);
    }

    out_img->mapped_image      = mapped;
    out_img->mapped_size       = aligned_image_size;
    out_img->image_base        = image_base;
    out_img->entry_point_rva   = entry_rva;
    out_img->section_alignment = sec_align;
    out_img->file_alignment    = file_align;
    out_img->section_count     = num_sections;
    out_img->sections          = sec_table;
    return PE64_OK;
}

pe64_status_t pe64_apply_relocations(pe64_image_t *img, uint64_t target_base) {
    if (!img || !img->mapped_image) return PE64_ERR_NULL_ARG;
    int64_t delta = (int64_t)(target_base - img->image_base);
    if (delta == 0) return PE64_OK;

    uint32_t e_lfanew = read_u32_le(img->mapped_image + 60u);
    const uint8_t *opt = img->mapped_image + e_lfanew + 24u;
    uint32_t num_rvas = read_u32_le(opt + 108u);
    if (num_rvas <= DIR_BASERELOC) return PE64_OK;

    const uint8_t *dd = opt + 112u + (DIR_BASERELOC * 8u);
    uint32_t reloc_rva  = read_u32_le(dd);
    uint32_t reloc_size = read_u32_le(dd + 4u);
    if (reloc_rva == 0 || reloc_size == 0) return PE64_OK;
    if ((size_t)reloc_rva + (size_t)reloc_size > img->mapped_size) return PE64_ERR_BOUNDS;

    size_t pos = reloc_rva;
    size_t end = (size_t)reloc_rva + (size_t)reloc_size;
    while (pos + 8u <= end) {
        uint32_t page_rva   = read_u32_le(img->mapped_image + pos);
        uint32_t block_size = read_u32_le(img->mapped_image + pos + 4u);
        if (block_size < 8u || pos + block_size > end) return PE64_ERR_BOUNDS;

        size_t count = (block_size - 8u) / 2u;
        for (size_t i = 0; i < count; ++i) {
            uint16_t entry = read_u16_le(img->mapped_image + pos + 8u + (i * 2u));
            uint16_t type  = entry >> 12;
            uint16_t off   = entry & 0x0FFFu;
            if (type == 0) continue;
            if (type != IMAGE_REL_BASED_DIR64) return PE64_ERR_ALIGNMENT;

            size_t patch_rva = (size_t)page_rva + (size_t)off;
            if (patch_rva + 8u > img->mapped_size) return PE64_ERR_BOUNDS;

            uint8_t *slot = img->mapped_image + patch_rva;
            write_u64_le_at(slot, read_u64_le(slot) + (uint64_t)delta);
        }
        pos += block_size;
    }
    img->image_base = target_base;
    return PE64_OK;
}

pe64_status_t pe64_bind_imports(
    pe64_image_t *img,
    const pe64_import_binding_t *bindings,
    size_t binding_count
) {
    if (!img || !img->mapped_image) return PE64_ERR_NULL_ARG;
    uint32_t e_lfanew = read_u32_le(img->mapped_image + 60u);
    const uint8_t *opt = img->mapped_image + e_lfanew + 24u;
    uint32_t num_rvas = read_u32_le(opt + 108u);
    if (num_rvas <= DIR_IMPORT) return PE64_OK;

    const uint8_t *dd = opt + 112u + (DIR_IMPORT * 8u);
    uint32_t imp_rva  = read_u32_le(dd);
    uint32_t imp_size = read_u32_le(dd + 4u);
    if (imp_rva == 0 || imp_size == 0) return PE64_OK;
    if ((size_t)imp_rva + 20u > img->mapped_size) return PE64_ERR_BOUNDS;

    for (size_t desc_off = imp_rva; desc_off + 20u <= img->mapped_size; desc_off += 20u) {
        const uint8_t *desc = img->mapped_image + desc_off;
        uint32_t oft_rva  = read_u32_le(desc);
        uint32_t name_rva = read_u32_le(desc + 12u);
        uint32_t iat_rva  = read_u32_le(desc + 16u);
        if (oft_rva == 0 && name_rva == 0 && iat_rva == 0) break;
        if (name_rva >= img->mapped_size || iat_rva == 0) return PE64_ERR_BOUNDS;

        const char *dll = (const char *)(img->mapped_image + name_rva);
        uint32_t lookup_rva = (oft_rva != 0) ? oft_rva : iat_rva;

        for (size_t idx = 0; ; idx += 8u) {
            if ((size_t)lookup_rva + idx + 8u > img->mapped_size ||
                (size_t)iat_rva + idx + 8u > img->mapped_size) {
                return PE64_ERR_BOUNDS;
            }
            uint64_t thunk = read_u64_le(img->mapped_image + lookup_rva + idx);
            if (thunk == 0) break;
            if (thunk & (1ULL << 63)) return PE64_ERR_BOUNDS;

            uint32_t hint_name_rva = (uint32_t)(thunk & 0x7FFFFFFFULL);
            if ((size_t)hint_name_rva + 3u > img->mapped_size) return PE64_ERR_BOUNDS;
            const char *fn = (const char *)(img->mapped_image + hint_name_rva + 2u);

            uint64_t resolved = 0;
            for (size_t k = 0; k < binding_count; ++k) {
                if (ascii_icmp(dll, bindings[k].dll_name) == 0 &&
                    strcmp(fn, bindings[k].func_name) == 0) {
                    resolved = bindings[k].stub_addr;
                    break;
                }
            }
            if (resolved == 0) return PE64_ERR_BOUNDS;

            write_u64_le_at(img->mapped_image + iat_rva + idx, resolved);
        }
    }
    return PE64_OK;
}
