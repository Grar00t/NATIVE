/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 * Checks the compositor plan against a per-pixel model: every damaged pixel
 * is painted exactly once, by the layer that shows there, and no pixel
 * outside the damage is painted. */
#include <stdio.h>
#include <string.h>

#include "window_manager.h"

#define SW 96
#define SH 72
#define TASK_Y 60
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "COMPOSITOR_TEST=FAIL line=%d\n", __LINE__); return 1; } } while (0)

static unsigned char g_hits[SH][SW];
static int g_owner[SH][SW];  /* -2 taskbar, -1 desktop, else window id */
static int g_bad;

static void paint(void *ctx, const struct wm_paint *p)
{
    (void)ctx;
    const int owner = p->layer == WM_LAYER_TASKBAR ? -2 : p->layer == WM_LAYER_DESKTOP ? -1 : (int)p->window_id;
    if (p->clip.x < 0 || p->clip.y < 0 || p->clip.x + p->clip.w > SW || p->clip.y + p->clip.h > SH) {
        g_bad = 1;
        return;
    }
    for (int y = p->clip.y; y < p->clip.y + p->clip.h; ++y)
        for (int x = p->clip.x; x < p->clip.x + p->clip.w; ++x) {
            ++g_hits[y][x];
            g_owner[y][x] = owner;
        }
}

static int expected_owner(const struct wm *m, int x, int y)
{
    if (y >= m->taskbar_y) return -2;
    for (uint32_t i = m->count; i-- > 0;) {
        const struct wm_window *w = &m->windows[i];
        if (!w->open || w->mode == WM_MINIMIZED) continue;
        if (x >= w->bounds.x && y >= w->bounds.y && x < w->bounds.x + w->bounds.w &&
            y < w->bounds.y + w->bounds.h)
            return (int)w->id;
    }
    return -1;
}

static unsigned g_seed = 12345U;
static int rnd(int n) { g_seed = g_seed * 1103515245U + 12345U; return (int)((g_seed >> 16) % (unsigned)n); }

static int check_plan(const struct wm *m, struct wm_rect damage, struct wm_paint_plan *plan)
{
    memset(g_hits, 0, sizeof g_hits);
    g_bad = 0;
    if (wm_composite_plan(m, damage, plan) != 0) return 2;
    wm_composite_run(plan, paint, NULL);
    if (g_bad) return 3;
    for (int y = 0; y < SH; ++y)
        for (int x = 0; x < SW; ++x) {
            const int in = x >= damage.x && y >= damage.y && x < damage.x + damage.w && y < damage.y + damage.h;
            if (g_hits[y][x] != (in ? 1 : 0)) return 4;
            if (in && g_owner[y][x] != expected_owner(m, x, y)) return 5;
        }
    return 0;
}

