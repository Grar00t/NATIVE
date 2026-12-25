/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * The C door to the vendored decoders the Viewer uses: stb_image
 * (stb_wiring.c), Lexbor (lexbor_port.c) and miniz (archive_wiring.c). Every
 * call starts from an empty arena and keeps nothing after it returns; all
 * input is untrusted and every output is bounded by its capacity. */
#ifndef HADEED_CODECS_H
#define HADEED_CODECS_H

#include "../ui/hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The memory the decoders share; codec_arena.c. NULL when it is full. The
 * most a picture takes is 3.2 MiB: 512 x 384 PNG with 16 bits a channel, once
 * as inflated and once as pixels, and the file's own bytes. */
#define CODEC_ARENA_BYTES (4096U * 1024U)
/* CODEC_ARENA_BYTES of memory aligned to 16, given once before any decode;
 * until then every allocation fails and the decoders refuse their input. */
void codec_arena_use(void *memory);
void codec_arena_reset(void);
/* Whether a request was refused for lack of room since the reset. */
int codec_arena_was_full(void);
void *codec_alloc(size_t size);
void *codec_realloc(void *ptr, size_t size);
void codec_free(void *ptr);

/* PNG, JPEG, BMP or GIF into 0xAABBGGRR pixels, at most max_pixels of them.
 * 0 on success, -1 when it is not such a picture, -2 when it is too large, -3
 * when decoding it takes more memory than there is. */
int hadeed_image_decode(const void *bytes, size_t size, unsigned *pixels, size_t max_pixels,
                        int *width, int *height);

/* The readable text of an HTML document. Each line is one style byte ('p'
 * paragraph, 'h' heading, 'l' list item, 'f' preformatted), the text and '\n'.
 * The bytes written, never more than capacity; -1 when it cannot be parsed. */
long hadeed_html_text(const void *bytes, size_t size, char *out, size_t capacity);

/* How many entries a ZIP has, filling *entry with the one at index when there
 * is one; -1 when the bytes are not a readable ZIP. */
int hadeed_zip_entry(const void *zip, size_t size, unsigned index, struct hal_zip_entry *entry);
/* One entry's bytes; -1 when it is damaged, encrypted or larger than capacity. */
long hadeed_zip_read(const void *zip, size_t size, unsigned index, void *out, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
