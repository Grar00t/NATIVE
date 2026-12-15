/* Copyright (c) 2026 Suliman Alshammari. MIT; see ../LICENSE. */
#include "memory.h"
#include "heap.h"
#include "input.h"
#define OLIVEC_IMPLEMENTATION
#include "third_party/olive.c"
#include "theme.h"
#include "icons.h"
#include "text.h"
#include "atlas.h"
#include "rtc.h"

#define BACK_BYTES ((usize)SCREEN_W * SCREEN_H * sizeof(u32))
#define FB_VIRTUAL 0xffff800100000000UL
#define BACK_VIRTUAL 0xffff800102000000UL
#define WALL_VIRTUAL 0xffff800103000000UL
#define BLUR_VIRTUAL 0xffff800104000000UL
#define VIDEO_HANDOFF 0x6600UL

struct video_handoff { u32 physical; u16 pitch, width, height; };
_Static_assert(__builtin_offsetof(struct video_handoff, height) == 8,
               "VBE handoff layout");

/* The linker places this after all other loaded bytes. A short load leaves it
 * unset, whatever the size of the image. */
#define IMAGE_TAIL 0x4c494154U
__attribute__((used, section(".tail")))
static const volatile u32 image_tail = IMAGE_TAIL;

volatile u64 g_ticks;
extern void idt_install(void);
extern int idt_check(void);
extern void pic_remap_irq0(void);
extern void pit_init_100hz(void);

static Olivec_Canvas canvas;
static Olivec_Canvas wallpaper;
static int launcher_open;
static volatile u32 *framebuffer;
static usize framebuffer_stride;
static u64 usable_pages;
static u32 backbuffer_order;
static int window_open;
static int window_x = 232;
static int window_y = 168;
static int dragging, drag_dx, drag_dy, drag_term;

/* The terminal window. */
#define TERM_W 640
#define TERM_H 400
#define TERM_COLS 64
#define TERM_ROWS 15
#define TERM_LINE 20
static int term_open, term_x = 300, term_y = 110, term_above;
static char term_lines[TERM_ROWS][TERM_COLS + 1];
static int term_count;
static char term_input[TERM_COLS + 1];
static int term_len;

/* The pointer is drawn straight to the framebuffer over the finished frame, so
 * moving it repaints only the pixels it covered. */
#define CUR_W 16
#define CUR_H 25
static unsigned char cur_shadow[CUR_W * CUR_H], cur_edge[CUR_W * CUR_H],
    cur_fill[CUR_W * CUR_H];
static int cursor_x = -1, cursor_y = -1;

static void debug_text(const char *s)
{
    for (; *s; ++s) __asm__ volatile ("outb %0, $0xe9" : : "a" ((u8)*s));
}

static void debug_number(u64 value)
{
    char digits[21];
    unsigned n = 0;
    do { digits[n++] = (char)('0' + value % 10UL); value /= 10UL; } while (value);
    while (n) {
        --n;
        __asm__ volatile ("outb %0, $0xe9" : : "a" ((u8)digits[n]));
    }
}

__attribute__((noreturn)) static void fail(const char *reason)
{
    debug_text("DESKTOP_FAIL "); debug_text(reason); debug_text("\n");
    __asm__ volatile ("outl %0, %w1" : : "a" (17U), "d" ((u16)0xf4));
    __asm__ volatile ("cli" : : : "memory");
    for (;;) __asm__ volatile ("hlt");
}

static int map_span(u64 physical, u64 virtual_address, usize pages)
{
    while (pages) {
        usize n = 512UL - ((virtual_address >> 12) & 511UL);
        if (n > pages) n = pages;
        if (map_pages_4k(physical, virtual_address, n)) return -1;
        physical += n * HADEED_PAGE_SIZE;
        virtual_address += n * HADEED_PAGE_SIZE;
        pages -= n;
    }
    return 0;
}