int main(void)
{
    static struct wm m;
    static struct wm_paint_plan plan;
    struct wm_rect o;

    /* Intersection and subtraction basics. */
    CHECK(wm_rect_intersect((struct wm_rect){0, 0, 10, 10}, (struct wm_rect){5, 5, 10, 10}, &o) &&
          o.x == 5 && o.y == 5 && o.w == 5 && o.h == 5);
    CHECK(!wm_rect_intersect((struct wm_rect){0, 0, 10, 10}, (struct wm_rect){10, 0, 5, 5}, &o));
    static struct wm_rect_list list, scratch;
    list.n = 1;
    list.r[0] = (struct wm_rect){0, 0, 10, 10};
    CHECK(wm_rect_list_subtract(&list, (struct wm_rect){3, 3, 4, 4}, &scratch) == 0 && list.n == 4);
    int area = 0;
    for (uint32_t i = 0; i < list.n; ++i) area += list.r[i].w * list.r[i].h;
    CHECK(area == 100 - 16);

    /* A fixed scene: overlap, a minimized window, a maximized one later. */
    wm_init(&m, SW, SH, TASK_Y);
    CHECK(wm_create(&m, 1, (struct wm_rect){4, 4, 40, 30}) == 0);
    CHECK(wm_create(&m, 2, (struct wm_rect){20, 15, 40, 30}) == 0);
    CHECK(wm_create(&m, 3, (struct wm_rect){50, 2, 30, 20}) == 0);
    CHECK(check_plan(&m, (struct wm_rect){0, 0, SW, SH}, &plan) == 0);
    CHECK(check_plan(&m, (struct wm_rect){10, 10, 30, 55}, &plan) == 0);
    /* Damage partly off screen is clipped to it: no paint leaves the screen
     * and the on-screen part is covered once. */
    memset(g_hits, 0, sizeof g_hits);
    g_bad = 0;
    CHECK(wm_composite_plan(&m, (struct wm_rect){-20, -20, 40, 40}, &plan) == 0);
    wm_composite_run(&plan, paint, NULL);
    CHECK(!g_bad);
    for (int y = 0; y < SH; ++y)
        for (int x = 0; x < SW; ++x) CHECK(g_hits[y][x] == ((x < 20 && y < 20) ? 1 : 0));
    CHECK(wm_minimize(&m, 2) == 0);
    CHECK(check_plan(&m, (struct wm_rect){0, 0, SW, SH}, &plan) == 0);
    CHECK(wm_focus(&m, 1) == 0);   /* raised to the top */
    CHECK(check_plan(&m, (struct wm_rect){0, 0, SW, SH}, &plan) == 0);
    CHECK(wm_maximize(&m, 3) == 0);
    CHECK(check_plan(&m, (struct wm_rect){0, 0, SW, SH}, &plan) == 0);
    /* Only the maximized window and the taskbar show, as two paints. */
    CHECK(plan.count == 2);

    /* Random scenes and damage. */
    for (int round = 0; round < 300; ++round) {
        wm_init(&m, SW, SH, TASK_Y);
        const int n = 1 + rnd(12);
        for (int i = 0; i < n; ++i) {
            const int w = 2 + rnd(SW - 2), h = 2 + rnd(TASK_Y - 2);
            (void)wm_create(&m, (uint32_t)(i + 10), (struct wm_rect){rnd(SW - w + 1), rnd(TASK_Y - h + 1), w, h});
            if (rnd(5) == 0) (void)wm_minimize(&m, (uint32_t)(i + 10));
        }
        if (rnd(2)) (void)wm_focus(&m, (uint32_t)(10 + rnd(n)));
        const struct wm_rect damage = { rnd(SW), rnd(SH), 1 + rnd(SW), 1 + rnd(SH) };
        struct wm_rect clipped;
        if (!wm_rect_intersect(damage, (struct wm_rect){0, 0, SW, SH}, &clipped)) continue;
        const int rc = check_plan(&m, clipped, &plan);
        if (rc != 0) {
            fprintf(stderr, "COMPOSITOR_TEST=FAIL round=%d rc=%d\n", round, rc);
            return 1;
        }
    }

    /* A subtraction that cannot fit leaves the list as it was. */
    list.n = WM_COMPOSITOR_MAX_RECTS;
    for (uint32_t i = 0; i < list.n; ++i) list.r[i] = (struct wm_rect){(int)i * 10, 0, 9, 9};
    CHECK(wm_rect_list_subtract(&list, (struct wm_rect){3, 3, 2, 2}, &scratch) == -1);
    CHECK(list.n == WM_COMPOSITOR_MAX_RECTS && list.r[0].w == 9 && list.r[0].x == 0);

    /* Thirty-two staggered windows on the real screen size still fit. */
    wm_init(&m, 1024, 768, 728);
    for (uint32_t i = 0; i < HADEED_WM_MAX_WINDOWS; ++i)
        CHECK(wm_create(&m, i + 1, (struct wm_rect){(int)(i * 29), (int)(i * 20), 120, 80}) == 0);
    CHECK(wm_composite_plan(&m, (struct wm_rect){0, 0, 1024, 768}, &plan) == 0 && plan.count > 0U);

    puts("COMPOSITOR_TEST=PASS");
    return 0;
}
