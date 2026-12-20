/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 *
 * Host tool: rasterize chosen code points from TrueType fonts with FreeType
 * into 4-bit glyph tables for the desktop. It never runs in the kernel.
 *
 * usage: atlas SPEC OUTPUT.h [--coverage COVERAGE.tsv]
 * SPEC lines:
 *   face NAME PIXELS            starts a face; faces are used by name
 *   font PATH FIRST-LAST...     adds the code points the font maps in these
 *                               hexadecimal ranges; an earlier font wins
 */
#include <ft2build.h>
#include FT_FREETYPE_H

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FACES 8
#define MAX_GLYPHS 4096
#define MAX_BITS (512u * 1024u)

typedef struct {
    unsigned long code;
    int advance, left, top, width, height;
    size_t offset;
} Glyph;

typedef struct {
    char name[32];
    int pixels, ascent, descent;
    Glyph glyphs[MAX_GLYPHS];
    int count;
} Face;

static Face faces[MAX_FACES];
static int face_count;
static unsigned char bits[MAX_BITS];
static size_t bit_count;

static void fail(const char *what, const char *detail)
{
    fprintf(stderr, "atlas: %s%s%s\n", what, detail ? ": " : "", detail ? detail : "");
    exit(1);
}

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int known(const Face *face, unsigned long code)
{
    for (int i = 0; i < face->count; ++i)
        if (face->glyphs[i].code == code) return 1;
    return 0;
}

static void add_glyph(Face *face, FT_Face font, unsigned long code, FT_UInt index)
{
    if (FT_Load_Glyph(font, index, FT_LOAD_NO_HINTING) ||
        FT_Render_Glyph(font->glyph, FT_RENDER_MODE_NORMAL))
        fail("cannot render a glyph", font->family_name);
    const FT_GlyphSlot slot = font->glyph;
    const FT_Bitmap *map = &slot->bitmap;
    if (face->count == MAX_GLYPHS) fail("too many glyphs", face->name);
    if (map->width > 255 || map->rows > 255 || slot->bitmap_left < -128 ||
        slot->bitmap_left > 127 || slot->bitmap_top < -128 || slot->bitmap_top > 127)
        fail("glyph does not fit the record", face->name);
    const long advance = (slot->advance.x + 32) >> 6;
    if (advance < 0 || advance > 255) fail("advance does not fit the record", face->name);

    Glyph *g = &face->glyphs[face->count++];
    g->code = code;
    g->advance = (int)advance;
    g->left = slot->bitmap_left;
    g->top = slot->bitmap_top;
    g->width = (int)map->width;
    g->height = (int)map->rows;
    g->offset = bit_count;
    const size_t pixels = (size_t)map->width * map->rows;
    if (bit_count + (pixels + 1) / 2 > MAX_BITS) fail("glyph data too large", NULL);
    /* Continuous row-major stream, earlier pixel in the high nibble. */
    for (size_t i = 0; i < pixels; ++i) {
        const unsigned char *row = map->buffer + (long)(i / map->width) * map->pitch;
        const unsigned alpha = (row[i % map->width] * 15u + 127u) / 255u;
        if (i & 1u) bits[bit_count++] |= (unsigned char)alpha;
        else bits[bit_count] = (unsigned char)(alpha << 4);
    }
    if (pixels & 1u) ++bit_count;
}

static int by_code(const void *a, const void *b)
{
    const unsigned long x = ((const Glyph *)a)->code, y = ((const Glyph *)b)->code;
    return x < y ? -1 : x > y;
}