static void display_init(void)
{
    const volatile struct video_handoff *v =
        (const volatile struct video_handoff *)VIDEO_HANDOFF;
    const u64 physical = v->physical;
    const usize offset = physical & (HADEED_PAGE_SIZE - 1UL);
    const usize bytes = (usize)v->pitch * v->height;
    const usize pages = (offset + bytes + HADEED_PAGE_SIZE - 1UL) / HADEED_PAGE_SIZE;
    u64 back_physical;

    if (v->width != SCREEN_W || v->height != SCREEN_H ||
        v->pitch < SCREEN_W * sizeof(u32) || (v->pitch & 3U) ||
        !physical || (physical & 3UL) || bytes > 16UL * 1024UL * 1024UL ||
        physical + bytes > 0x100000000UL) fail("framebuffer_descriptor");
    if (map_span(physical - offset, FB_VIRTUAL, pages)) fail("framebuffer_map");
    framebuffer = (volatile u32 *)(usize)(FB_VIRTUAL + offset);
    framebuffer_stride = v->pitch / sizeof(u32);

    backbuffer_order = pages_to_order(BACK_BYTES / HADEED_PAGE_SIZE);
    back_physical = page_alloc(backbuffer_order);
    if (!back_physical) fail("backbuffer_allocation");
    if (map_span(back_physical, BACK_VIRTUAL, BACK_BYTES / HADEED_PAGE_SIZE))
        fail("backbuffer_map");
    canvas = olivec_canvas((u32 *)(usize)BACK_VIRTUAL, SCREEN_W, SCREEN_H, SCREEN_W);

    /* The wallpaper is painted once and copied under every frame. */
    back_physical = page_alloc(backbuffer_order);
    if (!back_physical) fail("wallpaper_allocation");
    if (map_span(back_physical, WALL_VIRTUAL, BACK_BYTES / HADEED_PAGE_SIZE))
        fail("wallpaper_map");
    wallpaper = olivec_canvas((u32 *)(usize)WALL_VIRTUAL, SCREEN_W, SCREEN_H, SCREEN_W);
    theme_wallpaper(wallpaper);
    /* Aero glass shows this blurred copy of the wallpaper. */
    back_physical = page_alloc(backbuffer_order);
    if (!back_physical) fail("glass_allocation");
    if (map_span(back_physical, BLUR_VIRTUAL, BACK_BYTES / HADEED_PAGE_SIZE))
        fail("glass_map");
    theme_blur_wallpaper(wallpaper.pixels, (u32 *)(usize)BLUR_VIRTUAL);
}

static void plot_ink(void *context, int x, int y, unsigned alpha)
{
    const u32 color = *(const u32 *)context;
    put(canvas, x, y, (color & 0x00ffffffU) | ((u32)alpha << 24));
}

enum align { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT };

/* Draws one line of UTF-8 on a baseline. x is the left edge, the centre or the
 * right edge, as align says. Every string here is the desktop's own, so a
 * layout failure or a missing glyph is a defect. */
static void write_text(const struct text_face *face, int x, int baseline, enum align align,
                       const char *utf8, u32 color)
{
    static struct text_line line;
    if (text_layout(face, utf8, TEXT_AUTO, &line)) fail("text_layout");
    if (line.missing) fail("text_glyph_missing");
    if (align == ALIGN_CENTER) x -= line.width / 2;
    else if (align == ALIGN_RIGHT) x -= line.width;
    text_render(face, &line, x, baseline, plot_ink, &color);
}

static void icon(int x, int y, const struct pixel_icon *art)
{
    for (int row = 0; row < art->height; ++row)
        for (int col = 0; col < art->width; ++col) {
            const unsigned entry = art->pixel[row * art->width + col];
            if (entry) put(canvas, x + col, y + row, icon_palette[entry]);
        }
}

/* Appends text, or a number in decimal, to a bounded string. */
#define CMOS_INDEX_PORT 0x70
#define CMOS_DATA_PORT 0x71
#define CMOS_REG_SECOND 0x00
#define CMOS_REG_MINUTE 0x02
#define CMOS_REG_HOUR 0x04
#define CMOS_REG_DAY 0x07
#define CMOS_REG_MONTH 0x08
#define CMOS_REG_YEAR 0x09
#define CMOS_REG_STATUS_A 0x0a
#define CMOS_REG_STATUS_B 0x0b
#define CMOS_UPDATE_IN_PROGRESS 0x80U
#define CMOS_UPDATE_SPIN 100000U
#define CMOS_READ_TRIES 4U

static u8 cmos_read(u8 reg)
{
    u8 value;
    __asm__ volatile ("outb %0, %1" : : "a" (reg), "Nd" ((u16)CMOS_INDEX_PORT));
    __asm__ volatile ("inb %1, %0" : "=a" (value) : "Nd" ((u16)CMOS_DATA_PORT));
    return value;
}

/* Reads the time registers once the update-in-progress flag is clear. */
static int rtc_snapshot(struct rtc_raw *raw)
{
    for (unsigned spin = 0; spin < CMOS_UPDATE_SPIN; ++spin) {
        if (cmos_read(CMOS_REG_STATUS_A) & CMOS_UPDATE_IN_PROGRESS) continue;
        raw->second = cmos_read(CMOS_REG_SECOND);
        raw->minute = cmos_read(CMOS_REG_MINUTE);
        raw->hour = cmos_read(CMOS_REG_HOUR);
        raw->day = cmos_read(CMOS_REG_DAY);
        raw->month = cmos_read(CMOS_REG_MONTH);
        raw->year = cmos_read(CMOS_REG_YEAR);
        return 1;
    }
    return 0;
}

