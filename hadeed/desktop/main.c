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
#include "theme.h"
#include "icons.h"

#define BACK_BYTES ((usize)SCREEN_W * SCREEN_H * sizeof(u32))
#define FB_VIRTUAL 0xffff800100000000UL
#define BACK_VIRTUAL 0xffff800102000000UL
#define WALL_VIRTUAL 0xffff800103000000UL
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

    /* The wallpaper is painted once and copied under every frame. */
    back_physical = page_alloc(backbuffer_order);
    if (!back_physical) fail("wallpaper_allocation");
    if (map_span(back_physical, WALL_VIRTUAL, BACK_BYTES / HADEED_PAGE_SIZE))
        fail("wallpaper_map");
    wallpaper = olivec_canvas((u32 *)(usize)WALL_VIRTUAL, SCREEN_W, SCREEN_H, SCREEN_W);
    theme_wallpaper(wallpaper);
}

static void label(int x, int y, const struct desktop_label *p, u32 color)
{
    for (unsigned row = 0; row < p->height; ++row) {
        for (unsigned col = 0; col < p->width; ++col) {
            const unsigned i = row * p->width + col;
            const unsigned packed = p->alpha4[i >> 1];
            const u32 alpha = ((i & 1U) ? (packed & 15U) : (packed >> 4)) * 17U;
            const int dx = x + (int)col, dy = y + (int)row;
            if (alpha && dx >= 0 && dx < SCREEN_W && dy >= 0 && dy < SCREEN_H)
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

static void icon(int x, int y, const struct pixel_icon *art)
{
    for (int row = 0; row < art->height; ++row)
        for (int col = 0; col < art->width; ++col) {
            const unsigned entry = art->pixel[row * art->width + col];
            if (entry) put(canvas, x + col, y + row, icon_palette[entry]);
        }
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

static void set_window(int value)
{
    if (window_open == value) return;
    window_open = value;
    dragging = 0;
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
        drag_dx = x - window_x;
        drag_dy = y - window_y;
    }
}

static void draw_window(const struct desktop_input *input)
{
    const int x = window_x, y = window_y;
    const struct box close = window_close_box(x, y), button = window_button_box(x, y);
    theme_window(canvas, x, y, box_has(close, input->x, input->y));
    icon(close.x + 8, close.y + 6, &icon_close16);
    label(x + 24, y + 13, &label_memory, WHITE);
    icon(x + 34 + label_memory.width, y + 14, &icon_memory16);
    label(x + WINDOW_W - 24 - label_physical.width, y + 65, &label_physical, INK);
    fill(canvas, x + 24, y + 103, WINDOW_W - 48, 1, RULE);
    label(x + WINDOW_W - 24 - label_pages.width, y + 121, &label_pages, INK);
    number(x + 28, y + 126, usable_pages, INK_VALUE);
    text(x + WINDOW_W - 24 - 120, y + 172, "free pages", INK, 2);
    number(x + 28, y + 172, free_page_count(), INK_VALUE);
    label(x + WINDOW_W - 24 - label_backbuffer.width, y + 209, &label_backbuffer, INK);
    text(x + 28, y + 213, "3 mib", INK_VALUE, 2);
    text(x + 28, y + 247, "reserved:", INK, 1);
    number(x + 90, y + 244, (1UL << backbuffer_order) / 256UL, INK);
    text(x + 109, y + 247, "mib", INK, 1);
    theme_button(canvas, button, button_stops, 4, 6,
                 box_has(button, input->x, input->y), 0);
    label(button.x + (button.w - label_close.width) / 2,
          button.y + (button.h - label_close.height) / 2, &label_close, INK);
}

/* One launcher entry: the icon on the right, its label to the left of it. */
static void menu_item(const struct desktop_input *input, struct box b,
                      const struct pixel_icon *art, const struct desktop_label *name)
{
    if (box_has(b, input->x, input->y))
        theme_button(canvas, b, amber_stops, 4, 7, 0, 0);
    icon(b.x + b.w - 42, b.y + 6, art);
    label(b.x + b.w - 52 - name->width, b.y + (b.h - name->height) / 2, name, WHITE);
}

static void draw_launcher(const struct desktop_input *input)
{
    const struct box menu = launcher_menu_box;
    theme_shadow(canvas, menu, 10);
    theme_glass(canvas, menu, 10);
    label(menu.x + menu.w - 20 - label_hadeed.width, menu.y + 12, &label_hadeed, WHITE);
    menu_item(input, launcher_memory_box, &icon_memory32, &label_memory);
    menu_item(input, launcher_close_box, &icon_close32, &label_close);
}

static void draw(const struct desktop_input *input)
{
    for (usize i = 0; i < (usize)SCREEN_W * SCREEN_H; ++i)
        canvas.pixels[i] = wallpaper.pixels[i];
    label(48, 46, &label_hadeed, WHITE);
    if (!window_open)
        label((SCREEN_W - label_hint.width) / 2, 332, &label_hint, WHITE);
    if (window_open) draw_window(input);
    theme_taskbar(canvas);

    theme_button(canvas, task_memory_box, amber_stops, 4, 7,
                 box_has(task_memory_box, input->x, input->y),
                 window_open);
    icon(task_memory_box.x + task_memory_box.w - 40, task_memory_box.y + 4, &icon_memory32);
    label(task_memory_box.x + (task_memory_box.w - 40 - label_memory.width) / 2,
          task_memory_box.y + (task_memory_box.h - label_memory.height) / 2,
          &label_memory, WHITE);

    theme_button(canvas, launcher_button_box, teal_stops, 4, 18,
                 box_has(launcher_button_box, input->x, input->y),
                 launcher_open);
    icon(launcher_button_box.x + (launcher_button_box.w - 32) / 2,
         launcher_button_box.y + 4, &icon_anvil32);

    const u64 seconds = g_ticks / 100UL;
    char clock[6] = {
        (char)('0' + (seconds / 60UL / 10UL) % 10UL),
        (char)('0' + (seconds / 60UL) % 10UL), ':',
        (char)('0' + (seconds / 10UL) % 6UL),
        (char)('0' + seconds % 10UL), '\0'
    };
    text(24, 735, clock, WHITE, 2);
    icon(clock_tray_box.x + clock_tray_box.w - 24, clock_tray_box.y + 10, &icon_anvil16);
    if (launcher_open) draw_launcher(input);
    icon(input->x, input->y, &icon_cursor);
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
        case DESKTOP_KEY_ESCAPE:
            if (launcher_open) set_launcher(0);
            else set_window(0);
            changed = 1;
            break;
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
