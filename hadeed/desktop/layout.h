/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Desktop geometry. Boxes are computed for a framebuffer fb_w by fb_h and
 * written for the left-to-right layout; box_mirror_rtl gives the right-to-left
 * one. The desktop boots at SCREEN_W by SCREEN_H; the host app test checks the
 * same functions at other sizes. Needs only box.h. */
#ifndef HADEED_LAYOUT_H
#define HADEED_LAYOUT_H

#include "box.h"

#define SCREEN_W 1024
#define SCREEN_H 768

/* Bottom strip: a 1 px top border and 30 px items inset 4 px. */
#define TASKBAR_H 38
#define TASK_ITEM_INSET 4
#define TASK_ITEM_H 30

#define TASK_Y (SCREEN_H - TASKBAR_H)
#define TASK_H TASKBAR_H
#define TASK_ITEM_Y (TASK_Y + TASK_ITEM_INSET)
#define GRID_PITCH 24

#define WINDOW_X 208
#define WINDOW_Y 16
#define TERM_W 664
#define TERM_H 368
#define TERM_X 208
#define TERM_Y 334
#define DOC_W 560
#define DOC_H 424
#define DOC_X 232
#define DOC_Y 120
#define DOC_INSET 16
#define DOC_PAD 8
#define DOC_LINE_H 26
#define DOC_FOOTER_H 30
#define DOC_BASELINE 20
#define DOC_CARET_TOP 3
#define DOC_CARET_W 2
#define DOC_KEYS_W 44
#define DOC_KEYS_BASELINE 17
#define DOC_STATUS_BASELINE 21

/* Where the windows of ui/ open first; their XML has their sizes. */
#define SET_X 222
#define SET_Y 72
#define FILES_X 140
#define FILES_Y 40

#define TITLE_H 28
#define ACCENT_STRIP_H 3
#define TAB_INDICATOR_H 3
#define CLOSE_SIZE 22
#define CLOSE_INSET 3
#define CLOSE_BASELINE 17
#define TEXT_INSET 12

#define LAUNCHER_ROWS 13
#define LAUNCHER_HEADER_H 26
#define LAUNCHER_MARK 10
#define LAUNCHER_MARK_GAP 10
#define LAUNCHER_ROW_H 30
#define LAUNCHER_PAD 8
#define LAUNCHER_W 220
#define LAUNCHER_H (2 * LAUNCHER_PAD + LAUNCHER_HEADER_H + LAUNCHER_ROWS * LAUNCHER_ROW_H)

/* The panel over the clock: a month, the network, sound and USB rows, then
 * restart and power off. */
#define PANEL_PAD 10
#define PANEL_CELL_W 41
#define PANEL_CELL_H 24
#define PANEL_WEEK_DAYS 7
#define PANEL_WEEKS 6
#define PANEL_HEAD_H 34
#define PANEL_ROWS 4
#define PANEL_ROW_H 34
#define PANEL_POWER_H 32
#define PANEL_BUTTON 24
#define PANEL_LABEL_W 80
#define PANEL_GAP 6
#define PANEL_W (2 * PANEL_PAD + PANEL_WEEK_DAYS * PANEL_CELL_W)
#define PANEL_ROWS_Y (PANEL_HEAD_H + (PANEL_WEEKS + 1) * PANEL_CELL_H + PANEL_GAP)
#define PANEL_POWER_Y (PANEL_ROWS_Y + PANEL_ROWS * PANEL_ROW_H + PANEL_GAP)
#define PANEL_H (PANEL_POWER_Y + PANEL_POWER_H + PANEL_PAD)

/* A short message in the top corner on the trailing side. */
#define NOTICE_W 400
#define NOTICE_H 40
#define NOTICE_INSET 12

/* Fixed taskbar slots: the start button at the leading edge and the tray
 * (mic, language, theme, clock) at the trailing edge. The tabs share the space
 * between them. */
enum task_slot { TASK_START, TASK_MIC, TASK_LANGUAGE, TASK_THEME, TASK_CLOCK, TASK_SLOT_COUNT };
#define TASK_TABS_X 112
#define TASK_TABS_END 280 /* from the trailing edge */
#define TASK_TAB_W 144
#define TASK_TAB_GAP 4

