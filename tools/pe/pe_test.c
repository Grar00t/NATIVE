/* Builds PE32 and PE32+ images in memory, checks what the reader reports, then
 * damages them field by field, by truncation and by random bytes. Each input is
 * an exact size heap block, so a sanitizer build sees any read past its end. */
#include "pe.h"

#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FILE_BYTES 0x800u
#define PE_AT 0x80u
#define COFF (PE_AT + 4u)
#define OPT (COFF + 20u)

static int failures;

#define CHECK(x) do { if (!(x)) { ++failures; \
    fprintf(stderr, "pe: line %d: %s\n", __LINE__, #x); } } while (0)

static void w16(uint8_t *f, size_t at, uint16_t v)
{
    f[at] = (uint8_t)v;
    f[at + 1] = (uint8_t)(v >> 8);
}

static void w32(uint8_t *f, size_t at, uint32_t v)
{
    w16(f, at, (uint16_t)v);
    w16(f, at + 2, (uint16_t)(v >> 16));
}

static void w64(uint8_t *f, size_t at, uint64_t v)
{
    w32(f, at, (uint32_t)v);
    w32(f, at + 4, (uint32_t)(v >> 32));
}

/* Two sections: .text at RVA 0x1000 (file 0x200) and .idata at RVA 0x2000
 * (file 0x400, 0x400 bytes) holding the import and relocation tables. */
typedef struct {
    int is_64;
    size_t optional_size, directories, text, data;
} Layout;

static Layout build(uint8_t *f, int is_64)
{
    Layout l = {is_64, is_64 ? 240u : 224u, 0, 0, 0};
    memset(f, 0, FILE_BYTES);
    w16(f, 0, 0x5a4d);
    w32(f, 0x3c, PE_AT);
    w32(f, PE_AT, 0x4550);
    w16(f, COFF, is_64 ? 0x8664 : 0x014c);
    w16(f, COFF + 2, 2);
    w16(f, COFF + 16, (uint16_t)l.optional_size);
    w16(f, COFF + 18, 0x0022);
    w16(f, OPT, is_64 ? 0x20b : 0x10b);
    w32(f, OPT + 16, 0x1010);
    if (is_64) w64(f, OPT + 24, 0x140000000ull);
    else w32(f, OPT + 28, 0x400000);
    w32(f, OPT + 32, 0x1000);
    w32(f, OPT + 36, 0x200);
    w32(f, OPT + 56, 0x3000);
    w32(f, OPT + 60, 0x200);
    w16(f, OPT + 68, 3);
    const size_t fixed = is_64 ? 112u : 96u;
    w32(f, OPT + fixed - 4, 16);
    l.directories = OPT + fixed;
    w32(f, l.directories + 8, 0x2000);      /* import directory */
    w32(f, l.directories + 12, 40);
    w32(f, l.directories + 40, 0x2300);     /* base relocations */
    w32(f, l.directories + 44, 24);

    const size_t table = OPT + l.optional_size;
    l.text = table;
    l.data = table + 40;
    memcpy(f + l.text, ".text", 5);
    w32(f, l.text + 8, 0x180);
    w32(f, l.text + 12, 0x1000);
    w32(f, l.text + 16, 0x200);
    w32(f, l.text + 20, 0x200);
    w32(f, l.text + 36, 0x60000020);
    memcpy(f + l.data, ".idata", 6);
    w32(f, l.data + 8, 0x400);
    w32(f, l.data + 12, 0x2000);
    w32(f, l.data + 16, 0x400);
    w32(f, l.data + 20, 0x400);
    w32(f, l.data + 36, 0xc0000040);

    /* One library: a named symbol and an ordinal. RVA 0x2000 is file 0x400. */
    w32(f, 0x400, 0x2080);      /* lookup table */
    w32(f, 0x400 + 12, 0x2100); /* library name */
    w32(f, 0x400 + 16, 0x20c0); /* address table */
    const size_t width = is_64 ? 8 : 4;
    for (int copy = 0; copy < 2; ++copy) {
        const size_t at = copy ? 0x4c0 : 0x480;
        if (is_64) {
            w64(f, at, 0x2120);
            w64(f, at + width, 0x8000000000000007ull);
        } else {
            w32(f, at, 0x2120);
            w32(f, at + width, 0x80000007u);
        }
    }
    memcpy(f + 0x500, "base.dll", 9);
    w16(f, 0x520, 42);
    memcpy(f + 0x522, "ExitProcess", 12);

    /* Two relocation blocks, one padding entry in the first. */
    const uint16_t type = is_64 ? 10 : 3;
    w32(f, 0x700, 0x1000);
    w32(f, 0x704, 12);
    w16(f, 0x708, (uint16_t)(type << 12 | 0x008));
    w16(f, 0x70a, 0);
    w32(f, 0x70c, 0x2000);
    w32(f, 0x710, 12);
    w16(f, 0x714, (uint16_t)(type << 12 | 0x0c0));
    w16(f, 0x716, (uint16_t)(type << 12 | 0xff8));
    return l;
}

static unsigned char arena_bytes[1u << 23];

static PeStatus parse_exact(const uint8_t *bytes, size_t size, PeImage *image, size_t arena_size)
{
    uint8_t *exact = malloc(size ? size : 1);
    if (!exact) {
        fputs("pe: out of memory\n", stderr);
        exit(1);
    }
    memcpy(exact, bytes, size);
    PeArena arena = {arena_bytes, arena_size, 0};
    const char *error = NULL;
    const PeStatus status = pe_parse(exact, size, &arena, image, &error);
    CHECK(error != NULL);
    CHECK(arena.used <= arena.size);
    if (status != PE_OK) CHECK(!image->sections && !image->imports && !image->relocations);
    free(exact);
    return status;
}

static void valid(int is_64)
{
    uint8_t f[FILE_BYTES];
    PeImage image;
    build(f, is_64);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_OK);
    if (!image.sections) return;
    CHECK(image.is_64 == is_64 && image.machine == (is_64 ? 0x8664 : 0x014c));
    CHECK(image.image_base == (is_64 ? 0x140000000ull : 0x400000ull));
    CHECK(image.entry_rva == 0x1010 && image.image_size == 0x3000 && image.subsystem == 3);
    CHECK(image.section_count == 2 && !strcmp(image.sections[0].name, ".text") &&
          !strcmp(image.sections[1].name, ".idata") && image.sections[1].rva == 0x2000);
    CHECK(image.import_count == 1 && !strcmp(image.imports[0].library, "base.dll") &&
          image.imports[0].address_table_rva == 0x20c0 && image.imports[0].symbol_count == 2);
    if (image.import_count == 1 && image.imports[0].symbol_count == 2) {
        const PeSymbol *s = image.imports[0].symbols;
        CHECK(s[0].name && !strcmp(s[0].name, "ExitProcess") && s[0].hint == 42);
        CHECK(!s[1].name && s[1].ordinal == 7);
    }
    CHECK(image.relocation_count == 3);
    if (image.relocation_count == 3) {
        CHECK(image.relocations[0].rva == 0x1008 && image.relocations[1].rva == 0x20c0);
        CHECK(image.relocations[2].rva == 0x2ff8 &&
              image.relocations[2].type == (is_64 ? 10 : 3));
    }

    /* Without a lookup table the address table is read. */
    w32(f, 0x400, 0);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_OK &&
          image.import_count == 1 && image.imports[0].symbol_count == 2);
    /* No import or relocation directory. */
    const Layout l = build(f, is_64);
    w32(f, l.directories - 4, 0);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_OK &&
          !image.import_count && !image.relocation_count);
}

