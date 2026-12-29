/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Z-order clipping for the desktop compositor. wm.c owns the windows and
 * their stacking order (last in the array is on top); this splits a damaged
 * area of the screen into rectangles that each belong to exactly one layer:
 * the taskbar band, the topmost window that shows there, or the desktop
 * behind every window. Painting each rectangle once, clipped to it, draws
 * every damaged pixel exactly once and no other pixel.
 *
 * No heap: the plan, and the scratch space it needs, live in a struct the
 * caller provides (static in the kernel). A plan that would need more
 * rectangles than it holds fails instead of painting part of the screen. */
#ifndef HADEED_WINDOW_MANAGER_H
#define HADEED_WINDOW_MANAGER_H

#include <stdint.h>
#include "wm.h"

#define WM_COMPOSITOR_MAX_RECTS 192U

enum wm_layer {
    WM_LAYER_DESKTOP = 0,
    WM_LAYER_WINDOW = 1,
    WM_LAYER_TASKBAR = 2
};

struct wm_paint {
    uint8_t layer;      /* enum wm_layer */
    uint32_t window_id; /* for WM_LAYER_WINDOW */
    struct wm_rect clip;
};

struct wm_rect_list {
    struct wm_rect r[WM_COMPOSITOR_MAX_RECTS];
    uint32_t n;
};

struct wm_paint_plan {
    struct wm_paint paint[WM_COMPOSITOR_MAX_RECTS];
    uint32_t count;
    /* Scratch for planning. */
    struct wm_rect_list remaining;
    struct wm_rect_list pieces;
};

typedef void (*wm_paint_fn)(void *ctx, const struct wm_paint *paint);

/* 1 and the overlap of a and b in *out when they overlap, else 0. */
int wm_rect_intersect(struct wm_rect a, struct wm_rect b, struct wm_rect *out);

/* Replaces the rectangles in list with what is left of them outside cut,
 * using scratch for the pieces. 0, or -1 when the result does not fit (the
 * list is then unchanged). */
int wm_rect_list_subtract(struct wm_rect_list *list, struct wm_rect cut,
                          struct wm_rect_list *scratch);

/* Plans the paints for damage, top layer first. Minimized windows take no
 * part. 0 on success; -1 when the plan does not fit, and plan->count is 0. */
int wm_composite_plan(const struct wm *manager, struct wm_rect damage, struct wm_paint_plan *plan);

/* Calls paint once per planned rectangle, bottom layer first. */
void wm_composite_run(const struct wm_paint_plan *plan, wm_paint_fn paint, void *ctx);

#endif
