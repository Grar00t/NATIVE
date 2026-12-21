#include "pe_page_permissions.h"

#ifndef PE_FREESTANDING
#include <string.h>
#endif

int pe_plan_permissions(
    const image_section_header_t *sections,
    uint16_t section_count,
    uint32_t image_size,
    uint32_t header_size,
    uint32_t entry_rva,
    pe_permission_plan_t *out
)
{
    if (!out || (!sections && section_count))
        return ERR_INVALID_ARG;

    pe_permission_plan_t temporary;
    pe_permission_plan_t *plan = &temporary;

    memset(plan, 0, sizeof(*plan));

    if (!image_size || header_size >= image_size)
        return ERR_BAD_SECTION;

    const uint64_t count =
        ((uint64_t)image_size + PE_PERM_PAGE_SIZE - 1U) /
        PE_PERM_PAGE_SIZE;

    if (count > PE_PERM_MAX_PAGES)
        return ERR_BAD_SECTION;

    plan->count = (uint32_t)count;

    /* Headers are readable, never executable by default. */
    const uint32_t header_pages =
        (header_size + PE_PERM_PAGE_SIZE - 1U) /
        PE_PERM_PAGE_SIZE;

    for (uint32_t i = 0; i < header_pages; ++i)
        plan->flags[i] = PE_PERM_READ;

    for (uint16_t i = 0; i < section_count; ++i) {
        const image_section_header_t *s = &sections[i];

        const uint64_t start = s->virtual_address;
        const uint64_t span =
            s->virtual_size > s->size_of_raw_data
                ? s->virtual_size
                : s->size_of_raw_data;

        if (!span)
            continue;

        if (start < header_size ||
            start >= image_size ||
            span > (uint64_t)image_size - start)
            return ERR_BAD_SECTION;

        /* Reject overlapping virtual section ranges. */
        for (uint16_t j = 0; j < i; ++j) {
            const image_section_header_t *previous = &sections[j];

            const uint64_t previous_start =
                previous->virtual_address;

            const uint64_t previous_span =
                previous->virtual_size > previous->size_of_raw_data
                    ? previous->virtual_size
                    : previous->size_of_raw_data;

            if (previous_span &&
                start < previous_start + previous_span &&
                previous_start < start + span)
                return ERR_BAD_SECTION;
        }

        uint8_t flags = 0;

        if (s->characteristics & IMAGE_SCN_MEM_READ)
            flags |= PE_PERM_READ;

        if (s->characteristics & IMAGE_SCN_MEM_WRITE)
            flags |= PE_PERM_WRITE;

        if (s->characteristics & IMAGE_SCN_MEM_EXECUTE)
            flags |= PE_PERM_EXEC;

        if ((flags & (PE_PERM_WRITE | PE_PERM_EXEC)) ==
            (PE_PERM_WRITE | PE_PERM_EXEC))
            return ERR_BAD_SECTION;

        const uint32_t first =
            (uint32_t)(start / PE_PERM_PAGE_SIZE);

        const uint32_t last =
            (uint32_t)((start + span - 1U) / PE_PERM_PAGE_SIZE);

        for (uint32_t page = first; page <= last; ++page) {
            const uint8_t merged = plan->flags[page] | flags;

            if ((merged & (PE_PERM_WRITE | PE_PERM_EXEC)) ==
                (PE_PERM_WRITE | PE_PERM_EXEC))
                return ERR_BAD_SECTION;

            plan->flags[page] = merged;
        }
    }

    if (entry_rva != 0U) {
        if (entry_rva >= image_size)
            return ERR_BAD_RVA;

        const uint32_t page = entry_rva / PE_PERM_PAGE_SIZE;

        if (!(plan->flags[page] & PE_PERM_EXEC))
            return ERR_BAD_RVA;
    }

    *out = *plan;
    return ERR_OK;
}