/* Two equal snapshots in a row rule out a read that straddled an update.
 * Returns 0 when the registers never settle or do not hold a real date. */
static int rtc_read(struct rtc_time *out)
{
    struct rtc_raw a, b;
    if (!rtc_snapshot(&a)) return 0;
    for (unsigned i = 0; i < CMOS_READ_TRIES; ++i) {
        if (!rtc_snapshot(&b)) return 0;
        if (rtc_raw_equal(&a, &b))
            return rtc_decode(&b, cmos_read(CMOS_REG_STATUS_B), out);
        a = b;
    }
    return 0;
}

static usize append(char *out, usize used, usize size, const char *s)
{
    while (*s && used + 1 < size) out[used++] = *s++;
    out[used] = '\0';
    return used;
}

static usize append_number(char *out, usize used, usize size, u64 value)
{
    char backwards[21];
    unsigned n = 0;
    do { backwards[n++] = (char)('0' + value % 10UL); value /= 10UL; } while (value);
    while (n && used + 1 < size) out[used++] = backwards[--n];
    out[used] = '\0';
    return used;
}

static void write_number(int x, int baseline, u64 value, u32 color)
{
    char digits[24];
    append_number(digits, 0, sizeof digits, value);
    write_text(&face_ui, x, baseline, ALIGN_LEFT, digits, color);
}

static u64 free_page_count(void)
{
    u64 total = 0;
    for (u32 order = 0; order <= HADEED_MAX_ORDER; ++order) {
        const u64 blocks = HADEED_MAX_PHYS_PAGES >> order;
        for (u64 block = 0; block < blocks; ++block) {
            const u64 bit = buddy_order_offsets[order] + block;
            if ((buddy_free_bitmap[bit >> 3] >> (bit & 7UL)) & 1U)
                total += 1UL << order;
        }
    }
    return total;
}

static void set_window(int value);

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static const char *after_word(const char *line, const char *word)
{
    while (*word) if (*line++ != *word++) return 0;
    if (*line == '\0') return line;
    return *line == ' ' ? line + 1 : 0;
}

/* Adds one line to the terminal history, scrolling the oldest away. */
static void term_line(const char *text, usize n)
{
    if (term_count == TERM_ROWS) {
        for (int i = 1; i < TERM_ROWS; ++i)
            for (int j = 0; j <= TERM_COLS; ++j) term_lines[i - 1][j] = term_lines[i][j];
        --term_count;
    }
    usize i = 0;
    for (; i < n && i < TERM_COLS; ++i) term_lines[term_count][i] = text[i];
    term_lines[term_count][i] = '\0';
    ++term_count;
}

/* Prints text, splitting it at newlines and wrapping long lines. */
static void term_print(const char *text)
{
    while (1) {
        usize n = 0;
        while (text[n] && text[n] != '\n') ++n;
        const char *line = text;
        usize left = n;
        do {
            const usize take = left > TERM_COLS ? TERM_COLS : left;
            term_line(line, take);
            line += take;
            left -= take;
        } while (left);
        if (!text[n]) return;
        text += n + 1;
    }
}

static u64 free_page_count(void);