static inline struct box layout_taskbar(int fb_w, int fb_h)
{
    return (struct box){0, fb_h - TASKBAR_H, fb_w, TASKBAR_H};
}

/* The area windows may occupy: everything above the taskbar. */
static inline struct box layout_workspace(int fb_w, int fb_h)
{
    return (struct box){0, 0, fb_w, fb_h - TASKBAR_H};
}

static inline struct box layout_task_box(int slot, int fb_w, int fb_h, int rtl)
{
    /* {leading x or distance of the right edge from fb_w, width} */
    static const struct { int at, w, trailing; } slots[TASK_SLOT_COUNT] = {
        [TASK_START] = {4, 104, 0},     [TASK_MIC] = {244, 32, 1},
        [TASK_LANGUAGE] = {196, 44, 1}, [TASK_THEME] = {104, 88, 1},
        [TASK_CLOCK] = {4, 96, 1},
    };
    /* Narrow viewports (e.g. 320px): compact tray + start slots so none overlap. */
    static const struct { int at, w, trailing; } narrow_slots[TASK_SLOT_COUNT] = {
        [TASK_START] = {4, 60, 0},      [TASK_MIC] = {176, 28, 1},
        [TASK_LANGUAGE] = {136, 36, 1}, [TASK_THEME] = {76, 56, 1},
        [TASK_CLOCK] = {4, 68, 1},
    };
    if (slot < 0 || slot >= TASK_SLOT_COUNT) return (struct box){0, 0, 0, 0};
    const int compact = fb_w < 440;
    const int at = compact ? narrow_slots[slot].at : slots[slot].at;
    const int w = compact ? narrow_slots[slot].w : slots[slot].w;
    const int trailing = compact ? narrow_slots[slot].trailing : slots[slot].trailing;
    const int x = trailing ? fb_w - at - w : at;
    return box_mirror_rtl((struct box){x, fb_h - TASKBAR_H + TASK_ITEM_INSET, w,
                                       TASK_ITEM_H}, fb_w, rtl);
}

/* Tab index of count. The tabs are of one width, narrower when they are many. */
static inline struct box layout_tab(int index, int count, int fb_w, int fb_h, int rtl)
{
    if (index < 0 || index >= count || count <= 0) return (struct box){0, 0, 0, 0};
    const int tabs_x = fb_w < 440 ? 68 : TASK_TABS_X;
    const int tabs_end = fb_w < 440 ? 208 : TASK_TABS_END;
    const int avail = fb_w - tabs_x - tabs_end - (count - 1) * TASK_TAB_GAP;
    if (avail <= 0) return (struct box){0, 0, 0, 0};
    int w = avail / count;
    if (w <= 0) return (struct box){0, 0, 0, 0};
    if (w > TASK_TAB_W) w = TASK_TAB_W;
    return box_mirror_rtl((struct box){tabs_x + index * (w + TASK_TAB_GAP),
                                       fb_h - TASKBAR_H + TASK_ITEM_INSET, w, TASK_ITEM_H}, fb_w, rtl);
}

/* The launcher opens flush on the taskbar at the leading edge. */
static inline struct box layout_launcher_menu(int fb_w, int fb_h, int rtl)
{
    return box_mirror_rtl((struct box){0, fb_h - TASKBAR_H - LAUNCHER_H, LAUNCHER_W, LAUNCHER_H},
                          fb_w, rtl);
}

static inline struct box layout_launcher_header(int fb_w, int fb_h, int rtl)
{
    const struct box menu = layout_launcher_menu(fb_w, fb_h, rtl);
    return (struct box){menu.x + 1, menu.y + 1, menu.w - 2, LAUNCHER_HEADER_H};
}

static inline struct box layout_launcher_row(int row, int fb_w, int fb_h, int rtl)
{
    const struct box menu = layout_launcher_menu(fb_w, fb_h, rtl);
    return (struct box){menu.x + LAUNCHER_PAD,
                        menu.y + LAUNCHER_PAD + LAUNCHER_HEADER_H + row * LAUNCHER_ROW_H,
                        menu.w - 2 * LAUNCHER_PAD, LAUNCHER_ROW_H};
}