typedef struct {
    const char *what;
    int from_directory, from_data_section; /* base of the offset */
    size_t at;
    unsigned bytes;
    uint64_t value;
    PeStatus expected;
} Damage;

static void damaged(int is_64)
{
    static const Damage list[] = {
        {"MZ signature", 0, 0, 0, 2, 0x1234, PE_MALFORMED},
        {"PE offset past end", 0, 0, 0x3c, 4, 0xfffffff0u, PE_TRUNCATED},
        {"PE offset near end", 0, 0, 0x3c, 4, FILE_BYTES - 2, PE_TRUNCATED},
        {"PE signature", 0, 0, PE_AT, 4, 0, PE_MALFORMED},
        {"section count", 0, 0, COFF + 2, 2, 97, PE_LIMIT},
        {"optional header size small", 0, 0, COFF + 16, 2, 64, PE_MALFORMED},
        {"optional header size large", 0, 0, COFF + 16, 2, 0xffff, PE_TRUNCATED},
        {"optional magic", 0, 0, OPT, 2, 0x107, PE_MALFORMED},
        {"entry outside image", 0, 0, OPT + 16, 4, 0x3000, PE_MALFORMED},
        {"section alignment zero", 0, 0, OPT + 32, 4, 0, PE_MALFORMED},
        {"file alignment odd", 0, 0, OPT + 36, 4, 0x300, PE_MALFORMED},
        {"file alignment above section", 0, 0, OPT + 36, 4, 0x2000, PE_MALFORMED},
        {"file alignment below 512 with page sections", 0, 0, OPT + 36, 4, 0x100, PE_MALFORMED},
        {"sub-page alignment mismatch", 0, 0, OPT + 32, 4, 0x800, PE_MALFORMED},
        {"image size zero", 0, 0, OPT + 56, 4, 0, PE_MALFORMED},
        {"image size unaligned", 0, 0, OPT + 56, 4, 0x3001, PE_MALFORMED},
        {"header size past file", 0, 0, OPT + 60, 4, 0x1000, PE_MALFORMED},
        {"header size unaligned", 0, 0, OPT + 60, 4, 0x201, PE_MALFORMED},
        {"header size excludes section table", 0, 0, OPT + 60, 4, 0, PE_MALFORMED},
        {"directory count", 1, 0, (size_t)-4, 4, 17, PE_MALFORMED},
        {"import address unmapped", 1, 0, 8, 4, 0x9000, PE_MALFORMED},
        {"import address in a gap", 1, 0, 8, 4, 0x1900, PE_MALFORMED},
        {"import size without address", 1, 0, 8, 4, 0, PE_MALFORMED},
        {"empty import directory", 1, 0, 12, 4, 0, PE_MALFORMED},
        {"import terminator beyond directory", 1, 0, 12, 4, 20, PE_MALFORMED},
        {"import terminator last byte beyond directory", 1, 0, 12, 4, 39, PE_MALFORMED},
        {"import directory beyond section", 1, 0, 12, 4, 0x800, PE_MALFORMED},
        {"import terminator lookup nonzero", 0, 0, 0x414, 4, 0x2080, PE_MALFORMED},
        {"import terminator stamp nonzero", 0, 0, 0x418, 4, 1, PE_MALFORMED},
        {"import terminator forwarder nonzero", 0, 0, 0x41c, 4, 1, PE_MALFORMED},
        {"relocation address unmapped", 1, 0, 40, 4, 0x8000, PE_MALFORMED},
        {"relocation size past section", 1, 0, 44, 4, 0x1000, PE_MALFORMED},
        {"relocation size without address", 1, 0, 40, 4, 0, PE_MALFORMED},
        {"section raw past end", 0, 1, 16, 4, 0x10000, PE_TRUNCATED},
        {"section raw offset past end", 0, 1, 20, 4, 0xfffffff0u, PE_TRUNCATED},
        {"section overlaps", 0, 1, 12, 4, 0x1000, PE_MALFORMED},
        {"section unaligned", 0, 1, 12, 4, 0x2001, PE_MALFORMED},
        {"section beyond image", 0, 1, 8, 4, 0xffffffffu, PE_MALFORMED},
        {"library name unmapped", 0, 0, 0x40c, 4, 0x7fffffffu, PE_MALFORMED},
        {"library name empty", 0, 0, 0x500, 1, 0, PE_MALFORMED},
        {"library name control byte", 0, 0, 0x500, 1, 0x1b, PE_MALFORMED},
        {"address table missing", 0, 0, 0x410, 4, 0, PE_MALFORMED},
        {"address table unmapped with valid lookup", 0, 0, 0x410, 4, 0x5000, PE_MALFORMED},
        {"address table in a gap with valid lookup", 0, 0, 0x410, 4, 0x1900, PE_MALFORMED},
        {"lookup table unmapped", 0, 0, 0x400, 4, 0x5000, PE_MALFORMED},
        {"symbol name unmapped", 0, 0, 0x480, 4, 0x6000, PE_MALFORMED},
        {"relocation block too small", 0, 0, 0x704, 4, 6, PE_MALFORMED},
        {"relocation block zero", 0, 0, 0x704, 4, 0, PE_MALFORMED},
        {"relocation block odd", 0, 0, 0x704, 4, 11, PE_MALFORMED},
        {"relocation block too large", 0, 0, 0x704, 4, 0x1000, PE_MALFORMED},
        {"relocation page unaligned", 0, 0, 0x700, 4, 0x1001, PE_MALFORMED},
        {"relocation type", 0, 0, 0x708, 2, 0x5008, PE_MALFORMED},
        {"relocation outside image", 0, 0, 0x70c, 4, 0x3000, PE_MALFORMED},
    };
    for (size_t i = 0; i < sizeof list / sizeof *list; ++i) {
        uint8_t f[FILE_BYTES];
        PeImage image;
        const Layout l = build(f, is_64);
        const Damage *d = &list[i];
        const size_t base = d->from_directory ? l.directories : d->from_data_section ? l.data : 0;
        const size_t at = base + d->at; /* (size_t)-4 steps back to the count */
        for (unsigned k = 0; k < d->bytes; ++k) f[at + k] = (uint8_t)(d->value >> (8 * k));
        const PeStatus status = parse_exact(f, sizeof f, &image, sizeof arena_bytes);
        if (status != d->expected) {
            fprintf(stderr, "pe: %s (%d bit): status %d, expected %d\n", d->what,
                    is_64 ? 64 : 32, status, d->expected);
            ++failures;
        }
    }

    uint8_t f[FILE_BYTES];
    PeImage image;
    /* Reserved bits in an ordinal entry. */
    const Layout l = build(f, is_64);
    if (is_64) w64(f, 0x488, 0x8000000100000007ull);
    else w32(f, 0x484, 0x80010007u);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_MALFORMED);
    /* A name that runs to the end of its section without a terminator. */
    build(f, is_64);
    memset(f + 0x6f0, 'a', 0x800 - 0x6f0);
    w32(f, 0x40c, 0x22f0);
    w32(f, l.directories + 40, 0);
    w32(f, l.directories + 44, 0);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_MALFORMED);
    /* Lookup entries that never end inside the section. */
    build(f, is_64);
    memset(f + 0x780, 0x01, 0x80);
    w32(f, 0x400, 0x2380);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) != PE_OK);
}

