/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 *
 * Host test of the desktop's shaping and layout code over a fixed string set.
 * It checks the visual code point sequence of each line, then renders the line
 * and compares the PNG byte for byte with the reviewed copy in golden/.
 *
 * usage: text_test GOLDEN_DIR [--write OUTPUT_DIR]
 * --write also writes the rendered images, for review before replacing a
 * golden image. */
#include "text.h"
#include "atlas.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_W 480
#define IMAGE_H 48

static int failures;

struct layout_case {
    const char *name, *utf8;
    const struct text_face *face;
    enum text_direction direction;
    const char *visual; /* expected code points, left to right, in hex */
};

/* Expected sequences follow from the Unicode joining types, the presentation
 * form decompositions and the bidirectional algorithm (UAX #9). */
static const struct layout_case cases[] = {
    {"arabic-hadeed", "\xd8\xad\xd8\xaf\xd9\x8a\xd8\xaf", &face_headline, TEXT_RTL,
     "FEAA FEF3 FEAA FEA3"},
    /* seen, lam-alef ligature (joined), meem isolated */
    {"arabic-salam", "\xd8\xb3\xd9\x84\xd8\xa7\xd9\x85", &face_ui, TEXT_RTL,
     "FEE1 FEFC FEB3"},
    /* an isolated lam-alef */
    {"arabic-la", "\xd9\x84\xd8\xa7", &face_ui, TEXT_RTL, "FEFB"},
    /* lam-alef with hamza below after alef, which does not join forward */
    {"arabic-lam-alef-hamza", "\xd8\xa7\xd9\x84\xd8\xa5", &face_ui, TEXT_RTL, "FEF9 FE8D"},
    /* initial, medial, final */
    {"arabic-bayt", "\xd8\xa8\xd9\x8a\xd8\xaa", &face_ui, TEXT_RTL, "FE96 FEF4 FE91"},
    /* harakat are skipped and do not break joining */
    {"arabic-marks", "\xd9\x85\xd9\x8f\xd8\xad\xd9\x8e\xd9\x85\xd9\x91\xd9\x8e\xd8\xaf", &face_ui,
     TEXT_RTL, "FEAA FEE4 FEA4 FEE3"},
    /* a zero width non-joiner ends the connection, a left-to-right mark does not */
    {"arabic-zwnj", "\xd8\xa8\xe2\x80\x8c\xd8\xa8", &face_ui, TEXT_RTL, "FE8F FE8F"},
    {"arabic-lrm-inside", "\xd8\xa8\xe2\x80\x8e\xd8\xa8", &face_ui, TEXT_RTL, "FE90 FE91"},
    /* Persian letters: peh, gaf, farsi yeh */
    {"persian", "\xd9\xbe\xda\xaf\xdb\x8c", &face_ui, TEXT_RTL, "FBFD FB95 FB58"},
    {"arabic-digits", "\xd8\xb5\xd9\x81\xd8\xad\xd8\xa9 \xd9\xa1\xd9\xa2\xd9\xa3", &face_ui,
     TEXT_RTL, "0661 0662 0663 0020 FE94 FEA4 FED4 FEBB"},
    /* European digits and a colon inside right-to-left text */
    {"arabic-clock", "\xd8\xa7\xd9\x84\xd9\x88\xd9\x82\xd8\xaa 12:45", &face_ui, TEXT_RTL,
     "0031 0032 003A 0034 0035 0020 FE96 FED7 FEEE FEDF FE8D"},
    /* without an isolate, European digits after Arabic move to the far side of the unit */
    {"mixed-reserved",
     "\xd8\xa7\xd9\x84\xd9\x85\xd8\xad\xd8\xac\xd9\x88\xd8\xb2: 4 MiB", &face_ui, TEXT_RTL,
     "004D 0069 0042 0020 0034 0020 003A FEAF FEEE FEA0 FEA4 FEE4 FEDF FE8D"},
    /* what the memory window draws: an isolate keeps the number before its unit */
    {"mixed-reserved-isolated",
     "\xd8\xa7\xd9\x84\xd9\x85\xd8\xad\xd8\xac\xd9\x88\xd8\xb2: \xe2\x81\xa6" "4 MiB\xe2\x81\xa9",
     &face_ui, TEXT_RTL,
     "0034 0020 004D 0069 0042 0020 003A FEAF FEEE FEA0 FEA4 FEE4 FEDF FE8D"},
    /* Latin inside Arabic, with mirrored parentheses */
    {"mixed-parentheses", "\xd9\x86\xd8\xb8\xd8\xa7\xd9\x85 (Hadeed 2)", &face_ui, TEXT_RTL,
     "0028 0048 0061 0064 0065 0065 0064 0020 0032 0029 0020 FEE1 FE8E FEC8 FEE7"},
    /* Arabic inside left-to-right text */
    {"latin-with-arabic", "File \xd9\x85\xd9\x84\xd9\x81 7", &face_ui, TEXT_LTR,
     "0046 0069 006C 0065 0020 0037 0020 FED2 FEE0 FEE3"},
    {"arabic-title", "\xd8\xa7\xd9\x84\xd8\xb0\xd8\xa7\xd9\x83\xd8\xb1\xd8\xa9", &face_title,
     TEXT_RTL, "FE93 FEAE FEDB FE8D FEAC FEDF FE8D"},
    {"arabic-sentence",
     "\xd8\xa7\xd9\x81\xd8\xaa\xd8\xad \xd8\xa7\xd9\x84\xd8\xb0\xd8\xa7\xd9\x83\xd8\xb1\xd8\xa9\xd8\x8c \xd8\xab\xd9\x85 \xd8\xa3\xd8\xba\xd9\x84\xd9\x82\xd9\x87\xd8\x9f",
     &face_ui, TEXT_AUTO, NULL},
    {"latin", "The quick brown fox: 0123456789 \xc3\xa9\xc3\xa0\xc3\xb1", &face_ui, TEXT_AUTO,
     NULL},
    {"greek", "\xce\x93\xce\xb5\xce\xb9\xce\xac \xcf\x83\xce\xbf\xcf\x85 \xce\xba\xcf\x8c\xcf\x83\xce\xbc\xce\xb5",
     &face_ui, TEXT_AUTO, NULL},
    {"cyrillic", "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 \xd0\xbc\xd0\xb8\xd1\x80",
     &face_ui, TEXT_AUTO, NULL},
    {"hebrew", "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d 42", &face_ui, TEXT_AUTO,
     "0034 0032 0020 05DD 05D5 05DC 05E9"},
};

