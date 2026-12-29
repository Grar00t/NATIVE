/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "wm.h"
#include <stddef.h>
#include <stdint.h>

/* The array is ordered bottom-to-top. No heap, libc or OS calls. */
static int valid_manager(const struct wm *m)
{
    return m && m->screen_width > 0 && m->screen_height > 0 &&
           m->taskbar_y > 0 && m->taskbar_y <= m->screen_height &&
           m->count <= HADEED_WM_MAX_WINDOWS;
}

static int valid_rect(const struct wm_rect *r)
{
    return r && r->w > 0 && r->h > 0 && r->x >= 0 && r->y >= 0;
}

static int fits(const struct wm *m, const struct wm_rect *r)
{
    return valid_rect(r) && r->x < m->screen_width &&
           r->y < m->taskbar_y && r->w <= m->screen_width - r->x &&
           r->h <= m->taskbar_y - r->y;
}

static int locate(const struct wm *m, uint32_t id)
{
    for (uint32_t i = 0; i < m->count; ++i)
        if (m->windows[i].id == id) return (int)i;
    return -1;
}

static void refresh_focus(struct wm *m)
{
    int selected = -1;
    for (uint32_t i = 0; i < m->count; ++i) {
        if (m->windows[i].open && m->windows[i].mode != WM_MINIMIZED)
            selected = (int)i;
        m->windows[i].focused = 0;
    }
    m->focused_id = 0; /* A focused flag disambiguates valid ID zero. */
    if (selected >= 0) {
        m->windows[selected].focused = 1;
        m->focused_id = m->windows[selected].id;
    }
}

static void raise_to_top(struct wm *m, uint32_t index)
{
    struct wm_window selected = m->windows[index];
    for (uint32_t i = index; i + 1 < m->count; ++i)
        m->windows[i] = m->windows[i + 1];
    m->windows[m->count - 1] = selected;
}

void wm_init(struct wm *manager, int width, int height, int taskbar_y)
{
    if (!manager) return;
    manager->count = 0;
    manager->focused_id = 0;
    manager->screen_width = width;
    manager->screen_height = height;
    manager->taskbar_y = taskbar_y;
    for (uint32_t i = 0; i < HADEED_WM_MAX_WINDOWS; ++i) {
        struct wm_window *w = &manager->windows[i];
        w->id = 0;
        w->open = 0;
        w->mode = WM_NORMAL;
        w->focused = 0;
        w->minimized_from_maximized = 0;
        w->bounds = (struct wm_rect){0, 0, 0, 0};
        w->restore_bounds = (struct wm_rect){0, 0, 0, 0};
    }
}

static void clamp_rect_to_workspace(const struct wm *m, struct wm_rect *r)
{
    if (r->w < 0) r->w = 0;
    if (r->h < 0) r->h = 0;
    if (r->w > m->screen_width) r->w = m->screen_width;
    if (r->h > m->taskbar_y) r->h = m->taskbar_y;
    if (r->x < 0) r->x = 0;
    if (r->y < 0) r->y = 0;
    if ((int64_t)r->x + r->w > m->screen_width) r->x = m->screen_width - r->w;
    if ((int64_t)r->y + r->h > m->taskbar_y) r->y = m->taskbar_y - r->h;
}

void wm_resize(struct wm *manager, int width, int height, int taskbar_y)
{
    if (!manager || width <= 0 || height <= 0 || taskbar_y <= 0 || taskbar_y > height)
        return;
    manager->screen_width = width;
    manager->screen_height = height;
    manager->taskbar_y = taskbar_y;
    for (uint32_t i = 0; i < manager->count; ++i) {
        struct wm_window *w = &manager->windows[i];
        if (!w->open) continue;
        clamp_rect_to_workspace(manager, &w->restore_bounds);
        if (w->mode == WM_MAXIMIZED) {
            w->bounds = (struct wm_rect){0, 0, width, taskbar_y};
        } else {
            clamp_rect_to_workspace(manager, &w->bounds);
        }
    }
}

int wm_create(struct wm *manager, uint32_t id, struct wm_rect bounds)
{
    if (!valid_manager(manager) || !fits(manager, &bounds) ||
        manager->count == HADEED_WM_MAX_WINDOWS || locate(manager, id) >= 0)
        return -1;
    struct wm_window *w = &manager->windows[manager->count++];
    w->id = id;
    w->open = 1;
    w->mode = WM_NORMAL;
    w->focused = 0;
    w->minimized_from_maximized = 0;
    w->bounds = bounds;
    w->restore_bounds = bounds;
    refresh_focus(manager);
    return 0;
}