static void import_and_alignment_boundaries(int is_64)
{
    uint8_t f[FILE_BYTES];
    PeImage image;
    const size_t width = is_64 ? 8u : 4u;
    const Layout l = build(f, is_64);

    /* Malformed raw alignment must fail even when import data is unaffected. */
    w32(f, l.text + 16, 0x201);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_MALFORMED);
    build(f, is_64);
    w32(f, l.text + 20, 0x201);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_MALFORMED);

    /* The last IAT terminator may end exactly at the backed section end. */
    build(f, is_64);
    const uint32_t address_rva = 0x2400u - (uint32_t)(3u * width);
    memcpy(f + FILE_BYTES - 3u * width, f + 0x4c0, 3u * width);
    w32(f, 0x410, address_rva);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_OK);
    w32(f, 0x410, address_rva + 1u);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_MALFORMED);

    build(f, is_64);
    f[0x4c0 + 2u * width] = 1u;
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_MALFORMED);

    /* Binding changes IAT addresses, not the separate import lookup table. */
    build(f, is_64);
    w32(f, 0x404, 1u);
    if (is_64) {
        w64(f, 0x4c0, UINT64_C(0x1234000033333333));
        w64(f, 0x4c8, UINT64_C(0x1234000044444444));
    } else {
        w32(f, 0x4c0, 0x76761111u);
        w32(f, 0x4c4, 0x76762222u);
    }
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_OK);
    CHECK(image.import_count == 1u && image.imports[0].symbol_count == 2u);

    /* Valid low-alignment x86 images keep file offsets equal to RVAs. */
    build(f, is_64);
    w32(f, OPT + 16, 0x210);
    w32(f, OPT + 32, 0x100);
    w32(f, OPT + 36, 0x100);
    w32(f, OPT + 56, FILE_BYTES);
    w32(f, l.directories - 4, 0);
    w32(f, l.text + 12, 0x200);
    w32(f, l.data + 12, 0x400);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_OK);
    CHECK(image.section_count == 2u && image.section_alignment == 0x100u);
    /* File alignment alone is insufficient below the x86 page size. */
    w32(f, l.text + 20, 0x300);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_MALFORMED);
}