static void term_run(const char *cmd)
{
    char out[160];
    usize used;
    const char *arg;
    while (*cmd == ' ') ++cmd;
    if (!*cmd) return;
    if (str_eq(cmd, "help")) {
        term_print("help     this list\n"
                   "mem      physical memory from the Hadeed page allocator\n"
                   "uptime   time since boot, from the PIT at 100 Hz\n"
                   "date     wall clock from the CMOS RTC\n"
                   "ver      kernel and desktop build\n"
                   "echo X   print X\n"
                   "memwin   open or close the memory window\n"
                   "clear    clear the screen\n"
                   "reboot   restart the machine");
    } else if (str_eq(cmd, "mem")) {
        const u64 freep = free_page_count();
        used = append(out, 0, sizeof out, "usable ");
        used = append_number(out, used, sizeof out, usable_pages);
        used = append(out, used, sizeof out, " pages (");
        used = append_number(out, used, sizeof out, usable_pages * 4UL / 1024UL);
        used = append(out, used, sizeof out, " MiB), free ");
        used = append_number(out, used, sizeof out, freep);
        used = append(out, used, sizeof out, " pages (");
        used = append_number(out, used, sizeof out, freep * 4UL / 1024UL);
        append(out, used, sizeof out, " MiB)");
        term_print(out);
    } else if (str_eq(cmd, "uptime")) {
        const u64 t = g_ticks;
        used = append(out, 0, sizeof out, "up ");
        used = append_number(out, used, sizeof out, t / 100UL);
        used = append(out, used, sizeof out, ".");
        used = append_number(out, used, sizeof out, (t / 10UL) % 10UL);
        used = append(out, used, sizeof out, " s (");
        used = append_number(out, used, sizeof out, t);
        append(out, used, sizeof out, " timer ticks)");
        term_print(out);
    } else if (str_eq(cmd, "date")) {
        struct rtc_time now;
        char day[RTC_DATE_CHARS], hms[RTC_TIME_CHARS];
        if (rtc_read(&now)) {
            rtc_format_date(&now, day);
            rtc_format_time(&now, hms);
            used = append(out, 0, sizeof out, day);
            used = append(out, used, sizeof out, " ");
            append(out, used, sizeof out, hms);
            term_print(out);
        } else {
            term_print("CMOS clock not readable");
        }
    } else if (str_eq(cmd, "ver")) {
        term_print("Hadeed x86-64, freestanding C and assembly, no libc\n"
                   "desktop: Olive.c renderer, VBE 1024x768x32, PS/2 input");
    } else if ((arg = after_word(cmd, "echo"))) {
        term_print(arg);
    } else if (str_eq(cmd, "memwin")) {
        set_window(!window_open);
    } else if (str_eq(cmd, "clear")) {
        term_count = 0;
    } else if (str_eq(cmd, "reboot")) {
        term_print("rebooting");
        __asm__ volatile ("outb %0, $0x64" : : "a" ((u8)0xfe));
    } else {
        used = append(out, 0, sizeof out, "unknown command: ");
        used = append(out, used, sizeof out, cmd);
        append(out, used, sizeof out, "  (type help)");
        term_print(out);
    }
}

static void set_terminal(int value)
{
    if (term_open == value) return;
    term_open = value;
    if (value) term_above = 1;
    dragging = 0;
    if (value && !term_count)
        term_print("Hadeed terminal. Type help for the commands.");
    debug_text(value ? "DESKTOP_TERMINAL_OPEN\n" : "DESKTOP_TERMINAL_CLOSE\n");
}

static void term_key(char c)
{
    if (c == '\b') {
        if (term_len) term_input[--term_len] = '\0';
    } else if (c == '\n') {
        char echo[TERM_COLS + 16];
        usize used = append(echo, 0, sizeof echo, "hadeed> ");
        append(echo, used, sizeof echo, term_input);
        term_print(echo);
        debug_text("DESKTOP_TERMINAL_RUN ");
        debug_text(term_input);
        debug_text("\n");
        term_run(term_input);
        term_len = 0;
        term_input[0] = '\0';
    } else if (c >= ' ' && c <= '~' && term_len < TERM_COLS - 9) {
        term_input[term_len++] = c;
        term_input[term_len] = '\0';
    }
}

static int term_on_top(void)
{
    return term_open && (term_above || !window_open);
}

static void set_window(int value)
{
    if (window_open == value) return;
    window_open = value;
    dragging = 0;
    if (value) term_above = 0;
    debug_text(value ? "DESKTOP_WINDOW_OPEN\n" : "DESKTOP_WINDOW_CLOSE\n");
}

static void set_launcher(int value)
{
    if (launcher_open == value) return;
    launcher_open = value;
    debug_text(value ? "DESKTOP_LAUNCHER_OPEN\n" : "DESKTOP_LAUNCHER_CLOSE\n");
}

static void click(int x, int y)
{
    if (box_has(launcher_button_box, x, y)) {
        set_launcher(!launcher_open);
        return;
    }
    if (launcher_open) {
        if (box_has(launcher_terminal_box, x, y)) {
            set_launcher(0);
            set_terminal(1);
            term_above = 1;
            return;
        }
        if (box_has(launcher_memory_box, x, y)) {
            set_launcher(0);
            set_window(1);
            return;
        }
        if (box_has(launcher_close_box, x, y)) {
            set_launcher(0);
            set_window(0);
            return;
        }
        if (box_has(launcher_menu_box, x, y)) return;
        set_launcher(0);
    }
    if (box_has(task_terminal_box, x, y)) {
        set_terminal(!term_open);
        return;
    }
    const struct box term_rect = {term_x, term_y, TERM_W, TERM_H};
    const int on_term = term_open && box_has(term_rect, x, y);
    const int on_mem = window_open &&
                       box_has((struct box){window_x, window_y, WINDOW_W, WINDOW_H}, x, y);
    if (!box_has(task_memory_box, x, y) && on_term && (!on_mem || term_above)) {
        term_above = 1;
        if (box_has(window_close_box(term_x, term_y), x, y)) set_terminal(0);
        else if (box_has((struct box){term_x, term_y, TERM_W, TITLE_H}, x, y)) {
            dragging = 1;
            drag_term = 1;
            drag_dx = x - term_x;
            drag_dy = y - term_y;
        }
        return;
    }
    if (on_mem) term_above = 0;
    if (box_has(task_memory_box, x, y)) {
        debug_text("DESKTOP_TASKBAR_CLICK\n");
        set_window(!window_open);
    } else if (window_open &&
               (box_has(window_close_box(window_x, window_y), x, y) ||
                box_has(window_button_box(window_x, window_y), x, y))) {
        debug_text("DESKTOP_CLOSE_CLICK\n");
        set_window(0);
    } else if (window_open &&
               box_has((struct box){window_x, window_y, WINDOW_W, TITLE_H}, x, y)) {
        dragging = 1;
        drag_term = 0;
        drag_dx = x - window_x;
        drag_dy = y - window_y;
    }
}

