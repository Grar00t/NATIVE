/* Copyright (c) 2026 Suliman Alshammari. MIT; see ../LICENSE. */
#include "memory.h"
#include "heap.h"
#include "input.h"
#include "assets.h"
#define OLIVEC_IMPLEMENTATION
/* Keep the pinned upstream header byte-identical. Its unused 3D helper
 * type-puns a float and its font uses nested {0} initializers. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-braces"
#pragma GCC diagnostic ignored "-Wstrict-aliasing"
#include "third_party/olive.c"
#pragma GCC diagnostic pop

#define SCREEN_W 1024U
#define SCREEN_H 768U
#define BACK_BYTES ((usize)SCREEN_W * SCREEN_H * sizeof(u32))
#define FB_VIRTUAL 0xffff800100000000UL
#define BACK_VIRTUAL 0xffff800102000000UL
#define VIDEO_HANDOFF 0x6600UL
#define TASK_Y 712
#define BUTTON_X 832
#define BUTTON_Y 720
#define BUTTON_W 176
#define BUTTON_H 40
#define WINDOW_W 560
#define WINDOW_H 336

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
static volatile u32 *framebuffer;
static usize framebuffer_stride;
static u64 usable_pages;
static u32 backbuffer_order;
static int window_open;
static int window_x = 232;
static int window_y = 168;
static int dragging, drag_dx, drag_dy;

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
}

static u32 rgba(unsigned r, unsigned g, unsigned b)
{
    return 0xff000000U | (b << 16) | (g << 8) | r;
}

static void rect(int x, int y, int w, int h, u32 color)
{
    olivec_rect(canvas, x, y, w, h, color);
}

static void label(int x, int y, const struct desktop_label *p, u32 color)
{
    for (unsigned row = 0; row < p->height; ++row) {
        for (unsigned col = 0; col < p->width; ++col) {
            const unsigned i = row * p->width + col;
            const unsigned packed = p->alpha4[i >> 1];
            const u32 alpha = ((i & 1U) ? (packed & 15U) : (packed >> 4)) * 17U;
            const int dx = x + (int)col, dy = y + (int)row;
            if (alpha && dx >= 0 && dx < (int)SCREEN_W && dy >= 0 && dy < (int)SCREEN_H)
                olivec_blend_color(&OLIVEC_PIXEL(canvas, dx, dy),
                                  (color & 0x00ffffffU) | (alpha << 24));
        }
    }
}

/* All callers supply bounded ASCII; Arabic uses the shaped masks above. */
static void text(int x, int y, const char *s, u32 color, unsigned scale)
{
    olivec_text(canvas, s, x, y, olivec_default_font, scale, color);
}

