/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
 *
 * The C door to the C++ applications. The desktop owns the windows and their
 * frames; an application owns what is inside, laid out by its XML file. */
#ifndef HADEED_UI_H
#define HADEED_UI_H

#include "hal.h"

#ifdef __cplusplus
extern "C" {
#endif

enum ui_app { UI_CALCULATOR, UI_SHEET, UI_DEVICES, UI_MEMORY, UI_SETTINGS, UI_FILES, UI_VIEWER, UI_APPS };
enum ui_key {
    UI_KEY_LEFT, UI_KEY_RIGHT, UI_KEY_UP, UI_KEY_DOWN, UI_KEY_HOME, UI_KEY_END, UI_KEY_DELETE,
    UI_KEY_PAGE_UP, UI_KEY_PAGE_DOWN, UI_KEY_TAB, UI_KEY_ESCAPE, UI_KEY_SAVE, UI_KEY_NEW
};

/* Loads every layout. 0, or one more than the application whose XML is wrong. */
int ui_start(const struct hal *hal);
const char *ui_title(enum ui_app app, int arabic);
/* The size its layout asks for, without the window frame. */
void ui_size(enum ui_app app, int *w, int *h);
void ui_draw(enum ui_app app, struct hal_box area, int pointer_x, int pointer_y, int active, int arabic);
void ui_click(enum ui_app app, struct hal_box area, int x, int y, int arabic);
/* Printable ASCII, '\b' or '\n'. */
void ui_char(enum ui_app app, char c);
/* 0 when the application has no use for the key now. */
int ui_command(enum ui_app app, enum ui_key key);
/* A number for the button at a point, 0 for none: a change needs a redraw. */
int ui_hover(enum ui_app app, struct hal_box area, int x, int y, int arabic);
/* Loads a file into the Viewer: a picture, an HTML or text document, or a ZIP,
 * DOCX or XLSX archive, told apart by their bytes. */
void ui_view(const char *path);
/* 1 while the application holds changes that no file has. */
int ui_unsaved(void);

/* The one question the desktop asks before anything that cannot be undone.
 * While it shows, it takes every key and click. "No" is what Enter and Escape
 * give, and "yes" is not taken in the first moments, so that a double click
 * or a key held down does not answer. The strings, English then Arabic, must
 * stay valid until the answer. yes() may ask again. */
struct ui_question { const char *title[2], *text[2], *yes[2]; };
#define UI_QUESTION_GUARD_MS 600U
void ui_ask(const struct ui_question *question, void (*yes)(void));
int ui_asking(void);
struct hal_box ui_question_box(int screen_w, int screen_h);
void ui_question_draw(struct hal_box area, int pointer_x, int pointer_y, int arabic);
void ui_question_click(struct hal_box area, int x, int y, int arabic);
void ui_question_char(char c);
void ui_question_command(enum ui_key key);
int ui_question_hover(struct hal_box area, int x, int y, int arabic);

#ifdef __cplusplus
}
#endif
#endif