/* Labels read from the right edge of the window; values sit at the left. */
static void row(int x, int baseline, const char *name, u64 value)
{
    write_text(&face_ui, x + WINDOW_W - 24, baseline, ALIGN_RIGHT, name, INK);
    write_number(x + 28, baseline, value, INK_VALUE);
}

static void caption(int x, int baseline, const char *title);

static void draw_window(const struct desktop_input *input)
{
    const int x = window_x, y = window_y;
    const struct box close = window_close_box(x, y), button = window_button_box(x, y);
    theme_window(canvas, x, y, box_has(close, input->x, input->y));
    icon(close.x + 15, close.y + 3, &icon_close16);
    icon(x + WINDOW_W - FRAME_SIDE - 22, y + 14, &icon_memory16);
    caption(x + WINDOW_W - FRAME_SIDE - 30, y + 29, "الذاكرة");
    write_text(&face_ui, x + WINDOW_W - 24, y + 82, ALIGN_RIGHT, "الذاكرة الفعلية", INK);
    fill(canvas, x + 24, y + 103, WINDOW_W - 48, 1, RULE);
    row(x, y + 136, "صفحات قابلة للاستخدام", usable_pages);
    row(x, y + 174, "الصفحات الحرة", free_page_count());
    write_text(&face_ui, x + WINDOW_W - 24, y + 212, ALIGN_RIGHT, "مخزن الرسم", INK);
    write_text(&face_ui, x + 28, y + 212, ALIGN_LEFT, "3 MiB", INK_VALUE);
    char reserved[64];
    usize used = append(reserved, 0, sizeof reserved, "المحجوز: ");
    used = append_number(reserved, used, sizeof reserved, (1UL << backbuffer_order) / 256UL);
    append(reserved, used, sizeof reserved, " MiB");
    write_text(&face_ui, x + WINDOW_W - 24, y + 250, ALIGN_RIGHT, reserved, INK);
    theme_button(canvas, button, button_stops, 4, 6,
                 box_has(button, input->x, input->y), 0);
    write_text(&face_ui, button.x + button.w / 2, button.y + 23, ALIGN_CENTER, "إغلاق", INK);
}

static int text_width(const struct text_face *face, const char *utf8)
{
    static struct text_line line;
    if (!*utf8) return 0;
    if (text_layout(face, utf8, TEXT_AUTO, &line)) fail("text_layout");
    return line.width;
}

/* Aero caption: dark text on a soft white glow, right aligned at x. */
static void caption(int x, int baseline, const char *title)
{
    for (int gy = -2; gy <= 2; ++gy)
        for (int gx = -3; gx <= 3; ++gx)
            write_text(&face_title, x + gx, baseline + gy, ALIGN_RIGHT, title,
                       THEME_RGBA(255, 255, 255, 34));
    write_text(&face_title, x, baseline, ALIGN_RIGHT, title, INK);
}

