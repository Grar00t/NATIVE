/* Copyright (c) 2026 Suliman Alshammari. MIT; see ../LICENSE. */
#include "memory.h"
#include "heap.h"
#include "input.h"
#define OLIVEC_IMPLEMENTATION
/* Keep the pinned upstream header byte-identical. Its unused 3D helper
 * type-puns a float, its font uses nested {0} initializers, and the desktop
 * draws text from its own atlas instead of that font. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-braces"
#pragma GCC diagnostic ignored "-Wstrict-aliasing"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "third_party/olive.c"
#pragma GCC diagnostic pop
#include "theme.h"
#include "icons.h"
#include "text.h"
#include "atlas.h"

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

/* Labels read from the right edge of the window; values sit at the left. */
static void row(int x, int baseline, const char *name, u64 value)
{
    write_text(&face_ui, x + WINDOW_W - 24, baseline, ALIGN_RIGHT, name, INK);
    write_number(x + 28, baseline, value, INK_VALUE);
}

static void draw_window(const struct desktop_input *input)
{
    const int x = window_x, y = window_y;
    const struct box close = window_close_box(x, y), button = window_button_box(x, y);
    theme_window(canvas, x, y, box_has(close, input->x, input->y));
    icon(close.x + 8, close.y + 6, &icon_close16);
    icon(close.x - 28, y + 14, &icon_memory16);
    write_text(&face_title, close.x - 36, y + 29, ALIGN_RIGHT, "الذاكرة", WHITE);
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
    menu_item(input, launcher_memory_box, &icon_memory32, "الذاكرة");
    menu_item(input, launcher_close_box, &icon_close32, "إغلاق");
}

static void draw(const struct desktop_input *input)
{
    for (usize i = 0; i < (usize)SCREEN_W * SCREEN_H; ++i)
        canvas.pixels[i] = wallpaper.pixels[i];
    write_text(&face_headline, SCREEN_W - 48, 58, ALIGN_RIGHT, "حديد", WHITE);
    if (!window_open)
        write_text(&face_ui, SCREEN_W / 2, 350, ALIGN_CENTER, "افتح الذاكرة من شريط المهام",
                   WHITE);
    if (window_open) draw_window(input);
    theme_taskbar(canvas);

    theme_button(canvas, task_memory_box, amber_stops, 4, 7,
                 box_has(task_memory_box, input->x, input->y),
                 window_open);
    icon(task_memory_box.x + task_memory_box.w - 40, task_memory_box.y + 4, &icon_memory32);
    write_text(&face_title, task_memory_box.x + (task_memory_box.w - 40) / 2,
               task_memory_box.y + 27, ALIGN_CENTER, "الذاكرة", WHITE);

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
    write_text(&face_ui, 24, 747, ALIGN_LEFT, clock, WHITE);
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