static void number(int x, int y, u64 value, u32 color)
{
    char backwards[21], digits[21];
    unsigned n = 0;
    do { backwards[n++] = (char)('0' + value % 10UL); value /= 10UL; } while (value);
    for (unsigned i = 0; i < n; ++i) digits[i] = backwards[n - i - 1U];
    digits[n] = '\0';
    text(x, y, digits, color, 2);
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

static int inside(int x, int y, int rx, int ry, int w, int h)
{
    return x >= rx && x < rx + w && y >= ry && y < ry + h;
}

static void set_window(int value)
{
    if (window_open == value) return;
    window_open = value;
    dragging = 0;
    debug_text(value ? "DESKTOP_WINDOW_OPEN\n" : "DESKTOP_WINDOW_CLOSE\n");
}

static void click(int x, int y)
{
    if (inside(x, y, BUTTON_X, BUTTON_Y, BUTTON_W, BUTTON_H)) {
        debug_text("DESKTOP_TASKBAR_CLICK\n");
        set_window(!window_open);
    } else if (window_open &&
               (inside(x, y, window_x + WINDOW_W - 44, window_y + 8, 32, 28) ||
                inside(x, y, window_x + WINDOW_W - 126, window_y + WINDOW_H - 54, 102, 34))) {
        debug_text("DESKTOP_CLOSE_CLICK\n");
        set_window(0);
    } else if (window_open && inside(x, y, window_x, window_y, WINDOW_W, 44)) {
        dragging = 1;
        drag_dx = x - window_x;
        drag_dy = y - window_y;
    }
}

static void draw_window(void)
{
    const int x = window_x, y = window_y;
    const u32 ink = rgba(27, 41, 59);
    rect(x + 7, y + 9, WINDOW_W, WINDOW_H, 0x88000000U);
    rect(x, y, WINDOW_W, WINDOW_H, rgba(236, 242, 249));
    olivec_frame(canvas, x, y, WINDOW_W, WINDOW_H, 2, rgba(35, 66, 111));
    for (int row = 0; row < 44; ++row)
        rect(x + 2, y + 2 + row, WINDOW_W - 4, 1,
             rgba(51U - (unsigned)row / 2U, 110U - (unsigned)row,
                  183U - (unsigned)row));
    label(x + 24, y + 13, &label_memory, rgba(255, 255, 255));
    rect(x + WINDOW_W - 44, y + 8, 32, 28, rgba(193, 64, 63));
    olivec_line(canvas, x + WINDOW_W - 34, y + 16,
                x + WINDOW_W - 22, y + 28, rgba(255, 255, 255));
    olivec_line(canvas, x + WINDOW_W - 22, y + 16,
                x + WINDOW_W - 34, y + 28, rgba(255, 255, 255));
    label(x + WINDOW_W - 24 - label_physical.width, y + 65,
          &label_physical, ink);
    rect(x + 24, y + 103, WINDOW_W - 48, 1, rgba(205, 215, 226));
    label(x + WINDOW_W - 24 - label_pages.width, y + 121, &label_pages, ink);
    number(x + 28, y + 126, usable_pages, rgba(29, 80, 128));
    text(x + WINDOW_W - 24 - 120, y + 172, "free pages", ink, 2);
    number(x + 28, y + 172, free_page_count(), rgba(29, 80, 128));
    label(x + WINDOW_W - 24 - label_backbuffer.width, y + 209, &label_backbuffer, ink);
    text(x + 28, y + 213, "3 mib", rgba(29, 80, 128), 2);
    text(x + 28, y + 247, "reserved:", ink, 1);
    number(x + 90, y + 244, (1UL << backbuffer_order) / 256UL, ink);
    text(x + 109, y + 247, "mib", ink, 1);
    rect(x + WINDOW_W - 126, y + WINDOW_H - 54, 102, 34, rgba(218, 228, 240));
    olivec_frame(canvas, x + WINDOW_W - 126, y + WINDOW_H - 54, 102, 34, 1,
                  rgba(155, 174, 199));
    label(x + WINDOW_W - 75 - label_close.width / 2,
          y + WINDOW_H - 46, &label_close, ink);
}

static void draw(const struct desktop_input *input)
{
    const u32 white = rgba(247, 251, 255);
    for (unsigned y = 0; y < SCREEN_H; ++y)
        rect(0, (int)y, SCREEN_W, 1,
             rgba(14U + y / 48U, 36U + y / 16U, 68U + y / 8U));
    olivec_circle(canvas, 905, 100, 240, 0x183b85f0U);
    olivec_circle(canvas, 92, 665, 180, 0x123edf8dU);
    label(48, 46, &label_hadeed, white);
    if (!window_open)
        label(((int)SCREEN_W - label_hint.width) / 2, 332, &label_hint, white);
    if (window_open) draw_window();
    for (int row = 0; row < 56; ++row)
        rect(0, TASK_Y + row, SCREEN_W, 1,
             rgba(34U - (unsigned)row / 4U, 75U - (unsigned)row / 2U,
                  134U - (unsigned)row));
    rect(0, TASK_Y, SCREEN_W, 1, rgba(113, 155, 195));
    const int hover = inside(input->x, input->y, BUTTON_X, BUTTON_Y, BUTTON_W, BUTTON_H);
    rect(BUTTON_X, BUTTON_Y, BUTTON_W, BUTTON_H,
         hover ? rgba(44, 138, 107) : rgba(30, 109, 85));
    olivec_frame(canvas, BUTTON_X, BUTTON_Y, BUTTON_W, BUTTON_H, 1,
                  window_open ? rgba(161, 226, 193) : rgba(78, 156, 126));
    label(BUTTON_X + (BUTTON_W - label_memory.width) / 2,
          BUTTON_Y + (BUTTON_H - label_memory.height) / 2, &label_memory, white);
    const u64 seconds = g_ticks / 100UL;
    char clock[6] = {
        (char)('0' + (seconds / 60UL / 10UL) % 10UL),
        (char)('0' + (seconds / 60UL) % 10UL), ':',
        (char)('0' + (seconds / 10UL) % 6UL),
        (char)('0' + seconds % 10UL), '\0'
    };
    text(24, 735, clock, white, 2);
    const int mx = input->x, my = input->y;
    olivec_triangle(canvas, mx, my, mx, my + 22, mx + 15, my + 15, rgba(10, 20, 32));
    olivec_triangle(canvas, mx + 2, my + 4, mx + 2, my + 18, mx + 11, my + 13, white);
    for (unsigned y = 0; y < SCREEN_H; ++y) {
        volatile u32 *dst = framebuffer + y * framebuffer_stride;
        const u32 *src = canvas.pixels + y * canvas.stride;
        for (unsigned x = 0; x < SCREEN_W; ++x) {
            const u32 color = src[x];
            /* Olive ABGR -> the boot-validated VBE XRGB8888 layout. */
            dst[x] = ((color & 0x000000ffU) << 16) |
                     (color & 0x0000ff00U) | ((color >> 16) & 0x000000ffU);
        }
    }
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
    if (desktop_input_init(&input, SCREEN_W, SCREEN_H)) fail("ps2_initialization");
    pic_remap_irq0();
    pit_init_100hz();
    __asm__ volatile ("sti" : : : "memory");
    draw(&input);
    last_second = g_ticks / 100UL;
    debug_text("HADEED_DESKTOP_READY 1024x768 olive.c\nUSABLE_PAGES ");
    debug_number(usable_pages);
    debug_text("\nBACKBUFFER_BYTES "); debug_number(BACK_BYTES);
    debug_text("\n");

    for (;;) {
        const int old_x = input.x, old_y = input.y;
        int changed = 0;
        desktop_input_poll(&input);
        switch (input.key) {
        case DESKTOP_KEY_MEMORY: set_window(!window_open); changed = 1; break;
        case DESKTOP_KEY_ESCAPE: set_window(0); changed = 1; break;
        case DESKTOP_KEY_LEFT: input.x -= 12; break;
        case DESKTOP_KEY_RIGHT: input.x += 12; break;
        case DESKTOP_KEY_UP: input.y -= 12; break;
        case DESKTOP_KEY_DOWN: input.y += 12; break;
        case DESKTOP_KEY_ENTER: click(input.x, input.y); changed = 1; break;
        default: break;
        }
        if (input.x < 0) input.x = 0;
        if (input.y < 0) input.y = 0;
        if (input.x >= (int)SCREEN_W) input.x = SCREEN_W - 1;
        if (input.y >= (int)SCREEN_H) input.y = SCREEN_H - 1;
        if (input.pressed & 1U) { click(input.x, input.y); changed = 1; }
        if (dragging && ((input.buttons | input.released) & 1U)) {
            window_x = input.x - drag_dx;
            window_y = input.y - drag_dy;
            if (window_x < 0) window_x = 0;
            if (window_x > (int)SCREEN_W - WINDOW_W) window_x = SCREEN_W - WINDOW_W;
            if (window_y < 0) window_y = 0;
            if (window_y > TASK_Y - WINDOW_H) window_y = TASK_Y - WINDOW_H;
        }
        if (input.released & 1U) dragging = 0;
        const u64 second = g_ticks / 100UL;
        if (changed || input.x != old_x || input.y != old_y || second != last_second) {
            draw(&input);
            last_second = second;
        }
        __asm__ volatile ("sti; hlt" : : : "memory");
    }
}