static void draw_terminal(const struct desktop_input *input)
{
    const int x = term_x, y = term_y;
    const struct box close = window_close_box(x, y);
    theme_window_sized(canvas, x, y, TERM_W, TERM_H, box_has(close, input->x, input->y),
                       THEME_RGB(12, 14, 20));
    icon(close.x + 15, close.y + 3, &icon_close16);
    write_text(&face_mono, x + TERM_W - FRAME_SIDE - 30, y + 28, ALIGN_LEFT, ">_",
               THEME_RGB(20, 40, 70));
    caption(x + TERM_W - FRAME_SIDE - 38, y + 29, "الطرفية");
    const int left = x + FRAME_SIDE + 10;
    int baseline = y + TITLE_H + 22;
    for (int i = 0; i < term_count; ++i, baseline += TERM_LINE)
        if (term_lines[i][0])
            write_text(&face_mono, left, baseline, ALIGN_LEFT, term_lines[i],
                       term_lines[i][0] == 'h' && term_lines[i][6] == '>' ?
                       THEME_RGB(120, 226, 150) : THEME_RGB(206, 214, 226));
    write_text(&face_mono, left, baseline, ALIGN_LEFT, "hadeed>", THEME_RGB(120, 226, 150));
    const int input_x = left + text_width(&face_mono, "hadeed> ");
    if (term_len)
        write_text(&face_mono, input_x, baseline, ALIGN_LEFT, term_input, WHITE);
    if (term_on_top() && (g_ticks / 50UL) % 2UL == 0UL)
        fill(canvas, input_x + text_width(&face_mono, term_input), baseline - 13, 9, 16,
             THEME_RGBA(220, 230, 240, 220));
}

/* One launcher entry: the icon on the right, its label to the left of it. */
static void menu_item(const struct desktop_input *input, struct box b,
                      const struct pixel_icon *art, const char *name)
{
    if (box_has(b, input->x, input->y))
        theme_button(canvas, b, amber_stops, 4, 7, 0, 0);
    icon(b.x + b.w - 42, b.y + 6, art);
    write_text(&face_ui, b.x + b.w - 52, b.y + 28, ALIGN_RIGHT, name, WHITE);
}

static void draw_launcher(const struct desktop_input *input)
{
    const struct box menu = launcher_menu_box;
    theme_shadow(canvas, menu, 10);
    theme_glass(canvas, menu, 10);
    write_text(&face_title, menu.x + menu.w - 20, menu.y + 30, ALIGN_RIGHT, "حديد", WHITE);
    menu_item(input, launcher_terminal_box, &icon_anvil32, "الطرفية");
    menu_item(input, launcher_memory_box, &icon_memory32, "الذاكرة");
    menu_item(input, launcher_close_box, &icon_close32, "إغلاق");
}

/* Even-odd test of a point against a polygon; coordinates in 1/40 pixel. */
static int inside(const int (*v)[2], int n, int px, int py)
{
    int in = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        const int xi = v[i][0], yi = v[i][1], xj = v[j][0], yj = v[j][1];
        if ((yi > py) != (yj > py)) {
            const long cross = xi + (long)(py - yi) * (xj - xi) / (yj - yi);
            if (px < cross) in = !in;
        }
    }
    return in;
}

/* Coverage 0..16 of pixel (x, y) by polygon v shifted by (dx, dy) tenths. */
static unsigned poly_cover(const int (*v)[2], int n, int x, int y, int dx, int dy)
{
    unsigned c = 0;
    for (int sy = 0; sy < 4; ++sy)
        for (int sx = 0; sx < 4; ++sx)
            c += (unsigned)inside(v, n, x * 40 + 5 + 10 * sx - dx * 4,
                                  y * 40 + 5 + 10 * sy - dy * 4);
    return c;
}

/* An arrow pointer: white body, dark edge, soft drop shadow. Vertices in
 * tenths of a pixel, scaled to 1/40 below. */
static void cursor_init(void)
{
    static const int outer10[7][2] = {{0, 0}, {0, 180}, {45, 140}, {75, 210},
                                      {100, 200}, {70, 130}, {125, 130}};
    static const int inner10[7][2] = {{13, 31}, {13, 150}, {49, 118}, {81, 193},
                                      {84, 186}, {53, 117}, {96, 117}};
    int outer[7][2], inner[7][2];
    for (int i = 0; i < 7; ++i)
        for (int k = 0; k < 2; ++k) {
            outer[i][k] = outer10[i][k] * 4;
            inner[i][k] = inner10[i][k] * 4;
        }
    for (int y = 0; y < CUR_H; ++y)
        for (int x = 0; x < CUR_W; ++x) {
            const int i = y * CUR_W + x;
            cur_edge[i] = (unsigned char)(poly_cover((const int (*)[2])outer, 7, x, y, 0, 0) * 255U / 16U);
            cur_fill[i] = (unsigned char)(poly_cover((const int (*)[2])inner, 7, x, y, 0, 0) * 255U / 16U);
            unsigned sh = 0;
            for (int oy = 0; oy < 3; ++oy)
                for (int ox = 0; ox < 3; ++ox)
                    sh += poly_cover((const int (*)[2])outer, 7, x, y, 5 + 10 * ox, 10 + 10 * oy);
            cur_shadow[i] = (unsigned char)(sh * 90U / (16U * 9U));
        }
}