/* Adjacent RVA sections may have a gap between their raw file ranges. */
static Layout build_adjacent_sections(uint8_t *f, int is_64, uint32_t data_at)
{
    uint8_t base[FILE_BYTES];
    const Layout l = build(base, is_64);
    memset(f, 0, 0x1800);
    memcpy(f, base, 0x400);
    memcpy(f + data_at, base + 0x400, 0x400);
    w32(f, l.text + 8, 0x1000);
    w32(f, l.text + 16, 0x1000);
    w32(f, l.data + 20, data_at);
    return l;
}

static void import_section_boundaries(int is_64)
{
    uint8_t f[0x1800];
    PeImage image;
    const unsigned width = is_64 ? 8u : 4u;
    for (uint32_t disjoint = 0; disjoint <= 1u; ++disjoint) {
        const uint32_t data_at = 0x1200u + disjoint * 0x200u;
        const size_t size = (size_t)data_at + 0x400u;

        for (unsigned split = 0; split < 2u; ++split) {
            const Layout l = build_adjacent_sections(f, is_64, data_at);
            uint8_t descriptor[20];
            const unsigned before = split ? 10u : 20u;
            memcpy(descriptor, f + data_at, sizeof descriptor);
            memset(f + data_at, 0, 40u - before);
            memcpy(f + 0x1200u - before, descriptor, before);
            memcpy(f + data_at, descriptor + before, 20u - before);
            w32(f, l.directories + 8, 0x2000u - before);
            CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == PE_OK);
            CHECK(image.import_count == 1u && image.imports[0].symbol_count == 2u);

            /* A gap in RVA space is different from a gap in file offsets. */
            w32(f, l.data + 12, 0x3000);
            w32(f, OPT + 56, 0x4000);
            CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == PE_MALFORMED);
            w32(f, l.data + 12, 0x2000);
            w32(f, OPT + 56, 0x3000);
            /* The first section's zero-filled tail is not file backed. */
            w32(f, l.text + 16, 0xe00);
            CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == PE_MALFORMED);
            w32(f, l.text + 16, 0x1000);
            CHECK(parse_exact(f, size - 1u, &image, sizeof arena_bytes) == PE_TRUNCATED);
        }

        for (unsigned split = 0; split < 2u; ++split) {
            for (unsigned fallback = 0; fallback < 2u; ++fallback) {
                const Layout l = build_adjacent_sections(f, is_64, data_at);
                uint8_t descriptor[20], table[24];
                const unsigned bytes = 3u * width;
                /* Split either before the terminator or inside its last word. */
                const unsigned before = split ? bytes - 1u : 2u * width;
                memcpy(descriptor, f + data_at, sizeof descriptor);
                memcpy(table, f + data_at + 0xc0u, bytes);
                memset(f + data_at, 0, 0x80);
                memcpy(f + data_at + 0x40u, descriptor, sizeof descriptor);
                memcpy(f + 0x1200u - before, table, before);
                memcpy(f + data_at, table + before, bytes - before);
                w32(f, l.directories + 8, 0x2040);
                w32(f, data_at + 0x50u, 0x2000u - before);
                if (fallback) w32(f, data_at + 0x40u, 0);
                CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == PE_OK);
                CHECK(image.import_count == 1u && image.imports[0].symbol_count == 2u);

                w32(f, l.text + 16, 0xe00);
                CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == PE_MALFORMED);
                w32(f, l.text + 16, 0x1000);
                CHECK(parse_exact(f, size - 1u, &image, sizeof arena_bytes) == PE_TRUNCATED);
                f[data_at + bytes - before - 1u] = 1u;
                CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == PE_MALFORMED);
            }
        }
    }
}

