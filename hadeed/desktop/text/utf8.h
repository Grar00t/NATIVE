/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE. */
#ifndef HADEED_UTF8_H
#define HADEED_UTF8_H

/* Strict UTF-8: overlong forms, surrogates and truncated or stray bytes become
 * U+FFFD, one per rejected byte. */
static inline unsigned int utf8_decode(const unsigned char **cursor)
{
    const unsigned char *p = *cursor;
    unsigned int c = *p, minimum;
    int more;
    if (c < 0x80U) { *cursor = p + 1; return c; }
    if ((c & 0xe0U) == 0xc0U) { c &= 0x1fU; more = 1; minimum = 0x80U; }
    else if ((c & 0xf0U) == 0xe0U) { c &= 0x0fU; more = 2; minimum = 0x800U; }
    else if ((c & 0xf8U) == 0xf0U) { c &= 0x07U; more = 3; minimum = 0x10000U; }
    else { *cursor = p + 1; return 0xfffdU; }
    for (int i = 1; i <= more; ++i) {
        if ((p[i] & 0xc0U) != 0x80U) { *cursor = p + 1; return 0xfffdU; }
        c = (c << 6) | (p[i] & 0x3fU);
    }
    if (c < minimum || c > 0x10ffffU || (c >= 0xd800U && c <= 0xdfffU)) {
        *cursor = p + 1;
        return 0xfffdU;
    }
    *cursor = p + more + 1;
    return c;
}

#endif