static u32 blend_xrgb(u32 dst, u32 rgb, unsigned a)
{
    u32 out = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        const unsigned d = (dst >> shift) & 255U, s = (rgb >> shift) & 255U;
        out |= ((s * a + d * (255U - a)) / 255U) << shift;
    }
    return out;
}

static u32 to_xrgb(u32 color)
{
    /* Olive ABGR -> the boot-validated VBE XRGB8888 layout. */
    return ((color & 0x000000ffU) << 16) | (color & 0x0000ff00U) |
           ((color >> 16) & 0x000000ffU);
}

/* Copies a rectangle of the finished frame to the screen. */
static void blit_rect(int x0, int y0, int w, int h)
{
    for (int y = y0 < 0 ? 0 : y0; y < y0 + h && y < (int)SCREEN_H; ++y)
        for (int x = x0 < 0 ? 0 : x0; x < x0 + w && x < (int)SCREEN_W; ++x)
            framebuffer[y * framebuffer_stride + x] = to_xrgb(canvas.pixels[y * canvas.stride + x]);
}

static void cursor_paint(int cx, int cy)
{
    for (int y = 0; y < CUR_H; ++y)
        for (int x = 0; x < CUR_W; ++x) {
            const int sx = cx + x, sy = cy + y;
            if (sx >= (int)SCREEN_W || sy >= (int)SCREEN_H) continue;
            const int i = y * CUR_W + x;
            u32 p = to_xrgb(canvas.pixels[sy * canvas.stride + sx]);
            if (cur_shadow[i]) p = blend_xrgb(p, 0x000000U, cur_shadow[i]);
            if (cur_edge[i]) p = blend_xrgb(p, 0x101418U, cur_edge[i]);
            if (cur_fill[i]) p = blend_xrgb(p, 0xffffffU, cur_fill[i]);
            framebuffer[sy * framebuffer_stride + sx] = p;
        }
    cursor_x = cx;
    cursor_y = cy;
}

static void cursor_move(int cx, int cy)
{
    if (cursor_x >= 0) blit_rect(cursor_x, cursor_y, CUR_W, CUR_H);
    cursor_paint(cx, cy);
}

/* Which interactive element the pointer is over; a change needs a redraw. */
static int hover_id(int x, int y)
{
    const struct box boxes[] = {
        launcher_button_box, task_memory_box, task_terminal_box,
        window_close_box(window_x, window_y), window_button_box(window_x, window_y),
        window_close_box(term_x, term_y), launcher_terminal_box, launcher_memory_box,
        launcher_close_box,
    };
    for (int i = 0; i < (int)(sizeof boxes / sizeof boxes[0]); ++i)
        if (box_has(boxes[i], x, y)) return i + 1;
    return 0;
}

static void draw(const struct desktop_input *input)
{
    for (usize i = 0; i < (usize)SCREEN_W * SCREEN_H; ++i)
        canvas.pixels[i] = wallpaper.pixels[i];
    write_text(&face_headline, SCREEN_W - 48, 58, ALIGN_RIGHT, "حديد", WHITE);
    if (!window_open)
        write_text(&face_ui, SCREEN_W / 2, 350, ALIGN_CENTER, "افتح الذاكرة من شريط المهام",
                   WHITE);
    if (term_open && !term_above) draw_terminal(input);
    if (window_open) draw_window(input);
    if (term_open && term_above) draw_terminal(input);
    theme_taskbar(canvas);

    theme_task_button(canvas, task_memory_box,
                      box_has(task_memory_box, input->x, input->y), window_open);
    icon(task_memory_box.x + task_memory_box.w - 40, task_memory_box.y + 4, &icon_memory32);
    write_text(&face_title, task_memory_box.x + (task_memory_box.w - 40) / 2,
               task_memory_box.y + 27, ALIGN_CENTER, "الذاكرة", WHITE);
    theme_task_button(canvas, task_terminal_box,
                      box_has(task_terminal_box, input->x, input->y), term_open);
    write_text(&face_mono, task_terminal_box.x + task_terminal_box.w - 34,
               task_terminal_box.y + 27, ALIGN_LEFT, ">_", THEME_RGB(120, 226, 150));
    write_text(&face_title, task_terminal_box.x + (task_terminal_box.w - 40) / 2,
               task_terminal_box.y + 27, ALIGN_CENTER, "الطرفية", WHITE);

    theme_orb(canvas, launcher_button_box,
              box_has(launcher_button_box, input->x, input->y), launcher_open);
    icon(launcher_button_box.x + (launcher_button_box.w - 32) / 2,
         launcher_button_box.y + (launcher_button_box.h - 32) / 2, &icon_anvil32);

    char clock[RTC_TIME_CHARS] = "--:--:--";
    struct rtc_time now;
    if (rtc_read(&now)) rtc_format_time(&now, clock);
    write_text(&face_ui, 24, 747, ALIGN_LEFT, clock, WHITE);
    icon(clock_tray_box.x + clock_tray_box.w - 24, clock_tray_box.y + 10, &icon_anvil16);
    if (launcher_open) draw_launcher(input);
    blit_rect(0, 0, SCREEN_W, SCREEN_H);
    cursor_paint(input->x, input->y);
}

