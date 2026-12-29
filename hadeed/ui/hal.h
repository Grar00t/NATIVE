/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
 *
 * The hardware abstraction layer of the C++ interface: everything it may ask
 * of the machine, as one table of C functions. desktop/hal.inc fills it from
 * the drivers; tests/ui_test.cpp fills it from memory. Code in ui/ includes
 * no driver header. */
#ifndef HADEED_UI_HAL_H
#define HADEED_UI_HAL_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct hal_box { int x, y, w, h; };

/* Colours by purpose; the theme decides what they look like. */
enum hal_ink {
    HAL_SURFACE, HAL_PANEL, HAL_BORDER, HAL_BORDER_STRONG, HAL_TEXT, HAL_MUTED, HAL_ACCENT,
    HAL_ACCENT_TEXT, HAL_INKS
};
enum hal_font { HAL_FONT_UI, HAL_FONT_MONO };
enum hal_align { HAL_LEFT, HAL_CENTER, HAL_RIGHT };
enum hal_file { HAL_FILE_OK, HAL_FILE_MISSING, HAL_FILE_TOO_LARGE, HAL_FILE_FAILED };

#define HAL_KIND_CHARS 32
#define HAL_TEXT_CHARS 96
struct hal_device {
    char kind[HAL_KIND_CHARS];   /* "Network" */
    char detail[HAL_TEXT_CHARS]; /* what it is and its state, read now */
    int working;                 /* a driver runs it */
};

/* A page of rows the machine fills in: a name, a value and perhaps a button.
 * Row texts are in the language asked for; NULL for no button. */
enum hal_page { HAL_PAGE_MEMORY, HAL_PAGE_SETTINGS };
struct hal_row {
    const char *name, *button;
    char value[HAL_TEXT_CHARS];
    int muted;
};

/* The folder that is open, and what can be asked of it. */
enum hal_browse { HAL_BROWSE_C, HAL_BROWSE_D, HAL_BROWSE_UP, HAL_BROWSE_OPEN };
struct hal_folder {
    const char *path;            /* D:\SUB\ */
    int count, skipped, failed;  /* entries, those over the limit, no volume */
    int has_c, has_d;
};
struct hal_entry { const char *name; unsigned size; int folder; };

/* One entry of a ZIP archive, copied out; the name is the file's own bytes. */
struct hal_zip_entry { char name[HAL_TEXT_CHARS]; unsigned size; int folder; };

struct hal {
    /* Display. Text is UTF-8; x is the left edge, centre or right edge. */
    void (*fill)(struct hal_box b, enum hal_ink ink);
    void (*clip)(const struct hal_box *b); /* NULL lifts it */
    int (*text_width)(enum hal_font font, const char *utf8);
    void (*text)(enum hal_font font, int x, int baseline, enum hal_align align, const char *utf8,
                 enum hal_ink ink);
    /* Storage: whole files, by a path such as D:\SHEET.CSV. */
    enum hal_file (*read_file)(const char *path, void *bytes, size_t capacity, size_t *size);
    enum hal_file (*write_file)(const char *path, const void *bytes, size_t size);
    /* The machine: device index, or 0 past the last one. */
    int (*device)(unsigned index, struct hal_device *out);
    int (*row)(enum hal_page page, unsigned index, int arabic, struct hal_row *out);
    void (*press)(enum hal_page page, unsigned index);
    void (*folder)(struct hal_folder *out);
    int (*entry)(unsigned index, struct hal_entry *out);
    void (*browse)(enum hal_browse what, unsigned index);
    unsigned (*milliseconds)(void);
    void (*log)(const char *line);
    /* A w by h picture of 0xAABBGGRR pixels, scaled to fill b. */
    void (*picture)(struct hal_box b, const unsigned *pixels, int w, int h);
    /* The decoders; desktop/codecs.h says what each returns. */
    int (*decode_image)(const void *bytes, size_t size, unsigned *pixels, size_t max_pixels,
                        int *width, int *height);
    long (*html_text)(const void *bytes, size_t size, char *out, size_t capacity);
    int (*zip_entry)(const void *zip, size_t size, unsigned index, struct hal_zip_entry *entry);
    long (*zip_read)(const void *zip, size_t size, unsigned index, void *out, size_t capacity);
};

#ifdef __cplusplus
}
#endif
#endif