int wm_focus(struct wm *manager, uint32_t id)
{
    if (!valid_manager(manager)) return -1;
    int index = locate(manager, id);
    if (index < 0 || !manager->windows[index].open ||
        manager->windows[index].mode == WM_MINIMIZED) return -1;
    raise_to_top(manager, (uint32_t)index);
    refresh_focus(manager);
    return 0;
}

int wm_minimize(struct wm *manager, uint32_t id)
{
    if (!valid_manager(manager)) return -1;
    int index = locate(manager, id);
    if (index < 0 || !manager->windows[index].open) return -1;
    struct wm_window *w = &manager->windows[index];
    if (w->mode == WM_MINIMIZED) return 0;
    w->minimized_from_maximized = (w->mode == WM_MAXIMIZED);
    if (w->mode == WM_NORMAL)
        w->restore_bounds = w->bounds;
    w->mode = WM_MINIMIZED;
    refresh_focus(manager);
    return 0;
}

int wm_maximize(struct wm *manager, uint32_t id)
{
    if (!valid_manager(manager)) return -1;
    int index = locate(manager, id);
    if (index < 0 || !manager->windows[index].open) return -1;
    struct wm_window *w = &manager->windows[index];
    if (w->mode == WM_NORMAL) w->restore_bounds = w->bounds;
    w->bounds = (struct wm_rect){0, 0, manager->screen_width, manager->taskbar_y};
    w->mode = WM_MAXIMIZED;
    w->minimized_from_maximized = 0;
    return wm_focus(manager, id);
}

int wm_restore(struct wm *manager, uint32_t id)
{
    if (!valid_manager(manager)) return -1;

    int index = locate(manager, id);
    if (index < 0 || !manager->windows[index].open)
        return -1;

    struct wm_window *w = &manager->windows[index];

    if (w->mode == WM_MINIMIZED &&
        w->minimized_from_maximized) {
        w->bounds = (struct wm_rect){
            0, 0, manager->screen_width, manager->taskbar_y
        };
        w->mode = WM_MAXIMIZED;
    } else if (w->mode != WM_NORMAL) {
        if (!fits(manager, &w->restore_bounds))
            return -1;

        w->bounds = w->restore_bounds;
        w->mode = WM_NORMAL;
    }

    w->minimized_from_maximized = 0;
    return wm_focus(manager, id);
}

int wm_close(struct wm *manager, uint32_t id)
{
    if (!valid_manager(manager)) return -1;
    int index = locate(manager, id);
    if (index < 0 || !manager->windows[index].open) return -1;
    for (uint32_t i = (uint32_t)index; i + 1 < manager->count; ++i)
        manager->windows[i] = manager->windows[i + 1];
    --manager->count;
    struct wm_window *last = &manager->windows[manager->count];
    *last = (struct wm_window){0};
    refresh_focus(manager);
    return 0;
}

int wm_move(struct wm *manager, uint32_t id, struct wm_rect bounds)
{
    if (!valid_manager(manager) || !fits(manager, &bounds)) return -1;
    int index = locate(manager, id);
    if (index < 0 || !manager->windows[index].open ||
        manager->windows[index].mode != WM_NORMAL) return -1;
    manager->windows[index].bounds = bounds;
    manager->windows[index].restore_bounds = bounds;
    return 0;
}

static void mirror_rect(const struct wm *m, struct wm_rect *r)
{
    if (r->w > 0) {
        int64_t nx = (int64_t)m->screen_width - ((int64_t)r->x + r->w);
        if (nx < INT32_MIN) nx = INT32_MIN;
        if (nx > INT32_MAX) nx = INT32_MAX;
        r->x = (int)nx;
    }
}

void wm_mirror(struct wm *manager)
{
    if (!valid_manager(manager)) return;
    for (uint32_t i = 0; i < manager->count; ++i) {
        mirror_rect(manager, &manager->windows[i].bounds);
        mirror_rect(manager, &manager->windows[i].restore_bounds);
    }
}

int wm_mode(const struct wm *manager, uint32_t id)
{
    if (!valid_manager(manager)) return -1;
    const int index = locate(manager, id);
    return index < 0 ? -1 : (int)manager->windows[index].mode;
}

int wm_bounds(const struct wm *manager, uint32_t id, struct wm_rect *out)
{
    if (!valid_manager(manager) || !out) return -1;
    const int index = locate(manager, id);
    if (index < 0) return -1;
    *out = manager->windows[index].bounds;
    return 0;
}
