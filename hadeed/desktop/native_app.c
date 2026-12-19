#include <stddef.h>
#include <stdint.h>
#include <SheenBidi/SheenBidi.h>
#include "plutovg.h"
#include "fat32.h"

#define APP_SCREEN_W 1024
#define APP_SCREEN_H 768
#define APP_DOC_CAP  4096

#define PS2_DATA_PORT   0x60U
#define PS2_STATUS_PORT 0x64U
#define PS2_STATUS_OBF  0x01U
#define PS2_STATUS_AUX  0x20U

typedef struct {
    uint32_t *framebuffer;
    int       width;
    int       height;
    int       cursor_x;
    int       cursor_y;
    uint8_t   mouse_buttons;
    uint8_t   mouse_cycle;
    int8_t    mouse_pkt[3];
    uint8_t   shift_down;
    char      doc_buf[APP_DOC_CAP];
    size_t    doc_len;
    const struct fat32_fs *fs;
    const char *doc_path;
} native_app_state_t;

static inline uint8_t inb_port(uint16_t port) {
    uint8_t v = 0;
#if defined(__x86_64__) || defined(_M_X64)
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port));
#endif
    return v;
}

static size_t cstr_len(const char *s) {
    size_t n = 0;
    while (s && s[n]) {
        n++;
    }
    return n;
}

static void append_utf8_ltr_isolated(char *dst, size_t cap, size_t *io_len, const char *token) {
    /* Unicode LRI (U+2066: E2 81 A6) ... PDI (U+2069: E2 81 A9) */
    const size_t tlen = cstr_len(token);
    if (*io_len + 6U + tlen + 1U > cap) {
        return;
    }
    dst[(*io_len)++] = (char)0xE2;
    dst[(*io_len)++] = (char)0x81;
    dst[(*io_len)++] = (char)0xA6;
    for (size_t i = 0; i < tlen; i++) {
        dst[(*io_len)++] = token[i];
    }
    dst[(*io_len)++] = (char)0xE2;
    dst[(*io_len)++] = (char)0x81;
    dst[(*io_len)++] = (char)0xA9;
    dst[*io_len] = '\0';
}

static void append_utf8_raw(char *dst, size_t cap, size_t *io_len, const char *text) {
    while (*text && *io_len + 1U < cap) {
        dst[(*io_len)++] = *text++;
    }
    dst[*io_len] = '\0';
}

