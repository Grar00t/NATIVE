/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 * Negative controls for signed integer overflow and negative-coordinate
 * handling in wm_resize(), wm_mirror(), and wm_rect_list_subtract(). */
#include <limits.h>
#include <stdint.h>
#include <stdio.h>

#include "window_manager.h"
#include "wm.h"

static int failures;
#define CHECK(c) do { \
    if (!(c)) { \
        ++failures; \
        fprintf(stderr, "WM_FB_NEG_TEST=FAIL line=%d: %s\n", __LINE__, #c); \
    } \
} while (0)

static void check_rect_clamped(const struct wm_rect *r, int width, int taskbar_y)
{
    CHECK(r->x >= 0 && r->y >= 0);
    CHECK(r->w >= 0 && r->h >= 0);
    CHECK(r->w <= width && r->h <= taskbar_y);
    CHECK((int64_t)r->x + r->w <= (int64_t)width);
    CHECK((int64_t)r->y + r->h <= (int64_t)taskbar_y);
}

static void test_wm_resize_neg(void)
{
    static struct wm m;
    wm_init(&m, 1024, 768, 728);
    CHECK(wm_create(&m, 1U, (struct wm_rect){10, 20, 100, 80}) == 0);
    CHECK(wm_create(&m, 2U, (struct wm_rect){10, 20, 100, 80}) == 0);
    CHECK(wm_create(&m, 3U, (struct wm_rect){10, 20, 100, 80}) == 0);
    CHECK(wm_create(&m, 4U, (struct wm_rect){10, 20, 100, 80}) == 0);

    /* Inject adversarial INT32_MAX / INT32_MIN / negative dimensions. */
    m.windows[0].bounds = (struct wm_rect){INT32_MAX, INT32_MAX, 100, 100};
    m.windows[0].restore_bounds = (struct wm_rect){500, 500, INT32_MAX, INT32_MAX};

    m.windows[1].bounds = (struct wm_rect){INT32_MIN, INT32_MIN, -50, -60};
    m.windows[1].restore_bounds = (struct wm_rect){-10, -20, INT32_MIN, INT32_MIN};

    m.windows[2].bounds = (struct wm_rect){INT32_MAX, INT32_MAX, INT32_MAX, INT32_MAX};
    m.windows[2].restore_bounds = (struct wm_rect){INT32_MAX - 5, INT32_MAX - 5, 100, 100};

    m.windows[3].bounds = (struct wm_rect){100, 100, -1, -1};
    m.windows[3].restore_bounds = (struct wm_rect){INT32_MAX, -100, -50, INT32_MAX};

    wm_resize(&m, 800, 600, 560);

    for (uint32_t i = 0U; i < m.count; ++i) {
        check_rect_clamped(&m.windows[i].bounds, 800, 560);
        check_rect_clamped(&m.windows[i].restore_bounds, 800, 560);
    }
    CHECK(m.windows[1].bounds.w == 0 && m.windows[1].bounds.h == 0);
    CHECK(m.windows[1].restore_bounds.w == 0 && m.windows[1].restore_bounds.h == 0);
    CHECK(m.windows[3].bounds.w == 0 && m.windows[3].bounds.h == 0);
}

static void test_wm_mirror_neg(void)
{
    static struct wm m;
    wm_init(&m, 1024, 768, 728);
    CHECK(wm_create(&m, 1U, (struct wm_rect){100, 50, 200, 150}) == 0);
    CHECK(wm_create(&m, 2U, (struct wm_rect){10, 10, 20, 20}) == 0);
    CHECK(wm_create(&m, 3U, (struct wm_rect){10, 10, 20, 20}) == 0);

    m.windows[1].bounds = (struct wm_rect){INT32_MAX, 0, 100, 50};
    m.windows[1].restore_bounds = (struct wm_rect){INT32_MAX, 0, INT32_MAX, 50};

    m.windows[2].bounds = (struct wm_rect){INT32_MIN, 0, 100, 50};
    m.windows[2].restore_bounds = (struct wm_rect){-100, 0, -50, 50};

    wm_mirror(&m);
    CHECK(m.windows[0].bounds.x == 1024 - (100 + 200));
    CHECK(m.windows[1].bounds.x == (int)((int64_t)1024 - ((int64_t)INT32_MAX + 100)));
    CHECK(m.windows[1].restore_bounds.x == INT32_MIN);
    CHECK(m.windows[2].bounds.x == INT32_MAX);
    CHECK(m.windows[2].restore_bounds.x == -100);

    wm_mirror(&m);
    CHECK(m.windows[0].bounds.x == 100);
}

static void test_wm_rect_list_subtract_neg(void)
{
    static struct wm_rect_list list;
    static struct wm_rect_list scratch;

    /* Overflowing x + w / y + h near INT32_MAX. */
    list.n = 1U;
    list.r[0] = (struct wm_rect){INT32_MAX - 10, INT32_MAX - 10, 100, 100};
    CHECK(wm_rect_list_subtract(&list, (struct wm_rect){INT32_MAX - 5, INT32_MAX - 5, 100, 100}, &scratch) == 0);

    /* Extreme INT32_MAX bounds & dimensions. */
    list.n = 1U;
    list.r[0] = (struct wm_rect){INT32_MAX, INT32_MAX, INT32_MAX, INT32_MAX};
    CHECK(wm_rect_list_subtract(&list, (struct wm_rect){INT32_MAX, INT32_MAX, 10, 10}, &scratch) == 0);

    /* INT32_MIN origin with huge width/height minus negative cut. */
    list.n = 1U;
    list.r[0] = (struct wm_rect){INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX};
    CHECK(wm_rect_list_subtract(&list, (struct wm_rect){-100, -100, 50, 50}, &scratch) == 0);

    /* Negative origin exact subtraction check. */
    list.n = 1U;
    list.r[0] = (struct wm_rect){-50, -50, 100, 100};
    CHECK(wm_rect_list_subtract(&list, (struct wm_rect){-20, -20, 40, 40}, &scratch) == 0);
    int64_t area = 0;
    for (uint32_t i = 0U; i < list.n; ++i) {
        CHECK(list.r[i].w > 0 && list.r[i].h > 0);
        area += (int64_t)list.r[i].w * (int64_t)list.r[i].h;
    }
    CHECK(area == 100 * 100 - 40 * 40);

    /* Negative width/height rect and non-overlapping INT32_MAX cut. */
    list.n = 1U;
    list.r[0] = (struct wm_rect){0, 0, -10, -10};
    CHECK(wm_rect_list_subtract(&list, (struct wm_rect){0, 0, 10, 10}, &scratch) == 0);
    CHECK(list.n == 0U);

    list.n = 1U;
    list.r[0] = (struct wm_rect){0, 0, 100, 100};
    CHECK(wm_rect_list_subtract(&list, (struct wm_rect){INT32_MAX, INT32_MAX, INT32_MAX, INT32_MAX}, &scratch) == 0);
    CHECK(list.n == 1U && list.r[0].w == 100 && list.r[0].h == 100);
}

int main(void)
{
    test_wm_resize_neg();
    test_wm_mirror_neg();
    test_wm_rect_list_subtract_neg();
    if (failures != 0) {
        fprintf(stderr, "WM_FB_NEG_TEST=FAIL failures=%d\n", failures);
        return 1;
    }
    puts("WM_FB_NEG_TEST=PASS");
    return 0;
}
