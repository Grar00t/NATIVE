/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Host test of the desktop's input queue, document model and picture decoders. */
#include "document.h"
#include "input_ring.h"
#include "media.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "DESKTOP_APP_TEST=FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static unsigned long seed = 2463534242UL;
static unsigned long draw(unsigned long below)
{
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    return seed % below;
}

static void ring_test(void)
{
    static struct input_ring ring;
    unsigned short v;
    ring.head = ring.tail = 0U - 3U; /* the counters wrap during the test */
    CHECK(!input_ring_pop(&ring, &v));
    for (unsigned i = 0; i < INPUT_RING_SIZE; ++i) input_ring_push(&ring, (unsigned short)i);
    CHECK(!ring.overrun);
    input_ring_push(&ring, 9999U);
    CHECK(ring.overrun);
    for (unsigned i = 0; i < INPUT_RING_SIZE; ++i) CHECK(input_ring_pop(&ring, &v) && v == i);
    CHECK(!input_ring_pop(&ring, &v));
}

/* Every code point is 10 px wide. */
static int ten(void *context, const char *utf8, int bytes, int rtl)
{
    (void)context; (void)rtl;
    int n = 0;
    for (int i = 0; i < bytes; ++i) n += ((unsigned char)utf8[i] & 0xc0U) != 0x80U;
    return n * 10;
}

static struct document doc;

static void load(const char *s, int width, int neutral)
{
    CHECK(document_load(&doc, (const unsigned char *)s, strlen(s)) == 0);
    document_layout(&doc, width, neutral, ten, NULL);
}

static int line_is(int i, const char *s, int rtl)
{
    const int n = doc.line[i].end - doc.line[i].start;
    return i < doc.line_count && n == (int)strlen(s) &&
           !memcmp(doc.text + doc.line[i].start, s, (size_t)n) && doc.line[i].right_to_left == rtl;
}

static void document_test(void)
{
    load("", 100, 1);
    CHECK(doc.line_count == 1 && line_is(0, "", 1) && document_cursor_line(&doc) == 0);
    load("one two three", 80, 1);
    CHECK(doc.line_count == 2 && line_is(0, "one two ", 0) && line_is(1, "three", 0));
    load("abcdefghijkl", 50, 0); /* a word wider than the line is split */
    CHECK(doc.line_count == 3 && line_is(0, "abcde", 0) && line_is(2, "kl", 0));
    load("abc", 1, 0); /* always at least one character */
    CHECK(doc.line_count == 3);
    load("1 \xd9\x85 a\n\nb \xd9\x85\n7", 1000, 1); /* first strong character decides */
    CHECK(doc.line_count == 4 && doc.line[0].right_to_left && line_is(1, "", 1) &&
          !doc.line[2].right_to_left && line_is(3, "7", 1));
    load("a\n", 100, 0);
    CHECK(doc.line_count == 2 && line_is(1, "", 0));

    CHECK(document_load(&doc, (const unsigned char *)"\xef\xbb\xbf" "a\tb\r\0\x01\xff" "c", 11) == 0);
    CHECK(!strcmp(doc.text, "a b\xef\xbf\xbd" "c") && doc.length == 7);
    CHECK(document_load(&doc, (const unsigned char *)"\xd9", 1) == 0 && doc.length == 3);

    load("", 100, 0);
    const char *typed = "hgsglh"; /* keys for alsalam without its last letter */
    for (int i = 0; typed[i]; ++i) CHECK(!document_insert_arabic_key(&doc, typed[i]));
    CHECK(!strcmp(doc.text, "\xd8\xa7\xd9\x84\xd8\xb3\xd9\x84\xd9\x85\xd8\xa7"));
    document_backspace(&doc);
    document_backspace(&doc);
    CHECK(!strcmp(doc.text, "\xd8\xa7\xd9\x84\xd8\xb3\xd9\x84") && doc.cursor == 8);
    document_insert_arabic_key(&doc, 'b'); /* one key, two letters */
    CHECK(doc.length == 12);
    document_insert_arabic_key(&doc, 'Q'); /* a vowel mark: nothing */
    document_insert_arabic_key(&doc, '7');
    CHECK(doc.length == 13 && doc.text[12] == '7');

    load("ab\xd8\xa8" "c\nxy\nlonger", 1000, 0);
    for (int i = 0; i < 4; ++i) document_step(&doc, 1);
    CHECK(doc.cursor == 5);
    document_step_line(&doc, 1);
    CHECK(doc.cursor == 8); /* clamped to the short line */
    document_step_line(&doc, 1);
    CHECK(doc.cursor == 11);
    document_step_line(&doc, 1);
    CHECK(doc.cursor == 11);
    document_step_line(&doc, 0);
    document_step_line(&doc, 0);
    CHECK(doc.cursor == 2 && document_cursor_line(&doc) == 0);
    load("aa bbbb", 40, 0); /* up from the end of a wrapped line leaves that line */
    doc.cursor = doc.length;
    CHECK(doc.line_count == 2);
    document_step_line(&doc, 0);
    CHECK(document_cursor_line(&doc) == 0);
    document_step_line(&doc, 1);
    CHECK(document_cursor_line(&doc) == 1);

    /* The buffer fills to its last byte and then refuses. */
    document_load(&doc, NULL, 0);
    while (doc.length < DOCUMENT_BYTES) CHECK(!document_insert(&doc, 'x'));
    CHECK(document_insert(&doc, 'x') == -1 && document_insert_arabic_key(&doc, 'b') == -1);
    document_backspace(&doc);
    CHECK(document_insert(&doc, 0x628U) == -1 && doc.length == DOCUMENT_BYTES - 1);
    static unsigned char big[DOCUMENT_BYTES + 1];
    memset(big, '\n', sizeof big);
    CHECK(document_load(&doc, big, sizeof big) == 1 && doc.length == DOCUMENT_BYTES);
    document_layout(&doc, 100, 0, ten, NULL);
    CHECK(doc.line_count == DOCUMENT_BYTES + 1);
}