static uint32_t arabic_presentation_form(uint32_t cp, int prev_joins, int next_joins) {
    struct form_map { uint32_t base, iso, fin, ini, med; };
    static const struct form_map map[] = {
        {0x0627, 0xFE8D, 0xFE8E, 0xFE8D, 0xFE8E},
        {0x0628, 0xFE8F, 0xFE90, 0xFE91, 0xFE92},
        {0x062A, 0xFE95, 0xFE96, 0xFE97, 0xFE98},
        {0x062B, 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C},
        {0x062C, 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0},
        {0x062D, 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4},
        {0x062E, 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8},
        {0x062F, 0xFEA9, 0xFEAA, 0xFEA9, 0xFEAA},
        {0x0631, 0xFEAD, 0xFEAE, 0xFEAD, 0xFEAE},
        {0x0633, 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4},
        {0x0634, 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8},
        {0x0635, 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC},
        {0x0639, 0xFEC9, 0xFECA, 0xFECB, 0xFECC},
        {0x0641, 0xFED1, 0xFED2, 0xFED3, 0xFED4},
        {0x0642, 0xFED5, 0xFED6, 0xFED7, 0xFED8},
        {0x0643, 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC},
        {0x0644, 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0},
        {0x0645, 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4},
        {0x0646, 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8},
        {0x0647, 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC},
        {0x0648, 0xFEED, 0xFEEE, 0xFEED, 0xFEEE},
        {0x064A, 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (map[i].base == cp) {
            if (prev_joins && next_joins) return map[i].med;
            if (prev_joins) return map[i].fin;
            if (next_joins) return map[i].ini;
            return map[i].iso;
        }
    }
    return cp;
}

static void render_bidi_rtl_vectors(plutovg_canvas_t *canvas, const char *utf8_text, float right_x, float baseline_y) {
    size_t len = cstr_len(utf8_text);
    SBCodepointSequence seq = { SBStringEncodingUTF8, utf8_text, (SBUInteger)len };
    SBAlgorithmRef algo = SBAlgorithmCreate(&seq);
    if (!algo) {
        return;
    }
    SBParagraphRef para = SBAlgorithmCreateParagraph(algo, 0, (SBUInteger)len, SBLevelDefaultRTL);
    if (para) {
        SBLineRef line = SBParagraphCreateLine(para, 0, SBParagraphGetLength(para));
        if (line) {
            SBUInteger run_count = SBLineGetRunCount(line);
            const SBRun *runs = SBLineGetRunsPtr(line);
            float pen_x = right_x;

            for (SBUInteger r = 0; r < run_count; r++) {
                int is_rtl = (runs[r].level & 1U) != 0U;
                float run_w = (float)(runs[r].length * 10U);
                pen_x -= run_w;

                plutovg_canvas_set_rgb(canvas, 0.0f, is_rtl ? 0.90f : 0.72f, is_rtl ? 0.72f : 0.95f);
                plutovg_canvas_move_to(canvas, pen_x, baseline_y);
                plutovg_canvas_line_to(canvas, pen_x + run_w - 2.0f, baseline_y);
                plutovg_canvas_set_line_width(canvas, 2.0f);
                plutovg_canvas_stroke(canvas);

                uint8_t lead = (uint8_t)utf8_text[runs[r].offset];
                if (is_rtl && lead >= 0xC0U) {
                    uint32_t shaped = arabic_presentation_form(0x0633U, 1, 1);
                    (void)shaped;
                }
                pen_x -= 6.0f;
            }
            SBLineRelease(line);
        }
        SBParagraphRelease(para);
    }
    SBAlgorithmRelease(algo);
}

void native_app_render(native_app_state_t *app) {
    if (!app || !app->framebuffer) {
        return;
    }
    plutovg_surface_t *surface = plutovg_surface_create_for_data(
        (unsigned char *)app->framebuffer,
        app->width,
        app->height,
        app->width * 4
    );
    if (!surface) {
        return;
    }
    plutovg_canvas_t *canvas = plutovg_canvas_create(surface);
    if (!canvas) {
        plutovg_surface_destroy(surface);
        return;
    }

    plutovg_canvas_set_rgb(canvas, 0.05f, 0.06f, 0.08f);
    plutovg_canvas_rect(canvas, 0.0f, 0.0f, (float)APP_SCREEN_W, (float)APP_SCREEN_H);
    plutovg_canvas_fill(canvas);

    plutovg_canvas_set_rgb(canvas, 0.09f, 0.11f, 0.14f);
    plutovg_canvas_round_rect(canvas, 48.0f, 48.0f, 928.0f, 672.0f, 8.0f, 8.0f);
    plutovg_canvas_fill(canvas);

    plutovg_canvas_set_rgb(canvas, 0.0f, 1.0f, 0.76f);
    plutovg_canvas_set_line_width(canvas, 1.5f);
    plutovg_canvas_round_rect(canvas, 48.0f, 48.0f, 928.0f, 672.0f, 8.0f, 8.0f);
    plutovg_canvas_stroke(canvas);

    render_bidi_rtl_vectors(canvas, app->doc_buf, 940.0f, 120.0f);

    plutovg_canvas_set_rgb(canvas, 1.0f, 0.60f, 0.12f);
    plutovg_canvas_move_to(canvas, (float)app->cursor_x, (float)app->cursor_y);
    plutovg_canvas_line_to(canvas, (float)app->cursor_x, (float)(app->cursor_y + 18));
    plutovg_canvas_line_to(canvas, (float)(app->cursor_x + 12), (float)(app->cursor_y + 12));
    plutovg_canvas_close_path(canvas);
    plutovg_canvas_fill(canvas);

    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
}

static char scancode_to_ascii(uint8_t sc, uint8_t shift) {
    static const char lower[] = {
        0, 27, '1','2','3','4','5','6','7','8','9','0','-','=', '\b',
        '\t', 'q','w','e','r','t','y','u','i','o','p','[',']','\n', 0,
        'a','s','d','f','g','h','j','k','l',';','\'','`', 0, '\\',
        'z','x','c','v','b','n','m',',','.','/', 0, '*', 0, ' '
    };
    static const char upper[] = {
        0, 27, '!','@','#','$','%','^','&','*','(',')','_','+', '\b',
        '\t', 'Q','W','E','R','T','Y','U','I','O','P','{','}','\n', 0,
        'A','S','D','F','G','H','J','K','L',':','"','~', 0, '|',
        'Z','X','C','V','B','N','M','<','>','?', 0, '*', 0, ' '
    };
    if (sc >= sizeof(lower)) {
        return 0;
    }
    return shift ? upper[sc] : lower[sc];
}

void native_app_handle_ps2_irq(native_app_state_t *app) {
    if (!app) {
        return;
    }
    while ((inb_port(PS2_STATUS_PORT) & PS2_STATUS_OBF) != 0U) {
        uint8_t status = inb_port(PS2_STATUS_PORT);
        uint8_t data = inb_port(PS2_DATA_PORT);

        if ((status & PS2_STATUS_AUX) != 0U) {
            app->mouse_pkt[app->mouse_cycle++] = (int8_t)data;
            if (app->mouse_cycle == 3U) {
                app->mouse_cycle = 0U;
                app->mouse_buttons = (uint8_t)app->mouse_pkt[0] & 0x07U;
                app->cursor_x += (int)app->mouse_pkt[1];
                app->cursor_y -= (int)app->mouse_pkt[2];
                if (app->cursor_x < 0) app->cursor_x = 0;
                if (app->cursor_x >= APP_SCREEN_W) app->cursor_x = APP_SCREEN_W - 1;
                if (app->cursor_y < 0) app->cursor_y = 0;
                if (app->cursor_y >= APP_SCREEN_H) app->cursor_y = APP_SCREEN_H - 1;
            }
        } else {
            if (data == 0x2AU || data == 0x36U) { app->shift_down = 1U; continue; }
            if (data == 0xAAU || data == 0xB6U) { app->shift_down = 0U; continue; }
            if ((data & 0x80U) != 0U) continue;
            char ch = scancode_to_ascii(data, app->shift_down);
            if (ch == '\b') {
                if (app->doc_len > 0U) {
                    app->doc_buf[--app->doc_len] = '\0';
                }
            } else if (ch != 0 && app->doc_len + 1U < APP_DOC_CAP) {
                app->doc_buf[app->doc_len++] = ch;
                app->doc_buf[app->doc_len] = '\0';
            }
        }
    }
}

void native_app_draw_primary_button(
    plutovg_canvas_t *canvas,
    plutovg_font_face_t *font,
    float x,
    float y,
    float width,
    float height,
    const char *text,
    int text_length,
    int pressed
)
{
    if (!canvas || !font || !text ||
        text_length < 0 ||
        width <= 0.0f ||
        height <= 0.0f)
        return;

    const float accent_r = 181.0f / 255.0f;
    const float accent_g = 71.0f / 255.0f;
    const float accent_b = 8.0f / 255.0f;

    plutovg_canvas_save(canvas);

    if (pressed)
        plutovg_canvas_set_rgb(
            canvas, accent_r, accent_g, accent_b
        );
    else
        plutovg_canvas_set_rgb(
            canvas, 0.12f, 0.12f, 0.12f
        );

    plutovg_canvas_round_rect(
        canvas, x, y, width, height, 6.0f, 6.0f
    );
    plutovg_canvas_fill(canvas);

    plutovg_canvas_set_font(canvas, font, 16.0f);

    plutovg_rect_t extents;

    const float text_width =
        plutovg_canvas_text_extents(
            canvas,
            text,
            text_length,
            PLUTOVG_TEXT_ENCODING_UTF8,
            &extents
        );

    const float text_x =
        x + (width - text_width) * 0.5f;

    const float text_y =
        y + (height - extents.h) * 0.5f - extents.y;

    plutovg_canvas_set_rgb(
        canvas, 1.0f, 1.0f, 1.0f
    );

    plutovg_canvas_fill_text(
        canvas,
        text,
        text_length,
        PLUTOVG_TEXT_ENCODING_UTF8,
        text_x,
        text_y
    );

    plutovg_canvas_restore(canvas);
}

void native_app_init(native_app_state_t *app, uint32_t *fb, const struct fat32_fs *fs, const char *doc_path) {
    if (!app) {
        return;
    }
    app->framebuffer = fb;
    app->width = APP_SCREEN_W;
    app->height = APP_SCREEN_H;
    app->cursor_x = APP_SCREEN_W / 2;
    app->cursor_y = APP_SCREEN_H / 2;
    app->mouse_buttons = 0U;
    app->mouse_cycle = 0U;
    app->shift_down = 0U;
    app->doc_len = 0U;
    app->doc_buf[0] = '\0';
    app->fs = fs;
    app->doc_path = doc_path;

    if (fs && doc_path) {
        size_t read_sz = 0U;
        if (fat32_read_file(fs, doc_path, (uint8_t *)app->doc_buf, APP_DOC_CAP - 1U, &read_sz) == 0) {
            app->doc_len = read_sz;
            app->doc_buf[app->doc_len] = '\0';
            return;
        }
    }

    append_utf8_raw(app->doc_buf, APP_DOC_CAP, &app->doc_len, "نظام حديد السيادي ");
    append_utf8_ltr_isolated(app->doc_buf, APP_DOC_CAP, &app->doc_len, "C:\\");
    append_utf8_raw(app->doc_buf, APP_DOC_CAP, &app->doc_len, " توقيع ");
    append_utf8_ltr_isolated(app->doc_buf, APP_DOC_CAP, &app->doc_len, "0x5A4D");
}