static void read_spec(FT_Library library, const char *path, FILE *coverage)
{
    FILE *spec = fopen(path, "r");
    if (!spec) fail(path, strerror(errno));
    char line[1024];
    while (fgets(line, sizeof line, spec)) {
        char *word = strtok(line, " \t\r\n");
        if (!word || word[0] == '#') continue;
        if (!strcmp(word, "face")) {
            const char *name = strtok(NULL, " \t\r\n"), *size = strtok(NULL, " \t\r\n");
            if (!name || !size || face_count == MAX_FACES || strlen(name) >= 32)
                fail("bad face line", name);
            Face *face = &faces[face_count++];
            memcpy(face->name, name, strlen(name) + 1);
            face->pixels = atoi(size);
            if (face->pixels < 8 || face->pixels > 64) fail("bad pixel size", size);
            continue;
        }
        if (strcmp(word, "font") || !face_count) fail("unexpected line", word);
        const char *file = strtok(NULL, " \t\r\n");
        if (!file) fail("font line without a path", NULL);
        Face *face = &faces[face_count - 1];
        FT_Face font;
        if (FT_New_Face(library, file, 0, &font) ||
            FT_Set_Pixel_Sizes(font, 0, (FT_UInt)face->pixels))
            fail("cannot open font", file);
        const int ascent = (int)((font->size->metrics.ascender + 63) >> 6);
        const int descent = (int)((-font->size->metrics.descender + 63) >> 6);
        if (ascent > face->ascent) face->ascent = ascent;
        if (descent > face->descent) face->descent = descent;
        char *range;
        int ranges = 0;
        while ((range = strtok(NULL, " \t\r\n")) != NULL) {
            char *dash;
            const unsigned long first = strtoul(range, &dash, 16);
            if (*dash != '-') fail("range must be FIRST-LAST", range);
            char *end;
            const unsigned long last = strtoul(dash + 1, &end, 16);
            if (*end || last < first || last > 0x10ffff) fail("bad range", range);
            ++ranges;
            unsigned long added = 0;
            for (unsigned long code = first; code <= last; ++code) {
                const FT_UInt index = FT_Get_Char_Index(font, code);
                if (!index || known(face, code)) continue;
                add_glyph(face, font, code, index);
                ++added;
            }
            if (coverage)
                fprintf(coverage, "%s\t%d\t%s\t%04lX\t%04lX\t%lu\n", face->name, face->pixels,
                        base_name(file), first, last, added);
        }
        if (!ranges) fail("font line without ranges", file);
        FT_Done_Face(font);
    }
    if (ferror(spec) || fclose(spec)) fail("cannot read", path);
    if (!face_count) fail("no faces in", path);
}

static void write_header(const char *path)
{
    FILE *out = fopen(path, "w");
    if (!out) fail(path, strerror(errno));
    int major, minor, patch;
    FT_Library probe;
    if (FT_Init_FreeType(&probe)) fail("FreeType initialization", NULL);
    FT_Library_Version(probe, &major, &minor, &patch);
    FT_Done_FreeType(probe);
    fprintf(out, "/* Generated by desktop/text/atlas.c with FreeType %d.%d.%d.\n"
            " * Glyphs of fonts under the SIL Open Font License 1.1; see\n"
            " * desktop/third_party/fonts. */\n"
            "#ifndef HADEED_ATLAS_H\n#define HADEED_ATLAS_H\n\n"
            "#include \"text.h\"\n\n", major, minor, patch);
    fprintf(out, "static const unsigned char atlas_alpha4[%zu] = {", bit_count);
    for (size_t i = 0; i < bit_count; ++i)
        fprintf(out, "%s%u,", i % 20 ? "" : "\n    ", bits[i]);
    fprintf(out, "\n};\n");
    for (int f = 0; f < face_count; ++f) {
        Face *face = &faces[f];
        if (!face->count) fail("face has no glyphs", face->name);
        qsort(face->glyphs, (size_t)face->count, sizeof(Glyph), by_code);
        fprintf(out, "\nstatic const struct text_glyph atlas_%s_glyphs[%d] = {\n",
                face->name, face->count);
        for (int i = 0; i < face->count; ++i) {
            const Glyph *g = &face->glyphs[i];
            fprintf(out, "    {0x%04lx, %zu, %d, %d, %d, %d, %d},\n", g->code, g->offset,
                    g->advance, g->left, g->top, g->width, g->height);
        }
        fprintf(out, "};\nstatic const struct text_face face_%s = {\n"
                "    atlas_%s_glyphs, atlas_alpha4, %d, %d, %d\n};\n",
                face->name, face->name, face->count, face->ascent, face->descent);
    }
    fprintf(out, "\n#endif\n");
    if (ferror(out) || fclose(out)) fail("cannot write", path);
    for (int f = 0; f < face_count; ++f)
        printf("face %s %d px: %d glyphs\n", faces[f].name, faces[f].pixels, faces[f].count);
    printf("glyph bitmaps %zu bytes, FreeType %d.%d.%d\n", bit_count, major, minor, patch);
}

int main(int argc, char **argv)
{
    if (argc != 3 && !(argc == 5 && !strcmp(argv[3], "--coverage")))
        fail("usage: atlas SPEC OUTPUT.h [--coverage COVERAGE.tsv]", NULL);
    FT_Library library;
    if (FT_Init_FreeType(&library)) fail("FreeType initialization", NULL);
    FILE *coverage = NULL;
    if (argc == 5) {
        coverage = fopen(argv[4], "w");
        if (!coverage) fail(argv[4], strerror(errno));
        fprintf(coverage, "face\tpixels\tfont\tfirst\tlast\tglyphs\n");
    }
    read_spec(library, argv[1], coverage);
    write_header(argv[2]);
    if (coverage && (ferror(coverage) || fclose(coverage))) fail("cannot write", argv[4]);
    FT_Done_FreeType(library);
    return 0;
}
