#include "boot_display.h"
#include "memory.h"
#include "fonts/font8x8_basic.h"

#define VIDEO_HANDOFF 0x6600UL
#define VIDEO_VIRTUAL 0x40000000UL
#define WIDTH 640U
#define HEIGHT 480U
#define MARGIN 24U
#define LOG_TOP 72U
#define CELL 16U
#define LINE_HEIGHT 22U
#define BACKGROUND 0x142326U
#define FOREGROUND 0xe3eeeaU
#define ACCENT 0x8bd5b6U

/* Normalized by boot/vbe.inc after checking the linear XRGB8888 layout. */
struct video_handoff {
    u32 physical;
    u16 pitch;
    u16 width;
    u16 height;
};
_Static_assert(__builtin_offsetof(struct video_handoff, height) == 8, "VBE handoff layout");

static volatile u32 *pixels;
static u32 stride, cursor_x, cursor_y;
static char pending[96];
static usize pending_count;

static void fill(unsigned x, unsigned y, unsigned w, unsigned h, u32 color)
{
    for (unsigned row = y; row < y + h; ++row) {
        volatile u32 *p = pixels + row * stride + x;
        for (unsigned col = 0; col < w; ++col) p[col] = color;
    }
}

static void draw_glyph(unsigned x, unsigned y, unsigned ch, u32 color)
{
    for (unsigned row = 0; row < 8; ++row) {
        unsigned bits = font8x8_basic[ch][row];
        volatile u32 *p = pixels + (y + 2 * row) * stride + x;
        for (unsigned col = 0; col < 8; ++col) {
            u32 ink = (bits & (1U << col)) ? color : BACKGROUND;
            p[0] = p[1] = p[stride] = p[stride + 1] = ink;
            p += 2;
        }
    }
}

static void new_line(void)
{
    cursor_x = MARGIN;
    cursor_y += LINE_HEIGHT;
    if (cursor_y + CELL > HEIGHT - MARGIN) {
        fill(MARGIN, LOG_TOP, WIDTH - 2 * MARGIN, HEIGHT - LOG_TOP, BACKGROUND);
        cursor_y = LOG_TOP;
    }
}

void boot_display_putc(char ch)
{
    unsigned c = (unsigned char)ch;
    if (!pixels) {
        if (pending_count < sizeof pending) pending[pending_count++] = ch;
        return;
    }
    if (ch == '\n') { new_line(); return; }
    if (ch == '\r') { cursor_x = MARGIN; return; }
    if (cursor_x + CELL > WIDTH - MARGIN) new_line();
    draw_glyph(cursor_x, cursor_y, (c >= 32 && c <= 126) ? c : '?', FOREGROUND);
    cursor_x += CELL;
}

int boot_display_open(const char *banner)
{
    const volatile struct video_handoff *v = (const volatile struct video_handoff *)VIDEO_HANDOFF;
    const u64 pa = v->physical;
    const u64 offset = pa % HADEED_PAGE_SIZE;
    const usize bytes = (usize)v->pitch * v->height;
    const usize pages = (offset + bytes + HADEED_PAGE_SIZE - 1) / HADEED_PAGE_SIZE;

    if (v->width != WIDTH || v->height != HEIGHT || v->pitch < WIDTH * sizeof(u32) ||
        v->pitch % sizeof(u32) || !pa || pa % sizeof(u32) || pages > 512 ||
        map_pages_4k(pa - offset, VIDEO_VIRTUAL, pages) != 0) return -1;

    pixels = (volatile u32 *)(VIDEO_VIRTUAL + offset);
    stride = v->pitch / sizeof(u32);
    fill(0, 0, WIDTH, HEIGHT, BACKGROUND);
    fill(MARGIN, 52, WIDTH - 2 * MARGIN, 2, ACCENT);
    for (unsigned i = 0; i < (WIDTH - 2 * MARGIN) / CELL && banner[i]; ++i) {
        unsigned ch = (unsigned char)banner[i];
        draw_glyph(MARGIN + i * CELL, 22, ch < 128 ? ch : '?', ACCENT);
    }
    cursor_x = MARGIN;
    cursor_y = LOG_TOP;
    for (usize i = 0; i < pending_count; ++i) boot_display_putc(pending[i]);
    pending_count = 0;
    return 0;
}