static void truncation_and_memory(int is_64)
{
    uint8_t f[FILE_BYTES];
    PeImage image;
    build(f, is_64);
    for (size_t size = 0; size < FILE_BYTES; ++size)
        CHECK(parse_exact(f, size, &image, sizeof arena_bytes) != PE_OK);
    size_t first_success = 0;
    for (size_t arena = 0; arena <= 4096; ++arena) {
        const PeStatus status = parse_exact(f, sizeof f, &image, arena);
        if (status == PE_OK && !first_success) first_success = arena;
        CHECK(status == (first_success ? PE_OK : PE_NO_MEMORY));
    }
    CHECK(first_success > 0);

    /* Empty arrays are allocations too: a library without symbols, then a
     * relocation block of padding only, with the arena ending at every byte. */
    const Layout l = build(f, is_64);
    w32(f, 0x480, 0);
    w32(f, 0x4c0, 0);
    if (is_64) w32(f, 0x484, 0);
    if (is_64) w32(f, 0x4c4, 0);
    w32(f, l.directories + 44, 12);
    w16(f, 0x708, 0);
    first_success = 0;
    for (size_t arena = 0; arena <= 4096; ++arena) {
        const PeStatus status = parse_exact(f, sizeof f, &image, arena);
        if (status == PE_OK && !first_success) first_success = arena;
        CHECK(status == (first_success ? PE_OK : PE_NO_MEMORY));
    }
    CHECK(first_success > 0);
    CHECK(parse_exact(f, sizeof f, &image, 4096) == PE_OK && image.import_count == 1 &&
          !image.imports[0].symbol_count && !image.relocation_count);
}