static void check(int ok, const char *what, const char *name)
{
    if (ok) return;
    fprintf(stderr, "text: %s: %s\n", name, what);
    ++failures;
}

static void visual_hex(const struct text_line *line, char *out, size_t size)
{
    size_t used = 0;
    out[0] = '\0';
    for (int i = 0; i < line->count && used + 8 < size; ++i)
        used += (size_t)snprintf(out + used, size - used, "%s%04X", i ? " " : "",
                                 line->item[i].code);
}

static unsigned char canvas[IMAGE_H][IMAGE_W];
static int clipped;

static void plot(void *context, int x, int y, unsigned alpha)
{
    (void)context;
    if (x < 0 || y < 0 || x >= IMAGE_W || y >= IMAGE_H) { clipped = 1; return; }
    const unsigned old = canvas[y][x];
    canvas[y][x] = (unsigned char)(old + (255U - old) * alpha / 255U);
}

/* A grayscale PNG with stored (uncompressed) deflate blocks, so the bytes
 * depend only on the pixels. */
static unsigned char png[128 + IMAGE_H * (IMAGE_W + 1)];
static size_t png_size;

static void put_bytes(const void *data, size_t size)
{
    memcpy(png + png_size, data, size);
    png_size += size;
}

static void put_be32(unsigned long value)
{
    const unsigned char b[4] = {(unsigned char)(value >> 24), (unsigned char)(value >> 16),
                                (unsigned char)(value >> 8), (unsigned char)value};
    put_bytes(b, 4);
}

static unsigned long crc32_of(const unsigned char *p, size_t n)
{
    unsigned long crc = 0xffffffffUL;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xedb88320UL & (0UL - (crc & 1UL)));
    }
    return crc ^ 0xffffffffUL;
}

static void chunk(const char *type, const unsigned char *data, size_t size)
{
    put_be32((unsigned long)size);
    const size_t start = png_size;
    put_bytes(type, 4);
    put_bytes(data, size);
    put_be32(crc32_of(png + start, size + 4));
}

