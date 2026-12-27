/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "window_manager.h"

int wm_rect_intersect(struct wm_rect a, struct wm_rect b, struct wm_rect *out)
{
    const int x0 = a.x > b.x ? a.x : b.x;
    const int y0 = a.y > b.y ? a.y : b.y;
    const long ax1 = (long)a.x + a.w, bx1 = (long)b.x + b.w;
    const long ay1 = (long)a.y + a.h, by1 = (long)b.y + b.h;
    const long x1 = ax1 < bx1 ? ax1 : bx1;
    const long y1 = ay1 < by1 ? ay1 : by1;
    if (a.w <= 0 || a.h <= 0 || b.w <= 0 || b.h <= 0 || x1 <= x0 || y1 <= y0) return 0;
    out->x = x0;
    out->y = y0;
    out->w = (int)(x1 - x0);
    out->h = (int)(y1 - y0);
    return 1;
}

static int push(struct wm_rect_list *l, int64_t x, int64_t y, int64_t w, int64_t h)
{
    if (w <= 0 || h <= 0) return 0;
    if (x < INT32_MIN || x > INT32_MAX || y < INT32_MIN || y > INT32_MAX ||
        w > INT32_MAX || h > INT32_MAX)
        return 0;
    if (l->n == WM_COMPOSITOR_MAX_RECTS) return -1;
    l->r[l->n].x = (int)x;
    l->r[l->n].y = (int)y;
    l->r[l->n].w = (int)w;
    l->r[l->n].h = (int)h;
    ++l->n;
    return 0;
}

int wm_rect_list_subtract(struct wm_rect_list *list, struct wm_rect cut,
                          struct wm_rect_list *scratch)
{
    scratch->n = 0;
    for (uint32_t i = 0; i < list->n; ++i) {
        const struct wm_rect r = list->r[i];
        struct wm_rect o;
        if (!wm_rect_intersect(r, cut, &o)) {
            if (push(scratch, r.x, r.y, r.w, r.h) < 0) return -1;
            continue;
        }
        const int64_t r_end_x = (int64_t)r.x + r.w;
        const int64_t r_end_y = (int64_t)r.y + r.h;
        const int64_t o_end_x = (int64_t)o.x + o.w;
        const int64_t o_end_y = (int64_t)o.y + o.h;
        /* Full-width bands above and below the overlap, then the parts to
         * its left and right: at most four pieces, none overlapping. */
        if (push(scratch, r.x, r.y, r.w, (int64_t)o.y - r.y) < 0 ||
            push(scratch, r.x, o_end_y, r.w, r_end_y - o_end_y) < 0 ||
            push(scratch, r.x, o.y, (int64_t)o.x - r.x, o.h) < 0 ||
            push(scratch, o_end_x, o.y, r_end_x - o_end_x, o.h) < 0)
            return -1;
    }
    for (uint32_t i = 0; i < scratch->n; ++i) list->r[i] = scratch->r[i];
    list->n = scratch->n;
    return 0;
}

static int plan_add(struct wm_paint_plan *plan, uint8_t layer, uint32_t id, struct wm_rect clip)
{
    if (plan->count == WM_COMPOSITOR_MAX_RECTS) return -1;
    plan->paint[plan->count].layer = layer;
    plan->paint[plan->count].window_id = id;
    plan->paint[plan->count].clip = clip;
    ++plan->count;
    return 0;
}

static int plan_fail(struct wm_paint_plan *plan)
{
    plan->count = 0;
    return -1;
}

int wm_composite_plan(const struct wm *m, struct wm_rect damage, struct wm_paint_plan *plan)
{
    plan->count = 0;
    plan->remaining.n = 0;
    const struct wm_rect screen = { 0, 0, m->screen_width, m->screen_height };
    struct wm_rect visible;
    if (!wm_rect_intersect(damage, screen, &visible)) return 0;

    /* The taskbar band is drawn over everything. */
    const struct wm_rect band = { 0, m->taskbar_y, m->screen_width, m->screen_height - m->taskbar_y };
    struct wm_rect part;
    if (wm_rect_intersect(visible, band, &part) && plan_add(plan, WM_LAYER_TASKBAR, 0, part) < 0)
        return plan_fail(plan);

    const struct wm_rect workspace = { 0, 0, m->screen_width, m->taskbar_y };
    if (!wm_rect_intersect(visible, workspace, &part)) return 0;
    plan->remaining.r[0] = part;
    plan->remaining.n = 1;

    /* Each window, top first, takes what is still uncovered within its
     * bounds; what is left at the end is the desktop. */
    for (uint32_t i = m->count; i-- > 0 && plan->remaining.n > 0;) {
        const struct wm_window *w = &m->windows[i];
        if (!w->open || w->mode == WM_MINIMIZED) continue;
        for (uint32_t k = 0; k < plan->remaining.n; ++k)
            if (wm_rect_intersect(plan->remaining.r[k], w->bounds, &part) &&
                plan_add(plan, WM_LAYER_WINDOW, w->id, part) < 0)
                return plan_fail(plan);
        if (wm_rect_list_subtract(&plan->remaining, w->bounds, &plan->pieces) < 0)
            return plan_fail(plan);
    }
    for (uint32_t k = 0; k < plan->remaining.n; ++k)
        if (plan_add(plan, WM_LAYER_DESKTOP, 0, plan->remaining.r[k]) < 0)
            return plan_fail(plan);
    return 0;
}

void wm_composite_run(const struct wm_paint_plan *plan, wm_paint_fn paint, void *ctx)
{
    for (uint32_t i = plan->count; i-- > 0;) paint(ctx, &plan->paint[i]);
}