/* Failed parses must not consume the caller's arena or invalidate earlier
 * successful outputs, even when the base and initial watermark are unaligned. */
static void arena_rollback(int is_64)
{
    uint8_t valid_bytes[FILE_BYTES], bad[FILE_BYTES];
    unsigned char storage[1024], saved[1024];
    PeImage previous, image, zero;
    const char *error;
    memset(&zero, 0, sizeof zero);
    const Layout l = build(valid_bytes, is_64);

    for (unsigned mode = 0; mode < 4u; ++mode) {
        memset(storage, 0xa5, sizeof storage);
        PeArena arena = {storage + 1, sizeof storage - 1u, 3u};
        CHECK(pe_parse(valid_bytes, sizeof valid_bytes, &arena, &previous, &error) == PE_OK);
        if (!previous.sections || !previous.imports) return;
        const size_t watermark = arena.used;
        memcpy(saved, arena.base, watermark);
        memcpy(bad, valid_bytes, sizeof bad);
        PeStatus expected = PE_MALFORMED;
        switch (mode) {
        case 0: /* Fail after all import allocations, in the relocation reader. */
            w32(bad, 0x704, 6);
            break;
        case 1: /* Fail after allocating the section array. */
            w32(bad, l.data + 20u, 0xfffffff0u);
            expected = PE_TRUNCATED;
            break;
        case 2: /* Fail after section allocation, before import allocation. */
            arena.size = watermark + 2u * sizeof(PeSection) + 8u;
            expected = PE_NO_MEMORY;
            break;
        case 3: /* Fail after the section and import arrays were allocated. */
            memset(bad + 0x500, 'a', PE_MAX_NAME + 1u);
            expected = PE_LIMIT;
            break;
        }
        const unsigned rounds = mode == 0u ? 4096u : 1u;
        for (unsigned i = 0; i < rounds; ++i) {
            memset(&image, 0xa5, sizeof image);
            const PeStatus status = pe_parse(bad, sizeof bad, &arena, &image, &error);
            CHECK(status == expected);
            CHECK(error && strcmp(error, "no error") != 0);
            CHECK(memcmp(&image, &zero, sizeof image) == 0);
            CHECK(memcmp(arena.base, saved, watermark) == 0);
            if (arena.used != watermark) {
                fprintf(stderr, "arena rollback: PE%s mode=%u before=%zu after=%zu\n",
                        is_64 ? "32+" : "32", mode, watermark, arena.used);
                CHECK(arena.used == watermark);
                break;
            }
            if (status != expected) break;
        }
        arena.size = sizeof storage - 1u;
        CHECK(pe_parse(valid_bytes, sizeof valid_bytes, &arena, &image, &error) == PE_OK);
        CHECK(arena.used > watermark);
        CHECK(memcmp(arena.base, saved, watermark) == 0);
        CHECK(!strcmp(previous.imports[0].library, "base.dll"));
    }
}

/* The arena base may have any alignment; the returned arrays must not. */
static void unaligned_arena(int is_64)
{
    uint8_t f[FILE_BYTES];
    build(f, is_64);
    for (size_t shift = 0; shift < 64; ++shift) {
        PeArena arena = {arena_bytes + shift, 4096, 0};
        PeImage image;
        const char *error;
        CHECK(pe_parse(f, sizeof f, &arena, &image, &error) == PE_OK);
        if (!image.sections) continue;
        CHECK((uintptr_t)image.sections % 64u == 0);
        CHECK((uintptr_t)image.imports % 64u == 0);
        CHECK((uintptr_t)image.imports[0].symbols % 64u == 0);
        CHECK((uintptr_t)image.relocations % 64u == 0);
        CHECK((uintptr_t)image.imports[0].library % 64u == 0);
        CHECK((uintptr_t)image.imports[0].symbols[0].name % 64u == 0);
    }
}

