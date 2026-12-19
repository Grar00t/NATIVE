/* Copyright (c) 2026 Suliman Alshammari. MIT. */
#ifndef HADEED_WM_H
#define HADEED_WM_H
#include <stdint.h>
#define HADEED_WM_MAX_WINDOWS 32
enum wm_mode { WM_NORMAL = 0, WM_MINIMIZED = 1, WM_MAXIMIZED = 2 };
struct wm_rect { int x, y, w, h; };
struct wm_window {
    uint32_t id;
    uint8_t open, mode, focused;
    struct wm_rect bounds, restore_bounds;
};
struct wm {
    struct wm_window windows[HADEED_WM_MAX_WINDOWS];
    uint32_t count, focused_id;
    int screen_width, screen_height, taskbar_y;
};
void wm_init(struct wm *manager, int width, int height, int taskbar_y);
int wm_create(struct wm *manager, uint32_t id, struct wm_rect bounds);
int wm_minimize(struct wm *manager, uint32_t id);
int wm_maximize(struct wm *manager, uint32_t id);
int wm_restore(struct wm *manager, uint32_t id);
int wm_focus(struct wm *manager, uint32_t id);
int wm_close(struct wm *manager, uint32_t id);
#endif