void kmain(void)
{
    struct desktop_input input;
    u64 last_second;
    debug_text("HADEED_DESKTOP_BOOT\n");
    if (image_tail != IMAGE_TAIL) fail("kernel_load");
    idt_install();
    if (!idt_check()) fail("idt");
    usable_pages = memory_init();
    if (!usable_pages) fail("memory_map");
    heap_init();
    display_init();
    cursor_init();
    if (desktop_input_init(&input, SCREEN_W, SCREEN_H)) fail("ps2_initialization");
    pic_remap_irq0();
    pit_init_100hz();
    __asm__ volatile ("sti" : : : "memory");
    draw(&input);
    last_second = g_ticks / 50UL;
    debug_text("HADEED_DESKTOP_READY 1024x768 olive.c\nUSABLE_PAGES ");
    debug_number(usable_pages);
    debug_text("\nBACKBUFFER_BYTES "); debug_number(BACK_BYTES);
    debug_text("\n");
    {
        struct rtc_time boot_time;
        char day[RTC_DATE_CHARS], hms[RTC_TIME_CHARS];
        if (rtc_read(&boot_time)) {
            rtc_format_date(&boot_time, day);
            rtc_format_time(&boot_time, hms);
            debug_text("DESKTOP_CLOCK "); debug_text(day);
            debug_text(" "); debug_text(hms); debug_text("\n");
        } else {
            debug_text("DESKTOP_CLOCK unavailable\n");
        }
    }

    for (;;) {
        const int old_x = input.x, old_y = input.y;
        int changed = 0;
        desktop_input_poll(&input);
        const int typing = term_on_top() && !launcher_open;
        if (typing && input.text_len) {
            for (unsigned i = 0; i < input.text_len; ++i) term_key(input.text[i]);
            changed = 1;
        }
        switch (input.key) {
        case DESKTOP_KEY_MEMORY:
            if (!typing) { set_window(!window_open); changed = 1; }
            break;
        case DESKTOP_KEY_ESCAPE:
            if (launcher_open) set_launcher(0);
            else if (typing) set_terminal(0);
            else set_window(0);
            changed = 1;
            break;
        case DESKTOP_KEY_LEFT: input.x -= 12; break;
        case DESKTOP_KEY_RIGHT: input.x += 12; break;
        case DESKTOP_KEY_UP: input.y -= 12; break;
        case DESKTOP_KEY_DOWN: input.y += 12; break;
        case DESKTOP_KEY_ENTER:
            if (!typing) { click(input.x, input.y); changed = 1; }
            break;
        default: break;
        }
        if (input.x < 0) input.x = 0;
        if (input.y < 0) input.y = 0;
        if (input.x >= (int)SCREEN_W) input.x = SCREEN_W - 1;
        if (input.y >= (int)SCREEN_H) input.y = SCREEN_H - 1;
        if (input.pressed & 1U) { click(input.x, input.y); changed = 1; }
        if (dragging && ((input.buttons | input.released) & 1U)) {
            int *wx = drag_term ? &term_x : &window_x, *wy = drag_term ? &term_y : &window_y;
            const int ww = drag_term ? TERM_W : WINDOW_W, wh = drag_term ? TERM_H : WINDOW_H;
            *wx = input.x - drag_dx;
            *wy = input.y - drag_dy;
            if (*wx < 0) *wx = 0;
            if (*wx > (int)SCREEN_W - ww) *wx = SCREEN_W - ww;
            if (*wy < 0) *wy = 0;
            if (*wy > TASK_Y - wh) *wy = TASK_Y - wh;
            changed = 1;
        }
        if (input.released & 1U) dragging = 0;
        /* Half-second steps: the clock and the terminal caret. */
        const u64 second = g_ticks / 50UL;
        const int moved = input.x != old_x || input.y != old_y;
        if (changed || second != last_second ||
            (moved && hover_id(input.x, input.y) != hover_id(old_x, old_y))) {
            draw(&input);
            last_second = second;
        } else if (moved) {
            cursor_move(input.x, input.y);
        }
        __asm__ volatile ("sti; hlt" : : : "memory");
    }
}