/* Classic recessed tray well framing the clock at the trailing edge. */
static inline struct box layout_tray_box(int fb_w, int fb_h, int rtl)
{
    return layout_task_box(TASK_CLOCK, fb_w, fb_h, rtl);
}

/* The structured title bar rect inside the window's 1 px outer frame. */
static inline struct box window_title_box(struct box window)
{
    return (struct box){window.x + 1, window.y + 1, window.w - 2, TITLE_H - 1};
}

/* The search box appears on top of the launcher once something is typed. */
static inline struct box layout_launcher_search(int fb_w, int fb_h, int rtl)
{
    const struct box menu = layout_launcher_menu(fb_w, fb_h, rtl);
    return (struct box){menu.x, menu.y - LAUNCHER_ROW_H - 1, menu.w, LAUNCHER_ROW_H};
}

/* The menu a right click opens over a taskbar tab, from the tab's leading
 * edge. */
#define TAB_MENU_ROWS 4
#define TAB_MENU_W 160
#define TAB_MENU_H (2 * LAUNCHER_PAD + TAB_MENU_ROWS * LAUNCHER_ROW_H)

static inline struct box layout_tab_menu(struct box tab, int fb_h, int rtl)
{
    return (struct box){rtl ? tab.x + tab.w - TAB_MENU_W : tab.x, fb_h - TASKBAR_H - TAB_MENU_H,
                        TAB_MENU_W, TAB_MENU_H};
}

static inline struct box tab_menu_row_box(struct box menu, int row)
{
    return (struct box){menu.x + LAUNCHER_PAD, menu.y + LAUNCHER_PAD + row * LAUNCHER_ROW_H,
                        menu.w - 2 * LAUNCHER_PAD, LAUNCHER_ROW_H};
}

/* b, laid out inside panel from its left edge, or its mirror image there. */
static inline struct box box_inside(struct box panel, struct box b, int rtl)
{
    b = box_mirror_rtl(b, panel.w, rtl);
    return (struct box){panel.x + b.x, panel.y + b.y, b.w, b.h};
}

/* The panel stands on the taskbar at the trailing edge, over the clock. */
static inline struct box layout_panel(int fb_w, int fb_h, int rtl)
{
    return box_mirror_rtl((struct box){fb_w - TASK_ITEM_INSET - PANEL_W,
                                       fb_h - TASKBAR_H - TASK_ITEM_INSET - PANEL_H,
                                       PANEL_W, PANEL_H}, fb_w, rtl);
}

/* The month before (0) or after (1). */
static inline struct box panel_month_box(struct box panel, int after, int rtl)
{
    const int from_edge = PANEL_PAD + (after ? 0 : PANEL_BUTTON + PANEL_GAP) + PANEL_BUTTON;
    return box_inside(panel, (struct box){PANEL_W - from_edge, (PANEL_HEAD_H - PANEL_BUTTON) / 2,
                                          PANEL_BUTTON, PANEL_BUTTON}, rtl);
}

/* Row 0 holds the names of the days, rows 1 to PANEL_WEEKS the dates. */
static inline struct box panel_day_box(struct box panel, int day, int row, int rtl)
{
    return box_inside(panel, (struct box){PANEL_PAD + day * PANEL_CELL_W,
                                          PANEL_HEAD_H + row * PANEL_CELL_H,
                                          PANEL_CELL_W, PANEL_CELL_H}, rtl);
}

static inline struct box panel_row_box(struct box panel, int row)
{
    return (struct box){panel.x + 1, panel.y + PANEL_ROWS_Y + row * PANEL_ROW_H, panel.w - 2,
                        PANEL_ROW_H};
}

/* Quieter (0), louder (1) and mute (2) at the trailing end of the sound row. */
static inline struct box panel_sound_box(struct box panel, int button, int rtl)
{
    static const struct { int at, w; } buttons[3] = {{88 + 2 * PANEL_GAP + 24, 24}, {88 + PANEL_GAP, 24}, {0, 88}};
    const int y = PANEL_ROWS_Y + PANEL_ROW_H + (PANEL_ROW_H - PANEL_BUTTON) / 2;
    return box_inside(panel, (struct box){PANEL_W - PANEL_PAD - buttons[button].at - buttons[button].w,
                                          y, buttons[button].w, PANEL_BUTTON}, rtl);
}