/* File bytes past a section's virtual size are not part of the loaded image,
 * and a relocation may not patch past the end of the image. */
static void section_bounds(int is_64)
{
    uint8_t f[FILE_BYTES];
    PeImage image;
    Layout l = build(f, is_64);
    w32(f, l.data + 8, 0x100);  /* keeps the descriptors, drops the names */
    w32(f, l.directories + 40, 0);
    w32(f, l.directories + 44, 0);
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_MALFORMED);

    build(f, is_64);
    w16(f, 0x716, (uint16_t)(is_64 ? 10u << 12 | 0xff9u : 3u << 12 | 0xffdu));
    CHECK(parse_exact(f, sizeof f, &image, sizeof arena_bytes) == PE_MALFORMED);
}

/* The test image with its second section grown to `bytes` zero bytes. */
static uint8_t *grown(int is_64, uint32_t bytes, size_t *size, Layout *l)
{
    *size = 0x400u + (size_t)bytes;
    uint8_t *f = calloc(*size, 1);
    if (!f) {
        fputs("pe: out of memory\n", stderr);
        exit(1);
    }
    uint8_t head[FILE_BYTES];
    *l = build(head, is_64);
    memcpy(f, head, 0x400);
    w32(f, l->data + 8, bytes);
    w32(f, l->data + 16, bytes);
    w32(f, OPT + 56, 0x2000u + ((bytes + 0xfffu) & ~0xfffu));
    w32(f, l->directories + 8, 0);
    w32(f, l->directories + 12, 0);
    w32(f, l->directories + 40, 0);
    w32(f, l->directories + 44, 0);
    return f;
}

/* Each count limit accepts its maximum and rejects one more. File offset
 * 0x400 is RVA 0x2000. */
static void limits(int is_64)
{
    Layout l;
    size_t size;
    PeImage image;
    const size_t width = is_64 ? 8 : 4;

    for (uint32_t extra = 0; extra <= 1; ++extra) {
        const uint32_t count = PE_MAX_IMPORT_LIBRARIES + extra;
        uint8_t *f = grown(is_64, 0x6000, &size, &l);
        for (uint32_t i = 0; i < count; ++i) {
            w32(f, 0x400 + i * 20u + 12, 0x7800);     /* name */
            w32(f, 0x400 + i * 20u + 16, 0x7900);     /* empty address table */
        }
        memcpy(f + 0x400 + 0x5800, "base.dll", 9);
        w32(f, l.directories + 8, 0x2000);
        w32(f, l.directories + 12, (count + 1u) * 20u);
        CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == (extra ? PE_LIMIT : PE_OK));
        if (!extra) CHECK(image.import_count == count);
        free(f);
    }

    for (uint32_t extra = 0; extra <= 1; ++extra) {
        const uint32_t count = PE_MAX_SYMBOLS + extra;
        uint8_t *f = grown(is_64, 0x90000, &size, &l);
        w32(f, 0x400 + 12, 0x2080);
        w32(f, 0x400 + 16, 0x2100);
        memcpy(f + 0x480, "base.dll", 9);
        for (uint32_t i = 0; i < count; ++i) {
            const size_t at = 0x500 + i * width;
            if (is_64) w64(f, at, 0x8000000000000001ull);
            else w32(f, at, 0x80000001u);
        }
        w32(f, l.directories + 8, 0x2000);
        w32(f, l.directories + 12, 40);
        CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == (extra ? PE_LIMIT : PE_OK));
        if (!extra) CHECK(image.import_count == 1 && image.imports[0].symbol_count == count);
        free(f);
    }

    for (uint32_t extra = 0; extra <= 1; ++extra) {
        const uint32_t count = PE_MAX_RELOCATIONS + extra;
        const uint32_t block = 8u + ((count + 1u) & ~1u) * 2u; /* padded to four bytes */
        uint8_t *f = grown(is_64, 0x81000, &size, &l);
        w32(f, 0x400, 0x1000);
        w32(f, 0x404, block);
        for (uint32_t i = 0; i < count; ++i)
            w16(f, 0x408 + i * 2u, (uint16_t)((is_64 ? 10u : 3u) << 12));
        w32(f, l.directories + 40, 0x2000);
        w32(f, l.directories + 44, block);
        CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == (extra ? PE_LIMIT : PE_OK));
        if (!extra) CHECK(image.relocation_count == count);
        free(f);
    }

    for (uint32_t extra = 0; extra <= 1; ++extra) {
        uint8_t *f = grown(is_64, 0x1000, &size, &l);
        w32(f, 0x400 + 12, 0x2100);
        w32(f, 0x400 + 16, 0x2080);
        memset(f + 0x500, 'a', PE_MAX_NAME + extra);
        w32(f, l.directories + 8, 0x2000);
        w32(f, l.directories + 12, 40);
        CHECK(parse_exact(f, size, &image, sizeof arena_bytes) == (extra ? PE_LIMIT : PE_OK));
        free(f);
    }
}

