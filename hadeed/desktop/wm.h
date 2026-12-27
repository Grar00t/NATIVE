/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_WM_H
#define HADEED_WM_H

#include <stdint.h>

#define HADEED_WM_MAX_WINDOWS 32

enum wm_mode {
    WM_NORMAL = 0,
    WM_MINIMIZED = 1,
    WM_MAXIMIZED = 2
};

struct wm_rect {
    int x;
    int y;
    int w;
    int h;
};

struct wm_window {
    uint32_t id;
    uint8_t open;
    uint8_t mode;
    uint8_t focused;
    uint8_t minimized_from_maximized;

    struct wm_rect bounds;
    struct wm_rect restore_bounds;
};

struct wm {
    struct wm_window windows[HADEED_WM_MAX_WINDOWS];
    uint32_t count;
    uint32_t focused_id;
    int screen_width;
    int screen_height;
    int taskbar_y;
};

void wm_init(
    struct wm *manager,
    int width,
    int height,
    int taskbar_y
);

/* Updates screen geometry on dynamic display resize, clamping open windows. */
void wm_resize(
    struct wm *manager,
    int width,
    int height,
    int taskbar_y
);

int wm_create(
    struct wm *manager,
    uint32_t id,
    struct wm_rect bounds
);

int wm_minimize(struct wm *manager, uint32_t id);
int wm_maximize(struct wm *manager, uint32_t id);
int wm_restore(struct wm *manager, uint32_t id);
int wm_focus(struct wm *manager, uint32_t id);
int wm_close(struct wm *manager, uint32_t id);
/* Moves a window in WM_NORMAL mode; the new bounds must fit the workspace.
 * They also become the bounds a later restore returns to. */
int wm_move(struct wm *manager, uint32_t id, struct wm_rect bounds);
/* Reflects every window, and every saved restore position, across the
 * vertical centre line, for a change of layout direction. */
void wm_mirror(struct wm *manager);
/* enum wm_mode of a window, or -1 when there is none with that id. */
int wm_mode(const struct wm *manager, uint32_t id);
/* Current bounds of a window; -1 when there is none with that id. */
int wm_bounds(const struct wm *manager, uint32_t id, struct wm_rect *out);

#endif