static void encode_png(void)
{
    static const unsigned char signature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    const unsigned char header[13] = {0, 0, IMAGE_W >> 8, IMAGE_W & 255, 0, 0, 0, IMAGE_H,
                                      8, 0, 0, 0, 0};
    static unsigned char raw[IMAGE_H * (IMAGE_W + 1)], z[sizeof raw + 32];
    unsigned long a = 1, b = 0;
    size_t n = 0;
    _Static_assert(sizeof raw <= 65535, "one stored block");
    for (int y = 0; y < IMAGE_H; ++y) {
        raw[n++] = 0;
        memcpy(raw + n, canvas[y], IMAGE_W);
        n += IMAGE_W;
    }
    for (size_t i = 0; i < n; ++i) {
        a = (a + raw[i]) % 65521UL;
        b = (b + a) % 65521UL;
    }
    size_t used = 0;
    z[used++] = 0x78; z[used++] = 0x01;
    z[used++] = 1; /* final, stored */
    z[used++] = (unsigned char)n; z[used++] = (unsigned char)(n >> 8);
    z[used++] = (unsigned char)~n; z[used++] = (unsigned char)(~n >> 8);
    memcpy(z + used, raw, n);
    used += n;
    const unsigned long adler = (b << 16) | a;
    z[used++] = (unsigned char)(adler >> 24); z[used++] = (unsigned char)(adler >> 16);
    z[used++] = (unsigned char)(adler >> 8); z[used++] = (unsigned char)adler;
    png_size = 0;
    put_bytes(signature, 8);
    chunk("IHDR", header, sizeof header);
    chunk("IDAT", z, used);
    chunk("IEND", z, 0);
}

static int same_as_file(const char *path)
{
    static unsigned char stored[sizeof png + 1];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    const size_t n = fread(stored, 1, sizeof stored, f);
    const int ok = !ferror(f) && fclose(f) == 0;
    return ok && n == png_size && memcmp(stored, png, n) == 0;
}

static void run_case(const struct layout_case *c, const char *golden, const char *write_to)
{
    static struct text_line line;
    char actual[TEXT_MAX * 6], path[1024];
    check(text_layout(c->face, c->utf8, c->direction, &line) == 0, "layout failed", c->name);
    check(line.missing == 0, "a glyph is missing from the face", c->name);
    visual_hex(&line, actual, sizeof actual);
    if (c->visual && strcmp(actual, c->visual) != 0) {
        fprintf(stderr, "text: %s: visual order\n  got      %s\n  expected %s\n", c->name,
                actual, c->visual);
        ++failures;
    }
    memset(canvas, 0, sizeof canvas);
    clipped = 0;
    const int x = c->direction == TEXT_LTR ? 8 : IMAGE_W - 8 - line.width;
    text_render(c->face, &line, x, IMAGE_H - 14, plot, NULL);
    check(!clipped, "line does not fit the image", c->name);
    encode_png();
    if (write_to) {
        snprintf(path, sizeof path, "%s/%s.png", write_to, c->name);
        FILE *f = fopen(path, "wb");
        check(f && fwrite(png, 1, png_size, f) == png_size && fclose(f) == 0,
              "cannot write the image", c->name);
    }
    snprintf(path, sizeof path, "%s/%s.png", golden, c->name);
    check(same_as_file(path), "image differs from the golden copy", c->name);
}

static void limits(void)
{
    static struct text_line line;
    char long_text[4 * (TEXT_MAX + 1) + 1];
    memset(long_text, 'a', TEXT_MAX);
    long_text[TEXT_MAX] = '\0';
    check(text_layout(&face_ui, long_text, TEXT_AUTO, &line) == 0 && line.count == TEXT_MAX,
          "longest line refused", "limits");
    memset(long_text, 'a', TEXT_MAX + 1);
    long_text[TEXT_MAX + 1] = '\0';
    check(text_layout(&face_ui, long_text, TEXT_AUTO, &line) == -1, "long line accepted", "limits");
    check(text_layout(&face_ui, "", TEXT_AUTO, &line) == 0 && !line.count && !line.width,
          "empty line", "limits");
    /* Overlong, surrogate, truncated and stray bytes become U+FFFD. */
    check(text_layout(&face_ui, "\xc0\xaf", TEXT_LTR, &line) == 0 && line.count == 2 &&
          line.item[0].code == 0xfffdU, "overlong accepted", "limits");
    check(text_layout(&face_ui, "\xed\xa0\x80", TEXT_LTR, &line) == 0 && line.count == 3,
          "surrogate accepted", "limits");
    check(text_layout(&face_ui, "\xd8", TEXT_LTR, &line) == 0 && line.count == 1 &&
          line.item[0].code == 0xfffdU, "truncated sequence", "limits");
    /* A character outside the face is counted and shown as "?". */
    check(text_layout(&face_ui, "\xe4\xb8\xad", TEXT_LTR, &line) == 0 && line.missing == 1 &&
          line.item[0].code == '?', "missing glyph not reported", "limits");
    /* Deep nesting and many runs stay inside the arena. */
    char nested[TEXT_MAX * 4 + 1];
    size_t used = 0;
    for (int i = 0; i < TEXT_MAX / 2; ++i) {
        memcpy(nested + used, "\xe2\x81\xa7(", 4); /* right-to-left isolate */
        used += 4;
    }
    nested[used] = '\0';
    check(text_layout(&face_ui, nested, TEXT_AUTO, &line) == 0, "nested isolates", "limits");
    used = 0;
    for (int i = 0; i < TEXT_MAX / 2; ++i) {
        memcpy(nested + used, "a\xd8\xa8", 3);
        used += 3;
    }
    nested[used] = '\0';
    check(text_layout(&face_ui, nested, TEXT_AUTO, &line) == 0 && line.count == TEXT_MAX,
          "alternating directions", "limits");
}