/* Random edits keep the cursor on a boundary and the lines a partition. */
static void document_sweep(void)
{
    static const unsigned codes[] = {'a', ' ', '\n', '7', 0x628U, 0x644U, 0x627U, 0x20acU, 0x1f600U};
    document_load(&doc, NULL, 0);
    for (int i = 0; i < 60000; ++i) {
        switch (draw(8)) {
        case 0: document_backspace(&doc); break;
        case 1: document_step(&doc, 0); break;
        case 2: document_step(&doc, 1); break;
        case 3: document_step_line(&doc, (int)draw(2)); break;
        default: document_insert(&doc, codes[draw(sizeof codes / sizeof *codes)]); break;
        }
        if (draw(600) == 0) document_load(&doc, NULL, 0);
        document_layout(&doc, 10 + (int)draw(300), (int)draw(2), ten, NULL);
        CHECK(doc.cursor >= 0 && doc.cursor <= doc.length && doc.text[doc.length] == '\0');
        CHECK(((unsigned char)doc.text[doc.cursor] & 0xc0U) != 0x80U);
        int at = 0;
        for (int k = 0; k < doc.line_count; ++k) {
            CHECK(doc.line[k].start == at && doc.line[k].end >= at);
            at = doc.line[k].end;
            if (k + 1 < doc.line_count && doc.text[at] == '\n' ) ++at;
        }
        CHECK(at == doc.length);
    }
}

#define W 5U
#define H 2U
#define STRIDE 24U
/* Every QOI operation once: RGB, run, index, diff, luma, RGBA. */
static const unsigned char qoi[] = {
    'q','o','i','f', 0,0,0,5, 0,0,0,2, 4,0,
    0xfe, 100,50,20,        /* 100 50 20 255 */
    0xc1,                   /* two more of it */
    0x40 | 3<<4 | 1<<2 | 2, /* +1 -1 0: 101 49 20 */
    0x80 | (32+10), (8+3)<<4 | (8-2), /* green +10, red +13, blue +8: 114 59 28 */
    0xff, 1,2,3,4,          /* 1 2 3 4 */
    (100*3 + 50*5 + 20*7 + 255*11) % 64, /* 100 50 20 255 again */
    0xc2,                   /* three more */
    0,0,0,0,0,0,0,1};
static const unsigned char want[W * H][4] = {
    {100,50,20,255},{100,50,20,255},{100,50,20,255},{101,49,20,255},{114,59,28,255},
    {1,2,3,4},{100,50,20,255},{100,50,20,255},{100,50,20,255},{100,50,20,255}};

