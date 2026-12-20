/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Desktop geometry at 1024x768. Every box is written for the left-to-right
 * layout; box_mirror_rtl gives the right-to-left one. Include after theme.h. */
#ifndef HADEED_LAYOUT_H
#define HADEED_LAYOUT_H

static inline struct box box_mirror_rtl(struct box r, int rtl)
{
    return rtl ? (struct box){SCREEN_W - (r.x + r.w), r.y, r.w, r.h} : r;
}

#define TASK_Y 730
#define TASK_H (SCREEN_H - TASK_Y)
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

#define TITLE_H 28
#define ACCENT_STRIP_H 3
#define TAB_INDICATOR_H 2
#define CLOSE_SIZE 22
#define CLOSE_INSET 3
#define CLOSE_BASELINE 17
#define TEXT_INSET 12

#define LAUNCHER_ROWS 5
#define LAUNCHER_ROW_H 32
#define LAUNCHER_PAD 8
#define LAUNCHER_W 220
#define LAUNCHER_H (2 * LAUNCHER_PAD + LAUNCHER_ROWS * LAUNCHER_ROW_H)

#define TASK_ITEM_Y 734
#define TASK_ITEM_H 30
static const struct box launcher_button_ltr = {4, TASK_ITEM_Y, 104, TASK_ITEM_H};
static const struct box task_memory_ltr = {112, TASK_ITEM_Y, 144, TASK_ITEM_H};
static const struct box task_terminal_ltr = {260, TASK_ITEM_Y, 144, TASK_ITEM_H};
static const struct box task_document_ltr = {408, TASK_ITEM_Y, 144, TASK_ITEM_H};
static const struct box lang_toggle_ltr = {784, TASK_ITEM_Y, 44, TASK_ITEM_H};
static const struct box theme_toggle_ltr = {832, TASK_ITEM_Y, 88, TASK_ITEM_H};
static const struct box clock_ltr = {924, TASK_ITEM_Y, 96, TASK_ITEM_H};
static const struct box launcher_menu_ltr = {0, TASK_Y - LAUNCHER_H, LAUNCHER_W, LAUNCHER_H};
static const struct box build_stamp_ltr = {812, 702, 200, 16};

/* The close button sits at the trailing end of a window's titlebar. */
static inline struct box window_close_box(struct box window, int rtl)
{
    const int dx = rtl ? CLOSE_INSET : window.w - CLOSE_INSET - CLOSE_SIZE;
    return (struct box){window.x + dx, window.y + CLOSE_INSET, CLOSE_SIZE, CLOSE_SIZE};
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
    const struct box menu = box_mirror_rtl(launcher_menu_ltr, rtl);
    return (struct box){menu.x + LAUNCHER_PAD, menu.y + LAUNCHER_PAD + row * LAUNCHER_ROW_H,
                        menu.w - 2 * LAUNCHER_PAD, LAUNCHER_ROW_H};
}

#endif
