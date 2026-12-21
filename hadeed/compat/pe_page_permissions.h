#ifndef HADEED_PE_PAGE_PERMISSIONS_H
#define HADEED_PE_PAGE_PERMISSIONS_H

#include "pe_loader.h"

/*
 * Plan per-page permissions for an image. Headers are read-only; section
 * flags merge per page. Rejects RWX sections, shared-page W+X, overlapping
 * or out-of-image sections, images over PE_PERM_MAX_PAGES pages, and an
 * entry point outside an executable page. *out is written only on success.
 */
int pe_plan_permissions(
    const image_section_header_t *sections,
    uint16_t section_count,
    uint32_t image_size,
    uint32_t header_size,
    uint32_t entry_rva,
    pe_permission_plan_t *out
);

#endif
