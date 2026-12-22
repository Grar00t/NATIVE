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

#define WINDOW_W 400
#define WINDOW_H 302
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
#define DOC_ROWS ((DOC_H - TITLE_H - DOC_PAD - DOC_FOOTER_H) / DOC_LINE_H)
#define DOC_BASELINE 20
#define DOC_CARET_TOP 3
#define DOC_CARET_W 2
#define DOC_KEYS_W 44
#define DOC_KEYS_BASELINE 17
#define DOC_STATUS_BASELINE 21

/* Settings: one row per subsystem, a toggle at the trailing end of some. */
#define SET_W 580
#define SET_H 420
#define SET_X 222
#define SET_Y 72
#define SET_TOP 12
#define SET_ROW_H 44
#define SET_ROWS 8
#define SET_LABEL_W 150
#define SET_BUTTON_W 104
#define SET_BUTTON_H 28
#define SET_BASELINE 27

/* Files: a bar with the drive buttons and Up, then one row per entry and a
 * footer that pages through a long directory. */
#define FILES_W 560
#define FILES_H 470
#define FILES_X 140
#define FILES_Y 40
#define FILES_BAR_H 40
#define FILES_ROW_H 26
#define FILES_FOOTER_H 30
#define FILES_ROWS ((FILES_H - TITLE_H - FILES_BAR_H - FILES_FOOTER_H - 2) / FILES_ROW_H)
#define FILES_BUTTON_W 48
#define FILES_BUTTON_H 28
#define FILES_BASELINE 18

#define TITLE_H 28
#define ACCENT_STRIP_H 3
#define TAB_INDICATOR_H 2
#define CLOSE_SIZE 22
#define CLOSE_INSET 3
#define CLOSE_BASELINE 17
#define TEXT_INSET 12

#define LAUNCHER_ROWS 9
#define LAUNCHER_ROW_H 32
#define LAUNCHER_PAD 8
#define LAUNCHER_W 220
#define LAUNCHER_H (2 * LAUNCHER_PAD + LAUNCHER_ROWS * LAUNCHER_ROW_H)

/* The panel over the clock: a month, the network, sound and USB rows, then
 * restart and power off. */
#define PANEL_PAD 10
#define PANEL_CELL_W 41
#define PANEL_CELL_H 24
#define PANEL_WEEK_DAYS 7
#define PANEL_WEEKS 6
#define PANEL_HEAD_H 34
#define PANEL_ROWS 3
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

/* Taskbar slots. The first four sit at a fixed offset from the leading edge,
 * the tray (language, theme, clock) at a fixed offset from the trailing edge,
 * so a wider framebuffer opens space between them. */
enum task_slot {
    TASK_START, TASK_MEMORY, TASK_TERMINAL, TASK_DOCUMENT,
    TASK_LANGUAGE, TASK_THEME, TASK_CLOCK, TASK_FILES, TASK_SETTINGS, TASK_SLOT_COUNT
};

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
        [TASK_START] = {4, 104, 0},       [TASK_MEMORY] = {112, 144, 0},
        [TASK_TERMINAL] = {260, 144, 0},  [TASK_DOCUMENT] = {408, 144, 0},
        [TASK_LANGUAGE] = {196, 44, 1},   [TASK_THEME] = {104, 88, 1},
        [TASK_CLOCK] = {4, 96, 1},
        [TASK_FILES] = {556, 108, 0},     [TASK_SETTINGS] = {668, 108, 0},
    };
    if (slot < 0 || slot >= TASK_SLOT_COUNT) return (struct box){0, 0, 0, 0};
    const int x = slots[slot].trailing ? fb_w - slots[slot].at - slots[slot].w : slots[slot].at;
    return box_mirror_rtl((struct box){x, fb_h - TASKBAR_H + TASK_ITEM_INSET, slots[slot].w,
                                       TASK_ITEM_H}, fb_w, rtl);
}

/* The launcher opens flush on the taskbar at the leading edge. */
static inline struct box layout_launcher_menu(int fb_w, int fb_h, int rtl)
{
    return box_mirror_rtl((struct box){0, fb_h - TASKBAR_H - LAUNCHER_H, LAUNCHER_W, LAUNCHER_H},
                          fb_w, rtl);
}

static inline struct box layout_launcher_row(int row, int fb_w, int fb_h, int rtl)
{
    const struct box menu = layout_launcher_menu(fb_w, fb_h, rtl);
    return (struct box){menu.x + LAUNCHER_PAD, menu.y + LAUNCHER_PAD + row * LAUNCHER_ROW_H,
                        menu.w - 2 * LAUNCHER_PAD, LAUNCHER_ROW_H};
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

/* Restart (0) and power off (1), side by side. */
static inline struct box panel_power_box(struct box panel, int off, int rtl)
{
    const int w = (PANEL_W - 2 * PANEL_PAD - PANEL_GAP) / 2;
    return box_inside(panel, (struct box){PANEL_PAD + off * (w + PANEL_GAP), PANEL_POWER_Y, w,
                                          PANEL_POWER_H}, rtl);
}

static inline struct box layout_notice(int fb_w, int rtl)
{
    return box_mirror_rtl((struct box){fb_w - NOTICE_INSET - NOTICE_W, NOTICE_INSET, NOTICE_W,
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

/* The toggle of a settings row, at the trailing end of the row. */
static inline struct box settings_button_box(struct box window, int row, int rtl)
{
    const int y = window.y + TITLE_H + SET_TOP + row * SET_ROW_H + (SET_ROW_H - SET_BUTTON_H) / 2;
    const int dx = rtl ? 16 : window.w - 16 - SET_BUTTON_W;
    return (struct box){window.x + dx, y, SET_BUTTON_W, SET_BUTTON_H};
}

static inline struct box settings_row_box(struct box window, int row)
{
    return (struct box){window.x + 1, window.y + TITLE_H + SET_TOP + row * SET_ROW_H,
                        window.w - 2, SET_ROW_H};
}

/* Files bar buttons from the leading edge: 0 is C:, 1 is D:, 2 is Up. */
static inline struct box files_button_box(struct box window, int index, int rtl)
{
    const int x = 8 + index * (FILES_BUTTON_W + 6);
    const int dx = rtl ? window.w - x - FILES_BUTTON_W : x;
    return (struct box){window.x + dx, window.y + TITLE_H + (FILES_BAR_H - FILES_BUTTON_H) / 2,
                        FILES_BUTTON_W, FILES_BUTTON_H};
}

static inline struct box files_row_box(struct box window, int row)
{
    return (struct box){window.x + 1, window.y + TITLE_H + FILES_BAR_H + row * FILES_ROW_H,
                        window.w - 2, FILES_ROW_H};
}

static inline struct box files_footer_box(struct box window)
{
    return (struct box){window.x + 1, window.y + window.h - FILES_FOOTER_H - 1, window.w - 2,
                        FILES_FOOTER_H};
}

static inline struct box launcher_row_box(int row, int rtl)
{
    return layout_launcher_row(row, SCREEN_W, SCREEN_H, rtl);
}

#endif
