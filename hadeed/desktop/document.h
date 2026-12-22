/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * The document window's text: a bounded UTF-8 buffer with a caret, paragraph
 * directions and line wrapping. Freestanding and free of allocation; the host
 * test compiles the same file. */
#ifndef HADEED_DOCUMENT_H
#define HADEED_DOCUMENT_H

#include <stddef.h>

#define DOCUMENT_BYTES 24576
/* Code points on one line; text_layout accepts at most TEXT_MAX. */
#define DOCUMENT_LINE_CODES 120
#define DOCUMENT_LINE_BYTES (DOCUMENT_LINE_CODES * 4)

struct document {
    char text[DOCUMENT_BYTES + 1];
    int length, cursor; /* bytes; the cursor is on a code point boundary */
    int line_count;
    /* Every line but one holds a byte or ends in a newline. */
    struct document_line { short start, end; unsigned char right_to_left; } line[DOCUMENT_BYTES + 1];
};

/* Width in pixels of bytes of UTF-8 drawn as one line. */
typedef int (*document_measure)(void *context, const char *utf8, int bytes, int right_to_left);

/* Replaces the text and moves the cursor to the start. Bytes that are not
 * UTF-8 become U+FFFD, tabs become spaces and other control characters are
 * dropped. Returns 1 when the input did not fit and was cut, else 0. */
int document_load(struct document *doc, const unsigned char *bytes, size_t size);
/* Inserts one code point at the cursor. Returns -1 when it does not fit. */
int document_insert(struct document *doc, unsigned int code);
/* Inserts what a US key position types on the Arabic (101) layout. */
int document_insert_arabic_key(struct document *doc, char ascii);
void document_backspace(struct document *doc);
/* Moves the cursor by code points in logical order. */
void document_step(struct document *doc, int forward);
/* Moves the cursor one line down or up, keeping its code point column. */
void document_step_line(struct document *doc, int down);
/* Rebuilds the line table. A paragraph takes the direction of its first strong
 * character, or neutral_right_to_left when it has none. Call after every edit. */
void document_layout(struct document *doc, int width, int neutral_right_to_left,
                     document_measure measure, void *context);
int document_cursor_line(const struct document *doc);
/* Number of code points in text[start..end). */
int document_codes(const struct document *doc, int start, int end);

#endif
