/* peinfo FILE: print the headers, sections, imports and base relocations of a
 * PE/COFF image. */
#include "pe.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#define MAX_FILE ((size_t)64 * 1024 * 1024)
#define ARENA_BYTES ((size_t)32 * 1024 * 1024)

int main(int argc, char **argv)
{
    if (argc != 2) {
        fputs("usage: peinfo FILE\n", stderr);
        return 64;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 66;
    }
    uint8_t *data = malloc(MAX_FILE + 1u);
    PeArena arena = {malloc(ARENA_BYTES), ARENA_BYTES, 0};
    int status = 70;
    if (!data || !arena.base) {
        fputs("peinfo: out of memory\n", stderr);
        goto done;
    }
    const size_t size = fread(data, 1, MAX_FILE + 1u, f);
    if (ferror(f)) {
        perror(argv[1]);
        status = 74;
        goto done;
    }
    if (size > MAX_FILE) {
        fputs("peinfo: file is larger than 64 MiB\n", stderr);
        status = 65;
        goto done;
    }
    PeImage image;
    const char *error;
    if (pe_parse(data, size, &arena, &image, &error) != PE_OK) {
        fprintf(stderr, "peinfo: %s\n", error);
        status = 65;
        goto done;
    }
    printf("format %s machine 0x%04x subsystem %u characteristics 0x%04x\n",
           image.is_64 ? "PE32+" : "PE32", image.machine, image.subsystem,
           image.characteristics);
    printf("image base 0x%" PRIx64 " entry 0x%" PRIx32 " size 0x%" PRIx32
           " alignment 0x%" PRIx32 "/0x%" PRIx32 "\n", image.image_base, image.entry_rva,
           image.image_size, image.section_alignment, image.file_alignment);
    printf("sections %zu\n", image.section_count);
    for (size_t i = 0; i < image.section_count; ++i) {
        const PeSection *s = &image.sections[i];
        printf("  %-8s rva 0x%08" PRIx32 " vsize 0x%08" PRIx32 " raw 0x%08" PRIx32
               " at 0x%08" PRIx32 " flags 0x%08" PRIx32 "\n", s->name, s->rva, s->virtual_size,
               s->raw_size, s->raw_offset, s->characteristics);
    }
    printf("import libraries %zu\n", image.import_count);
    for (size_t i = 0; i < image.import_count; ++i) {
        const PeImport *lib = &image.imports[i];
        printf("  %s address table 0x%08" PRIx32 " symbols %zu\n", lib->library,
               lib->address_table_rva, lib->symbol_count);
        for (size_t k = 0; k < lib->symbol_count; ++k) {
            if (lib->symbols[k].name)
                printf("    %s hint %u\n", lib->symbols[k].name, lib->symbols[k].hint);
            else
                printf("    ordinal %u\n", lib->symbols[k].ordinal);
        }
    }
    printf("relocations %zu\n", image.relocation_count);
    for (size_t i = 0; i < image.relocation_count; ++i)
        printf("  0x%08" PRIx32 " %s\n", image.relocations[i].rva,
               image.relocations[i].type == 10 ? "DIR64" : "HIGHLOW");
    status = fflush(stdout) || ferror(stdout) ? 74 : 0;
done:
    free(arena.base);
    free(data);
    if (fclose(f) && !status) status = 74;
    return status;
}