static void random_damage(int is_64)
{
    uint64_t state = UINT64_C(88172645463325252) + (is_64 ? 1u : 0u);
    unsigned long accepted = 0;
    for (int round = 0; round < 100000; ++round) {
        uint8_t f[FILE_BYTES];
        PeImage image;
        build(f, is_64);
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        const unsigned changes = 1 + (unsigned)(state % 8);
        for (unsigned k = 0; k < changes; ++k) {
            state ^= state << 13; state ^= state >> 7; state ^= state << 17;
            /* Mostly the headers and tables, where the fields are. */
            const size_t region = state % 4 == 0 ? FILE_BYTES : 0x200;
            const size_t start = state % 4 == 1 ? 0x400 : state % 4 == 2 ? 0x700 : 0;
            const size_t length = start == 0x700 ? 0x20 : start == 0x400 ? 0x140 : region;
            const size_t at = start + (size_t)((state >> 8) % length);
            const unsigned kind = (unsigned)((state >> 40) % 4);
            if (kind == 0) f[at] ^= (uint8_t)(1u << ((state >> 48) % 8));
            else if (kind == 1) f[at] = (uint8_t)(state >> 48);
            else if (kind == 2) f[at] = 0xff;
            else if (at + 4 <= FILE_BYTES)
                w32(f, at, (uint32_t)((state >> 20) % 0x4000));
        }
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        const size_t size = state % 8 ? FILE_BYTES : (size_t)(state % FILE_BYTES);
        if (parse_exact(f, size, &image, sizeof arena_bytes) != PE_OK) continue;
        ++accepted;
        for (size_t i = 0; i < image.import_count; ++i) {
            CHECK(strlen(image.imports[i].library) <= PE_MAX_NAME);
            for (size_t k = 0; k < image.imports[i].symbol_count; ++k)
                if (image.imports[i].symbols[k].name)
                    CHECK(strlen(image.imports[i].symbols[k].name) <= PE_MAX_NAME);
        }
        for (size_t i = 0; i < image.relocation_count; ++i)
            CHECK(image.relocations[i].rva < image.image_size);
    }
    CHECK(accepted > 0 && accepted < 100000);
}

/* `pe_test --image 32|64 FILE` saves a generated image for the peinfo test. */
static int save_image(int is_64, const char *path)
{
    uint8_t f[FILE_BYTES];
    build(f, is_64);
    FILE *out = fopen(path, "wb");
    if (!out) {
        perror(path);
        return 1;
    }
    const int short_write = fwrite(f, 1, sizeof f, out) != sizeof f;
    if (fclose(out) || short_write) {
        perror(path);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "--image"))
        return save_image(!strcmp(argv[2], "64"), argv[3]);
    for (int is_64 = 0; is_64 <= 1; ++is_64) {
        valid(is_64);
        damaged(is_64);
        import_and_alignment_boundaries(is_64);
        import_section_boundaries(is_64);
        truncation_and_memory(is_64);
        arena_rollback(is_64);
        unaligned_arena(is_64);
        section_bounds(is_64);
        limits(is_64);
        random_damage(is_64);
    }
    if (failures) {
        fprintf(stderr, "PE_TEST=FAIL failures=%d\n", failures);
        return 1;
    }
    puts("PE_TEST=PASS formats=2 random_inputs=200000");
    return 0;
}
