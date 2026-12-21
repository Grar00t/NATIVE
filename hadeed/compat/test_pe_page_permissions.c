#include "pe_page_permissions.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "PE_PERMISSIONS_FAIL line=%d\n", __LINE__); \
        return 1; \
    } \
} while (0)

int main(void)
{
    pe_permission_plan_t plan;

    image_section_header_t sections[3];
    memset(sections, 0, sizeof(sections));

    sections[0].virtual_address = 0x1000;
    sections[0].virtual_size = 0x1000;
    sections[0].characteristics =
        IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;

    sections[1].virtual_address = 0x2000;
    sections[1].virtual_size = 0x1000;
    sections[1].characteristics =
        IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;

    sections[2].virtual_address = 0x3000;
    sections[2].virtual_size = 0x1000;
    sections[2].characteristics = IMAGE_SCN_MEM_READ;

    CHECK(pe_plan_permissions(
        sections, 3, 0x4000, 0x200, 0x1000, &plan
    ) == ERR_OK);

    CHECK(plan.flags[0] == PE_PERM_READ);
    CHECK(plan.flags[1] == (PE_PERM_READ | PE_PERM_EXEC));
    CHECK(plan.flags[2] == (PE_PERM_READ | PE_PERM_WRITE));
    CHECK(plan.flags[3] == PE_PERM_READ);

    /* Reject explicit RWX. */
    sections[0].characteristics |= IMAGE_SCN_MEM_WRITE;

    CHECK(pe_plan_permissions(
        sections, 3, 0x4000, 0x200, 0x1000, &plan
    ) == ERR_BAD_SECTION);

    sections[0].characteristics &= ~IMAGE_SCN_MEM_WRITE;

    /* Reject entry point in data. */
    CHECK(pe_plan_permissions(
        sections, 3, 0x4000, 0x200, 0x2000, &plan
    ) == ERR_BAD_RVA);

    /* Reject out-of-range section. */
    sections[2].virtual_address = 0x5000;

    CHECK(pe_plan_permissions(
        sections, 3, 0x4000, 0x200, 0x1000, &plan
    ) == ERR_BAD_SECTION);


    /* Restore a valid section. */
    sections[2].virtual_address = 0x3000;

    /* Reject overlapping virtual sections. */
    sections[1].virtual_address = 0x1800;

    CHECK(pe_plan_permissions(
        sections, 3, 0x4000, 0x200, 0x1000, &plan
    ) == ERR_BAD_SECTION);

    sections[1].virtual_address = 0x2000;

    /* Shared-page W^X: distinct ranges occupying the same page. */
    sections[0].virtual_size = 0x800;
    sections[1].virtual_address = 0x1800;
    sections[1].virtual_size = 0x800;

    CHECK(pe_plan_permissions(
        sections, 3, 0x4000, 0x200, 0x1000, &plan
    ) == ERR_BAD_SECTION);

    sections[0].virtual_size = 0x1000;
    sections[1].virtual_address = 0x2000;
    sections[1].virtual_size = 0x1000;

    /* Atomic failure: caller output remains unchanged. */
    memset(&plan, 0xA5, sizeof(plan));

    sections[0].characteristics |= IMAGE_SCN_MEM_WRITE;

    CHECK(pe_plan_permissions(
        sections, 3, 0x4000, 0x200, 0x1000, &plan
    ) == ERR_BAD_SECTION);

    const unsigned char *bytes =
        (const unsigned char *)&plan;

    for (size_t i = 0; i < sizeof(plan); ++i)
        CHECK(bytes[i] == 0xA5);


    /* Reset the section table. */
    memset(sections, 0, sizeof(sections));

    sections[0].virtual_address = 0x1000;
    sections[0].virtual_size = 0x1000;
    sections[0].characteristics =
        IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;

    /* Maximum supported image: exactly 512 pages. */
    CHECK(pe_plan_permissions(
        sections, 1, 0x200000, 0x200, 0x1000, &plan
    ) == ERR_OK);

    CHECK(plan.count == PE_PERM_MAX_PAGES);

    /* One byte beyond the maximum image size. */
    CHECK(pe_plan_permissions(
        sections, 1, 0x200001, 0x200, 0x1000, &plan
    ) == ERR_BAD_SECTION);

    /* Header size must be smaller than image size. */
    CHECK(pe_plan_permissions(
        sections, 1, 0x4000, 0x4000, 0x1000, &plan
    ) == ERR_BAD_SECTION);

    /* Section overlapping headers. */
    sections[0].virtual_address = 0x100;

    CHECK(pe_plan_permissions(
        sections, 1, 0x4000, 0x200, 0x100, &plan
    ) == ERR_BAD_SECTION);

    /* Section extending beyond image boundary. */
    sections[0].virtual_address = 0x3000;
    sections[0].virtual_size = 0x2000;

    CHECK(pe_plan_permissions(
        sections, 1, 0x4000, 0x200, 0x3000, &plan
    ) == ERR_BAD_SECTION);

    /* Zero-sized section: no pages should be granted. */
    sections[0].virtual_address = 0x1000;
    sections[0].virtual_size = 0;
    sections[0].size_of_raw_data = 0;

    CHECK(pe_plan_permissions(
        sections, 1, 0x4000, 0x200, 0, &plan
    ) == ERR_OK);

    CHECK(plan.flags[1] == 0);

    /* Null output must be rejected. */
    CHECK(pe_plan_permissions(
        sections, 1, 0x4000, 0x200, 0, NULL
    ) == ERR_INVALID_ARG);

    puts("PE_PAGE_PERMISSIONS_TEST=PASS");
    return 0;
}
