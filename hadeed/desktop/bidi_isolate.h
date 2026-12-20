/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_DESKTOP_BIDI_ISOLATE_H
#define HADEED_DESKTOP_BIDI_ISOLATE_H

/*
 * UAX #9 directional isolates for technical tokens. Drive letters, paths,
 * file names, hex values, sizes and prompts keep left-to-right order when
 * they are embedded in Arabic or Urdu text.
 */

#include <stddef.h>

#define UTF8_LRI "\xE2\x81\xA6" /* U+2066 LEFT-TO-RIGHT ISOLATE */
#define UTF8_RLI "\xE2\x81\xA7" /* U+2067 RIGHT-TO-LEFT ISOLATE */
#define UTF8_FSI "\xE2\x81\xA8" /* U+2068 FIRST STRONG ISOLATE */
#define UTF8_PDI "\xE2\x81\xA9" /* U+2069 POP DIRECTIONAL ISOLATE */
#define UTF8_ISOLATE_BYTES 3U

/* Literal-only helper: UTF8_LTR_LITERAL("C:\\") is "LRI C:\\ PDI". */
#define UTF8_LTR_LITERAL(s) UTF8_LRI s UTF8_PDI

/*
 * Writes LRI + token + PDI + NUL into out. Returns the number of bytes
 * written without the NUL, or 0 when an argument is NULL or out is too
 * small; out is left as an empty string whenever out_max > 0 and the call
 * fails. An empty token produces the six-byte pair LRI PDI.
 */
static inline size_t bidi_isolate_ltr_token(const char *token, char *out,
                                            size_t out_max)
{
    static const char lri[UTF8_ISOLATE_BYTES] = {'\xE2', '\x81', '\xA6'};
    static const char pdi[UTF8_ISOLATE_BYTES] = {'\xE2', '\x81', '\xA9'};
    if (!out || out_max == 0U)
        return 0U;
    out[0] = '\0';
    if (!token)
        return 0U;
    size_t len = 0;
    while (token[len])
        ++len;
    if (len > out_max || out_max - len < 2U * UTF8_ISOLATE_BYTES + 1U)
        return 0U;
    size_t at = 0;
    for (size_t i = 0; i < UTF8_ISOLATE_BYTES; ++i)
        out[at++] = lri[i];
    for (size_t i = 0; i < len; ++i)
        out[at++] = token[i];
    for (size_t i = 0; i < UTF8_ISOLATE_BYTES; ++i)
        out[at++] = pdi[i];
    out[at] = '\0';
    return at;
}

#endif /* HADEED_DESKTOP_BIDI_ISOLATE_H */
