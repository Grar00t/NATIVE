/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Integer screen rectangles. No other header is needed, so the layout can be
 * tested on the host at any framebuffer size. */
#ifndef HADEED_BOX_H
#define HADEED_BOX_H

struct box { int x, y, w, h; };

static inline int box_has(struct box b, int x, int y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

/* The single right-to-left mirror: reflects r across the vertical centre line
 * of a framebuffer fb_w pixels wide. Applying it twice gives r back. */
static inline struct box box_mirror_rtl(struct box r, int fb_w, int rtl)
{
    return rtl ? (struct box){fb_w - (r.x + r.w), r.y, r.w, r.h} : r;
}

#endif