/* The caret sits on the side of a character that faces the text before it. */
static void carets(void)
{
    static struct text_line line;
    check(text_layout(&face_ui, "", TEXT_LTR, &line) == 0 && text_caret_x(&line, 0) == 0,
          "empty line", "carets");
    check(text_layout(&face_ui, "ab", TEXT_LTR, &line) == 0 && text_caret_x(&line, 0) == 0 &&
          text_caret_x(&line, 1) == line.item[1].x && text_caret_x(&line, 2) == line.width,
          "left to right", "carets");
    /* Beh, beh: the first letter is the rightmost one. */
    check(text_layout(&face_ui, "\xd8\xa8\xd8\xa8", TEXT_RTL, &line) == 0 &&
          text_caret_x(&line, 0) == line.width && text_caret_x(&line, 1) == line.item[1].x &&
          text_caret_x(&line, 2) == 0, "right to left", "carets");
    /* Inside a lam-alef ligature there is no edge; the caret moves past it. */
    check(text_layout(&face_ui, "\xd9\x84\xd8\xa7", TEXT_RTL, &line) == 0 && line.count == 1 &&
          text_caret_x(&line, 0) == line.width && text_caret_x(&line, 1) == 0,
          "ligature", "carets");
}

/* Every short byte string decodes and lays out without a failure. */
static void sweep(void)
{
    static struct text_line line;
    unsigned long state = 2463534242UL;
    static const char *const pieces[] = {"a", " ", "1", "(", ")", "\xd8\xa8", "\xd9\x84",
        "\xd8\xa7", "\xd9\x8e", "\xd7\x90", "\xe2\x80\x8c", "\xe2\x80\x8f", "\xe2\x80\xae",
        "\xe2\x81\xa7", "\xe2\x81\xa9", "\xd9\xa3", ".", "\xff", "\xc3", "\n"};
    for (int i = 0; i < 100000; ++i) {
        char text[256];
        size_t used = 0;
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        const unsigned length = (unsigned)(state % 60UL);
        for (unsigned k = 0; k < length; ++k) {
            state ^= state << 13; state ^= state >> 7; state ^= state << 17;
            const char *piece = pieces[state % (sizeof pieces / sizeof *pieces)];
            const size_t n = strlen(piece);
            memcpy(text + used, piece, n);
            used += n;
        }
        text[used] = '\0';
        if (text_layout(&face_ui, text, (enum text_direction)(i % 3), &line) != 0 ||
            line.count > TEXT_MAX || line.width < 0) {
            check(0, "generated line failed", "sweep");
            return;
        }
    }
}

int main(int argc, char **argv)
{
    if (argc != 2 && !(argc == 4 && !strcmp(argv[2], "--write"))) {
        fputs("usage: text_test GOLDEN_DIR [--write OUTPUT_DIR]\n", stderr);
        return 2;
    }
    const size_t count = sizeof cases / sizeof *cases;
    for (size_t i = 0; i < count; ++i)
        run_case(&cases[i], argv[1], argc == 4 ? argv[3] : NULL);
    limits();
    carets();
    sweep();
    if (failures) {
        fprintf(stderr, "TEXT_LAYOUT_TEST=FAIL failures=%d\n", failures);
        return 1;
    }
    printf("TEXT_LAYOUT_TEST=PASS cases=%zu generated=100000 arena_peak_bytes=%zu\n", count,
           text_arena_peak());
    return 0;
}