/* Monitor (0) and Start/Stop (1) at the trailing end of the mic row. */
static inline struct box panel_mic_box(struct box panel, int button, int rtl)
{
    static const struct { int at, w; } buttons[2] = {{64 + PANEL_GAP, 56}, {0, 64}};
    const int y = PANEL_ROWS_Y + 2 * PANEL_ROW_H + (PANEL_ROW_H - PANEL_BUTTON) / 2;
    return box_inside(panel, (struct box){PANEL_W - PANEL_PAD - buttons[button].at - buttons[button].w,
                                          y, buttons[button].w, PANEL_BUTTON}, rtl);
}

/* Restart (0) and power off (1), side by side. */
static inline struct box panel_power_box(struct box panel, int off, int rtl)
{
    const int w = (PANEL_W - 2 * PANEL_PAD - PANEL_GAP) / 2;
    return box_inside(panel, (struct box){PANEL_PAD + off * (w + PANEL_GAP), PANEL_POWER_Y, w,
                                          PANEL_POWER_H}, rtl);
}

static inline struct box layout_notice(int fb_w, int rtl)
{
    const int max_w = fb_w - 2 * NOTICE_INSET;
    const int w = (max_w > 0 && max_w < NOTICE_W) ? max_w : NOTICE_W;
    return box_mirror_rtl((struct box){fb_w - NOTICE_INSET - w, NOTICE_INSET, w,
                                       NOTICE_H}, fb_w, rtl);
}

/* The build stamp in the trailing corner just above the taskbar. */
static inline struct box layout_build_stamp(int fb_w, int fb_h, int rtl)
{
    return box_mirror_rtl((struct box){fb_w - 212, fb_h - TASKBAR_H - 28, 200, 16}, fb_w, rtl);
}

/* Desktop icons: ICON_COLS tiles per row from the leading top corner. */
#define ICON_COLS 3
#define ICON_X 16
#define ICON_Y 16
#define ICON_TILE 48
#define ICON_GAP 12 /* the C11_SPACE_3 token; icon_grid.h checks they agree */

static inline struct box layout_icon_tile(int action, int fb_w, int rtl)
{
    const int pitch = ICON_TILE + ICON_GAP;
    return box_mirror_rtl((struct box){ICON_X + action % ICON_COLS * pitch,
                                       ICON_Y + action / ICON_COLS * pitch,
                                       ICON_TILE, ICON_TILE}, fb_w, rtl);
}

/* The boot framebuffer. */
static inline struct box task_box(int slot, int rtl)
{
    return layout_task_box(slot, SCREEN_W, SCREEN_H, rtl);
}

/* Titlebar buttons from the trailing end: close, maximize, minimize. */
enum window_button { WINDOW_CLOSE, WINDOW_MAXIMIZE, WINDOW_MINIMIZE, WINDOW_BUTTONS };

static inline struct box window_button_box(struct box window, int button, int rtl)
{
    const int from_edge = CLOSE_INSET + button * (CLOSE_SIZE + CLOSE_INSET);
    const int dx = rtl ? from_edge : window.w - from_edge - CLOSE_SIZE;
    return (struct box){window.x + dx, window.y + CLOSE_INSET, CLOSE_SIZE, CLOSE_SIZE};
}

static inline struct box window_close_box(struct box window, int rtl)
{
    return window_button_box(window, WINDOW_CLOSE, rtl);
}

/* The keyboard layout button at the leading end of the document's footer. */
static inline struct box document_keys_box(struct box window, int rtl)
{
    const int dx = rtl ? window.w - CLOSE_INSET - 1 - DOC_KEYS_W : CLOSE_INSET + 1;
    return (struct box){window.x + dx, window.y + window.h - DOC_FOOTER_H + CLOSE_INSET,
                        DOC_KEYS_W, DOC_FOOTER_H - 2 * CLOSE_INSET - 1};
}

static inline struct box launcher_row_box(int row, int rtl)
{
    return layout_launcher_row(row, SCREEN_W, SCREEN_H, rtl);
}

#endif
