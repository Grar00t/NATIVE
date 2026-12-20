/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 *
 * Single line text layout shared by the desktop kernel and its host test:
 * UTF-8 decoding, the Unicode bidirectional algorithm (SheenBidi), Arabic
 * joining over presentation forms, and glyph placement from a build-time
 * atlas. No allocation outside one fixed arena. */
#ifndef HADEED_TEXT_H
#define HADEED_TEXT_H

#include <stddef.h>

#define TEXT_MAX 128

struct text_glyph {
    unsigned int code, offset;
    unsigned char advance;
    signed char left, top;
    unsigned char width, height;
};

struct text_face {
    const struct text_glyph *glyphs; /* sorted by code point */
    const unsigned char *alpha4;
    int count, ascent, descent;
};

enum text_direction { TEXT_AUTO, TEXT_LTR, TEXT_RTL };

struct text_line {
    int count, width;
    int missing; /* characters the face has no glyph for */
    struct {
        unsigned int code; /* code point drawn, after shaping and mirroring */
        const struct text_glyph *glyph;
        int x;
        int source;        /* index of the code point in the input */
        int right_to_left; /* direction of the run it belongs to */
    } item[TEXT_MAX];
};

/* Lays out one line in visual order. Returns 0, or -1 when the input has more
 * than TEXT_MAX code points or the bidi arena is exhausted. */
int text_layout(const struct text_face *face, const char *utf8,
                enum text_direction direction, struct text_line *line);

/* Calls plot for every pixel with non-zero coverage (1..255). The line starts
 * at x and sits on the given baseline. */
void text_render(const struct text_face *face, const struct text_line *line, int x, int baseline,
                 void (*plot)(void *context, int x, int y, unsigned alpha), void *context);

/* Horizontal caret position, from the line's left edge, for an insertion point
 * before code point index. */
int text_caret_x(const struct text_line *line, int index);

/* Largest number of arena bytes any layout has used. */
size_t text_arena_peak(void);

#endif