static void expect(const unsigned char *data, size_t size, enum media_result result)
{
    /* Exact allocations let AddressSanitizer see any access outside them. */
    unsigned char *copy = malloc(size ? size : 1U), *out = malloc(STRIDE * H);
    CHECK(copy && out);
    memcpy(copy, data, size);
    memset(out, 0xee, STRIDE * H);
    struct media_surface s = {out, STRIDE * H, STRIDE, 9, 9};
    CHECK(media_decode(copy, size, &s) == result);
    CHECK(result ? !s.width && !s.height : s.width == W && s.height == H);
    for (unsigned y = 0; y < H; ++y) {
        for (unsigned i = W * 4U; i < STRIDE; ++i) CHECK(out[y * STRIDE + i] == 0xee);
        for (unsigned x = 0; !result && x < W; ++x)
            CHECK(!memcmp(out + y * STRIDE + x * 4U, want[y * W + x], 4U));
    }
    free(copy);
    free(out);
}

static void media_test(void)
{
    unsigned char bad[sizeof qoi + 1];
    CHECK(!strcmp(media_probe(qoi, sizeof qoi)->name, "QOI") && !media_probe(NULL, 0));
    expect(qoi, sizeof qoi, MEDIA_OK);
    for (size_t n = 0; n < sizeof qoi; ++n) expect(qoi, n, n < 4U ? MEDIA_UNKNOWN : MEDIA_MALFORMED);
    memcpy(bad, qoi, sizeof qoi);
    bad[sizeof qoi] = 0;
    expect(bad, sizeof bad, MEDIA_MALFORMED);     /* a byte after the end marker */
    bad[11] = 1;
    expect(bad, sizeof qoi, MEDIA_MALFORMED);     /* more pixels than the header says */
    bad[11] = 3;
    expect(bad, sizeof qoi, MEDIA_TOO_LARGE);     /* one row too many */
    bad[11] = 2; bad[7] = 7;
    expect(bad, sizeof qoi, MEDIA_TOO_LARGE);     /* a row wider than the stride */
    bad[7] = 0;
    expect(bad, sizeof qoi, MEDIA_MALFORMED);
    memset(bad + 4, 0xff, 8);
    expect(bad, sizeof qoi, MEDIA_TOO_LARGE);

    unsigned char ppm[64];
    size_t n = (size_t)sprintf((char *)ppm, "P6 # comment\n%u %u\n255\n", W, H), header = n;
    unsigned char alpha_free[W * H][4];
    for (unsigned i = 0; i < W * H; ++i)
        for (unsigned k = 0; k < 4U; ++k) {
            alpha_free[i][k] = k == 3U ? 255U : want[i][k];
            if (k < 3U) ppm[n++] = want[i][k];
        }
    unsigned char out[W * H * 4U];
    struct media_surface s = {out, sizeof out, W * 4U, 0, 0};
    CHECK(media_decode(ppm, n, &s) == MEDIA_OK && !memcmp(out, alpha_free, sizeof out));
    for (size_t k = 3; k < n; ++k) {
        unsigned char *copy = malloc(k);
        CHECK(copy);
        memcpy(copy, ppm, k);
        CHECK(media_decode(copy, k, &s) != MEDIA_OK);
        free(copy);
    }
    ppm[header - 2U] = '4'; /* a maximum of 254 is not supported */
    CHECK(media_decode(ppm, n, &s) == MEDIA_MALFORMED);

    /* Damaged data never reads or writes out of bounds. */
    for (int i = 0; i < 100000; ++i) {
        unsigned char *copy = malloc(sizeof qoi), *pixels = malloc(STRIDE * H);
        CHECK(copy && pixels);
        memcpy(copy, qoi, sizeof qoi);
        for (unsigned long k = 1 + draw(4); k; --k)
            copy[4 + draw(sizeof qoi - 4U)] = (unsigned char)draw(256);
        struct media_surface noise = {pixels, STRIDE * H, STRIDE, 0, 0};
        (void)media_decode(copy, 4U + draw(sizeof qoi - 3U), &noise);
        free(copy);
        free(pixels);
    }
}

int main(void)
{
    ring_test();
    document_test();
    document_sweep();
    media_test();
    puts("DESKTOP_APP_TEST=PASS edits=60000 damaged_pictures=100000");
    return 0;
}
