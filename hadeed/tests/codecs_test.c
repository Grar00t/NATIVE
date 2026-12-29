/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
 *
 * The Viewer's decoders on the host, with the real libraries: known pictures,
 * documents and archives, then thousands of damaged copies of each. */
#include "codecs.h"
#include "stb_ttf.h"
#include <miniz.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(x) do { if (!(x)) { ++failures; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

#define MAX_PIXELS (512U * 384U)
static unsigned pixels[MAX_PIXELS];
static char text[65536];

static unsigned random_state = 2463534242U;
static unsigned next_random(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

/* Feeds every decoder a damaged copy, in an allocation of exactly its size. */
static void damage(const void *good, size_t size, int rounds)
{
    for (int round = 0; round < rounds; ++round) {
        const size_t length = 1U + (next_random() & 1U ? next_random() % size : size - 1U);
        unsigned char *const bad = malloc(length);
        if (!bad) exit(2);
        memcpy(bad, good, length);
        for (unsigned k = next_random() % 6U; k; --k) bad[next_random() % length] = (unsigned char)next_random();
        int w, h;
        (void)hadeed_image_decode(bad, length, pixels, MAX_PIXELS, &w, &h);
        const long n = hadeed_html_text(bad, length, text, sizeof text);
        CHECK(n >= -1 && n <= (long)sizeof text);
        struct hal_zip_entry entry;
        const int count = hadeed_zip_entry(bad, length, 0, &entry);
        if (count > 0) (void)hadeed_zip_read(bad, length, next_random() % (unsigned)count, text, sizeof text);
        free(bad);
    }
}

static unsigned char *chunk(unsigned char *at, const char *type, const void *data, size_t size)
{
    for (int i = 0; i < 4; ++i) at[i] = (unsigned char)(size >> (24 - 8 * i));
    memcpy(at + 4, type, 4);
    if (size) memcpy(at + 8, data, size);
    const unsigned long crc = mz_crc32(MZ_CRC32_INIT, at + 4, size + 4);
    for (int i = 0; i < 4; ++i) at[8 + size + (size_t)i] = (unsigned char)(crc >> (24 - 8 * i));
    return at + 12 + size;
}

/* 512 x 384 with 16 bits a channel: what takes the most memory to decode. */
static void deep_picture(void)
{
    enum { ROW = 1 + 512 * 8 };
    unsigned char *const rows = calloc(384, ROW);
    static const unsigned char header[13] = {0, 0, 2, 0, 0, 0, 1, 128, 16, 6, 0, 0, 0};
    size_t packed_size = 0;
    void *const packed = rows ? tdefl_compress_mem_to_heap(rows, 384 * ROW, &packed_size,
                                                           TDEFL_WRITE_ZLIB_HEADER | 128) : NULL;
    unsigned char *const png = packed ? malloc(packed_size + 64) : NULL;
    if (!png) exit(2);
    memcpy(png, "\x89PNG\r\n\x1a\n", 8);
    unsigned char *at = chunk(png + 8, "IHDR", header, sizeof header);
    at = chunk(at, "IDAT", packed, packed_size);
    at = chunk(at, "IEND", NULL, 0);
    int w = 0, h = 0;
    CHECK(hadeed_image_decode(png, (size_t)(at - png), pixels, MAX_PIXELS, &w, &h) == 0 && w == 512 && h == 384);
    free(png);
    mz_free(packed);
    free(rows);
}

static void pictures(void)
{
    static unsigned char rgb[64 * 48 * 3];
    for (size_t i = 0; i < sizeof rgb; ++i) rgb[i] = (unsigned char)(i % 3 == 0 ? 200 : i % 3 == 1 ? 100 : 50);
    size_t size = 0;
    void *const png = tdefl_write_image_to_png_file_in_memory(rgb, 64, 48, 3, &size);
    CHECK(png && size);
    int w = 0, h = 0;
    CHECK(hadeed_image_decode(png, size, pixels, MAX_PIXELS, &w, &h) == 0);
    CHECK(w == 64 && h == 48 && pixels[0] == 0xff3264c8U && pixels[64 * 48 - 1] == 0xff3264c8U);
    CHECK(hadeed_image_decode(png, size, pixels, 64 * 47, &w, &h) == -2 && !w && !h);
    CHECK(hadeed_image_decode("not a picture", 13, pixels, MAX_PIXELS, &w, &h) == -1);
    damage(png, size, 3000);

    /* The largest picture the Viewer takes fits the arena. */
    unsigned char *const big = malloc(512 * 384 * 4);
    if (!big) exit(2);
    for (size_t i = 0; i < 512 * 384 * 4; ++i) big[i] = (unsigned char)next_random();
    size_t big_size = 0;
    void *const noise = tdefl_write_image_to_png_file_in_memory(big, 512, 384, 4, &big_size);
    CHECK(noise && hadeed_image_decode(noise, big_size, pixels, MAX_PIXELS, &w, &h) == 0 && w == 512 && h == 384);
    mz_free(noise);
    free(big);
    deep_picture();
    mz_free(png);
}

static void documents(void)
{
    static const char page[] =
        "<!doctype html><html><head><title>Title</title><style>p{}</style></head><body>"
        "<h1>Head &amp; one</h1><script>no()</script><p>two   <b>bold</b>\n words</p>"
        "<ul><li>first<li>second</ul><pre>a  b\nc</pre><p>\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7</p></body>";
    const long n = hadeed_html_text(page, sizeof page - 1, text, sizeof text);
    static const char want[] =
        "hTitle\nhHead & one\nptwo bold words\nlfirst\nlsecond\nfa  b\nfc\np\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7\n";
    CHECK(n == (long)(sizeof want - 1) && !memcmp(text, want, sizeof want - 1));
    if (n > 0 && failures) fwrite(text, 1, (size_t)n, stderr);

    char small[8];
    const long cut = hadeed_html_text(page, sizeof page - 1, small, sizeof small);
    CHECK(cut > 0 && cut <= (long)sizeof small && small[cut - 1] == '\n');
    damage(page, sizeof page - 1, 3000);

    /* The most the Viewer reads, as tags, and as nesting. */
    static char heavy[192 * 1024];
    for (size_t i = 0; i + 4 <= sizeof heavy; i += 4) memcpy(heavy + i, "<p>x", 4);
    const long many = hadeed_html_text(heavy, sizeof heavy, text, sizeof text);
    CHECK(many >= -1 && many <= (long)sizeof text);
    for (size_t i = 0; i + 5 <= 60000; i += 5) memcpy(heavy + i, "<div>", 5);
    const long deep = hadeed_html_text(heavy, 60000, text, sizeof text);
    CHECK(deep >= -1);
    printf("html: 192 KiB of paragraphs %ld, 12000 nested blocks %ld\n", many, deep);
}

static void archives(void)
{
    mz_zip_archive zip;
    void *bytes = NULL;
    size_t size = 0;
    memset(&zip, 0, sizeof zip);
    static const char body[] = "<w:document><w:p><w:t>hello</w:t></w:p></w:document>";
    CHECK(mz_zip_writer_init_heap(&zip, 0, 0));
    CHECK(mz_zip_writer_add_mem(&zip, "word/", NULL, 0, 0));
    CHECK(mz_zip_writer_add_mem(&zip, "word/document.xml", body, sizeof body - 1, MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_finalize_heap_archive(&zip, &bytes, &size));
    CHECK(mz_zip_writer_end(&zip));

    struct hal_zip_entry entry;
    CHECK(hadeed_zip_entry(bytes, size, 0, &entry) == 2 && entry.folder && !strcmp(entry.name, "word/"));
    CHECK(hadeed_zip_entry(bytes, size, 1, &entry) == 2 && !entry.folder && entry.size == sizeof body - 1);
    CHECK(hadeed_zip_read(bytes, size, 1, text, sizeof text) == (long)(sizeof body - 1));
    CHECK(!memcmp(text, body, sizeof body - 1));
    CHECK(hadeed_zip_read(bytes, size, 1, text, 10) == -1);
    CHECK(hadeed_zip_read(bytes, size, 2, text, sizeof text) == -1);
    CHECK(hadeed_zip_entry("PK not really", 13, 0, &entry) == -1);
    damage(bytes, size, 6000);
    mz_free(bytes);
}

static _Alignas(16) unsigned char arena[CODEC_ARENA_BYTES];

static unsigned ttf_lit_pixels;
static void ttf_count_plot(void *ctx, int px, int py, unsigned alpha)
{
    (void)ctx;
    if (px >= -64 && px < 1024 && py >= -64 && py < 256 && alpha > 0U) ++ttf_lit_pixels;
}

static unsigned char *read_font_file(const char *path, size_t *out_sz)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *out_sz = (size_t)sz;
    return buf;
}

static void truetype_fonts(void)
{
    size_t lat_sz = 0U, ar_sz = 0U;
    unsigned char *lat_bytes = read_font_file("desktop/third_party/fonts/NotoSans-Regular.ttf", &lat_sz);
    unsigned char *ar_bytes = read_font_file("desktop/third_party/fonts/NotoSansArabic-Regular.ttf", &ar_sz);
    CHECK(lat_bytes != NULL && ar_bytes != NULL);
    if (lat_bytes && ar_bytes) {
        hadeed_ttf_font_t lat_f, ar_f;
        CHECK(hadeed_ttf_init(&lat_f, lat_bytes, lat_sz) == 0);
        CHECK(hadeed_ttf_init(&ar_f, ar_bytes, ar_sz) == 0);
        ttf_lit_pixels = 0U;
        const int en_w = hadeed_ttf_draw_utf8(&lat_f, &ar_f, "Hadeed OS", 24, 0, 10, 40, ttf_count_plot, NULL);
        CHECK(en_w > 40 && ttf_lit_pixels > 100U);
        ttf_lit_pixels = 0U;
        const int ar_w = hadeed_ttf_draw_utf8(&lat_f, &ar_f, "\xd8\xad\xd8\xaf\xd9\x8a\xd8\xaf", 24, 1, 10, 40, ttf_count_plot, NULL);
        CHECK(ar_w > 15 && ttf_lit_pixels > 40U);
    }
    free(lat_bytes);
    free(ar_bytes);
}

int main(void)
{
    int w, h;
    CHECK(!codec_alloc(1) && hadeed_html_text("<p>x", 4, text, sizeof text) == -1);
    CHECK(hadeed_image_decode("BM", 2, pixels, MAX_PIXELS, &w, &h) == -1);
    codec_arena_use(arena);
    pictures();
    documents();
    archives();
    truetype_fonts();
    printf("codecs-test: %d failures\n", failures);
    return failures != 0;
}
