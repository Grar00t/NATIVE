/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "memory.h"
#include "heap.h"
#include "klog.h"
#include "input.h"
#define OLIVEC_IMPLEMENTATION
#include "third_party/olive.c"
#include "theme.h"
#include "layout.h"
#include "codecs.h"
#include "stb_ttf.h"
#include "llm.h"
#include "q4_bridge.h"
#include "g4_engine.h"
#include "ai_guard.h"
/* The screen size is the one the loader hands over (display_init), not the
 * 1024x768 layout.h boots at. Every SCREEN_W, SCREEN_H and TASK_Y below, and
 * in icon_grid.h, reads these variables. MIN is the smallest size the fixed
 * window positions fit in; MAX bounds the framebuffer mapping. */
#define MIN_SCREEN_W 1024U
#define MIN_SCREEN_H 768U
#define MAX_SCREEN_W 1920U
#define MAX_SCREEN_H 1200U
static int screen_w = 1024, screen_h = 768;
#undef SCREEN_W
#undef SCREEN_H
#undef TASK_Y
#undef TASK_ITEM_Y
#define SCREEN_W screen_w
#define SCREEN_H screen_h
#define TASK_Y (SCREEN_H - TASKBAR_H)
#define TASK_ITEM_Y (TASK_Y + TASK_ITEM_INSET)
#include "icon_grid.h"
#include "icons.h"
#include "text.h"
#include "atlas.h"
#include "rtc.h"
#include "ata.h"
#include "fat32.h"
#include "disk.h"
#include "ahci.h"
#include "nvme.h"
#include "virtio_blk.h"
#include "xhci.h"
#include "power.h"
#include "pci.h"
#include "document.h"
#include "shell_line.h"
#include "shell_text.h"
#include "wm.h"
#include "window_manager.h"
#include "pe_info.h"
#include "media.h"
#include "user_mode.h"
#include "win32_dispatch.h"
#include "win32_input.h"
#include "net_dev.h"
#include "native_object.h"
#include "audio_dev.h"
#include "acpi_madt.h"
#include "delay.h"
#include "apic.h"
#include "smp.h"
#include "virtio_gpu.h"
#include "fw_cfg.h"
#include "virtual_map.h"
#include "saved_settings.h"
#include "boot_info.h"
#include "ui.h"

#define BACK_BYTES ((usize)SCREEN_W * SCREEN_H * sizeof(u32))
_Static_assert(BACK_VIRTUAL + (usize)MAX_SCREEN_W * MAX_SCREEN_H * sizeof(u32) <= AHCI_VA,
               "back buffer region");
_Static_assert(CODEC_VIRTUAL + CODEC_ARENA_BYTES <= PAGING_TEST_VA, "codec region");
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
#define MS_PER_TICK 10U   /* the PIT runs at 100 Hz */
static uint32_t clock_ms(void) { return (uint32_t)(g_ticks * MS_PER_TICK); }
extern void idt_install(void);
extern int idt_check(void);
extern void pic_remap_irq0(void);
extern void pit_init_100hz(void);

static Olivec_Canvas canvas;
static int launcher_open;
static int welcome_open = 1;
static int32_t welcome_ball_x, welcome_ball_y, welcome_ball_vx, welcome_ball_vy;
static int welcome_dragging, welcome_flying, welcome_ball_ready;
static int welcome_score, welcome_hits;
static u64 welcome_last_tick;
static char launcher_query[24]; /* typed while the launcher is open */
static int launcher_query_len;
static int launcher_selected = -1;
static int panel_open, panel_month; /* months from the current one */
static volatile u32 *framebuffer;
static usize framebuffer_stride;
static u64 usable_pages;
static u32 backbuffer_order;
static u64 back_physical_addr;
static usize backbuffer_mapped_pages;
static int wm_ready_flag;
static struct desktop_input *desktop_state;

enum window_id {
    WIN_MEMORY, WIN_TERMINAL, WIN_DOCUMENT, WIN_SETTINGS, WIN_FILES,
    WIN_CALCULATOR, WIN_SHEET, WIN_DEVICES, WIN_VIEWER, WIN_COUNT, WIN_NONE = WIN_COUNT
};
/* Bounds of each window: its current bounds while it is open, and where it
 * reopens while it is closed. */
static struct { struct box r; } windows[WIN_COUNT] = {
    [WIN_MEMORY] = {{WINDOW_X, WINDOW_Y, 0, 0}},
    [WIN_TERMINAL] = {{TERM_X, TERM_Y, TERM_W, TERM_H}},
    [WIN_DOCUMENT] = {{DOC_X, DOC_Y, DOC_W, DOC_H}},
    [WIN_SETTINGS] = {{SET_X, SET_Y, 0, 0}},
    [WIN_FILES] = {{FILES_X, FILES_Y, 0, 0}},
    /* start_ui sets their sizes, from their XML. */
    [WIN_CALCULATOR] = {{360, 130, 0, 0}},
    [WIN_SHEET] = {{120, 90, 0, 0}},
    [WIN_DEVICES] = {{200, 110, 0, 0}},
    [WIN_VIEWER] = {{240, 100, 0, 0}},
};
/* The windows whose inside is C++ (ui/); the others are drawn here. */
static const signed char window_app[WIN_COUNT] = {
    [WIN_TERMINAL] = -1, [WIN_DOCUMENT] = -1,
    [WIN_MEMORY] = UI_MEMORY, [WIN_SETTINGS] = UI_SETTINGS, [WIN_FILES] = UI_FILES,
    [WIN_CALCULATOR] = UI_CALCULATOR, [WIN_SHEET] = UI_SHEET, [WIN_DEVICES] = UI_DEVICES,
    [WIN_VIEWER] = UI_VIEWER,
};
static int is_ui(int id) { return id >= 0 && id < WIN_COUNT && window_app[id] >= 0; }
static enum ui_app ui_of(int id) { return (enum ui_app)window_app[id]; }
/* Memory and Settings have buttons only: keys keep their desktop meaning. */
static int takes_keys(int id) { return is_ui(id) && id != WIN_MEMORY && id != WIN_SETTINGS; }

static struct hal_box ui_area(int id)
{
    const struct box r = windows[id].r;
    return (struct hal_box){r.x + 1, r.y + TITLE_H, r.w - 2, r.h - TITLE_H - 1};
}

static int dragging, drag_dx, drag_dy, drag_window;
/* wm.c owns which windows are open, their stacking order (shell_wm.windows,
 * bottom to top), focus, modes and restore positions. A window exists in it
 * only while it is open. */
static struct wm shell_wm;
/* Two presses on one titlebar within this many 100 Hz ticks maximize or
 * restore the window. */
#define DOUBLE_CLICK_TICKS 50U
#define DOUBLE_CLICK_SLOP 4
static u64 title_click_tick;
static int title_click_window = WIN_NONE, title_click_x, title_click_y;

/* The terminal window. */
static struct { int theme; int rtl; } ui = {THEME_LIGHT, 1};
#define TERM_COLS 64
#define TERM_LINE_BYTES (TERM_COLS * 4) /* 64 characters of up to 4 UTF-8 bytes */
#define TERM_HISTORY 300
#define TERM_LINE 20
#define TERM_FIRST_BASELINE (TITLE_H + 22)
/* The lines of output over the prompt: 15 at the usual size. */
static int term_rows(void) { return (windows[WIN_TERMINAL].r.h - TERM_FIRST_BASELINE - 8) / TERM_LINE; }
static char term_lines[TERM_HISTORY][TERM_LINE_BYTES + 1];
static int term_count;
static int term_back; /* lines scrolled up from the newest */
static struct shell_line term_edit;
/* What the commands of a pipe print, instead of the window. */
static struct { int on, full; size_t used; char text[SHELL_TEXT_MAX + 1U]; } captured;

/* The document window: a text with a caret, or a picture. */
#define DOC_NAME_CHARS 48
#define DOC_FILE_BYTES 65536U
#define PICTURE_W 320
#define PICTURE_H 240
static struct document doc;
static char doc_name[DOC_NAME_CHARS];
static int doc_top_line, doc_arabic_keys = 1;
static u32 picture_pixels[PICTURE_W * PICTURE_H];
static struct media_surface picture = {
    (unsigned char *)picture_pixels, sizeof picture_pixels, PICTURE_W * sizeof(u32), 0, 0};

/* The FAT32 volumes. D: is the test disk (the IDE slave after a BIOS boot)
 * or the first volume found; C: is the next volume found on another disk or
 * partition. Each records its source so one volume never gets two letters. */
static struct ata_device disk_device;
static struct fat32_fs disk, disk_c;
static int disk_ready, disk_c_ready;
static const void *volume_dev[2];
static u64 volume_first[2];

/* The volume a drive letter names, or NULL when it is not mounted. */
static const struct fat32_fs *volume_of(char letter)
{
    if (letter == 'D' || letter == 'd') return disk_ready ? &disk : 0;
    if (letter == 'C' || letter == 'c') return disk_c_ready ? &disk_c : 0;
    return 0;
}

/* Hardware the settings window reports: PCI is scanned once at boot. */
static struct pci_device wifi_adapter, bluetooth_adapter;
static int wifi_found, bluetooth_found;
/* Win32 programs that ended in a trap; the desktop kept running each time. */
static u64 guest_traps;

/* The pointer is not part of the finished frame: it is added while copying to
 * the framebuffer, so moving it repaints only the pixels it covers. */
static int cursor_x = -1, cursor_y = -1;

static unsigned channel(u32 color, unsigned index)
{
    return (color >> (index * THEME_CHANNEL_BITS)) & THEME_CHANNEL_MAX;
}

static void debug_text(const char *s)
{
    for (; *s; ++s) {
        const u8 b = (u8)*s;
        __asm__ volatile ("outb %0, $0xe9" : : "a" (b));
        klog_put_char(b);
    }
}

/* One line on the debug console. */
static void debug_line(const char *s)
{
    debug_text(s);
    debug_text("\n");
}

static void debug_number(u64 value)
{
    char digits[21];
    unsigned n = 0;
    do { digits[n++] = (char)('0' + value % 10UL); value /= 10UL; } while (value);
    while (n) {
        const u8 b = (u8)digits[--n];
        __asm__ volatile ("outb %0, $0xe9" : : "a" (b));
        klog_put_char(b);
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

static int map_wc_span(u64 physical, u64 virtual_address, usize pages)
{
    while (pages) {
        usize n = 512UL - ((virtual_address >> 12) & 511UL);
        if (n > pages) n = pages;
        if (map_wc_pages_4k(physical, virtual_address, n)) return -1;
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

    if (v->width < MIN_SCREEN_W || v->width > MAX_SCREEN_W ||
        v->height < MIN_SCREEN_H || v->height > MAX_SCREEN_H ||
        v->pitch < v->width * sizeof(u32) || (v->pitch & 3U) ||
        !physical || (physical & 3UL) || bytes > 16UL * 1024UL * 1024UL ||
        physical + bytes > 0x100000000UL) fail("framebuffer_descriptor");
    screen_w = (int)v->width;
    screen_h = (int)v->height;
    memory_enable_wc_pat();
    if (map_wc_span(physical - offset, FB_VIRTUAL, pages)) fail("framebuffer_map");
    framebuffer = (volatile u32 *)(usize)(FB_VIRTUAL + offset);
    framebuffer_stride = v->pitch / sizeof(u32);

    backbuffer_mapped_pages = BACK_BYTES / HADEED_PAGE_SIZE;
    backbuffer_order = pages_to_order(backbuffer_mapped_pages);
    back_physical = page_alloc(backbuffer_order);
    if (!back_physical) fail("backbuffer_allocation");
    back_physical_addr = back_physical;
    if (map_span(back_physical, BACK_VIRTUAL, backbuffer_mapped_pages))
        fail("backbuffer_map");
    canvas = olivec_canvas((u32 *)(usize)BACK_VIRTUAL, SCREEN_W, SCREEN_H, SCREEN_W);

}

static int display_set_resolution(int w, int h)
{
    if (!virtio_gpu_active()) return -1;
    if (w < (int)MIN_SCREEN_W || w > (int)MAX_SCREEN_W ||
        h < (int)MIN_SCREEN_H || h > (int)MAX_SCREEN_H)
        return -2;
    const usize need_bytes = (usize)w * (usize)h * sizeof(u32);
    const usize need_pages = (need_bytes + HADEED_PAGE_SIZE - 1UL) / HADEED_PAGE_SIZE;
    const u32 need_order = pages_to_order(need_pages);
    if (need_order > backbuffer_order) {
        const u64 fresh = page_alloc(need_order);
        if (!fresh) return -3;
        if (backbuffer_mapped_pages > 0UL) {
            unmap_pages_4k(BACK_VIRTUAL, backbuffer_mapped_pages);
        }
        if (map_span(fresh, BACK_VIRTUAL, need_pages)) {
            if (back_physical_addr && backbuffer_mapped_pages > 0UL) {
                (void)map_span(back_physical_addr, BACK_VIRTUAL, backbuffer_mapped_pages);
            }
            page_free(fresh, need_order);
            return -4;
        }
        if (back_physical_addr) page_free(back_physical_addr, backbuffer_order);
        back_physical_addr = fresh;
        backbuffer_order = need_order;
        backbuffer_mapped_pages = need_pages;
    } else if (need_pages > backbuffer_mapped_pages) {
        if (map_span(back_physical_addr + backbuffer_mapped_pages * HADEED_PAGE_SIZE,
                     BACK_VIRTUAL + backbuffer_mapped_pages * HADEED_PAGE_SIZE,
                     need_pages - backbuffer_mapped_pages))
            return -4;
        backbuffer_mapped_pages = need_pages;
    }
    if ((uint32_t)w != virtio_gpu_width() || (uint32_t)h != virtio_gpu_height()) {
        if (virtio_gpu_set_mode((uint32_t)w, (uint32_t)h) != 0) return -5;
    }
    screen_w = w;
    screen_h = h;
    framebuffer = (volatile u32 *)virtio_gpu_framebuffer();
    framebuffer_stride = virtio_gpu_pitch() / sizeof(u32);
    canvas = olivec_canvas((u32 *)(usize)BACK_VIRTUAL, SCREEN_W, SCREEN_H, SCREEN_W);
    if (wm_ready_flag) wm_resize(&shell_wm, SCREEN_W, SCREEN_H, TASK_Y);
    if (desktop_state) desktop_input_set_bounds(desktop_state, (unsigned)SCREEN_W, (unsigned)SCREEN_H);
    return 0;
}

/* The Viewer's decoders work in pages of their own. Without them the desktop
 * still starts, and the Viewer says it cannot show the file. */
static void codec_memory_init(void)
{
    const usize pages = CODEC_ARENA_BYTES / HADEED_PAGE_SIZE;
    const u64 physical = page_alloc(pages_to_order(pages));
    if (!physical || map_span(physical, CODEC_VIRTUAL, pages)) {
        debug_text("DESKTOP_CODEC_MEMORY=NONE\n");
        return;
    }
    codec_arena_use((void *)(usize)CODEC_VIRTUAL);
}

/* Continues UEFI loader squares. Redraw from square 0 so the count
 * survives prior painting; draw() overwrites the row when desktop starts.
 * BIOS has no loader squares, but kmain stages still begin at 6. */
static void boot_stage_mark(unsigned stage)
{
    static const u32 colors[] = {
        0x000000FFU,         0x0000FF00U,         0x00FFFF00U,         0x0000FFFFU,
        0x00FF00FFU,         0x00FFFFFFU,         0x00FF8000U,         0x0000FF80U,
        0x008000FFU,         0x00A0A0A0U,         0x0080FF00U,         0x00FF0080U,
        0x0080C0FFU,         0x00FFC000U,         0x0080FFC0U,         0x00FF80C0U,
    };
    if (!framebuffer || !framebuffer_stride) return;
    if (stage >= sizeof colors / sizeof colors[0])
        stage = (unsigned)(sizeof colors / sizeof colors[0]) - 1U;
    for (unsigned c = 0; c <= stage; ++c)
        for (unsigned y = 720; y < 752; ++y) {
            volatile u32 *row = framebuffer + (usize)y * framebuffer_stride;
            for (unsigned x = 16 + c * 48U; x < 48 + c * 48U; ++x)
                row[x] = colors[c];
        }
}


/* Hardware-visible checkpoints between boot stages 14 and 15.
 * Second row: y=672..704. Each completed stage adds one square.
 * draw() overwrites these markers after successful desktop boot.
 */
static void boot_substage_mark(unsigned stage)
{
    static const u32 colors[8] = {
        0x000000FFU,
        0x0000FF00U,
        0x00FFFF00U,
        0x0000FFFFU,
        0x00FF00FFU,
        0x00FFFFFFU,
        0x00FF8000U,
        0x008000FFU
    };

    if (!framebuffer || !framebuffer_stride)
        return;

    if (stage > 8U)
        stage = 8U;

    for (unsigned c = 0; c < stage; ++c) {
        for (unsigned y = 672; y < 704; ++y) {
            volatile u32 *row =
                framebuffer + (usize)y * framebuffer_stride;

            for (unsigned x = 16 + c * 48U;
                 x < 48 + c * 48U; ++x)
                row[x] = colors[c];
        }
    }
}

static void boot_ps2_failure_mark(void)
{
    if (!framebuffer || !framebuffer_stride)
        return;

    for (unsigned y = 672; y < 704; ++y) {
        volatile u32 *row =
            framebuffer + (usize)y * framebuffer_stride;

        for (unsigned x = 448; x < 480; ++x)
            row[x] = 0x00FF0000U;
    }
}

static void plot_ink(void *context, int x, int y, unsigned alpha)
{
    const u32 color = *(const u32 *)context;
    put(canvas, x, y, color, alpha);
}

enum align { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT };

/* Draws one line of UTF-8 on a baseline. x is the left edge, the centre or the
 * right edge, as align says. Every string here is the desktop's own, so a
 * layout failure or a missing glyph is a defect. */
static void write_text_in(const struct text_face *face, int x, int baseline, enum align align,
                          enum text_direction direction, const char *utf8, u32 color)
{
    static struct text_line line;
    if (text_layout(face, utf8, direction, &line)) fail("text_layout");
    if (line.missing) fail("text_glyph_missing");
    if (align == ALIGN_CENTER) x -= line.width / 2;
    else if (align == ALIGN_RIGHT) x -= line.width;
    text_render(face, &line, x, baseline, plot_ink, &color);
}

/* Terminal text is data, not an interface string: a character the face has
 * no glyph for is drawn as '?' (text_layout puts it there) instead of
 * stopping the desktop, and a line it cannot lay out is skipped. */
static void term_text(const struct text_face *face, int x, int baseline, enum align align,
                      enum text_direction direction, const char *utf8, u32 color)
{
    static struct text_line line;
    if (text_layout(face, utf8, direction, &line)) return;
    if (align == ALIGN_CENTER) x -= line.width / 2;
    else if (align == ALIGN_RIGHT) x -= line.width;
    text_render(face, &line, x, baseline, plot_ink, &color);
}

static void write_text(const struct text_face *face, int x, int baseline, enum align align,
                       const char *utf8, u32 color)
{
    write_text_in(face, x, baseline, align, TEXT_AUTO, utf8, color);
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

/* The CMOS clock holds UTC; the desktop shows it in this zone. Win32 programs
 * get UTC. */
static int zone_minutes = 3 * 60;

static int local_time(struct rtc_time *out)
{
    if (!rtc_read(out)) return 0;
    rtc_shift(out, zone_minutes);
    return 1;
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

/* "0x" and exactly digits hexadecimal digits. */
static usize append_hex(char *out, usize used, usize size, u64 value, unsigned digits)
{
    used = append(out, used, size, "0x");
    while (digits-- && used + 1 < size)
        out[used++] = "0123456789abcdef"[(value >> (digits * 4U)) & 0xfU];
    out[used] = '\0';
    return used;
}


static u64 free_page_count(void)
{
    return memory_free_pages();
}

static void set_window(int value);
static void open_file(const char *name);
static void run_win32_file(const char *name);
static void cursor_move(int cx, int cy);
static void set_settings(int value);
static void set_ui(int id, int value);
static void set_files(int value);
static void files_open_drive(char letter);
static void repair_system(void);
static void term_repair(void);
static void save_settings(void);
static void term_settings_note(void);
static const char *fat32_reason(int rc);
static const char *tr(const char *en, const char *ar);
static void mount_volumes(void);
static int window_open(int id);
static void open_document(void);
static void set_theme(int theme);
static void set_language(int rtl);
static void request_power(int off, int typed);
static int window_visible(int id);
static void debug_value(const char *label, u64 value);

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static const char *after_word(const char *line, const char *word)
{
    while (*word) if (*line++ != *word++) return 0;
    if (*line == '\0') return line;
    if (*line != ' ') return 0;
    while (*line == ' ') ++line;
    return line;
}

static int term_is_ascii(const char *s)
{
    for (; *s; ++s) if ((u8)*s >= 0x80U) return 0;
    return 1;
}

/* Whether the first strong letter is Arabic or Hebrew (U+0590..U+08FF). */
static int term_starts_rtl(const char *s)
{
    for (const u8 *p = (const u8 *)s; *p; ++p) {
        if ((*p | 32U) >= 'a' && (*p | 32U) <= 'z') return 0;
        if (*p >= 0xd6U && *p <= 0xdfU) return 1; /* lead bytes of U+0580..U+07FF */
        if (*p == 0xe0U && p[1] >= 0xa0U && p[1] <= 0xa3U) return 1; /* U+0800..U+08FF */
    }
    return 0;
}

/* Bytes of the UTF-8 character at s (n bytes left): 1 for ASCII or a broken
 * sequence, which then shows as one question mark. */
static usize utf8_step(const char *s, usize n)
{
    const u8 c = (u8)s[0];
    if (c < 0x80U) return 1U;
    const usize len = c >= 0xc2U && c <= 0xdfU ? 2U : c >= 0xe0U && c <= 0xefU ? 3U
                    : c >= 0xf0U && c <= 0xf4U ? 4U : 0U;
    if (!len) return 1U;
    for (usize k = 1; k < len; ++k)
        if (k >= n || ((u8)s[k] & 0xc0U) != 0x80U) return 1U;
    return len;
}

/* Characters (not bytes) in s[0..len). */
static usize utf8_cols(const char *s, usize len)
{
    usize cols = 0;
    for (usize i = 0; i < len; ++i)
        if (((u8)s[i] & 0xc0U) != 0x80U) ++cols;
    return cols;
}

/* Adds one line to the terminal history, scrolling the oldest away. A line
 * holds up to TERM_COLS characters, so Arabic (two bytes a letter) is as long
 * as English. UTF-8 is kept whole; a tab shows as a space, other control
 * bytes and broken sequences as one question mark. */
static void term_line(const char *text, usize n)
{
    if (term_count == TERM_HISTORY) {
        for (int i = 1; i < TERM_HISTORY; ++i)
            for (int j = 0; j <= TERM_LINE_BYTES; ++j) term_lines[i - 1][j] = term_lines[i][j];
        --term_count;
    }
    usize used = 0, cols = 0;
    for (usize i = 0; i < n && cols < (usize)TERM_COLS;) {
        const u8 c = (u8)text[i];
        if (c == '\r') { ++i; continue; }
        const usize len = utf8_step(text + i, n - i);
        if (len == 1U) {
            if (used >= (usize)TERM_LINE_BYTES) break;
            term_lines[term_count][used++] = c == '\t' ? ' ' : c < ' ' || c > '~' ? '?' : (char)c;
        } else {
            if (used + len > (usize)TERM_LINE_BYTES) break;
            for (usize k = 0; k < len; ++k) term_lines[term_count][used++] = text[i + k];
        }
        ++cols;
        i += len;
    }
    term_lines[term_count][used] = '\0';
    ++term_count;
    term_back = 0;
}

static void capture_line(const char *text)
{
    while (*text && captured.used < SHELL_TEXT_MAX) captured.text[captured.used++] = *text++;
    if (*text || captured.used == SHELL_TEXT_MAX) captured.full = 1;
    else captured.text[captured.used++] = '\n';
}

static void term_ai(const char *arg);

/* Prints text, splitting it at newlines and wrapping long lines. */
static void term_print(const char *text)
{
    if (captured.on) { capture_line(text); return; }
    while (1) {
        usize n = 0;
        while (text[n] && text[n] != '\n') ++n;
        const char *line = text;
        usize left = n;
        do {
            usize take = 0, cols = 0;
            while (take < left && cols < (usize)TERM_COLS) {
                const usize step = utf8_step(line + take, left - take);
                if (take + step > (usize)TERM_LINE_BYTES) break;
                if (line[take] != '\r') ++cols;
                take += step;
            }
            term_line(line, take);
            line += take;
            left -= take;
        } while (left);
        if (!text[n]) return;
        text += n + 1;
    }
}


static u64 free_page_count(void);

/* Native Object Shell: bounded, allocation-free output backed by kernel/native_object.c. */

typedef enum {
    SHELL_OBJ_MEMORY = 1,
    SHELL_OBJ_VOLUME = 2,
    SHELL_OBJ_FILE = 3
} shell_object_type_t;

typedef struct {
    shell_object_type_t type;
    u64 id;
    u64 value;
    u32 flags;
    const char *name;
} shell_object_row_t;

static void shell_object_print(const shell_object_row_t *obj)
{
    char out[160];
    usize n = 0;

    if (!obj) return;

    n = append(out, n, sizeof out, obj->name ? obj->name : "object");
    n = append(out, n, sizeof out, " | id=");
    n = append_number(out, n, sizeof out, obj->id);
    n = append(out, n, sizeof out, " | value=");
    n = append_number(out, n, sizeof out, obj->value);

    term_print(out);
}

static void native_get_memory(void)
{
    shell_object_row_t obj;

    term_print("TYPE | ID | VALUE");

    obj.type = SHELL_OBJ_MEMORY;
    obj.id = 0;
    obj.flags = 0;

    obj.name = "usable_pages";
    obj.value = usable_pages;
    shell_object_print(&obj);

    obj.name = "free_pages";
    obj.value = free_page_count();
    shell_object_print(&obj);

    obj.name = "used_pages";
    obj.value = usable_pages >= obj.value
              ? usable_pages - obj.value : 0;
    shell_object_print(&obj);
}

static void native_print_volume(const char *label, const struct fat32_fs *fs, u64 id)
{
    shell_object_row_t obj;
    term_print(label);
    obj.type = SHELL_OBJ_VOLUME;
    obj.flags = 0;
    obj.id = id;

    obj.name = "total_sectors";
    obj.value = fs->total_sectors;
    shell_object_print(&obj);

    obj.name = "sector_bytes";
    obj.value = FAT32_SECTOR_SIZE;
    shell_object_print(&obj);

    obj.name = "cluster_sectors";
    obj.value = fs->sectors_per_cluster;
    shell_object_print(&obj);

    obj.name = "total_clusters";
    obj.value = fs->total_clusters;
    shell_object_print(&obj);
}

static void native_get_volume(void)
{
    if (!disk_ready && !disk_c_ready) {
        term_print("no mounted FAT32 volume");
        return;
    }
    if (disk_c_ready) native_print_volume("VOLUME C: FAT32", &disk_c, 0);
    if (disk_ready) native_print_volume("VOLUME D: FAT32", &disk, 1);
}

typedef struct {
    u64 count;
} native_directory_context_t;

static int native_directory_callback(
    const struct fat32_dirent *entry,
    void *user
)
{
    native_directory_context_t *ctx =
        (native_directory_context_t *)user;
    char out[TERM_COLS + 16];
    usize n = 0;

    if (!entry || !ctx) return 1;
    ++ctx->count;

    n = append(out, n, sizeof out,
               (entry->attr & FAT32_ATTR_DIRECTORY) ? "[DIR]  " : "[FILE] ");
    n = append(out, n, sizeof out, entry->name);
    n = append(out, n, sizeof out, " | size=");
    n = append_number(out, n, sizeof out, entry->size);
    n = append(out, n, sizeof out, " | attr=0x");
    append_hex(out, n, sizeof out, entry->attr, 2U);
    term_print(out);
    return 0;
}

static const struct fat32_fs *drive_path(const char *arg, char *path, usize size);

static void native_get_child_item(const char *path)
{
    native_directory_context_t ctx = {0};
    char resolved[TERM_COLS + 4];
    const struct fat32_fs *fs = drive_path((path && *path) ? path : "D:\\", resolved, sizeof resolved);

    if (!fs) {
        term_print("Get-ChildItem: that drive has no mounted FAT32 volume");
        return;
    }

    const int rc = fat32_list_dir(fs, resolved, native_directory_callback, &ctx);
    if (rc != FAT32_OK) {
        char out[TERM_COLS + 16];
        usize used = append(out, 0, sizeof out, resolved);
        used = append(out, used, sizeof out, ": ");
        append(out, used, sizeof out, fat32_reason(rc));
        term_print(out);
        return;
    }

    if (ctx.count == 0)
        term_print("Directory is empty");
}

static uint32_t vol_object_id[2]; /* 0 = D:, 1 = C: */

static void sync_one_volume_object(int slot, char letter, int ready, const struct fat32_fs *fs)
{
    const char name[3] = {letter, ':', '\0'};
    native_object_t *obj = vol_object_id[slot] ? native_object_get_by_id(vol_object_id[slot]) : NULL;
    if (!ready) {
        if (obj) (void)native_object_free(obj);
        vol_object_id[slot] = 0U;
        return;
    }
    if (!obj) {
        obj = native_object_alloc(NATIVE_OBJ_KIND_FILE, name);
        if (!obj) return;
        vol_object_id[slot] = obj->id;
    }
    obj->attr.file.size_bytes = fs->total_sectors * FAT32_SECTOR_SIZE;
    obj->attr.file.first_cluster = fs->root_cluster;
    obj->attr.file.drive_letter = (uint8_t)letter;
    obj->attr.file.is_directory = true;
    obj->attr.file.read_only = (fs->write_sector == NULL);
}

static void sync_volume_objects(void)
{
    sync_one_volume_object(0, 'D', disk_ready, &disk);
    sync_one_volume_object(1, 'C', disk_c_ready, &disk_c);
}

static void register_pci_objects(void)
{
    static struct pci_device devs[64];
    const int n = pci_scan(pci_cfg_read32, 0, devs, 64);
    for (int i = 0; i < n && i < 64; ++i) {
        const struct pci_device *d = &devs[i];
        const char *label = pci_kind_name(pci_kind_of(d));
        if (d->class_code == 0x0D && d->subclass == 0x11) label = "bluetooth";
        else if (d->class_code == 0x0D && (d->subclass == 0x20 || d->subclass == 0x21 || d->subclass == 0x80))
            label = "wifi";
        else if (d->class_code == 0x04 && d->subclass == 0x03) label = "hda";
        else if (d->vendor == 0x1af4U && d->device == 0x1059U) label = "virtio-snd";
        native_object_t *obj = native_object_alloc(NATIVE_OBJ_KIND_DEVICE, label);
        if (!obj) break;
        uint64_t mmio = 0ULL;
        const unsigned bar_idx = (pci_kind_of(d) == PCI_AHCI) ? 5U : 0U;
        (void)pci_bar_mmio(d, bar_idx, &mmio);
        obj->attr.device.mmio_base = mmio;
        obj->attr.device.vendor_id = d->vendor;
        obj->attr.device.pci_device = d->device;
        obj->attr.device.class_code = d->class_code;
        obj->attr.device.subclass_code = d->subclass;
        obj->attr.device.prog_if = d->prog_if;
        obj->attr.device.bus = d->bus;
        obj->attr.device.slot = d->dev;
        obj->attr.device.function = d->fn;
    }
}

static void record_win32_error_object(u32 code)
{
    native_object_t *obj = native_object_alloc(NATIVE_OBJ_KIND_ERROR, "win32_trap");
    if (!obj) return;
    obj->attr.error.code = (int32_t)code;
    obj->attr.error.source_object_id = 0U;
    (void)append(obj->attr.error.subsystem, 0, sizeof obj->attr.error.subsystem, "win32");
}

static const char *native_kind_name(native_obj_kind_t k)
{
    switch (k) {
    case NATIVE_OBJ_KIND_FILE: return "file";
    case NATIVE_OBJ_KIND_DEVICE: return "device";
    case NATIVE_OBJ_KIND_WINDOW: return "window";
    case NATIVE_OBJ_KIND_NET_ADAPTER: return "net";
    case NATIVE_OBJ_KIND_ERROR: return "error";
    case NATIVE_OBJ_KIND_CONSOLE: return "console";
    case NATIVE_OBJ_KIND_SOCKET: return "socket";
    case NATIVE_OBJ_KIND_THREAD: return "thread";
    default: return "free";
    }
}

static usize append_ipv4(char *out, usize used, usize size, u32 ip);

static void term_objects(const char *arg)
{
    char out[TERM_COLS + 32];
    native_obj_kind_t filter = NATIVE_OBJ_KIND_FREE;
    if (*arg && !str_eq(arg, "all")) {
        if (str_eq(arg, "device") || str_eq(arg, "dev")) filter = NATIVE_OBJ_KIND_DEVICE;
        else if (str_eq(arg, "net")) filter = NATIVE_OBJ_KIND_NET_ADAPTER;
        else if (str_eq(arg, "file") || str_eq(arg, "volume") || str_eq(arg, "vol"))
            filter = NATIVE_OBJ_KIND_FILE;
        else if (str_eq(arg, "window") || str_eq(arg, "win")) filter = NATIVE_OBJ_KIND_WINDOW;
        else if (str_eq(arg, "error") || str_eq(arg, "err")) filter = NATIVE_OBJ_KIND_ERROR;
        else {
            term_print("usage: objects [all|device|net|volume|window|error]");
            return;
        }
    }
    u32 shown = 0;
    for (uint32_t i = 0; i < NATIVE_OBJ_POOL_SIZE; ++i) {
        const native_object_t *obj = native_object_at(i);
        if (!obj) continue;
        if (filter != NATIVE_OBJ_KIND_FREE && obj->kind != filter) continue;
        usize n = append(out, 0, sizeof out, "[");
        n = append(out, n, sizeof out, native_kind_name(obj->kind));
        n = append(out, n, sizeof out, "] ");
        n = append(out, n, sizeof out, obj->name);
        n = append(out, n, sizeof out, " id=");
        n = append_number(out, n, sizeof out, obj->id);
        if (obj->kind == NATIVE_OBJ_KIND_DEVICE) {
            n = append(out, n, sizeof out, " ");
            n = append_hex(out, n, sizeof out, obj->attr.device.vendor_id, 4U);
            n = append(out, n, sizeof out, ":");
            n = append_hex(out, n, sizeof out, obj->attr.device.pci_device, 4U);
            n = append(out, n, sizeof out, " cls=");
            n = append_hex(out, n, sizeof out, obj->attr.device.class_code, 2U);
            n = append(out, n, sizeof out, "/");
            n = append_hex(out, n, sizeof out, obj->attr.device.subclass_code, 2U);
        } else if (obj->kind == NATIVE_OBJ_KIND_NET_ADAPTER) {
            n = append(out, n, sizeof out, obj->attr.net.link_up ? " up " : " down ");
            n = append_ipv4(out, n, sizeof out, obj->attr.net.ipv4_address);
            n = append(out, n, sizeof out, " rx=");
            n = append_number(out, n, sizeof out, obj->attr.net.rx_packets);
            n = append(out, n, sizeof out, " tx=");
            n = append_number(out, n, sizeof out, obj->attr.net.tx_packets);
        } else if (obj->kind == NATIVE_OBJ_KIND_FILE) {
            n = append(out, n, sizeof out, " bytes=");
            n = append_number(out, n, sizeof out, obj->attr.file.size_bytes);
            n = append(out, n, sizeof out, obj->attr.file.read_only ? " ro" : " rw");
        } else if (obj->kind == NATIVE_OBJ_KIND_ERROR) {
            n = append(out, n, sizeof out, " sub=");
            n = append(out, n, sizeof out, obj->attr.error.subsystem);
            n = append(out, n, sizeof out, " code=");
            n = append_number(out, n, sizeof out, (u64)(u32)obj->attr.error.code);
        }
        term_print(out);
        ++shown;
    }
    if (!shown) term_print("objects: none matching filter");
    else if (!captured.on) {
        usize n = append_number(out, 0, sizeof out, shown);
        n = append(out, n, sizeof out, " shown, ");
        n = append_number(out, n, sizeof out, native_object_live_count());
        append(out, n, sizeof out, " live");
        term_print(out);
    }
}

/* Builds a full path from a terminal argument: "NAME" is on D:, "C:\NAME"
 * keeps its drive. Returns the volume, or NULL when that drive is not
 * mounted. */
static const struct fat32_fs *drive_path(const char *arg, char *path, usize size)
{
    if (arg[0] && arg[1] == ':') {
        append(path, 0, size, arg);
        return volume_of(arg[0]);
    }
    append(path, append(path, 0, size, "D:\\"), size, arg);
    return volume_of('D');
}

struct ls_context { u64 entries; };

static int ls_entry(const struct fat32_dirent *entry, void *user)
{
    struct ls_context *ctx = (struct ls_context *)user;
    char out[TERM_COLS + 1];
    usize used = 0;
    if (entry->attr & FAT32_ATTR_DIRECTORY) used = append(out, used, sizeof out, "     <DIR>  ");
    else {
        char digits[24];
        const usize n = append_number(digits, 0, sizeof digits, entry->size);
        for (usize pad = n; pad < 10; ++pad) used = append(out, used, sizeof out, " ");
        used = append(out, used, sizeof out, digits);
        used = append(out, used, sizeof out, "  ");
    }
    append(out, used, sizeof out, entry->name);
    term_print(out);
    ++ctx->entries;
    return 0;
}

/* ls [path]: a directory of the FAT32 volume on disk D. */
static void term_ls(const char *arg)
{
    char path[TERM_COLS + 4];
    char out[TERM_COLS + 16];
    struct ls_context ctx = {0};
    const struct fat32_fs *fs = drive_path(arg, path, sizeof path);
    if (!fs) { term_print("ls: that drive has no mounted FAT32 volume"); return; }
    const int rc = fat32_list_dir(fs, path, ls_entry, &ctx);
    if (rc != FAT32_OK) {
        usize used = append(out, 0, sizeof out, path);
        used = append(out, used, sizeof out, ": ");
        append(out, used, sizeof out, fat32_reason(rc));
        term_print(out);
        return;
    }
    usize used = append_number(out, 0, sizeof out, ctx.entries);
    append(out, used, sizeof out, ctx.entries == 1 ? " entry" : " entries");
    if (!captured.on) term_print(out);
    debug_value("DESKTOP_LS entries=", ctx.entries);
}

/* cat PATH: a text file, line by line. */
static void term_cat(const char *arg)
{
    char path[TERM_COLS + 4];
    size_t size = 0;
    if (!*arg) { term_print("usage: cat <file>"); return; }
    const struct fat32_fs *fs = drive_path(arg, path, sizeof path);
    if (!fs) { term_print("cat: that drive has no mounted FAT32 volume"); return; }
    const u64 phys = page_alloc(4U); /* 64 KiB, the limit of open too */
    if (!phys) { term_print("cat: out of memory"); return; }
    char *const text = (char *)(usize)phys;
    const int rc = fat32_read_file(fs, path, (u8 *)text, DOC_FILE_BYTES - 1U, &size);
    if (rc != FAT32_OK) {
        term_print(rc == FAT32_ERR_NOT_FOUND ? "cat: file not found"
                   : rc == FAT32_ERR_IS_DIR ? "cat: that is a directory"
                   : rc == FAT32_ERR_TOO_LARGE ? "cat: the file is over 64 KiB"
                                               : "cat: disk read failed");
    } else {
        for (size_t i = 0; i < size; ++i) if (!text[i]) text[i] = '?';
        if (size && text[size - 1U] == '\n') --size;
        text[size] = '\0';
        term_print(text);
        debug_value("DESKTOP_CAT bytes=", size);
    }
    page_free(phys, 4U);
}

/* tz [+H[:MM]]: the zone the clock is shown in. */
static void term_zone(const char *arg)
{
    char out[RTC_ZONE_CHARS + 16];
    char zone[RTC_ZONE_CHARS];
    if (*arg && !rtc_parse_zone(arg, &zone_minutes)) {
        term_print("usage: tz [+H[:MM]|-H[:MM]], as in tz +3");
        return;
    }
    rtc_format_zone(zone_minutes, zone);
    append(out, append(out, 0, sizeof out, "time zone "), sizeof out, zone);
    term_print(out);
    debug_text("DESKTOP_ZONE "); debug_text(zone); debug_text("\n");
    if (*arg) {
        save_settings();
        term_settings_note();
    }
}

/* Why a FAT32 call failed, for the user. */
static const char *fat32_reason(int rc)
{
    switch (rc) {
    case FAT32_ERR_IO: return "the disk did not answer";
    case FAT32_ERR_BAD_FS:
    case FAT32_ERR_CORRUPT_FAT: return "the volume is damaged";
    case FAT32_ERR_NOT_FOUND: return "no such file or directory";
    case FAT32_ERR_NOT_DIR: return "part of the path is not a directory";
    case FAT32_ERR_IS_DIR: return "that is a directory";
    case FAT32_ERR_TOO_LARGE: return "too large";
    case FAT32_ERR_READ_ONLY: return "that drive is not mounted for writing";
    case FAT32_ERR_EXISTS: return "it is already there";
    case FAT32_ERR_NO_SPACE: return "the volume is full";
    case FAT32_ERR_BAD_NAME: return "names are 8.3: up to 8 characters, a dot and 3";
    default: return "wrong arguments";
    }
}

/* The file commands: mkfile (create only), write, append, mkdir and rm. The
 * text commands store the text and a newline. A volume that is not mounted
 * for writing returns READ_ONLY (9). */
enum file_command { FILE_MKFILE, FILE_WRITE, FILE_APPEND, FILE_MKDIR, FILE_RM };

static int run_file_command(enum file_command command, const char *arg,
                            char *path, usize path_size, usize *bytes)
{
    char token[TERM_COLS + 4];
    char content[TERM_COLS + 2];
    const char *text;
    usize n = 0, len = 0;

    path[0] = '\0';
    *bytes = 0;
    while (*arg == ' ') ++arg;
    while (arg[n] && arg[n] != ' ') {
        if (n + 1 >= sizeof token) return FAT32_ERR_ARG;
        token[n] = arg[n];
        ++n;
    }
    token[n] = '\0';
    if (!n) return FAT32_ERR_ARG;
    for (text = arg + n; *text == ' ';) ++text;
    while (text[len]) {
        if (len + 2 >= sizeof content) return FAT32_ERR_ARG;
        content[len] = text[len];
        ++len;
    }
    if (len) content[len++] = '\n';

    const struct fat32_fs *fs = drive_path(token, path, path_size);
    if (!fs) return FAT32_ERR_READ_ONLY;
    if (command == FILE_MKDIR || command == FILE_RM) {
        if (len) return FAT32_ERR_ARG;
        return command == FILE_MKDIR ? fat32_mkdir(fs, path) : fat32_unlink(fs, path);
    }
    *bytes = len;
    if (command == FILE_MKFILE)
        return fat32_create_file(fs, path, (const uint8_t *)content, len);
    return fat32_write_file(fs, path, 0U, (const uint8_t *)content, len,
                            FAT32_WRITE_CREATE |
                            (command == FILE_WRITE ? FAT32_WRITE_TRUNC : FAT32_WRITE_APPEND));
}

static void term_file_command(enum file_command command, const char *arg)
{
    static const char *const names[] = {"MKFILE", "WRITE", "APPEND", "MKDIR", "RM"};
    static const char *const usage[] = {"mkfile <path> [text]", "write <path> <text>",
                                        "append <path> <text>", "mkdir <path>", "rm <file>"};
    static const char *const done[] = {"created ", "wrote ", "added to ", "created directory ", "deleted "};
    char path[TERM_COLS + 4];
    char out[TERM_COLS + 48];
    usize bytes;
    const int rc = run_file_command(command, arg, path, sizeof path, &bytes);
    usize used = append(out, 0, sizeof out, "DESKTOP_");
    used = append(out, used, sizeof out, names[command]);
    if (rc == FAT32_OK) {
        used = append(out, used, sizeof out, "_OK ");
        used = append(out, used, sizeof out, path);
        if (command <= FILE_APPEND) {
            used = append(out, used, sizeof out, " bytes=");
            append_number(out, used, sizeof out, bytes);
        }
    } else {
        used = append(out, used, sizeof out, "_ERROR ");
        append_number(out, used, sizeof out, (u64)rc);
    }
    debug_line(out);
    if (rc == FAT32_OK) {
        used = append(out, 0, sizeof out, done[command]);
        used = append(out, used, sizeof out, path);
        if (command <= FILE_APPEND) {
            used = append(out, used, sizeof out, ", ");
            used = append_number(out, used, sizeof out, bytes);
            append(out, used, sizeof out, " bytes");
        }
    } else if (rc == FAT32_ERR_ARG) {
        append(out, append(out, 0, sizeof out, "usage: "), sizeof out, usage[command]);
    } else {
        used = append(out, 0, sizeof out, path[0] ? path : usage[command]);
        used = append(out, used, sizeof out, ": ");
        append(out, used, sizeof out, fat32_reason(rc));
    }
    term_print(out);
}

/* Flushes the cache of every volume mounted for writing. 1 when all did. */
static int sync_volumes(void)
{
    int good = 1;
    if (disk_ready && disk.write_sector && fat32_sync(&disk) != FAT32_OK) good = 0;
    if (disk_c_ready && disk_c.write_sector && fat32_sync(&disk_c) != FAT32_OK) good = 0;
    return good;
}

/* One line about a USB port: number, speed, device and what became of it. */
static void usb_port_line(char *out, usize size, const struct xhci_port_info *p)
{
    static const char *const speeds[] = {"?", "full", "low", "high", "super"};
    static const char *const states[] = {"empty", "keyboard", "mouse", "no driver", "failed at "};
    static const char *const steps[] = {
        "", "port reset", "memory", "enable slot", "address", "device descriptor",
        "configuration", "endpoint", "set configuration"};
    usize used = append(out, 0, size, "port ");
    used = append_number(out, used, size, p->port);
    used = append(out, used, size, " ");
    used = append(out, used, size, speeds[p->speed < 4U ? p->speed : 4U]);
    if (p->vendor) {
        used = append(out, used, size, " ");
        used = append_hex(out, used, size, p->vendor, 4U);
        used = append(out, used, size, ":");
        used = append_hex(out, used, size, p->product, 4U);
    }
    used = append(out, used, size, " ");
    used = append(out, used, size, states[p->state]);
    if (p->state != XHCI_PORT_FAILED) return;
    used = append(out, used, size, steps[p->step]);
    used = append(out, used, size, ", code ");
    append_number(out, used, size, (u64)(p->code < 0 ? 0 : p->code));
}

/* What xhci_probe_debug returned at boot. */
static int usb_probe;

static const char *usb_controller_state(void)
{
    if (xhci_present()) return "USB controller running";
    return usb_probe == -1 ? "no USB (xHCI) controller found" : "the USB controller did not start";
}

static void term_usb(void)
{
    struct xhci_port_info port;
    char out[96];
    term_print(usb_controller_state());
    for (unsigned i = 0; xhci_port_report(i, &port); ++i) {
        usb_port_line(out, sizeof out, &port);
        term_print(out);
    }
}

/* sync: the terminal command. */
static void term_sync(void)
{
    const int writable = (disk_ready && disk.write_sector) || (disk_c_ready && disk_c.write_sector);
    const int good = sync_volumes();
    term_print(!writable ? "sync: no drive is mounted for writing"
               : good ? "sync: everything is on the disk" : "sync: a disk did not take the data");
    debug_line(good ? "DESKTOP_SYNC_OK" : "DESKTOP_SYNC_ERROR");
}

/* peinfo FILE: the PE32+ headers of a file on disk D. */
static void term_peinfo(const char *arg)
{
    char path[TERM_COLS + 4];
    char out[TERM_COLS + 16];
    usize used;
    size_t size = 0;
    struct pe_info info;
    if (!*arg) { term_print("usage: peinfo <file.exe>"); return; }
    const struct fat32_fs *fs = drive_path(arg, path, sizeof path);
    if (!fs) { term_print("peinfo: that drive has no mounted FAT32 volume"); return; }
    /* The same 64 KiB limit as win32, from the page allocator. */
    const u64 phys = page_alloc(4U);
    if (!phys) { term_print("peinfo: out of memory"); return; }
    u8 *const bytes = (u8 *)(usize)phys;
    if (fat32_read_file(fs, path, bytes, DOC_FILE_BYTES, &size) != FAT32_OK) {
        page_free(phys, 4U);
        used = append(out, 0, sizeof out, "peinfo: cannot read ");
        used = append(out, used, sizeof out, path);
        append(out, used, sizeof out, " (missing or over 64 KiB)");
        term_print(out);
        return;
    }
    const int status = pe_info_read(bytes, size, &info);
    page_free(phys, 4U);
    if (status != PE_INFO_OK) {
        used = append(out, 0, sizeof out, "peinfo: ");
        append(out, used, sizeof out, pe_info_status_text(status));
        term_print(out);
        debug_value("DESKTOP_PEINFO_ERROR ", (u64)status);
        return;
    }
    const char *machine = pe_info_machine_name(info.machine);
    used = append(out, 0, sizeof out, "PE32+ ");
    used = append(out, used, sizeof out, machine ? machine : "machine");
    used = append(out, used, sizeof out, " ");
    used = append_hex(out, used, sizeof out, info.machine, 4);
    used = append(out, used, sizeof out, ", ");
    append(out, used, sizeof out, pe_info_subsystem_name(info.subsystem));
    term_print(out);
    used = append(out, 0, sizeof out, "entry ");
    used = append_hex(out, used, sizeof out, info.entry_rva, 8);
    used = append(out, used, sizeof out, info.entry_in_file ? " in file" : " NOT in file");
    used = append(out, used, sizeof out, ", base ");
    append_hex(out, used, sizeof out, info.image_base, 16);
    term_print(out);
    used = append_number(out, 0, sizeof out, info.section_count);
    used = append(out, used, sizeof out, " sections, image ");
    used = append_number(out, used, sizeof out, info.image_size);
    used = append(out, used, sizeof out, " B, file ");
    used = append_number(out, used, sizeof out, size);
    append(out, used, sizeof out, " B");
    term_print(out);
    used = append(out, 0, sizeof out, "DESKTOP_PEINFO machine=");
    append_hex(out, used, sizeof out, info.machine, 4);
    debug_text(out);
    debug_value(" sections=", info.section_count);
}

/* ---- Network commands: the stack in kernel/net_dev.c waits by polling. */

static usize append_ipv4(char *out, usize used, usize size, u32 ip)
{
    for (int shift = 24; shift >= 0; shift -= 8) {
        used = append_number(out, used, size, (ip >> shift) & 0xffU);
        if (shift) used = append(out, used, size, ".");
    }
    return used;
}

static int net_ready(const char *command)
{
    char out[TERM_COLS + 16];
    if (!net_dev_iface()) {
        usize used = append(out, 0, sizeof out, command);
        append(out, used, sizeof out, ": no supported network card found");
        term_print(out);
        return 0;
    }
    return 1;
}

static void term_wireless_status(void)
{
    char out[TERM_COLS + 16];
    usize used;
    if (wifi_found) {
        used = append(out, 0, sizeof out, "wifi ");
        used = append_hex(out, used, sizeof out, wifi_adapter.vendor, 4U);
        used = append(out, used, sizeof out, ":");
        used = append_hex(out, used, sizeof out, wifi_adapter.device, 4U);
        append(out, used, sizeof out, " (no driver in Hadeed)");
        term_print(out);
    } else {
        term_print("wifi: no PCI Wi-Fi adapter found (USB not scanned; no driver)");
    }
    if (bluetooth_found) {
        used = append(out, 0, sizeof out, "bluetooth ");
        used = append_hex(out, used, sizeof out, bluetooth_adapter.vendor, 4U);
        used = append(out, used, sizeof out, ":");
        used = append_hex(out, used, sizeof out, bluetooth_adapter.device, 4U);
        append(out, used, sizeof out, " (no driver in Hadeed)");
        term_print(out);
    }
}

/* net: the card, the address, the protocol counters, and wireless status. */
static void term_net(void)
{
    char out[TERM_COLS + 16];
    usize used;
    if (!net_ready("net")) {
        term_wireless_status();
        return;
    }
    const net_iface_t *nif = net_dev_iface();
    const dhcp_client_t *dc = net_dev_dhcp_client();
    const tcp_stack_t *tcp = net_dev_tcp();
    static const char hex[] = "0123456789abcdef";
    used = append(out, 0, sizeof out, "card ");
    used = append(out, used, sizeof out, net_dev_driver_name());
    used = append(out, used, sizeof out, " mac ");
    for (unsigned i = 0; i < NET_MAC_LEN; ++i) {
        const char pair[4] = {hex[nif->mac[i] >> 4], hex[nif->mac[i] & 15U], i + 1U < NET_MAC_LEN ? ':' : '\0', '\0'};
        used = append(out, used, sizeof out, pair);
    }
    append(out, used, sizeof out, nif->link_up ? " link up" : " link down");
    term_print(out);
    if (!nif->ip) {
        used = append(out, 0, sizeof out, "no address (dhcp: ");
        used = append(out, used, sizeof out, dhcp_state_name(dc->state));
        append(out, used, sizeof out, "); run dhcp");
        term_print(out);
    } else {
        used = append(out, 0, sizeof out, "ipv4 ");
        used = append_ipv4(out, used, sizeof out, nif->ip);
        used = append(out, used, sizeof out, " mask ");
        used = append_ipv4(out, used, sizeof out, nif->netmask);
        used = append(out, used, sizeof out, " gateway ");
        used = append_ipv4(out, used, sizeof out, nif->gateway);
        term_print(out);
        used = append(out, 0, sizeof out, "dns ");
        used = append_ipv4(out, used, sizeof out, nif->dns_server);
        used = append(out, used, sizeof out, "  dhcp ");
        used = append(out, used, sizeof out, dhcp_state_name(dc->state));
        used = append(out, used, sizeof out, ", lease ");
        used = append_number(out, used, sizeof out, dc->lease_s);
        append(out, used, sizeof out, " s");
        term_print(out);
    }
    used = append(out, 0, sizeof out, "frames rx ");
    used = append_number(out, used, sizeof out, nif->rx_frames);
    used = append(out, used, sizeof out, " tx ");
    used = append_number(out, used, sizeof out, nif->tx_frames);
    used = append(out, used, sizeof out, " dropped ");
    used = append_number(out, used, sizeof out, nif->rx_dropped);
    used = append(out, used, sizeof out, "; tcp segments in ");
    used = append_number(out, used, sizeof out, tcp->segments_in);
    used = append(out, used, sizeof out, " out ");
    used = append_number(out, used, sizeof out, tcp->segments_out);
    used = append(out, used, sizeof out, " resent ");
    append_number(out, used, sizeof out, tcp->retransmits);
    term_print(out);
    term_wireless_status();
}

/* dhcp [release]: lease an address, or give it back. */
static void term_dhcp(const char *arg)
{
    char out[TERM_COLS + 16];
    usize used;
    if (!net_ready("dhcp")) return;
    if (str_eq(arg, "release")) {
        const dhcp_state_t held = net_dev_dhcp_client()->state;
        if (held != DHCP_BOUND && held != DHCP_RENEWING) term_print("dhcp: there is no address to release");
        else term_print(net_dev_release() ? "dhcp: address released"
                                          : "dhcp: address dropped; the server could not be told");
        return;
    }
    if (*arg) { term_print("usage: dhcp [release]"); return; }
    term_print("dhcp: asking for an address (up to 20 s)...");
    if (net_dev_dhcp() != 0) {
        used = append(out, 0, sizeof out, "dhcp: no lease (");
        used = append(out, used, sizeof out, dhcp_state_name(net_dev_dhcp_client()->state));
        append(out, used, sizeof out, !net_dev_iface()->link_up ? "): the cable is unplugged"
               : net_dev_dhcp_client()->nak_seen ? "): the server refused" : "): no DHCP server answered");
        term_print(out);
        debug_text("DESKTOP_DHCP failed\n");
        return;
    }
    const net_iface_t *nif = net_dev_iface();
    used = append(out, 0, sizeof out, "dhcp: bound ");
    used = append_ipv4(out, used, sizeof out, nif->ip);
    used = append(out, used, sizeof out, " gateway ");
    used = append_ipv4(out, used, sizeof out, nif->gateway);
    used = append(out, used, sizeof out, " dns ");
    append_ipv4(out, used, sizeof out, nif->dns_server);
    term_print(out);
    debug_text("DESKTOP_DHCP bound\n");
}

/* Splits "word rest": the first word into word, the rest returned. */
static const char *first_word(const char *s, char *word, usize size)
{
    usize n = 0;
    while (*s == ' ') ++s;
    while (*s && *s != ' ' && n + 1 < size) word[n++] = *s++;
    word[n] = '\0';
    if (*s && *s != ' ') return NULL;            /* word too long */
    while (*s == ' ') ++s;
    return s;
}

/* Resolves for a command, printing the failure. */
static int term_lookup(const char *command, const char *name, u32 *ip)
{
    char out[DNS_NAME_MAX + 80];
    const dns_failure_t why = net_dev_resolve(name, false, ip);
    if (why == DNS_FAIL_NONE) return 1;
    usize used = append(out, 0, sizeof out, command);
    used = append(out, used, sizeof out, ": ");
    used = append(out, used, sizeof out, name);
    used = append(out, used, sizeof out, ": ");
    append(out, used, sizeof out, dns_failure_text(why));
    term_print(out);
    return 0;
}

/* resolve NAME: the IPv4 address of a DNS name. */
static void term_resolve(const char *arg)
{
    char name[DNS_NAME_MAX + 1], out[DNS_NAME_MAX + 80];
    u32 ip;
    const char *rest = first_word(arg, name, sizeof name);
    if (!name[0] || !rest || *rest) { term_print("usage: resolve <name>"); return; }
    if (!net_ready("resolve") || !term_lookup("resolve", name, &ip)) return;
    usize used = append(out, 0, sizeof out, name);
    used = append(out, used, sizeof out, " has address ");
    append_ipv4(out, used, sizeof out, ip);
    term_print(out);
    debug_value("DESKTOP_RESOLVE ok ", ip);
}

/* ping HOST [COUNT]: ICMP echo, one second apart. */
#define PING_INTERVAL_TICKS 100U  /* one second of the 100 Hz PIT */
static void term_ping(const char *arg)
{
    char host[DNS_NAME_MAX + 1], out[TERM_COLS + 16];
    u32 ip;
    const char *rest = first_word(arg, host, sizeof host);
    unsigned count = 4;
    if (rest && *rest) {
        count = 0;
        for (const char *p = rest; *p; ++p) {
            if (*p < '0' || *p > '9' || count > 100) { count = 0; break; }
            count = count * 10 + (unsigned)(*p - '0');
        }
    }
    if (!host[0] || !rest || count == 0 || count > 100) { term_print("usage: ping <host> [1-100]"); return; }
    if (!net_ready("ping")) return;
    if (!net_dev_iface()->ip) { term_print("ping: no address; run dhcp"); return; }
    if (!term_lookup("ping", host, &ip)) return;
    unsigned answered = 0;
    for (unsigned seq = 1; seq <= count; ++seq) {
        const u32 started = (u32)g_ticks;
        const int ms = net_dev_ping(ip, (u16)seq, 2000);
        usize used = append(out, 0, sizeof out, "reply from ");
        if (ms < 0) used = append(out, 0, sizeof out, "no reply from ");
        used = append_ipv4(out, used, sizeof out, ip);
        used = append(out, used, sizeof out, " seq ");
        used = append_number(out, used, sizeof out, seq);
        if (ms >= 0) {
            used = append(out, used, sizeof out, " time ");
            used = append_number(out, used, sizeof out, (u64)ms);
            append(out, used, sizeof out, " ms");
            ++answered;
        }
        term_print(out);
        while (seq < count && (u32)g_ticks - started < PING_INTERVAL_TICKS) {
            net_dev_poll();
            audio_dev_pump();
            __asm__ volatile ("sti; hlt" ::: "memory");
        }
    }
    usize used = append_number(out, 0, sizeof out, answered);
    used = append(out, used, sizeof out, " of ");
    used = append_number(out, used, sizeof out, count);
    append(out, used, sizeof out, " answered");
    term_print(out);
    debug_value("DESKTOP_PING answered=", answered);
}

/* fetch [http://|https://]HOST[:PORT][/PATH] [PATH]: HTTP/1.0 or BearSSL
 * TLS 1.2 HTTPS GET; prints the status and the start of the body. browse
 * saves the page to D:\PAGE.HTM (or C:\PAGE.HTM) and opens it in the Viewer
 * (Lexbor HTML). */
#define FETCH_BODY_BYTES 16384U
#define FETCH_PRINT_LINES 8U
static void term_fetch_impl(const char *arg, int open_viewer)
{
    static u8 body[FETCH_BODY_BYTES];
    char target[DNS_NAME_MAX + TERM_COLS + 16], host[DNS_NAME_MAX + 1], out[TERM_COLS + 16];
    const char *cmd = open_viewer ? "browse" : "fetch";
    const char *rest = first_word(arg, target, sizeof target);
    char path_buf[TERM_COLS + 1];
    const char *path = "/";
    u32 ip, port = HTTP_PORT;
    int use_https = 0;
    usize n = 0, used;
    if (!target[0] || !rest) {
        term_print(open_viewer ? "usage: browse [https://]<host>[:port] [/path]"
                               : "usage: fetch [https://]<host>[:port] [/path]");
        return;
    }
    const char *t = target;
    if (t[0] == 'h' && t[1] == 't' && t[2] == 't' && t[3] == 'p' &&
        t[4] == 's' && t[5] == ':' && t[6] == '/' && t[7] == '/') {
        use_https = 1;
        port = 443U;
        t += 8;
    } else if (t[0] == 'h' && t[1] == 't' && t[2] == 't' && t[3] == 'p' &&
               t[4] == ':' && t[5] == '/' && t[6] == '/') {
        t += 7;
    }
    if (*rest) {
        const char *extra = first_word(rest, path_buf, sizeof path_buf);
        if (!extra || *extra) {
            term_print(open_viewer ? "usage: browse [https://]<host>[:port] [/path]"
                                   : "usage: fetch [https://]<host>[:port] [/path]");
            return;
        }
        path = path_buf;
    }
    while (t[n] && t[n] != ':' && t[n] != '/' && n < DNS_NAME_MAX) { host[n] = t[n]; ++n; }
    host[n] = '\0';
    if (t[n] == ':') {
        port = 0;
        const char *p = t + n + 1;
        if (!*p || *p == '/') port = 0x10000U;
        for (; *p && *p != '/'; ++p) {
            if (*p < '0' || *p > '9' || port > 0xffffU) { port = 0x10000U; break; }
            port = port * 10U + (u32)(*p - '0');
        }
        if (*p == '/' && !*rest) {
            usize pi = 0;
            while (p[pi] && pi < TERM_COLS) { path_buf[pi] = p[pi]; ++pi; }
            path_buf[pi] = '\0';
            path = path_buf;
        }
    } else if (t[n] == '/') {
        if (!*rest) {
            usize pi = 0;
            while (t[n + pi] && pi < TERM_COLS) { path_buf[pi] = t[n + pi]; ++pi; }
            path_buf[pi] = '\0';
            path = path_buf;
        }
    } else if (t[n]) {
        port = 0x10000U;
    }
    if (port == 443U) use_https = 1;
    if (!host[0] || port == 0 || port > 0xffffU || path[0] != '/') {
        term_print(open_viewer ? "usage: browse [https://]<host>[:port] [/path]"
                               : "usage: fetch [https://]<host>[:port] [/path]");
        return;
    }
    if (!net_ready(cmd)) return;
    if (!net_dev_iface()->ip) {
        term_print(open_viewer ? "browse: no address; run dhcp" : "fetch: no address; run dhcp");
        return;
    }
    if (!term_lookup(cmd, host, &ip)) return;
    u32 status_code = 0U;
    const char *reason_str = "";
    usize body_len = 0U;
    usize body_seen = 0U;
    int body_truncated = 0;
    if (use_https) {
        size_t got = 0U;
        uint32_t st = 0U;
        const int hrc = net_dev_https_get(ip, (u16)port, host, path, body, sizeof body, &got, &st);
        if (hrc != 0) {
            used = append(out, 0, sizeof out, cmd);
            used = append(out, used, sizeof out, ": TLS/HTTPS failed (code ");
            used = append_number(out, used, sizeof out, (u64)(hrc < 0 ? -hrc : hrc));
            append(out, used, sizeof out, ")");
            term_print(out);
            debug_value("DESKTOP_FETCH_ERROR ", (u64)(hrc < 0 ? -hrc : hrc));
            return;
        }
        status_code = st;
        reason_str = (st >= 200U && st < 300U) ? "OK" : "TLS";
        body_len = (usize)got;
        body_seen = (usize)got;
        body_truncated = (got == sizeof body) ? 1 : 0;
    } else {
        const http_response_t *r = NULL;
        const http_failure_t why = net_dev_fetch(ip, (u16)port, host, path, body, sizeof body, &r);
        if (why != HTTP_FAIL_NONE) {
            used = append(out, 0, sizeof out, cmd);
            used = append(out, used, sizeof out, ": ");
            append(out, used, sizeof out, http_failure_text(why));
            term_print(out);
            debug_value("DESKTOP_FETCH_ERROR ", (u64)why);
            return;
        }
        status_code = (u32)r->status;
        reason_str = r->reason;
        body_len = r->body_len;
        body_seen = r->body_seen;
        body_truncated = r->body_truncated ? 1 : 0;
    }
    used = append(out, 0, sizeof out, use_https ? "HTTPS " : "HTTP ");
    used = append_number(out, used, sizeof out, (u64)status_code);
    used = append(out, used, sizeof out, " ");
    used = append(out, used, sizeof out, reason_str);
    used = append(out, used, sizeof out, ", ");
    used = append_number(out, used, sizeof out, body_seen);
    used = append(out, used, sizeof out, " bytes");
    append(out, used, sizeof out, body_truncated ? " (first 16 KiB kept)" : "");
    term_print(out);
    if (open_viewer) {
        const struct fat32_fs *fs = (disk_ready && disk.write_sector) ? &disk
                                  : (disk_c_ready && disk_c.write_sector) ? &disk_c : NULL;
        const char *save_path = (fs == &disk) ? "D:\\PAGE.HTM" : "C:\\PAGE.HTM";
        if (!fs) {
            term_print("browse: no writable FAT32 volume to save PAGE.HTM");
            return;
        }
        const int wrc = fat32_write_file(fs, save_path, 0U, body, body_len,
                                         FAT32_WRITE_CREATE | FAT32_WRITE_TRUNC);
        if (wrc != FAT32_OK) {
            used = append(out, 0, sizeof out, "browse: ");
            append(out, used, sizeof out, fat32_reason(wrc));
            term_print(out);
            return;
        }
        set_ui(WIN_VIEWER, 1);
        ui_view(save_path);
        debug_value("DESKTOP_BROWSE status=", (u64)status_code);
        return;
    }
    /* The start of the body, with control bytes shown as dots. */
    usize at = 0;
    for (unsigned line = 0; line < FETCH_PRINT_LINES && at < body_len; ++line) {
        used = 0;
        while (at < body_len && body[at] != '\n' && used < TERM_COLS) {
            const u8 c = body[at++];
            out[used++] = c >= ' ' && c < 0x7f ? (char)c : (c == '\r' ? ' ' : '.');
        }
        out[used] = '\0';
        if (at < body_len && body[at] == '\n') ++at;
        term_print(out);
    }
    debug_value("DESKTOP_FETCH status=", (u64)status_code);
}

static void term_res(const char *arg)
{
    char out[96];
    if (!*arg) {
        usize n = append(out, 0, sizeof out, "display: ");
        n = append_number(out, n, sizeof out, (u64)SCREEN_W);
        n = append(out, n, sizeof out, "x");
        n = append_number(out, n, sizeof out, (u64)SCREEN_H);
        n = append(out, n, sizeof out, virtio_gpu_active() ? " (virtio-gpu)" : " (vbe/gop)");
        term_print(out);
        return;
    }
    char ws[16], hs[16];
    const char *rest = first_word(arg, ws, sizeof ws);
    if (!rest || !*ws) { term_print("usage: res [width height]"); return; }
    const char *tail = first_word(rest, hs, sizeof hs);
    if (!tail || *tail || !*hs) { term_print("usage: res [width height]"); return; }
    int w = 0, h = 0;
    for (usize i = 0; ws[i]; ++i) {
        if (ws[i] < '0' || ws[i] > '9' || w > 9999) { term_print("res: bad width"); return; }
        w = w * 10 + (ws[i] - '0');
    }
    for (usize i = 0; hs[i]; ++i) {
        if (hs[i] < '0' || hs[i] > '9' || h > 9999) { term_print("res: bad height"); return; }
        h = h * 10 + (hs[i] - '0');
    }
    const int rc = display_set_resolution(w, h);
    if (rc != 0) {
        term_print(rc == -1 ? "res: dynamic resize requires virtio-gpu"
                            : "res: unsupported resolution (1024x768..1920x1080)");
        return;
    }
    usize n = append(out, 0, sizeof out, "display resized to ");
    n = append_number(out, n, sizeof out, (u64)SCREEN_W);
    n = append(out, n, sizeof out, "x");
    append_number(out, n, sizeof out, (u64)SCREEN_H);
    term_print(out);
}

static void term_fetch(const char *arg) { term_fetch_impl(arg, 0); }
static void term_browse(const char *arg) { term_fetch_impl(arg, 1); }

/* ring3: runs the built-in ring 3 programs and shows how each ended. */
static void term_ring3_line(const char *line)
{
    term_print(line);
    debug_line(line);
}

/* desktop/linker.ld loads the kernel at 1 MiB (8 MiB max file size by default);
 * __kernel_file_end marks the end of the loaded bytes. */
#define KERNEL_LOAD_ADDRESS 0x00100000UL
#ifndef KERNEL_FILE_LIMIT
#define KERNEL_FILE_LIMIT 8388608UL
#endif
#ifndef DESKTOP_IMAGE_SECTORS
#define DESKTOP_IMAGE_SECTORS 16400ULL
#endif
extern const char __kernel_file_end[];

/* about: what this desktop is and what it runs with, from live values. */
static void term_about(void)
{
    char out[TERM_COLS + 16];
    usize used;
    const u64 kernel_bytes = (u64)(usize)__kernel_file_end - KERNEL_LOAD_ADDRESS;
    term_print("Hadeed desktop, x86-64 freestanding C11 and C++20, no libc\n"
               "renderer olive.c + SheenBidi + Noto glyph atlas");
    used = append_number(out, 0, sizeof out, SCREEN_W);
    used = append(out, used, sizeof out, "x");
    used = append_number(out, used, sizeof out, SCREEN_H);
    used = append(out, used, sizeof out, "x32 VBE, theme ");
    used = append(out, used, sizeof out, ui.theme == THEME_DARK ? "dark" : "light");
    used = append(out, used, sizeof out, ", lang ");
    append(out, used, sizeof out, ui.rtl ? "ar (RTL)" : "en (LTR)");
    term_print(out);
    used = append(out, 0, sizeof out, "kernel.bin ");
    used = append_number(out, used, sizeof out, kernel_bytes);
    used = append(out, used, sizeof out, " of ");
    used = append_number(out, used, sizeof out, KERNEL_FILE_LIMIT);
    used = append(out, used, sizeof out, " B (");
    used = append_number(out, used, sizeof out, KERNEL_FILE_LIMIT - kernel_bytes);
    append(out, used, sizeof out, " B free)");
    term_print(out);
    used = append(out, 0, sizeof out, "pages ");
    used = append_number(out, used, sizeof out, usable_pages);
    used = append(out, used, sizeof out, " usable, ");
    used = append_number(out, used, sizeof out, free_page_count());
    used = append(out, used, sizeof out, " free; back buffer ");
    used = append_number(out, used, sizeof out, BACK_BYTES);
    append(out, used, sizeof out, " B");
    term_print(out);
    debug_value("DESKTOP_ABOUT kernel_bytes=", kernel_bytes);
}

/* Writes the captured kernel/desktop debug log to D:\BOOTLOG.TXT ONLY when
 * booted via UEFI and D: is the owner's writable GPT partition named HADEED. */
static int klog_dump_to_hadeed(size_t *out_bytes);

static void term_klog(const char *arg)
{
    if (str_eq(arg, "save")) {
        size_t bytes = 0U;
        if (klog_dump_to_hadeed(&bytes) == 0) {
            char out[96];
            usize used = append(out, 0, sizeof out, "klog: saved D:\\BOOTLOG.TXT (");
            used = append_number(out, used, sizeof out, bytes);
            append(out, used, sizeof out, " bytes)");
            term_print(out);
        } else {
            term_print("klog: refused (requires writable HADEED partition)");
        }
        return;
    }
    if (*arg) {
        term_print("usage: klog [save]");
        return;
    }
    size_t len = 0U;
    const char *buf = klog_data(&len);
    char out[96];
    usize used = append(out, 0, sizeof out, "klog: ");
    used = append_number(out, used, sizeof out, len);
    used = append(out, used, sizeof out, " / ");
    used = append_number(out, used, sizeof out, HADEED_KLOG_CAP);
    append(out, used, sizeof out, " bytes (run 'klog save' to write D:\\BOOTLOG.TXT)");
    term_print(out);
    (void)buf;
}

static void term_audio_status(void)
{
    char out[96];
    if (audio_dev_backend() == AUDIO_BACKEND_SILENT) {
        term_print("no audio device found: nothing can play");
        return;
    }
    usize used = append(out, 0, sizeof out, "audio ");
    used = append(out, used, sizeof out,
                  audio_dev_backend() == AUDIO_BACKEND_HDA ? "hda" : "virtio");
    used = append(out, used, sizeof out, " volume ");
    used = append_number(out, used, sizeof out, audio_dev_volume());
    if (audio_dev_muted())
        used = append(out, used, sizeof out, " muted");
    if (audio_dev_has_capture())
        used = append(out, used, sizeof out, audio_dev_mic_enabled() ? " mic=on" : " mic=off");
    term_print(out);
}

static void term_mic_status(void)
{
    char out[112];
    if (!audio_dev_has_capture()) {
        term_print("mic: no capture device found");
        return;
    }
    usize used = append(out, 0, sizeof out, audio_dev_mic_enabled() ? "mic on level=" : "mic off level=");
    used = append_number(out, used, sizeof out, audio_dev_mic_level());
    used = append(out, used, sizeof out, "% mon=");
    used = append(out, used, sizeof out, audio_dev_mic_monitor() ? "on" : "off");
    used = append(out, used, sizeof out, " frames=");
    used = append_number(out, used, sizeof out, audio_dev_captured_frames());
    used = append(out, used, sizeof out, " overruns=");
    append_number(out, used, sizeof out, audio_dev_rx_overruns());
    term_print(out);
}

/* The commands Tab completes; the short name where there are several. */
static const char *const term_commands[] = {
    "about", "ai", "append", "audio", "browse", "calc", "cat", "clear", "cls", "date", "devices", "dhcp", "dir", "echo", "fetch",
    "files", "free", "Get-ChildItem", "Get-Content", "Get-Date", "Get-Help", "Get-Memory",
    "Get-Object", "Get-Uptime", "Get-Volume", "help", "ifconfig", "ip", "ipconfig", "klog", "lang", "ls", "mem", "memwin", "mic",
    "mkdir", "mkfile", "net", "nslookup", "objects", "open", "peinfo", "ping", "poweroff", "reboot",
    "repair", "res", "resolve", "Resolve-DnsName", "Restart-Computer", "ring3", "rm", "settings", "sheet",
    "shutdown", "Stop-Computer", "sync", "Test-Connection", "theme", "tone", "type", "tz",
    "uname", "uptime", "usb", "ver", "volume", "wifi", "win32", "write", "Write-Output",
};

static void term_run(const char *cmd)
{
    char out[160];
    usize used;
    const char *arg;
    while (*cmd == ' ') ++cmd;
    if (!*cmd) return;
    if (str_eq(cmd, "help") || str_eq(cmd, "Get-Help") ||
        str_eq(cmd, "get-help") || str_eq(cmd, "?")) {
        term_print("help     this list\n"
                   "ai       ai model.gguf your words: a language model on this machine\n"
                   "mem      physical memory from the Hadeed page allocator\n"
                   "uptime   time since boot, from the PIT at 100 Hz\n"
                   "date     date and time; tz +3 sets the time zone\n"
                   "ver      kernel and desktop build\n"
                   "about    build, renderer, display and memory figures\n"
                   "echo X   print X\n"
                   "theme    switch theme: theme [light|dark]\n"
                   "lang     switch language: lang [en|ar]\n"
                   "memwin   open or close the memory window\n"
                   "open X   show text or picture X (D: unless X names C:)\n"
                   "win32 X  run PE32+ X (D: unless X names C:)\n"
                   "ls [P]   list directory P, C:\\ or D:\\ (dir, Get-ChildItem)\n"
                   "cat P    print text file P (type, Get-Content)\n"
                   "mkfile   create file: mkfile <path> [text]\n"
                   "write P T   replace file P with text T; append P T adds\n"
                   "mkdir P  create directory P; rm P deletes a file\n"
                   "sync     write everything to the disks\n"
                   "peinfo X PE32+ headers of file X\n"
                   "files [C:|D:] open the file browser\n"
                   "calc     calculator\n"
                   "sheet    spreadsheet, saved as CSV\n"
                   "devices  what the drivers found\n"
                   "objects  live kernel objects: objects [device|net|volume|error]\n"
                   "settings open settings: theme, language, network, devices\n"
                   "repair   check the volumes and the network, mend what it can\n"
                   "ring3    run the ring 3 test programs\n"
                   "net      network card, address and counters (ip, ipconfig)\n"
                   "wifi     detected PCI Wi-Fi/Bluetooth adapters and driver state\n"
                   "dhcp     lease an address (dhcp release: give it back)\n"
                   "ping H   ICMP echo to host H (ping H N: N times)\n"
                   "resolve N  IPv4 address of DNS name N\n"
                   "fetch [https://]H[:P] [/path]  HTTP/HTTPS (TLS 1.2) GET\n"
                   "browse [https://]H[:P] [/path] HTTP/HTTPS GET into Viewer\n"
                   "audio    sound: audio | volume N|mute|unmute | tone\n"
                   "mic      mic [on|off|mon on|mon off]\n"
                   "clear    clear the screen (cls, Clear-Host)\n"
                   "usb      USB ports and what is on them\n"
                   "reboot   write the disks and restart\n"
                   "poweroff write the disks and switch the machine off\n"
                   "A | B    B works on the text A prints: grep findstr sort\n"
                   "         uniq head tail wc, or the PowerShell names\n"
                   "         Select-String Sort-Object Get-Unique\n"
                   "         Select-Object Measure-Object Out-Null\n"
                   "A > P    write what A prints to file P; >> adds to it\n"
                   "keys     Tab completes, Up/Down and Ctrl+R recall,\n"
                   "         Page Up/Down scroll, Ctrl+A E K U C L");
    } else if (str_eq(cmd, "Get-Memory") ||
               str_eq(cmd, "get-memory")) {
        native_get_memory();
    } else if (str_eq(cmd, "Get-Volume") ||
               str_eq(cmd, "get-volume")) {
        native_get_volume();
    } else if ((arg = after_word(cmd, "objects")) ||
               (arg = after_word(cmd, "Get-Object")) ||
               (arg = after_word(cmd, "get-object"))) {
        term_objects(arg);
    } else if ((arg = after_word(cmd, "Get-ChildItem")) ||
               (arg = after_word(cmd, "get-childitem")) ||
               (arg = after_word(cmd, "dir"))) {
        native_get_child_item(arg);
    } else if (str_eq(cmd, "mem") || str_eq(cmd, "free")) {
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
    } else if (str_eq(cmd, "uptime") || str_eq(cmd, "Get-Uptime") ||
               str_eq(cmd, "get-uptime")) {
        const u64 t = g_ticks;
        used = append(out, 0, sizeof out, "up ");
        used = append_number(out, used, sizeof out, t / 100UL);
        used = append(out, used, sizeof out, ".");
        used = append_number(out, used, sizeof out, (t / 10UL) % 10UL);
        used = append(out, used, sizeof out, " s (");
        used = append_number(out, used, sizeof out, t);
        append(out, used, sizeof out, " timer ticks)");
        term_print(out);
    } else if (str_eq(cmd, "date") || str_eq(cmd, "Get-Date") ||
               str_eq(cmd, "get-date")) {
        struct rtc_time now;
        char day[RTC_DATE_CHARS], hms[RTC_TIME_CHARS];
        if (local_time(&now)) {
            char zone[RTC_ZONE_CHARS];
            rtc_format_date(&now, day);
            rtc_format_time(&now, hms);
            rtc_format_zone(zone_minutes, zone);
            used = append(out, 0, sizeof out, day);
            used = append(out, used, sizeof out, " ");
            used = append(out, used, sizeof out, hms);
            used = append(out, used, sizeof out, " ");
            append(out, used, sizeof out, zone);
            term_print(out);
        } else {
            term_print("CMOS clock not readable");
        }
    } else if (str_eq(cmd, "ver") || str_eq(cmd, "uname")) {
        term_print("Hadeed x86-64, freestanding C, C++20 and assembly, no libc");
        used = append(out, 0, sizeof out, "desktop: flat shell, ");
        used = append_number(out, used, sizeof out, (u64)SCREEN_W);
        used = append(out, used, sizeof out, "x");
        used = append_number(out, used, sizeof out, (u64)SCREEN_H);
        append(out, used, sizeof out, "x32, PS/2 and USB input");
        term_print(out);
    } else if ((arg = after_word(cmd, "echo")) ||
               (arg = after_word(cmd, "Write-Output")) ||
               (arg = after_word(cmd, "write-output"))) {
        term_print(arg);
    } else if ((arg = after_word(cmd, "theme"))) {
        if (*arg && !str_eq(arg, "light") && !str_eq(arg, "dark")) {
            term_print("usage: theme [light|dark]");
            return;
        }
        set_theme(!*arg ? (ui.theme == THEME_DARK ? THEME_LIGHT : THEME_DARK)
                        : str_eq(arg, "dark") ? THEME_DARK : THEME_LIGHT);
        term_settings_note();
    } else if ((arg = after_word(cmd, "lang"))) {
        if (*arg && !str_eq(arg, "en") && !str_eq(arg, "ar")) {
            term_print("usage: lang [en|ar]");
            return;
        }
        set_language(!*arg ? !ui.rtl : str_eq(arg, "ar"));
        term_settings_note();
    } else if (str_eq(cmd, "memwin")) {
        set_window(!window_visible(WIN_MEMORY));
    } else if (str_eq(cmd, "settings")) {
        set_settings(1);
    } else if (str_eq(cmd, "repair")) {
        term_repair();
    } else if ((arg = after_word(cmd, "files"))) {
        if (*arg && (arg[1] != ':' || (arg[2] && (arg[2] != '\\' || arg[3])) ||
                     (arg[0] != 'C' && arg[0] != 'c' && arg[0] != 'D' && arg[0] != 'd'))) {
            term_print("usage: files [C:|D:]");
        } else if (*arg) {
            const char letter = arg[0] >= 'a' ? (char)(arg[0] - 'a' + 'A') : arg[0];
            if (!volume_of(letter)) {
                term_print("files: that drive has no mounted FAT32 volume");
                return;
            }
            files_open_drive(letter);
            if (!window_open(WIN_FILES)) set_files(1);
        } else set_files(1);
    } else if (str_eq(cmd, "calc")) {
        set_ui(WIN_CALCULATOR, 1);
    } else if (str_eq(cmd, "sheet")) {
        set_ui(WIN_SHEET, 1);
    } else if (str_eq(cmd, "devices")) {
        set_ui(WIN_DEVICES, 1);
    } else if ((arg = after_word(cmd, "ai"))) {
        term_ai(arg);
    } else if ((arg = after_word(cmd, "open"))) {
        if (*arg) open_file(arg);
        else open_document();
    } else if ((arg = after_word(cmd, "win32"))) {
        if (*arg) run_win32_file(arg);
        else term_print("usage: win32 <file.exe>");
    } else if ((arg = after_word(cmd, "ring3"))) {
        if (*arg) term_print("usage: ring3");
        else if (user_self_test(term_ring3_line) != 0) term_print("ring3: a program did not end as expected");
    } else if ((arg = after_word(cmd, "net")) ||
               (arg = after_word(cmd, "ip")) || (arg = after_word(cmd, "ipconfig")) ||
               (arg = after_word(cmd, "ifconfig"))) {
        if (*arg) term_print("usage: net, ip or ipconfig, with no arguments");
        else term_net();
    } else if ((arg = after_word(cmd, "wifi")) || (arg = after_word(cmd, "wlan"))) {
        if (*arg) term_print("usage: wifi");
        else term_wireless_status();
    } else if ((arg = after_word(cmd, "dhcp"))) {
        term_dhcp(arg);
    } else if ((arg = after_word(cmd, "ping")) ||
               (arg = after_word(cmd, "Test-Connection")) ||
               (arg = after_word(cmd, "test-connection"))) {
        term_ping(arg);
    } else if ((arg = after_word(cmd, "res"))) {
        term_res(arg);
    } else if ((arg = after_word(cmd, "resolve")) ||
               (arg = after_word(cmd, "nslookup")) ||
               (arg = after_word(cmd, "Resolve-DnsName")) ||
               (arg = after_word(cmd, "resolve-dnsname"))) {
        term_resolve(arg);
    } else if ((arg = after_word(cmd, "fetch"))) {
        term_fetch(arg);
    } else if ((arg = after_word(cmd, "browse"))) {
        term_browse(arg);
    } else if ((arg = after_word(cmd, "cat")) || (arg = after_word(cmd, "type")) ||
               (arg = after_word(cmd, "gc")) || (arg = after_word(cmd, "Get-Content")) ||
               (arg = after_word(cmd, "get-content"))) {
        term_cat(arg);
    } else if ((arg = after_word(cmd, "tz"))) {
        term_zone(arg);
    } else if ((arg = after_word(cmd, "ls"))) {
        term_ls(arg);
    } else if ((arg = after_word(cmd, "mkfile"))) {
        term_file_command(FILE_MKFILE, arg);
    } else if ((arg = after_word(cmd, "write"))) {
        term_file_command(FILE_WRITE, arg);
    } else if ((arg = after_word(cmd, "append"))) {
        term_file_command(FILE_APPEND, arg);
    } else if ((arg = after_word(cmd, "mkdir"))) {
        term_file_command(FILE_MKDIR, arg);
    } else if ((arg = after_word(cmd, "rm"))) {
        term_file_command(FILE_RM, arg);
    } else if ((arg = after_word(cmd, "sync"))) {
        if (*arg) term_print("usage: sync");
        else term_sync();
    } else if ((arg = after_word(cmd, "peinfo"))) {
        term_peinfo(arg);
    } else if ((arg = after_word(cmd, "about"))) {
        if (*arg) term_print("usage: about");
        else term_about();
    } else if ((arg = after_word(cmd, "klog"))) {
        term_klog(arg);
    } else if ((arg = after_word(cmd, "audio"))) {
        if (*arg) term_print("usage: audio");
        else term_audio_status();
    } else if ((arg = after_word(cmd, "volume"))) {
        if (!*arg || audio_dev_backend() == AUDIO_BACKEND_SILENT) {
            term_audio_status();
        } else if (str_eq(arg, "mute") || str_eq(arg, "unmute")) {
            audio_dev_set_muted(str_eq(arg, "mute"));
            save_settings();
            term_audio_status();
            term_settings_note();
        } else {
            unsigned value = 0;
            int valid = *arg != 0;
            for (const char *p = arg; *p && valid; ++p) {
                if (*p < '0' || *p > '9') valid = 0;
                else {
                    value = value * 10U + (unsigned)(*p - '0');
                    if (value > 100U) valid = 0;
                }
            }
            if (!valid) term_print("usage: volume [0-100|mute|unmute]");
            else {
                audio_dev_set_volume(value);
                audio_dev_set_muted(0);
                save_settings();
                term_audio_status();
                term_settings_note();
            }
        }
    } else if ((arg = after_word(cmd, "tone"))) {
        if (*arg) term_print("usage: tone");
        else if (audio_dev_backend() == AUDIO_BACKEND_SILENT) term_print("tone: no audio device");
        else if (audio_dev_self_test() != 0) term_print("tone: playback failed");
        else term_print("tone: 441 Hz played");
    } else if ((arg = after_word(cmd, "mic"))) {
        if (!*arg) term_mic_status();
        else if (str_eq(arg, "on")) {
            if (audio_dev_set_mic(1) != 0) term_print("mic: no capture device");
            else term_mic_status();
        } else if (str_eq(arg, "off")) {
            (void)audio_dev_set_mic(0);
            term_mic_status();
        } else if (str_eq(arg, "mon on") || str_eq(arg, "mon off")) {
            audio_dev_set_mic_monitor(str_eq(arg, "mon on"));
            term_mic_status();
        } else term_print("usage: mic [on|off|mon on|mon off]");
    } else if (str_eq(cmd, "clear") || str_eq(cmd, "cls") ||
               str_eq(cmd, "Clear-Host") || str_eq(cmd, "clear-host")) {
        term_count = term_back = 0;
    } else if (str_eq(cmd, "reboot") ||
               str_eq(cmd, "Restart-Computer") ||
               str_eq(cmd, "restart-computer")) {
        request_power(0, 1);
    } else if (str_eq(cmd, "poweroff") || str_eq(cmd, "shutdown") ||
               str_eq(cmd, "Stop-Computer") || str_eq(cmd, "stop-computer")) {
        request_power(1, 1);
    } else if (str_eq(cmd, "usb")) {
        term_usb();
    } else {
        const char *filter = NULL;
        for (unsigned i = 0; !filter && (filter = shell_filter_name(i)) && !after_word(cmd, filter); ++i)
            filter = NULL;
        if (filter && after_word(cmd, filter)) {
            used = append(out, 0, sizeof out, filter);
            append(out, used, sizeof out, " works on the output of a command: cat FILE | ...");
            term_print(out);
            return;
        }
        for (unsigned i = 0; i < sizeof term_commands / sizeof term_commands[0]; ++i) {
            if (!(arg = after_word(cmd, term_commands[i])) || !*arg) continue;
            used = append(out, 0, sizeof out, "usage: ");
            used = append(out, used, sizeof out, term_commands[i]);
            append(out, used, sizeof out, " (it takes no arguments)");
            term_print(out);
            return;
        }
        used = append(out, 0, sizeof out, "unknown command: ");
        used = append(out, used, sizeof out, cmd);
        append(out, used, sizeof out, "  (type help)");
        term_print(out);
    }
}

/* Runs "a | b > file", or a single command as it stands. */
static void term_pipeline(const char *line)
{
    static struct shell_pipeline p;
    char out[TERM_COLS + 16];
    const char *wrong = NULL;
    int plain = 1;
    for (const char *c = line; *c; ++c) plain &= *c != '|' && *c != '>';
    if (plain) { term_run(line); return; }
    if ((wrong = shell_parse(line, &p))) {
        append(out, append(out, 0, sizeof out, "shell: "), sizeof out, wrong);
        term_print(out);
        return;
    }
    captured.used = 0;
    captured.full = 0;
    captured.on = 1;
    term_run(p.stage[0]);
    captured.on = 0;
    if (captured.full) { term_print("shell: more than 32 KiB of output; nothing was done with it"); return; }
    for (int i = 1; i < p.stages; ++i) {
        const enum shell_filter_result rc = shell_filter(p.stage[i], captured.text, &captured.used, &wrong);
        if (rc == SHELL_FILTER_OK) continue;
        usize used = append(out, 0, sizeof out, "shell: ");
        used = append(out, used, sizeof out, p.stage[i]);
        used = append(out, used, sizeof out, ": ");
        append(out, used, sizeof out, rc == SHELL_FILTER_USAGE ? wrong : "cannot stand after a pipe");
        term_print(out);
        return;
    }
    if (p.file) {
        char path[TERM_COLS + 4];
        const struct fat32_fs *fs = drive_path(p.file, path, sizeof path);
        const int rc = !fs ? FAT32_ERR_READ_ONLY
                     : fat32_write_file(fs, path, 0U, (const u8 *)captured.text, captured.used,
                                        FAT32_WRITE_CREATE | (p.append ? FAT32_WRITE_APPEND : FAT32_WRITE_TRUNC));
        usize used = append(out, 0, sizeof out, rc == FAT32_OK ? "wrote " : "shell: cannot write ");
        used = append(out, used, sizeof out, path);
        if (rc == FAT32_OK) {
            used = append(out, used, sizeof out, ", ");
            used = append_number(out, used, sizeof out, captured.used);
            append(out, used, sizeof out, " bytes");
        } else {
            used = append(out, used, sizeof out, ": ");
            append(out, used, sizeof out, fat32_reason(rc));
        }
        term_print(out);
        debug_line(out);
    } else if (captured.used) {
        if (captured.text[captured.used - 1U] == '\n') --captured.used;
        captured.text[captured.used] = '\0';
        term_print(captured.text);
        debug_text("DESKTOP_PIPE "); debug_line(captured.text);
    }
}

static int window_mode(int id)
{
    return wm_mode(&shell_wm, (uint32_t)id);
}

/* Open, in any mode: it keeps its taskbar tab even while minimized. */
static int window_open(int id)
{
    return window_mode(id) >= 0;
}

/* Open and not minimized: drawn, hit-tested and able to take focus. */
static int window_visible(int id)
{
    return window_mode(id) >= 0 && window_mode(id) != WM_MINIMIZED;
}

/* Id of the window at a stacking position; 0 is the bottom. */
static int stacked_window(uint32_t position)
{
    return (int)shell_wm.windows[position].id;
}

static void update_document(void);

static void sync_window_bounds(int id)
{
    struct wm_rect r;
    if (wm_bounds(&shell_wm, (uint32_t)id, &r) == 0)
        windows[id].r = (struct box){r.x, r.y, r.w, r.h};
    if (id == WIN_DOCUMENT) update_document();
}

static int top_window(void)
{
    for (uint32_t i = shell_wm.count; i--;)
        if (window_visible(stacked_window(i))) return stacked_window(i);
    return WIN_NONE;
}

static void cycle_window(void)
{
    int seen_top = 0;
    for (uint32_t i = shell_wm.count; i--;) {
        const int id = stacked_window(i);
        if (!window_visible(id)) continue;
        if (!seen_top) {
            seen_top = 1;
            continue;
        }
        (void)wm_focus(&shell_wm, (uint32_t)id);
        debug_text("DESKTOP_ALT_TAB\n");
        return;
    }
}

static void restore_window(int id)
{
    if (wm_restore(&shell_wm, (uint32_t)id) != 0) return;
    sync_window_bounds(id);
    dragging = 0;
    debug_value("DESKTOP_WINDOW_RESTORE ", (u64)id);
}

static void maximize_window(int id)
{
    if (!window_visible(id) || window_mode(id) == WM_MAXIMIZED) return;
    if (wm_maximize(&shell_wm, (uint32_t)id) != 0) return;
    sync_window_bounds(id);
    dragging = 0;
    debug_value("DESKTOP_WINDOW_MAXIMIZE ", (u64)id);
}

static void minimize_window(int id)
{
    if (!window_visible(id) || wm_minimize(&shell_wm, (uint32_t)id) != 0) return;
    dragging = 0;
    debug_value("DESKTOP_WINDOW_MINIMIZE ", (u64)id);
}

/* Returns 1 when the window changed state. Opening brings a minimized window
 * back, focuses a visible one (returning 0), and creates a closed one in
 * normal mode at its saved bounds, on top. Closing first restores the window
 * to normal mode so its saved bounds are the normal ones, then removes it. */
static int show_window(int id, int value)
{
    if (value) {
        if (window_mode(id) == WM_MINIMIZED) {
            restore_window(id);
            return 1;
        }
        if (window_visible(id)) {
            (void)wm_focus(&shell_wm, (uint32_t)id);
            return 0;
        }
        const struct box r = windows[id].r;
        if (wm_create(&shell_wm, (uint32_t)id, (struct wm_rect){r.x, r.y, r.w, r.h}) != 0)
            return 0;
        dragging = 0;
        audio_dev_play_cue(AUDIO_CUE_OPEN);
        return 1;
    }
    if (!window_open(id)) return 0;
    for (int step = 0; step < 2 && window_mode(id) > WM_NORMAL; ++step) {
        if (wm_restore(&shell_wm, (uint32_t)id) != 0) break;
        sync_window_bounds(id);
    }
    if (wm_close(&shell_wm, (uint32_t)id) != 0) return 0;
    dragging = 0;
    return 1;
}

static void set_terminal(int value)
{
    if (!show_window(WIN_TERMINAL, value)) return;
    if (value && !term_count)
        term_print("Hadeed terminal. Type help for the commands.");
    debug_text(value ? "DESKTOP_TERMINAL_OPEN\n" : "DESKTOP_TERMINAL_CLOSE\n");
}

static void open_terminal(void)
{
    set_terminal(1);
}

static void term_submit(const char *command)
{
    char echo[SHELL_LINE_MAX + 16];
    char line[SHELL_LINE_MAX + 1]; /* command may be the input line, which a guest program reuses */
    append(line, 0, sizeof line, command);
    usize used = append(echo, 0, sizeof echo, "hadeed> ");
    append(echo, used, sizeof echo, command);
    term_print(echo);
    debug_text("DESKTOP_TERMINAL_RUN ");
    debug_text(command);
    debug_text("\n");
    /* Before it runs: a program shows the terminal while the command goes on. */
    if (command == term_edit.text) shell_line_clear(&term_edit);
    term_pipeline(line);
}

static void term_key(char c)
{
    term_back = 0;
    if (c == '\b') shell_line_backspace(&term_edit);
    else if (c == '\n') {
        shell_line_remember(&term_edit);
        term_submit(term_edit.text);
    } else (void)shell_line_insert(&term_edit, c);
}

static int match_file(const struct fat32_dirent *entry, void *user)
{
    char name[sizeof entry->name + 2];
    if (entry->name[0] == '.') return 0;
    append(name, append(name, 0, sizeof name, entry->name), sizeof name,
           entry->attr & FAT32_ATTR_DIRECTORY ? "\\" : "");
    shell_match(user, name);
    return 0;
}

/* Tab: completes the word before the caret as far as its matches agree, and
 * lists them when that adds nothing. */
static void term_complete(void)
{
    static struct shell_matches m;
    static char word[SHELL_LINE_MAX + 1];
    enum shell_word kind;
    char path[TERM_COLS + 4];
    int start = shell_line_word(&term_edit, &kind), n = 0, name = 0;
    for (int i = start; i < term_edit.caret; ++i) {
        word[n++] = term_edit.text[i];
        if (word[n - 1] == '\\' || word[n - 1] == ':') name = n;
    }
    word[n] = '\0';
    m = (struct shell_matches){.want = word + (kind == SHELL_WORD_ARGUMENT ? name : 0)};
    if (kind == SHELL_WORD_COMMAND) {
        for (usize i = 0; i < sizeof term_commands / sizeof term_commands[0]; ++i)
            shell_match(&m, term_commands[i]);
    } else if (kind == SHELL_WORD_FILTER) {
        const char *filter;
        for (unsigned i = 0; (filter = shell_filter_name(i)); ++i) shell_match(&m, filter);
    } else {
        char folder[SHELL_LINE_MAX + 1];
        append(folder, 0, (usize)name + 1U, word);
        const struct fat32_fs *fs = drive_path(folder, path, sizeof path);
        if (!fs || fat32_list_dir(fs, path, match_file, &m) != FAT32_OK) return;
        start += name;
    }
    if (!m.count) return;
    const int had = term_edit.length;
    if (!shell_line_replace(&term_edit, start, m.common)) return;
    int end = 0;
    while (m.common[end]) ++end;
    if (m.count == 1 && end && m.common[end - 1] != '\\' && !term_edit.text[term_edit.caret])
        (void)shell_line_insert(&term_edit, ' ');
    else if (m.count > 1 && term_edit.length == had) term_print(m.list);
    debug_text("DESKTOP_COMPLETE "); debug_line(term_edit.text);
}

/* The editing keys. Ctrl+C leaves the line in the output and starts a new
 * one, Ctrl+U erases it, Ctrl+L clears the output and keeps it. Returns 0 for
 * a key that means nothing here. */
static int term_control(unsigned key, int ctrl)
{
    const int rows = term_rows(), most = term_count > rows ? term_count - rows : 0;
    switch (key) {
    case DESKTOP_KEY_CLEAR:
        term_count = term_back = 0;
        debug_text("DESKTOP_TERMINAL_CLEAR\n");
        return 1;
    case DESKTOP_KEY_LINE_CANCEL: {
        char line[SHELL_LINE_MAX + 16];
        usize used = append(line, 0, sizeof line, "hadeed> ");
        used = append(line, used, sizeof line, term_edit.text);
        append(line, used, sizeof line, "^C");
        term_print(line);
    } /* fall through */
    case DESKTOP_KEY_LINE_ERASE:
        shell_line_clear(&term_edit);
        debug_text("DESKTOP_TERMINAL_LINE_EMPTY\n");
        return 1;
    case DESKTOP_KEY_LEFT: shell_line_move(&term_edit, ctrl ? SHELL_WORD_LEFT : SHELL_LEFT); return 1;
    case DESKTOP_KEY_RIGHT: shell_line_move(&term_edit, ctrl ? SHELL_WORD_RIGHT : SHELL_RIGHT); return 1;
    case DESKTOP_KEY_UP: shell_line_move(&term_edit, SHELL_OLDER); break;
    case DESKTOP_KEY_DOWN: shell_line_move(&term_edit, SHELL_NEWER); break;
    case DESKTOP_KEY_LINE_START:
    case DESKTOP_KEY_HOME: shell_line_move(&term_edit, SHELL_HOME); return 1;
    case DESKTOP_KEY_END: shell_line_move(&term_edit, SHELL_END); return 1;
    case DESKTOP_KEY_DELETE: shell_line_delete(&term_edit); return 1;
    case DESKTOP_KEY_LINE_CUT: shell_line_cut_end(&term_edit); break;
    case DESKTOP_KEY_SEARCH: (void)shell_line_search(&term_edit); break;
    case DESKTOP_KEY_TAB: term_complete(); return 1;
    case DESKTOP_KEY_PAGE_UP:
        term_back = term_back + rows - 1 < most ? term_back + rows - 1 : most;
        return 1;
    case DESKTOP_KEY_PAGE_DOWN:
        term_back = term_back > rows - 1 ? term_back - (rows - 1) : 0;
        return 1;
    default: return 0;
    }
    debug_text("DESKTOP_TERMINAL_LINE "); debug_line(term_edit.text);
    return 1;
}

static void set_window(int value)
{
    if (show_window(WIN_MEMORY, value))
        debug_text(value ? "DESKTOP_WINDOW_OPEN\n" : "DESKTOP_WINDOW_CLOSE\n");
}

static void open_memory(void)
{
    set_window(1);
}

static int measure_document(void *context, const char *utf8, int bytes, int right_to_left)
{
    static struct text_line line;
    static char part[DOCUMENT_LINE_BYTES + 1];
    (void)context;
    if (bytes > DOCUMENT_LINE_BYTES) fail("document_line");
    for (int i = 0; i < bytes; ++i) part[i] = utf8[i];
    part[bytes] = '\0';
    if (text_layout(&face_ui, part, right_to_left ? TEXT_RTL : TEXT_LTR, &line))
        fail("text_layout");
    return line.width;
}

static int doc_rows(void)
{
    return (windows[WIN_DOCUMENT].r.h - TITLE_H - DOC_PAD - DOC_FOOTER_H) / DOC_LINE_H;
}

/* Wraps the text again and scrolls the caret into view. */
static void update_document(void)
{
    document_layout(&doc, windows[WIN_DOCUMENT].r.w - 2 * DOC_INSET, ui.rtl, measure_document, 0);
    const int line = document_cursor_line(&doc);
    if (line < doc_top_line) doc_top_line = line;
    if (line >= doc_top_line + doc_rows()) doc_top_line = line - doc_rows() + 1;
}

static void set_document(int value)
{
    if (!show_window(WIN_DOCUMENT, value)) return;
    if (value) update_document();
    debug_text(value ? "DESKTOP_DOCUMENT_OPEN\n" : "DESKTOP_DOCUMENT_CLOSE\n");
}

static void open_document(void)
{
    set_document(1);
}

static void set_document_keys(int arabic)
{
    doc_arabic_keys = arabic;
    debug_text(arabic ? "DESKTOP_DOCUMENT_KEYS ar\n" : "DESKTOP_DOCUMENT_KEYS en\n");
}

static void debug_value(const char *name, u64 value)
{
    debug_text(name);
    debug_number(value);
    debug_text("\n");
}

/* Opens a file of disk D. The contents decide whether it is a picture. */
static int doc_whole = 1; /* the window holds all the bytes of the file it shows */
static int doc_unsaved;

static int has_extension(const char *name, const char *upper);
static void set_ui(int id, int value);

static void load_file(const char *name)
{
    static u8 bytes[DOC_FILE_BYTES];
    char path[TERM_COLS + 4];
    size_t size = 0;
    const struct fat32_fs *fs = drive_path(name, path, sizeof path);
    if (!fs) { term_print("that drive has no mounted FAT32 volume"); return; }
    const int result = fat32_read_file(fs, path, bytes, sizeof bytes, &size);
    if (result != FAT32_OK) {
        term_print(result == FAT32_ERR_NOT_FOUND ? "file not found"
                   : result == FAT32_ERR_IS_DIR ? "that is a directory"
                   : result == FAT32_ERR_TOO_LARGE ? "file is larger than 64 KiB"
                                                   : "disk read failed");
        debug_text("DESKTOP_DOCUMENT_ERROR\n");
        return;
    }
    if (media_probe(bytes, size)) {
        /* Decode straight into the surface the window draws from. */
        const enum media_result decoded = media_decode(bytes, size, &picture);
        if (decoded) {
            term_print(decoded == MEDIA_TOO_LARGE ? "picture is larger than 320x240"
                                                  : "picture is damaged");
            debug_text("DESKTOP_DOCUMENT_ERROR\n");
            return;
        }
        debug_value("DESKTOP_DOCUMENT_PICTURE ", picture.width * (u64)picture.height);
    } else {
        picture.width = picture.height = 0;
        if (document_load(&doc, bytes, size)) term_print("only the first 24576 bytes are shown");
        doc_unsaved = 0;
        doc_whole = size == (size_t)doc.length;
        for (size_t i = 0; i < size && doc_whole; ++i) doc_whole = bytes[i] == (u8)doc.text[i];
        doc_top_line = 0;
        debug_value("DESKTOP_DOCUMENT_TEXT ", (u64)doc.length);
    }
    append(doc_name, 0, sizeof doc_name, name);
    if (!str_eq(doc_name, name)) doc_whole = 0; /* the name was cut */
    update_document();
    open_document();
}

static char wanted_file[TERM_COLS + 4];
static void open_wanted_file(void) { load_file(wanted_file); }

static void open_file(const char *name)
{
    static const struct ui_question question = {
        {"Open another document?", "فتح مستند آخر؟"},
        {"The changes that were not saved will be lost.", "ستُفقد التغييرات التي لم تُحفظ."},
        {"Discard changes", "ترك التغييرات"}};
    /* Pictures, pages and archives go to the Viewer, which only reads: the
     * document and its unsaved changes stay as they are. */
    static const char *const viewed[] = {".PNG", ".JPG", ".JPEG", ".BMP", ".GIF", ".HTM", ".HTML",
                                         ".ZIP", ".DOCX", ".XLSX"};
    for (unsigned i = 0; i < sizeof viewed / sizeof *viewed; ++i) {
        if (!has_extension(name, viewed[i])) continue;
        set_ui(WIN_VIEWER, 1);
        ui_view(name);
        return;
    }
    append(wanted_file, 0, sizeof wanted_file, name);
    if (doc_unsaved) ui_ask(&question, open_wanted_file);
    else open_wanted_file();
}

static void win32_hook_log(void *ctx, const char *s)
{
    (void)ctx;
    debug_text(s);
}

#define GUEST_OUTPUT_TICKS 10U /* a tenth of a second between redraws */

/* A guest program's console output. Programs write in pieces of any size, so
 * the text collects here until its line ends. */
static char guest_line[TERM_LINE_BYTES + 1];
static usize guest_line_len;
static int guest_output;      /* the terminal has lines the screen does not */
static u64 guest_output_tick; /* when the terminal was last drawn for them */
static void guest_output_show(void);

static void guest_line_end(void)
{
    guest_line[guest_line_len] = '\0';
    term_print(guest_line);
    guest_line_len = 0;
    guest_output = 1;
}

static void win32_hook_console(void *ctx, int is_stderr, const char *data, size_t len)
{
    (void)ctx;
    (void)is_stderr;
    for (size_t i = 0U; i < len; ++i) {
        const char one[2] = {data[i], '\0'};
        debug_text(one);
        if (data[i] == '\n') {
            guest_line_end();
        } else if (data[i] != '\r') {
            if (guest_line_len >= (usize)TERM_LINE_BYTES) guest_line_end();
            guest_line[guest_line_len++] = data[i];
        }
    }
    if (guest_output && g_ticks - guest_output_tick >= GUEST_OUTPUT_TICKS) guest_output_show();
}

/* The volume a Win32 path names: its drive letter's, else the guest's launch drive. */
static char guest_drive = 'D';
static const struct fat32_fs *win32_path_volume(const char *path)
{
    return path[0] && path[1] == ':' ? volume_of(path[0]) : volume_of(guest_drive ? guest_drive : 'D');
}

static uint32_t win32_fat32_error(int rc)
{
    if (rc == FAT32_OK) return WIN32_ERROR_SUCCESS;
    if (rc == FAT32_ERR_NOT_FOUND) return WIN32_ERROR_FILE_NOT_FOUND;
    if (rc == FAT32_ERR_NOT_DIR) return WIN32_ERROR_PATH_NOT_FOUND;
    if (rc == FAT32_ERR_TOO_LARGE) return WIN32_ERROR_NOT_ENOUGH_MEMORY;
    if (rc == FAT32_ERR_EXISTS) return WIN32_ERROR_FILE_EXISTS;
    if (rc == FAT32_ERR_NO_SPACE) return WIN32_ERROR_DISK_FULL;
    if (rc == FAT32_ERR_NOT_EMPTY) return 145U; /* ERROR_DIR_NOT_EMPTY */
    /* IS_DIR, READ_ONLY, and IO/BAD_FS/CORRUPT_FAT with no closer Win32 code wired. */
    return WIN32_ERROR_ACCESS_DENIED;
}

static uint32_t win32_hook_file_read(void *ctx, const char *path, uint8_t *buf, size_t cap, size_t *out_size)
{
    (void)ctx;
    const struct fat32_fs *fs = win32_path_volume(path);
    return fs ? win32_fat32_error(fat32_read_file(fs, path, buf, cap, out_size)) : WIN32_ERROR_NOT_READY;
}

static uint32_t win32_hook_file_create(void *ctx, const char *path)
{
    (void)ctx;
    const struct fat32_fs *fs = win32_path_volume(path);
    if (!fs) return WIN32_ERROR_NOT_READY;
    const int rc = fat32_create_file(fs, path, 0, 0U);
    /* For a file being created, what was not found is its directory. */
    return rc == FAT32_ERR_NOT_FOUND ? WIN32_ERROR_PATH_NOT_FOUND : win32_fat32_error(rc);
}

static uint32_t win32_hook_file_sync(void *ctx, const char *path)
{
    (void)ctx;
    const struct fat32_fs *fs = win32_path_volume(path);
    return fs ? win32_fat32_error(fat32_sync(fs)) : WIN32_ERROR_NOT_READY;
}

static uint32_t win32_hook_file_delete(void *ctx, const char *path)
{
    (void)ctx;
    const struct fat32_fs *fs = win32_path_volume(path);
    return fs ? win32_fat32_error(fat32_unlink(fs, path)) : WIN32_ERROR_NOT_READY;
}

static void win32_info_from(const struct fat32_dirent *e, win32_path_info_t *out)
{
    /* The low bits of a FAT attribute are the Win32 ones; none is NORMAL. */
    out->attributes = e->attr & 0x37U;
    if (out->attributes == 0U) out->attributes = 0x80U;
    out->size = e->size;
    size_t i = 0U;
    for (; e->name[i] != '\0' && i + 1U < sizeof out->name; ++i) out->name[i] = e->name[i];
    out->name[i] = '\0';
}

static uint32_t win32_hook_path_info(void *ctx, const char *path, win32_path_info_t *out)
{
    (void)ctx;
    struct fat32_dirent entry;
    const struct fat32_fs *fs = win32_path_volume(path);
    if (!fs) return WIN32_ERROR_NOT_READY;
    const int rc = fat32_stat(fs, path, &entry);
    if (rc == FAT32_OK) win32_info_from(&entry, out);
    return win32_fat32_error(rc);
}

struct win32_dir_pick { uint32_t left; int found; win32_path_info_t *out; };

static int win32_dir_pick_cb(const struct fat32_dirent *e, void *user)
{
    struct win32_dir_pick *pick = user;
    if ((e->attr & FAT32_ATTR_VOLUME_ID) != 0U ||
        (e->name[0] == '.' && (e->name[1] == '\0' || (e->name[1] == '.' && e->name[2] == '\0')))) return 0;
    if (pick->left-- != 0U) return 0;
    win32_info_from(e, pick->out);
    pick->found = 1;
    return 1;
}

static uint32_t win32_hook_dir_entry(void *ctx, const char *path, uint32_t index, win32_path_info_t *out)
{
    (void)ctx;
    struct win32_dir_pick pick = { index, 0, out };
    const struct fat32_fs *fs = win32_path_volume(path);
    if (!fs) return WIN32_ERROR_NOT_READY;
    const int rc = fat32_list_dir(fs, path, win32_dir_pick_cb, &pick);
    if (pick.found) return WIN32_ERROR_SUCCESS;
    return rc == FAT32_OK ? WIN32_ERROR_NO_MORE_FILES : win32_fat32_error(rc);
}

static uint32_t win32_hook_dir_create(void *ctx, const char *path)
{
    (void)ctx;
    const struct fat32_fs *fs = win32_path_volume(path);
    if (!fs) return WIN32_ERROR_NOT_READY;
    const int rc = fat32_mkdir(fs, path);
    return rc == FAT32_ERR_NOT_FOUND ? WIN32_ERROR_PATH_NOT_FOUND : win32_fat32_error(rc);
}

static uint32_t win32_hook_dir_remove(void *ctx, const char *path)
{
    (void)ctx;
    const struct fat32_fs *fs = win32_path_volume(path);
    if (!fs) return WIN32_ERROR_NOT_READY;
    return win32_fat32_error(fat32_rmdir(fs, path));
}

static uint32_t win32_hook_file_move(void *ctx, const char *old_path, const char *new_path)
{
    (void)ctx;
    const struct fat32_fs *src_fs = win32_path_volume(old_path);
    const struct fat32_fs *dst_fs = win32_path_volume(new_path);
    if (!src_fs || !dst_fs) return WIN32_ERROR_NOT_READY;
    if (src_fs != dst_fs) return WIN32_ERROR_NOT_SUPPORTED;
    return win32_fat32_error(fat32_rename(src_fs, old_path, new_path));
}

static uint32_t win32_hook_net_resolve(void *ctx, const char *name, uint32_t *out_ipv4)
{
    (void)ctx;
    return net_dev_resolve(name, false, out_ipv4) == DNS_FAIL_NONE
               ? WIN32_ERROR_SUCCESS : WIN32_ERROR_FILE_NOT_FOUND;
}

static uint32_t win32_hook_net_tcp_open(void *ctx, uint32_t ipv4, uint16_t port, int *out_handle)
{
    (void)ctx;
    tcp_stack_t *tcp = net_dev_tcp();
    if (!tcp || !out_handle) return WIN32_ERROR_NOT_READY;
    const int id = tcp_open(tcp, ipv4, port, clock_ms());
    if (id < 0) return WIN32_ERROR_ACCESS_DENIED;
    const uint32_t start = clock_ms();
    while (tcp->conn[id].state == TCP_SYN_SENT && (clock_ms() - start) < 8000U) {
        net_dev_poll();
        audio_dev_pump();
        __asm__ volatile ("sti; hlt" : : : "memory");
    }
    if (tcp->conn[id].state != TCP_ESTABLISHED) {
        tcp_close(tcp, id);
        return WIN32_ERROR_ACCESS_DENIED;
    }
    *out_handle = id;
    return WIN32_ERROR_SUCCESS;
}

static uint32_t win32_hook_net_tcp_send(void *ctx, int handle, const uint8_t *data, size_t len, size_t *out_sent)
{
    (void)ctx;
    tcp_stack_t *tcp = net_dev_tcp();
    if (!tcp || handle < 0 || handle >= (int)TCP_CONNS) return WIN32_ERROR_INVALID_HANDLE;
    const size_t sent = tcp_write(tcp, handle, data, len);
    net_dev_poll();
    if (out_sent) *out_sent = sent;
    return WIN32_ERROR_SUCCESS;
}

static uint32_t win32_hook_net_tcp_recv(void *ctx, int handle, uint8_t *buf, size_t cap,
                                        uint32_t timeout_ms, size_t *out_got)
{
    (void)ctx;
    tcp_stack_t *tcp = net_dev_tcp();
    if (!tcp || handle < 0 || handle >= (int)TCP_CONNS) return WIN32_ERROR_INVALID_HANDLE;
    const uint32_t start = clock_ms();
    size_t got = 0U;
    while ((got = tcp_read(tcp, handle, buf, cap)) == 0U &&
           tcp->conn[handle].state == TCP_ESTABLISHED &&
           (clock_ms() - start) < timeout_ms) {
        net_dev_poll();
        audio_dev_pump();
        __asm__ volatile ("sti; hlt" : : : "memory");
    }
    if (out_got) *out_got = got;
    return WIN32_ERROR_SUCCESS;
}

static void win32_hook_net_tcp_close(void *ctx, int handle)
{
    (void)ctx;
    tcp_stack_t *tcp = net_dev_tcp();
    if (tcp && handle >= 0 && handle < (int)TCP_CONNS) tcp_close(tcp, handle);
}

static void win32_hook_net_poll(void *ctx)
{
    (void)ctx;
    net_dev_poll();
}

static uint32_t win32_hook_http_get(void *ctx, uint32_t ipv4, uint16_t port, const char *host,
                                    const char *path, uint8_t *body, size_t cap,
                                    size_t *out_len, uint32_t *out_status)
{
    (void)ctx;
    const http_response_t *resp = NULL;
    const http_failure_t hf = net_dev_fetch(ipv4, port, host, path, body, cap, &resp);
    if (hf != HTTP_FAIL_NONE || !resp) return WIN32_ERROR_ACCESS_DENIED;
    if (out_len) *out_len = resp->body_len;
    if (out_status) *out_status = (uint32_t)resp->status;
    return WIN32_ERROR_SUCCESS;
}

static uint32_t win32_hook_audio_write(void *ctx, const int16_t *pcm_stereo,
                                       uint32_t frames, uint32_t *out_written)
{
    (void)ctx;
    audio_ring_t *ring = audio_dev_ring();
    if (!ring) return WIN32_ERROR_NOT_SUPPORTED;
    const uint32_t n = audio_ring_write(ring, pcm_stereo, frames);
    audio_dev_pump();
    if (out_written) *out_written = n;
    return WIN32_ERROR_SUCCESS;
}

static void win32_hook_audio_set_volume(void *ctx, uint32_t percent)
{
    (void)ctx;
    (void)audio_dev_set_volume(percent);
}

static uint32_t win32_hook_audio_get_volume(void *ctx)
{
    (void)ctx;
    return (uint32_t)audio_dev_volume();
}

_Static_assert(WIN32_HOOK_WRITE_CREATE == FAT32_WRITE_CREATE, "file_write CREATE flag");
_Static_assert(WIN32_HOOK_WRITE_TRUNC == FAT32_WRITE_TRUNC, "file_write TRUNC flag");
_Static_assert(WIN32_HOOK_WRITE_APPEND == FAT32_WRITE_APPEND, "file_write APPEND flag");
_Static_assert(WIN32_HOOK_WRITE_EXCL == FAT32_WRITE_EXCL, "file_write EXCL flag");

/* Whether the directory part of path exists; a path without one is in the root. */
static int win32_parent_exists(const struct fat32_fs *fs, const char *path)
{
    char parent[260];
    struct fat32_dirent entry;
    size_t len = 0U;
    for (size_t i = 0U; path[i] != '\0'; ++i) {
        if (path[i] == '/' || path[i] == '\\') len = i + 1U;
    }
    if (len == 0U) return 1;
    if (len >= sizeof(parent)) return 0;
    for (size_t i = 0U; i < len; ++i) parent[i] = path[i];
    parent[len] = '\0';
    return fat32_stat(fs, parent, &entry) == FAT32_OK;
}

/* fat32_write_file writes everything or reports an error. */
static uint32_t win32_hook_file_write(void *ctx, const char *path, uint64_t offset, const uint8_t *data,
                                      size_t size, uint32_t flags, size_t *out_written)
{
    (void)ctx;
    const struct fat32_fs *fs = win32_path_volume(path);
    *out_written = 0U;
    if (!fs) return WIN32_ERROR_NOT_READY;
    const int rc = fat32_write_file(fs, path, offset, data, size, flags);
    if (rc == FAT32_OK) *out_written = size;
    if (rc == FAT32_ERR_NOT_FOUND &&
        ((flags & WIN32_HOOK_WRITE_CREATE) != 0U || !win32_parent_exists(fs, path))) {
        return WIN32_ERROR_PATH_NOT_FOUND;
    }
    return win32_fat32_error(rc);
}

/* Line metrics of the UI face for a guest. The face's own reach to the
 * tallest stacked marks, twice the size of the letters; Windows programs lay
 * out by a line about as tall as this. */
#define GUEST_ASCENT  18
#define GUEST_DESCENT 6

/* A guest draws into the canvas. What it touched goes to the screen when it
 * next asks for a message or sleeps, so a window is never seen half drawn. */
static struct { int x0, y0, x1, y1; } guest_touched;

static int guest_window; /* the guest has drawn, so the canvas is its own */

static void guest_touch(int x, int y, int w, int h)
{
    guest_window = 1;
    if (guest_touched.x0 >= guest_touched.x1) {
        guest_touched.x0 = x;
        guest_touched.y0 = y;
        guest_touched.x1 = x + w;
        guest_touched.y1 = y + h;
        return;
    }
    if (x < guest_touched.x0) guest_touched.x0 = x;
    if (y < guest_touched.y0) guest_touched.y0 = y;
    if (x + w > guest_touched.x1) guest_touched.x1 = x + w;
    if (y + h > guest_touched.y1) guest_touched.y1 = y + h;
}

static void blit_rect(int x0, int y0, int w, int h);
static void guest_present(void)
{
    if (guest_touched.x0 < guest_touched.x1)
        blit_rect(guest_touched.x0, guest_touched.y0, guest_touched.x1 - guest_touched.x0, guest_touched.y1 - guest_touched.y0);
    guest_touched.x0 = guest_touched.x1 = 0;
}

/* The screen as it was when the guest started, to put back under a window
 * that moves or closes; NULL when there was no memory for it. */
static u32 *guest_backdrop;

static void win32_hook_fb_restore(void *ctx, int x, int y, int w, int h)
{
    (void)ctx;
    if (w <= 0 || h <= 0) return;
    const int64_t row_end = (int64_t)y + h;
    const int64_t col_end = (int64_t)x + w;
    for (int64_t row = y < 0 ? 0 : y; row < row_end && row < (int64_t)SCREEN_H; ++row)
        for (int64_t col = x < 0 ? 0 : x; col < col_end && col < (int64_t)SCREEN_W; ++col)
            OLIVEC_PIXEL(canvas, (int)col, (int)row) = guest_backdrop ? guest_backdrop[(usize)row * (usize)SCREEN_W + (usize)col] : 0xFF000000U;
    guest_touch(x, y, w, h);
}

static u32 swap_red_blue(u32 px)
{
    return (px & 0xFF00FF00U) | ((px >> 16) & 0xFFU) | ((px & 0xFFU) << 16);
}

static void win32_hook_fb_read_row(void *ctx, int x, int y, int w, uint32_t *out)
{
    (void)ctx;
    if (w <= 0 || out == NULL) return;
    for (int i = 0; i < w; ++i) {
        const int64_t px_x = (int64_t)x + i;
        out[i] = px_x >= 0 && px_x < (int64_t)SCREEN_W && y >= 0 && y < (int)SCREEN_H ? swap_red_blue(OLIVEC_PIXEL(canvas, (int)px_x, y)) : 0U;
    }
}

static void win32_hook_fill_rect(void *ctx, int x, int y, int w, int h, uint32_t abgr)
{
    (void)ctx;
    guest_touch(x, y, w, h);
    fill(canvas, (struct box){x, y, w, h}, abgr);
}

static void win32_hook_blit_pixels(void *ctx, int dst_x, int dst_y, int w, int h,
                                   const uint32_t *src, int src_x, int src_y,
                                   int src_stride_px, int src_is_bgra)
{
    (void)ctx;
    if (src == NULL || src_x < 0 || src_y < 0 || src_stride_px < 0 || w <= 0 || h <= 0) return;
    guest_touch(dst_x, dst_y, w, h);
    for (int row = 0; row < h; ++row) {
        const int64_t dy = (int64_t)dst_y + row;
        if (dy < 0 || dy >= (int64_t)SCREEN_H) continue;
        for (int col = 0; col < w; ++col) {
            const int64_t dx = (int64_t)dst_x + col;
            if (dx < 0 || dx >= (int64_t)SCREEN_W) continue;
            const int64_t src_off = ((int64_t)src_y + row) * (int64_t)src_stride_px + ((int64_t)src_x + col);
            uint32_t px = src[(usize)src_off];
            if (src_is_bgra) px = swap_red_blue(px);
            OLIVEC_PIXEL(canvas, (int)dx, (int)dy) = px | 0xFF000000U;
        }
    }
}

struct win32_plot_clip { int x0, y0, x1, y1; u32 color; };

static void win32_plot_ink_clip(void *context, int x, int y, unsigned alpha)
{
    const struct win32_plot_clip *c = (const struct win32_plot_clip *)context;
    if (x >= c->x0 && x < c->x1 && y >= c->y0 && y < c->y1) {
        put(canvas, x, y, c->color, alpha);
    }
}

static int win32_hook_text_out(void *ctx, int x, int y, int cx, int cy, int cw, int ch,
                               const char *utf8, uint32_t fg_abgr, uint32_t bg_abgr, int opaque)
{
    static struct text_line line;
    struct win32_plot_clip clip;
    (void)ctx;
    if (text_layout(&face_ui, utf8, TEXT_AUTO, &line)) return -1;
    guest_touch(cx, cy, cw, ch);
    clip.x0 = cx < 0 ? 0 : cx;
    clip.y0 = cy < 0 ? 0 : cy;
    clip.x1 = (cx + cw) > SCREEN_W ? SCREEN_W : (cx + cw);
    clip.y1 = (cy + ch) > SCREEN_H ? SCREEN_H : (cy + ch);
    if (opaque) {
        const int l = x > clip.x0 ? x : clip.x0, t = y > clip.y0 ? y : clip.y0;
        const int r = x + line.width < clip.x1 ? x + line.width : clip.x1;
        const int b = y + GUEST_ASCENT + GUEST_DESCENT < clip.y1 ? y + GUEST_ASCENT + GUEST_DESCENT : clip.y1;
        if (l < r && t < b) fill(canvas, (struct box){l, t, r - l, b - t}, bg_abgr);
    }
    clip.color = fg_abgr;
    text_render(&face_ui, &line, x, y + GUEST_ASCENT, win32_plot_ink_clip, &clip);
    return 0;
}

static int win32_hook_text_measure(void *ctx, const char *utf8, int caret, int *w, int *h, int *ascent, int *caret_x)
{
    static struct text_line line;
    (void)ctx;
    if (text_layout(&face_ui, utf8, TEXT_AUTO, &line)) return -1;
    *w = line.width;
    *h = GUEST_ASCENT + GUEST_DESCENT;
    *ascent = GUEST_ASCENT;
    *caret_x = text_caret_x(&line, caret);
    return 0;
}

struct win32_memory_ink { uint32_t *pixels; int stride, x0, y0, x1, y1; u32 color; };

static void win32_plot_memory(void *context, int x, int y, unsigned alpha)
{
    const struct win32_memory_ink *m = (const struct win32_memory_ink *)context;
    if (x < m->x0 || x >= m->x1 || y < m->y0 || y >= m->y1) return;
    uint32_t *px = m->pixels + (long)y * m->stride + x;
    u32 mixed = 0xFF000000U;
    for (unsigned shift = 0; shift < 24U; shift += 8U) {
        const unsigned under = (*px >> shift) & 0xFFU, ink = (m->color >> shift) & 0xFFU;
        mixed |= ((under * (255U - alpha) + ink * alpha + 127U) / 255U) << shift;
    }
    *px = mixed;
}

static int win32_hook_mem_text_out(void *ctx, uint32_t *pixels, int stride, int x, int y, int cx, int cy, int cw, int ch,
                                   const char *utf8, uint32_t fg_abgr)
{
    static struct text_line line;
    struct win32_memory_ink ink = { pixels, stride, cx, cy, cx + cw, cy + ch, swap_red_blue(fg_abgr) };
    (void)ctx;
    if (text_layout(&face_ui, utf8, TEXT_AUTO, &line)) return -1;
    text_render(&face_ui, &line, x, y + GUEST_ASCENT, win32_plot_memory, &ink);
    return 0;
}

static int win32_hook_fb_w(void *ctx) { (void)ctx; return SCREEN_W; }
static int win32_hook_fb_h(void *ctx) { (void)ctx; return SCREEN_H; }

static void draw(const struct desktop_input *input);

static uint64_t win32_hook_tick_ms(void *ctx)
{
    (void)ctx;
    return g_ticks * MS_PER_TICK;
}

/* Wall clock from the CMOS RTC, one-second resolution. 0 when the RTC does
 * not hold a real date; kernel32_extra then falls back to monotonic time. */
static uint64_t win32_hook_unix_ms(void *ctx)
{
    struct rtc_time now;
    u64 days = 0;
    (void)ctx;
    if (!rtc_read(&now)) return 0ULL;
    for (unsigned y = 1970U; y < now.year; ++y)
        days += rtc_leap(y) ? 366U : 365U;
    for (unsigned m = 1U; m < now.month; ++m)
        days += rtc_days_in_month(now.year, m);
    days += now.day - 1U;
    return (((days * 24U + now.hour) * 60U + now.minute) * 60U + now.second) * 1000ULL;
}

static void win32_hook_sleep_ms(void *ctx, uint32_t ms)
{
    const u64 deadline = g_ticks + (ms + MS_PER_TICK - 1U) / MS_PER_TICK;
    (void)ctx;
    if (guest_output) guest_output_show();
    guest_present();
    while (g_ticks < deadline) {
        audio_dev_pump();
        __asm__ volatile ("sti; hlt" ::: "memory");
    }
}

/* Input while a Win32 guest runs: one pointer and keyboard state shared by
 * its console reads and its message queue. */
static struct desktop_input guest;
/* desktop_state is declared above display_set_resolution(). */
static int guest_ready;

static void win32_guest_input_ready(void)
{
    if (guest_ready) return;
    if (desktop_state) guest = *desktop_state;
    else desktop_input_init(&guest, SCREEN_W, SCREEN_H);
    guest.pressed = guest.released = 0U;
    guest.key = DESKTOP_KEY_NONE;
    guest.text_len = guest.event_count = 0U;
    guest_ready = 1;
}

/* The desktop goes on from where the guest left the pointer and the locks. */
static void win32_guest_input_done(void)
{
    if (!guest_ready || !desktop_state) return;
    desktop_state->x = guest.x;
    desktop_state->y = guest.y;
    desktop_state->buttons = guest.buttons;
    desktop_state->modifiers = guest.modifiers;
    desktop_state->locks = guest.locks;
    guest_ready = 0;
}

/* Shows what a console program has printed so far. */
static void guest_output_show(void)
{
    guest_output = 0;
    guest_output_tick = g_ticks;
    if (guest_window) return; /* the terminal shows it when the program ends */
    win32_guest_input_ready();
    draw(&guest);
}

#define AI_TOKENS 64 /* tokens per answer; ai_guard.h stops loops sooner */
#define AI_PROMPT 256

/* One byte of the model's answer. A full line is broken at its last space, and
 * never inside a UTF-8 character. */
static void ai_byte(char c)
{
    if (c == '\n') { guest_line_end(); return; }
    if ((unsigned char)c < 32U) return;
    if (((u8)c & 0xc0U) != 0x80U &&
        (utf8_cols(guest_line, guest_line_len) >= (usize)TERM_COLS - 4U ||
         guest_line_len + 4U > (usize)TERM_LINE_BYTES)) {
        usize space = guest_line_len;
        while (space && guest_line[space - 1U] != ' ') --space;
        const usize end = guest_line_len;
        if (space) guest_line_len = space - 1U;
        guest_line_end();
        draw(&guest);
        /* The word cut off starts the next line; it is still in the buffer. */
        for (usize i = space; space && i < end; ++i) guest_line[guest_line_len++] = guest_line[i];
    }
    if (guest_line_len >= (usize)TERM_LINE_BYTES) return;
    guest_line[guest_line_len++] = c;
}

static void ai_answer(struct llm *model, const char *words)
{
    static int tokens[AI_PROMPT];
    static char text[AI_TOKENS * 64];
    static usize ends[AI_TOKENS];
#ifdef HADEED_AI_DEBUG_IDS
    static int ids[AI_TOKENS];
#endif
    const int count = llm_prompt(model, words, tokens, AI_PROMPT);
    if (count <= 0) { term_print("ai: the question is too long"); return; }
    /* Nothing is shown until generation stops, and bare metal is slow. */
    term_print("ai: generating");
    draw(&guest);
    const float *scores = 0;
    for (int i = 0; i < count; ++i) {
        scores = llm_eval(model, tokens[i]);
        if (!scores) { term_print("ai: the question is too long"); return; }
    }
    /* Greedy, as `niyah run --temperature 0`; the text is kept back until the
     * generation stops, so repeats can be cut before anything is shown. */
    struct ai_guard guard;
    ai_guard_init(&guard, AI_TOKENS);
    u64 seed = 1U;
    usize used = 0;
    unsigned generated = 0;
    while (guard.stop == AI_STOP_NONE) {
        if (!scores) { guard.stop = AI_STOP_CONTEXT_FULL; break; }
        const int token = llm_pick(model, scores, 0U, &seed);
        if (llm_is_end(model, token)) {
            /* Counted like Niyah counts it; it adds no text. */
#ifdef HADEED_AI_DEBUG_IDS
            ids[generated] = token;
#endif
            ends[generated++] = used;
            guard.stop = AI_STOP_EOS;
            break;
        }
        char piece[64];
        const usize length = llm_piece(model, token, piece, sizeof piece);
        for (usize b = 0; b < length && used < sizeof text; ++b) text[used++] = piece[b];
#ifdef HADEED_AI_DEBUG_IDS
        ids[generated] = token;
#endif
        ends[generated++] = used;
        if (ai_guard_token(&guard, token) != AI_STOP_NONE) break;
        scores = llm_eval(model, token);
    }
    int ellipsis = 0;
    const usize shown = ai_shown(&guard, text, ends, generated, &ellipsis);
    guest_line_len = 0;
    for (usize b = 0; b < shown; ++b) ai_byte(text[b]);
    if (ellipsis) { ai_byte('.'); ai_byte('.'); ai_byte('.'); }
    if (guest_line_len) guest_line_end();
    char line[64];
    usize n = append(line, 0, sizeof line, "ai: tokens=");
    n = append_number(line, n, sizeof line, generated);
    n = append(line, n, sizeof line, " stop=");
    append(line, n, sizeof line, ai_stop_name(guard.stop));
    term_print(line);
    debug_text("DESKTOP_AI_STOP "); debug_line(line);
#ifdef HADEED_AI_DEBUG_IDS
    /* The generated ids, for comparing with Niyah on Linux token by token:
     * make EXTRA_CFLAGS=-DHADEED_AI_DEBUG_IDS */
    debug_text("DESKTOP_AI_IDS");
    for (unsigned i = 0; i < generated; ++i) {
        char num[16];
        num[0] = ' ';
        num[append_number(num + 1, 0, sizeof num - 1, (u64)ids[i]) + 1] = '\0';
        debug_text(num);
    }
    debug_text("\n");
#endif
}

/* ai <model.gguf> <words>: runs the model on the processor. The file and the
 * working memory are taken from the page allocator and given back after. */
static void term_ai(const char *arg)
{
    char name[TERM_COLS + 1], path[TERM_COLS + 4];
    usize n = 0;
    while (arg[n] && arg[n] != ' ' && n < TERM_COLS) { name[n] = arg[n]; ++n; }
    name[n] = '\0';
    const char *words = arg + n;
    while (*words == ' ') ++words;
    if (!n || !*words) { term_print("usage: ai <model.gguf> <words | @file>"); return; }
    const struct fat32_fs *fs = drive_path(name, path, sizeof path);
    if (!fs) { term_print("that drive has no mounted FAT32 volume"); return; }
    /* @NAME takes the question from a text file, so a question in Arabic (or
     * any script the terminal keyboard does not type) can be asked. */
    static char asked[3 * 256];
    if (words[0] == '@') {
        char qpath[TERM_COLS + 4];
        const struct fat32_fs *qfs = drive_path(words + 1, qpath, sizeof qpath);
        size_t got = 0U;
        if (!qfs || fat32_read_file(qfs, qpath, (u8 *)asked, sizeof asked - 1U, &got) != FAT32_OK) {
            term_print("ai: cannot read the question file");
            return;
        }
        while (got && (asked[got - 1U] == '\n' || asked[got - 1U] == '\r')) --got;
        asked[got] = '\0';
        if (!got) { term_print("ai: the question file is empty"); return; }
        term_print(asked);
        words = asked;
    }
    struct fat32_dirent entry;
    if (fat32_stat(fs, path, &entry) != FAT32_OK || !entry.size) {
        term_print("ai: no such model file");
        return;
    }
    const u32 file_order = pages_to_order(((u64)entry.size + HADEED_PAGE_SIZE - 1U) / HADEED_PAGE_SIZE);
    const u64 file_phys = file_order <= HADEED_MAX_ORDER ? page_alloc(file_order) : 0U;
    u32 work_order = 13U; /* 32 MiB, or less on a small machine */
    u64 work_phys = 0U;
    while (file_phys && !(work_phys = page_alloc(work_order)) && work_order > 10U) --work_order;
    if (!work_phys) {
        term_print("ai: not enough memory for this model");
    } else {
        u8 *const bytes = (u8 *)(usize)file_phys;
        size_t size = 0U;
        struct llm *model = 0;
        term_print("ai: reading the model");
        draw(&guest);
        if (fat32_read_file(fs, path, bytes, (usize)HADEED_PAGE_SIZE << file_order, &size) != FAT32_OK) {
            term_print("ai: cannot read the model");
        } else {
            const char *const wrong = llm_open(&model, bytes, size, (void *)(usize)work_phys,
                                               (usize)HADEED_PAGE_SIZE << work_order);
            debug_text("DESKTOP_AI ");
            debug_text(wrong ? wrong : "READY");
            debug_text("\n");
            if (wrong) { term_print("ai:"); term_print(wrong); }
            else { draw(&guest); ai_answer(model, words); debug_text("DESKTOP_AI_DONE\n"); }
        }
    }
    if (work_phys) page_free(work_phys, work_order);
    if (file_phys) page_free(file_phys, file_order);
}

/* The guest's window messages: each desktop poll is translated into a batch
 * (win32_input.c) and handed out one message per call. poll_input never
 * blocks; wait_input is where GetMessage sleeps while the queue is empty. */
static struct win32_input_state guest_msg_state;
static struct win32_input_event guest_msgs[WIN32_INPUT_MAX_EVENTS];
static unsigned guest_msg_count, guest_msg_next;

static void guest_msgs_refill(void)
{
    win32_guest_input_ready();
    desktop_input_poll(&guest);
    guest_msg_next = 0U;
    guest_msg_count = win32_input_translate(&guest_msg_state, &guest, guest_msgs,
                                            WIN32_INPUT_MAX_EVENTS, NULL);
}

static int win32_hook_poll_input(void *ctx, uint32_t *out_msg, uint64_t *out_wp, int64_t *out_lp)
{
    (void)ctx;
    if (guest_msg_next >= guest_msg_count) {
        guest_present();
        guest_msgs_refill();
        if (guest.x != cursor_x || guest.y != cursor_y) cursor_move(guest.x, guest.y);
        if (guest_msg_count == 0U) return 0;
    }
    const struct win32_input_event *e = &guest_msgs[guest_msg_next++];
    *out_msg = e->msg;
    *out_wp = e->wparam;
    *out_lp = e->lparam;
    return 1;
}

/* GetMessage with nothing queued: halts until the next interrupt and polls
 * again, moving the pointer as it goes, until a poll yields a message or the
 * deadline passes. */
static int guest_wait(u64 deadline)
{
    guest_present();
    while (guest_msg_next >= guest_msg_count && g_ticks < deadline) {
        audio_dev_pump();
        __asm__ volatile ("sti; hlt" ::: "memory");
        guest_msgs_refill();
        if (guest.x != cursor_x || guest.y != cursor_y) cursor_move(guest.x, guest.y);
    }
    return 1;
}

/* Like Windows, waits for as long as it takes. */
static int win32_hook_wait_input(void *ctx) { (void)ctx; return guest_wait(~0UL); }

static int win32_hook_zone_minutes(void *ctx) { (void)ctx; return zone_minutes; }

static int win32_hook_wait_input_for(void *ctx, uint32_t ms)
{
    (void)ctx;
    return guest_wait(g_ticks + (ms + MS_PER_TICK - 1U) / MS_PER_TICK);
}

/* Cooked console input for the guest: edit in the terminal input row
 * (visible, with caret), Enter echoes the line into history and returns
 * it with '\n'. No EOF on a real keyboard; the guest blocks here. */
static uint32_t win32_hook_console_read(void *ctx, char *buf, size_t cap, size_t *out_len)
{
    (void)ctx;
    if (buf == NULL || cap == 0U || out_len == NULL)
        return WIN32_ERROR_INVALID_PARAMETER;
    win32_guest_input_ready();
    shell_line_clear(&term_edit);
    if (guest_line_len) guest_line_end(); /* a prompt */
    guest_output = 0;
    draw(&guest);
    for (;;) {
        desktop_input_poll(&guest);
        int changed = 0;
        for (unsigned i = 0; i < guest.text_len; ++i) {
            const char c = guest.text[i];
            if (c == '\b') {
                shell_line_backspace(&term_edit);
                changed = 1;
            } else if (c == '\n') {
                size_t n = 0U;
                while (term_edit.text[n] && n + 1U < cap) {
                    buf[n] = term_edit.text[n];
                    ++n;
                }
                buf[n++] = '\n';
                term_print(term_edit.text);
                shell_line_remember(&term_edit);
                shell_line_clear(&term_edit);
                draw(&guest);
                *out_len = n;
                return WIN32_ERROR_SUCCESS;
            } else if (shell_line_insert(&term_edit, c)) {
                changed = 1;
            }
        }
        if (changed) draw(&guest);
        net_dev_poll();
        audio_dev_pump();
        __asm__ volatile ("sti; hlt" ::: "memory");
    }
}

static int guest_protected_memory;

static int cpu_sse_enabled(void)
{
    u64 cr0, cr4;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    return (cr0 & (1UL << 2)) == 0UL && (cr4 & (1UL << 9)) != 0UL;
}

static uint32_t win32_hook_protect_memory(void *ctx, uint64_t addr,
                                          uint64_t size, uint32_t protect)
{
    int writable, executable, present;
    (void)ctx;
    switch (protect) {
    case 0x01U: writable = 0; executable = 0; present = 0; break;
    case 0x02U: writable = 0; executable = 0; present = 1; break;
    case 0x04U: writable = 1; executable = 0; present = 1; break;
    case 0x20U: writable = 0; executable = 1; present = 1; break;
    case 0x40U: writable = 1; executable = 1; present = 1; break;
    default: return 50U; /* write-copy/execute-only/modifiers: not enforced */
    }
    if ((size & 0xFFFULL) != 0ULL) return 87U;
    if (memory_protect_4k(addr, (usize)(size >> 12),
                          writable, executable, present) != 0)
        return 487U;
    guest_protected_memory = 1;
    return 0U;
}

static uint32_t win32_hook_drive_mask(void *ctx)
{
    (void)ctx;
    uint32_t mask = 0U;
    if (disk_c_ready) mask |= (1U << 2);
    if (disk_ready) mask |= (1U << 3);
    return mask;
}

static void win32_hook_mem_info(void *ctx, uint64_t *total_bytes, uint64_t *avail_bytes)
{
    (void)ctx;
    if (total_bytes) *total_bytes = usable_pages * HADEED_PAGE_SIZE;
    if (avail_bytes) *avail_bytes = free_page_count() * HADEED_PAGE_SIZE;
}

static uint32_t win32_hook_https_get(void *ctx, uint32_t ipv4, uint16_t port, const char *host, const char *path,
                                     uint8_t *body, size_t cap, size_t *out_len, uint32_t *out_status)
{
    (void)ctx;
    if (net_dev_https_get(ipv4, port ? port : 443U, host, path, body, cap, out_len, out_status) != 0)
        return WIN32_ERROR_NOT_READY;
    return WIN32_ERROR_SUCCESS;
}

static uint32_t win32_hook_file_read_at(void *ctx, const char *path, uint64_t offset,
                                        uint8_t *buf, size_t max_bytes, size_t *out_read)
{
    const struct fat32_fs *fs = win32_path_volume(path);
    (void)ctx;
    if (out_read) *out_read = 0U;
    if (!fs) return WIN32_ERROR_FILE_NOT_FOUND;
    const int rc = fat32_read_file_at(fs, path, offset, buf, max_bytes, out_read);
    return win32_fat32_error(rc);
}

static uint32_t win32_hook_obj_open(void *ctx, uint32_t kind, const char *name, uint64_t meta)
{
    (void)ctx;
    native_obj_kind_t nk = NATIVE_OBJ_KIND_FILE;
    if (kind == WIN32_OBJ_DEVICE) nk = NATIVE_OBJ_KIND_DEVICE;
    else if (kind == WIN32_OBJ_CONSOLE) nk = NATIVE_OBJ_KIND_CONSOLE;
    else if (kind == WIN32_OBJ_SOCKET) nk = NATIVE_OBJ_KIND_SOCKET;
    else if (kind == WIN32_OBJ_THREAD) nk = NATIVE_OBJ_KIND_THREAD;
    native_object_t *obj = native_object_alloc(nk, name ? name : "handle");
    if (!obj) return 0U;
    if (nk == NATIVE_OBJ_KIND_FILE) obj->attr.file.size_bytes = meta;
    else if (nk == NATIVE_OBJ_KIND_CONSOLE) obj->attr.console.stream_id = (uint32_t)meta;
    else if (nk == NATIVE_OBJ_KIND_THREAD) obj->attr.thread.tid = (uint32_t)meta;
    return obj->id;
}

static void win32_hook_obj_close(void *ctx, uint32_t obj_id)
{
    (void)ctx;
    if (obj_id == 0U) return;
    native_object_t *obj = native_object_get_by_id(obj_id);
    if (obj) (void)native_object_free(obj);
}

static uint32_t win32_kernel_thread_trampoline(uint64_t entry, uint64_t param)
{
    return (uint32_t)win32_call_guest((const void *)(uintptr_t)entry, param, 0ULL, 0ULL, 0ULL);
}

static uint32_t win32_hook_thread_create(void *ctx, uint64_t entry, uint64_t param,
                                         void *stack_base, size_t stack_bytes, uint32_t *out_tid)
{
    (void)ctx;
    const int rc = kernel_thread_spawn(win32_kernel_thread_trampoline, entry, param,
                                       stack_base, stack_bytes, out_tid);
    return rc == 0 ? WIN32_ERROR_SUCCESS : WIN32_ERROR_NOT_ENOUGH_MEMORY;
}

static uint32_t win32_hook_thread_wait(void *ctx, uint32_t tid, uint32_t timeout_ms, uint32_t *out_exit_code)
{
    (void)ctx;
    const int rc = kernel_thread_join(tid, timeout_ms, out_exit_code);
    if (rc == 0) return WIN32_ERROR_SUCCESS;
    if (rc == 1) return WIN32_WAIT_TIMEOUT;
    return WIN32_ERROR_INVALID_HANDLE;
}

static void win32_hook_thread_yield(void *ctx) { (void)ctx; kernel_thread_yield(); }
static uint32_t win32_hook_thread_current_id(void *ctx) { (void)ctx; return kernel_thread_current_id(); }

static uint32_t win32_hook_thread_exit_code(void *ctx, uint32_t tid, uint32_t *out_code)
{
    (void)ctx;
    return kernel_thread_get_exit_code(tid, out_code) == 0 ? WIN32_ERROR_SUCCESS : WIN32_ERROR_INVALID_HANDLE;
}

static void win32_hook_thread_exit(void *ctx, uint32_t exit_code)
{
    (void)ctx;
    kernel_thread_exit(exit_code);
}

static void run_win32_file(const char *name)
{
    static const win32_platform_hooks_t hooks = {
        .log_text = win32_hook_log,
        .console_write = win32_hook_console,
        .file_read = win32_hook_file_read,
        .fb_fill_rect = win32_hook_fill_rect,
        .fb_blit_pixels = win32_hook_blit_pixels,
        .fb_text_out = win32_hook_text_out,
        .fb_width = win32_hook_fb_w,
        .fb_height = win32_hook_fb_h,
        .poll_input = win32_hook_poll_input,
        .tick_ms = win32_hook_tick_ms,
        .unix_ms = win32_hook_unix_ms,
        .sleep_ms = win32_hook_sleep_ms,
        .console_read = win32_hook_console_read,
        .protect_memory = win32_hook_protect_memory,
        .wait_input = win32_hook_wait_input,
        .file_create = win32_hook_file_create,
        .file_sync = win32_hook_file_sync,
        .file_delete = win32_hook_file_delete,
        .file_write = win32_hook_file_write,
        .text_measure = win32_hook_text_measure,
        .mem_text_out = win32_hook_mem_text_out,
        .fb_restore = win32_hook_fb_restore,
        .fb_read_row = win32_hook_fb_read_row,
        .wait_input_for = win32_hook_wait_input_for,
        .zone_minutes = win32_hook_zone_minutes,
        .path_info = win32_hook_path_info,
        .dir_entry = win32_hook_dir_entry,
        .dir_create = win32_hook_dir_create,
        .drive_mask = win32_hook_drive_mask,
        .mem_info = win32_hook_mem_info,
        .dir_remove = win32_hook_dir_remove,
        .file_move = win32_hook_file_move,
        .net_resolve = win32_hook_net_resolve,
        .net_tcp_open = win32_hook_net_tcp_open,
        .net_tcp_send = win32_hook_net_tcp_send,
        .net_tcp_recv = win32_hook_net_tcp_recv,
        .net_tcp_close = win32_hook_net_tcp_close,
        .net_poll = win32_hook_net_poll,
        .http_get = win32_hook_http_get,
        .https_get = win32_hook_https_get,
        .audio_write = win32_hook_audio_write,
        .audio_set_volume = win32_hook_audio_set_volume,
        .audio_get_volume = win32_hook_audio_get_volume,
        .file_read_at = win32_hook_file_read_at,
        .obj_open = win32_hook_obj_open,
        .obj_close = win32_hook_obj_close,
        .thread_create = win32_hook_thread_create,
        .thread_wait = win32_hook_thread_wait,
        .thread_yield = win32_hook_thread_yield,
        .thread_current_id = win32_hook_thread_current_id,
        .thread_exit_code = win32_hook_thread_exit_code,
        .thread_exit = win32_hook_thread_exit,
    };
    char exe_name[TERM_COLS + 4];
    char path[TERM_COLS + 4];
    size_t size = 0U;
    guest_msg_state.have_position = 0;
    guest_msg_count = guest_msg_next = 0U;
    if (!first_word(name, exe_name, sizeof exe_name) || !exe_name[0]) {
        term_print("usage: win32 <file.exe> [args]");
        return;
    }
    const struct fat32_fs *fs = drive_path(exe_name, path, sizeof path);
    if (!fs) { term_print("that drive has no mounted FAT32 volume"); return; }
    guest_drive = (path[0] && path[1] == ':') ? path[0] : 'D';
    guest_protected_memory = 0;
    kernel_thread_reset();

    /* The program file, and the memory its image, heap, stack and bitmaps
     * come from: up to 32 and 128 MiB, stepping down on smaller machines. */
    unsigned exe_order = 13U, pool_order = 15U;
    u64 exe_phys = 0UL, pool_phys = 0UL;
    while (!(pool_phys = page_alloc(pool_order)) && pool_order > 7U) --pool_order;
    while (!(exe_phys = page_alloc(exe_order)) && exe_order > 4U) --exe_order;
    unsigned backdrop_order = 0U;
    while ((4096UL << backdrop_order) < (usize)SCREEN_W * SCREEN_H * sizeof(u32)) ++backdrop_order;
    const u64 backdrop_phys = page_alloc(backdrop_order);
    guest_backdrop = (u32 *)(usize)backdrop_phys;
    uint64_t exit_code = 0ULL;
    int rc = ERR_OK, ran = 0;
    if (!exe_phys || !pool_phys) {
        term_print("win32: out of memory");
    } else {
        u8 *const exe_bytes = (u8 *)(usize)exe_phys;
        mem_pool_t pool;
        win32_runtime_t rt;
        const int read = fat32_read_file(fs, path, exe_bytes, 4096UL << exe_order, &size);
        if (read != FAT32_OK) {
            term_print(read == FAT32_ERR_TOO_LARGE ? "win32: the program is too large" : "win32: cannot read PE32+ image");
        } else if (mem_pool_init(&pool, (u8 *)(usize)pool_phys, 4096UL << pool_order) != ERR_OK ||
                   win32_runtime_init(&rt, &pool, &hooks, exe_name, name, cpu_sse_enabled()) != ERR_OK ||
                   win32_load_pe_image(&rt, exe_bytes, size) != ERR_OK) {
            term_print("win32: PE32+ load failed");
        } else {
            /* The desktop as it is now, with the command that started this. */
            win32_guest_input_ready();
            guest_line_len = 0;
            guest_output = guest_window = 0;
            draw(&guest);
            for (usize i = 0; guest_backdrop && i < (usize)SCREEN_W * (usize)SCREEN_H; ++i)
                guest_backdrop[i] = OLIVEC_PIXEL(canvas, i % (usize)SCREEN_W, i / (usize)SCREEN_W);
            guest_touched.x0 = guest_touched.x1 = 0;
            rc = win32_run_pe_image(&rt, &exit_code);
            ran = 1;
            if (guest_line_len) guest_line_end();
            win32_guest_input_done();
            win32_hook_fb_restore(NULL, 0, 0, SCREEN_W, SCREEN_H);
        }
    }
    if (backdrop_phys) page_free(backdrop_phys, backdrop_order);
    else draw(&guest);
    guest_backdrop = NULL;
    if (pool_phys) {
        if (guest_protected_memory)
            (void)memory_protect_4k(pool_phys, 1UL << pool_order, 1, 1, 1);
        page_free(pool_phys, pool_order);
    }
    guest_protected_memory = 0;
    kernel_thread_reset();
    guest_drive = 'D';
    if (exe_phys) page_free(exe_phys, exe_order);
    if (!ran) return;
    if (rc != ERR_OK) {
        ++guest_traps;
        record_win32_error_object((u32)exit_code);
    }
    blit_rect(0, 0, SCREEN_W, SCREEN_H);
    char msg[64];
    usize u = append(msg, 0, sizeof msg, rc == ERR_OK ? "win32 exit=" : "win32 trap=");
    append_number(msg, u, sizeof msg, exit_code);
    term_print(msg);
    debug_value(rc == ERR_OK ? "DESKTOP_WIN32_EXIT " : "DESKTOP_WIN32_TRAP ", exit_code);
}

static void document_key(char c)
{
    if (picture.width) return;
    doc_unsaved = 1;
    if (c == '\b') document_backspace(&doc);
    else if (c == '\n') (void)document_insert(&doc, '\n');
    else if (doc_arabic_keys) (void)document_insert_arabic_key(&doc, c);
    else (void)document_insert(&doc, (unsigned char)c);
}

#define NOTICE_TICKS 600U /* six seconds */
static char notice[128];
static u64 notice_end;

static void show_notice(const char *text)
{
    append(notice, 0, sizeof notice, text);
    notice_end = g_ticks + NOTICE_TICKS;
    debug_text("DESKTOP_NOTICE "); debug_line(text);
}

static int notice_shown(void) { return notice_end != 0UL; }

static void empty_document(void)
{
    doc_unsaved = 0;
    doc_whole = 1;
    doc_name[0] = '\0';
    doc_top_line = 0;
    picture.width = picture.height = 0;
    (void)document_load(&doc, (const unsigned char *)"", 0U);
    update_document();
    debug_text("DESKTOP_DOCUMENT_NEW\n");
}

/* Ctrl+N: an empty document without a file. */
static void new_document(void)
{
    static const struct ui_question question = {
        {"Start an empty document?", "بدء مستند فارغ؟"},
        {"The changes that were not saved will be lost.", "ستُفقد التغييرات التي لم تُحفظ."},
        {"Discard changes", "ترك التغييرات"}};
    if (doc_unsaved) ui_ask(&question, empty_document);
    else empty_document();
}

#define NEW_DOCUMENTS 99U

/* Ctrl+S: writes the document to its file, or a new one to D:\DOCn.TXT. A
 * file the window could not hold whole is left alone. */
static void save_document(void)
{
    char path[TERM_COLS + 4];
    char name[DOC_NAME_CHARS];
    int rc = FAT32_ERR_READ_ONLY;
    if (picture.width || !doc_whole) {
        show_notice(ui.rtl ? "لا يمكن حفظ هذا الملف: لم يُقرأ كاملا كنص."
                           : "Not saved: this file was not read whole as text.");
        return;
    }
    if (doc_name[0]) {
        const struct fat32_fs *fs = drive_path(doc_name, path, sizeof path);
        if (fs) rc = fat32_write_file(fs, path, 0U, (const u8 *)doc.text, (size_t)doc.length,
                                      FAT32_WRITE_CREATE | FAT32_WRITE_TRUNC);
    } else {
        for (unsigned n = 1U; n <= NEW_DOCUMENTS; ++n) {
            usize used = append(name, 0, sizeof name, "DOC");
            used = append_number(name, used, sizeof name, n);
            append(name, used, sizeof name, ".TXT");
            const struct fat32_fs *fs = drive_path(name, path, sizeof path);
            if (!fs) break;
            rc = fat32_create_file(fs, path, (const u8 *)doc.text, (size_t)doc.length);
            if (rc != FAT32_ERR_EXISTS) break;
        }
        if (rc == FAT32_OK) append(doc_name, 0, sizeof doc_name, name);
    }
    if (rc == FAT32_OK) {
        doc_unsaved = 0;
        show_notice(ui.rtl ? "حُفظ المستند." : "The document was saved.");
        debug_text("DESKTOP_DOCUMENT_SAVED "); debug_line(path);
    } else {
        show_notice(ui.rtl ? "تعذر حفظ المستند على القرص." : "The disk did not take the document.");
        debug_value("DESKTOP_DOCUMENT_SAVE_ERROR ", (u64)rc);
    }
}

/* Restart and power off. A button always asks first; a typed command asks only
 * when changes would be lost. The disks are written before, and a disk that
 * refuses is a second question. */
static int power_down;

static void power_now(void)
{
    if (!power_down) {
        xhci_stop();
        power_restart();
    }
    power_off();
    show_notice(ui.rtl ? "لم ينطفئ الجهاز. استخدم زر الجهاز."
                       : "The machine did not power off. Use the button on it.");
}

static void power_confirmed(void)
{
    static const struct ui_question question = {
        {"A disk could not be written", "تعذرت كتابة القرص"},
        {"Going on may lose the last files that were saved.", "قد تضيع آخر الملفات المحفوظة إن تابعت."},
        {"Go on", "متابعة"}};
    if (sync_volumes()) power_now();
    else ui_ask(&question, power_now);
}

static void request_power(int off, int typed)
{
#define POWER_NOTHING_LOST {"Files that were saved are written to the disk first.", "تُكتب الملفات المحفوظة على القرص أولا."}
#define POWER_CHANGES_LOST {"Changes that were not saved will be lost.", "توجد تغييرات لم تُحفظ، وستُفقد."}
    static const struct ui_question questions[2][2] = {
        {{{"Restart the machine?", "إعادة تشغيل الجهاز؟"}, POWER_NOTHING_LOST, {"Restart", "إعادة التشغيل"}},
         {{"Restart the machine?", "إعادة تشغيل الجهاز؟"}, POWER_CHANGES_LOST, {"Restart without saving", "إعادة التشغيل بلا حفظ"}}},
        {{{"Power off the machine?", "إيقاف تشغيل الجهاز؟"}, POWER_NOTHING_LOST, {"Power off", "إيقاف التشغيل"}},
         {{"Power off the machine?", "إيقاف تشغيل الجهاز؟"}, POWER_CHANGES_LOST, {"Power off without saving", "إيقاف التشغيل بلا حفظ"}}},
    };
    const int unsaved = doc_unsaved || ui_unsaved();
    if (off && !power_can_off()) {
        show_notice(ui.rtl ? "لا تعطي ACPI طريقة للإيقاف. استخدم زر الجهاز."
                           : "ACPI gives no way to power off. Use the button on the machine.");
        return;
    }
    power_down = off;
    if (typed && !unsaved) power_confirmed();
    else ui_ask(&questions[off][unsaved], power_confirmed);
}

static void set_panel(int value)
{
    if (panel_open == value) return;
    panel_open = value;
    panel_month = 0;
    debug_text(value ? "DESKTOP_PANEL_OPEN\n" : "DESKTOP_PANEL_CLOSE\n");
}

static void set_launcher(int value)
{
    if (value) set_panel(0);
    if (launcher_open == value) return;
    launcher_open = value;
    launcher_query_len = 0;
    launcher_query[0] = '\0';
    launcher_selected = -1;
    audio_dev_play_cue(AUDIO_CUE_MENU);
    debug_text(value ? "DESKTOP_LAUNCHER_OPEN\n" : "DESKTOP_LAUNCHER_CLOSE\n");
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static struct saved_settings current_settings(void)
{
    const struct saved_settings now = {ui.theme == THEME_DARK, ui.rtl != 0, zone_minutes,
                                       (int)audio_dev_volume(), audio_dev_muted()};
    return now;
}

/* Keeps the settings on D: for the next start. settings_kept says how that
 * went, for the terminal and the settings window. */
#define SETTINGS_PATH "D:\\HADEED.CFG"
static int settings_kept = FAT32_OK;

static void save_settings(void)
{
    char text[SETTINGS_CHARS];
    const usize size = settings_format(current_settings(), text);
    const struct fat32_fs *fs = volume_of('D');
    settings_kept = !fs || !fs->write_sector ? FAT32_ERR_READ_ONLY
                    : fat32_write_file(fs, SETTINGS_PATH, 0U, (const u8 *)text, size,
                                       FAT32_WRITE_CREATE | FAT32_WRITE_TRUNC);
    if (settings_kept == FAT32_OK) settings_kept = fat32_sync(fs);
    if (settings_kept == FAT32_OK) debug_text("DESKTOP_SETTINGS saved\n");
    else debug_value("DESKTOP_SETTINGS save failed ", (u64)settings_kept);
}

static void term_settings_note(void)
{
    char out[TERM_COLS + 48];
    if (settings_kept == FAT32_OK) return;
    append(out, append(out, 0, sizeof out, "not kept after a restart: D: "), sizeof out,
           settings_kept == FAT32_ERR_READ_ONLY ? "is not mounted for writing" : fat32_reason(settings_kept));
    term_print(out);
}

/* Before the first frame: what the last run left. */
static void load_settings(void)
{
    static char text[1024];
    size_t size = 0;
    struct saved_settings s = current_settings();
    const struct fat32_fs *fs = volume_of('D');
    const int rc = fs ? fat32_read_file(fs, SETTINGS_PATH, (u8 *)text, sizeof text, &size)
                      : FAT32_ERR_NOT_FOUND;
    if (rc == FAT32_ERR_NOT_FOUND) return;
    if (rc != FAT32_OK) {
        debug_value("DESKTOP_SETTINGS load failed ", (u64)rc);
        return;
    }
    settings_parse(&s, text, size);
    ui.theme = s.dark ? THEME_DARK : THEME_LIGHT;
    ui.rtl = s.arabic;
    zone_minutes = s.zone;
    audio_dev_set_volume((unsigned)s.volume);
    audio_dev_set_muted(s.muted != 0);
    debug_text("DESKTOP_SETTINGS loaded\n");
}

/* The tray, the icons, the launcher and the terminal all change the theme and
 * the language through these two functions. */
static void set_theme(int theme)
{
    if (ui.theme == theme) return;
    ui.theme = theme;
    debug_text(theme == THEME_DARK ? "DESKTOP_THEME dark\n" : "DESKTOP_THEME light\n");
    save_settings();
}

static void set_language(int rtl)
{
    if (ui.rtl == rtl) return;
    ui.rtl = rtl;
    dragging = 0;
    /* Every window, and where each would restore to, changes sides. */
    wm_mirror(&shell_wm);
    /* A closed window is not in the WM: mirror where it will reopen. */
    for (int id = 0; id < WIN_COUNT; ++id) {
        if (window_open(id)) sync_window_bounds(id);
        else if (windows[id].r.w > 0) windows[id].r.x = SCREEN_W - (windows[id].r.x + windows[id].r.w);
    }
    update_document();
    debug_text(rtl ? "DESKTOP_LANG ar\n" : "DESKTOP_LANG en\n");
    save_settings();
}

static void run_action(int action)
{
    switch (action) {
    case ACTION_TERMINAL: open_terminal(); break;
    case ACTION_MEMORY: open_memory(); break;
    case ACTION_DATE: open_terminal(); term_submit("date"); break;
    case ACTION_VERSION: open_terminal(); term_submit("ver"); break;
    case ACTION_THEME: set_theme(ui.theme == THEME_DARK ? THEME_LIGHT : THEME_DARK); break;
    case ACTION_LANGUAGE: set_language(!ui.rtl); break;
    case ACTION_DOCUMENT: open_document(); break;
    case ACTION_FILES: set_files(1); break;
    case ACTION_SETTINGS: set_settings(1); break;
    case ACTION_CALCULATOR: set_ui(WIN_CALCULATOR, 1); break;
    case ACTION_SHEET: set_ui(WIN_SHEET, 1); break;
    case ACTION_DEVICES: set_ui(WIN_DEVICES, 1); break;
    case ACTION_VIEWER: set_ui(WIN_VIEWER, 1); break;
    case ACTION_RESTART: request_power(0, 0); break;
    case ACTION_POWER_OFF: request_power(1, 0); break;
    default: break;
    }
}

static const int launcher_actions[LAUNCHER_ROWS] = {
    ACTION_MEMORY, ACTION_TERMINAL, ACTION_THEME, ACTION_LANGUAGE, ACTION_DOCUMENT,
    ACTION_FILES, ACTION_SETTINGS, ACTION_CALCULATOR, ACTION_SHEET, ACTION_DEVICES,
    ACTION_VIEWER, ACTION_RESTART, ACTION_POWER_OFF,
};

static const char *const launcher_labels[LAUNCHER_ROWS][2] = {
    {"Memory", "الذاكرة"}, {"Terminal", "الطرفية"}, {"Theme", "المظهر"}, {"Language", "اللغة"},
    {"Document", "المستند"}, {"Files", "الملفات"}, {"Settings", "الإعدادات"},
    {"Calculator", "الحاسبة"}, {"Sheet", "الجداول"}, {"Devices", "الأجهزة"},
    {"Viewer", "العارض"}, {"Restart", "إعادة التشغيل"}, {"Power off", "إيقاف التشغيل"},
};

/* Whether a launcher row's English name holds what was typed. */
static int launcher_match(int row)
{
    for (const char *at = launcher_labels[row][0]; *at; ++at) {
        int n = 0;
        while (launcher_query[n] && at[n] && (at[n] | 0x20) == (launcher_query[n] | 0x20)) ++n;
        if (!launcher_query[n]) return 1;
    }
    return 0;
}

static int launcher_usable(int row)
{
    return row >= 0 && row < LAUNCHER_ROWS &&
           (launcher_actions[row] != ACTION_POWER_OFF || power_can_off()) &&
           launcher_match(row);
}

static int launcher_first_match(void)
{
    for (int row = 0; row < LAUNCHER_ROWS; ++row)
        if (launcher_usable(row)) return row;
    return -1;
}

static int launcher_last_match(void)
{
    for (int row = LAUNCHER_ROWS - 1; row >= 0; --row)
        if (launcher_usable(row)) return row;
    return -1;
}

static void launcher_step(int dir)
{
    int start = launcher_selected;
    if (start < 0 || start >= LAUNCHER_ROWS)
        start = dir > 0 ? LAUNCHER_ROWS - 1 : 0;
    for (int i = 1; i <= LAUNCHER_ROWS; ++i) {
        const int row = (start + dir * i + LAUNCHER_ROWS) % LAUNCHER_ROWS;
        if (launcher_usable(row)) {
            launcher_selected = row;
            debug_value("DESKTOP_LAUNCHER_SELECT ", (u64)row);
            return;
        }
    }
    launcher_selected = -1;
}

static int launcher_active_row(void)
{
    if (launcher_selected >= 0 && launcher_usable(launcher_selected)) return launcher_selected;
    return launcher_query_len ? launcher_first_match() : -1;
}

static void launcher_key(char c)
{
    if (c == '\b') {
        if (launcher_query_len) launcher_query[--launcher_query_len] = '\0';
        launcher_selected = launcher_query_len ? launcher_first_match() : -1;
    } else if (c == '\n') {
        const int row = launcher_active_row();
        if (row < 0) return;
        set_launcher(0);
        run_action(launcher_actions[row]);
        return;
    } else if (launcher_query_len + 1 < (int)sizeof launcher_query) {
        launcher_query[launcher_query_len++] = c;
        launcher_query[launcher_query_len] = '\0';
        launcher_selected = launcher_first_match();
    }
    debug_text("DESKTOP_LAUNCHER_QUERY "); debug_line(launcher_query);
}

static int window_action(int id)
{
    static const unsigned char map[WIN_COUNT] = {
        [WIN_MEMORY] = ACTION_MEMORY,         [WIN_TERMINAL] = ACTION_TERMINAL,
        [WIN_DOCUMENT] = ACTION_DOCUMENT,     [WIN_SETTINGS] = ACTION_SETTINGS,
        [WIN_FILES] = ACTION_FILES,           [WIN_CALCULATOR] = ACTION_CALCULATOR,
        [WIN_SHEET] = ACTION_SHEET,           [WIN_DEVICES] = ACTION_DEVICES,
        [WIN_VIEWER] = ACTION_VIEWER,
    };
    return id >= 0 && id < WIN_COUNT ? (int)map[id] : -1;
}

static const char *action_label(int action)
{
    if (action == ACTION_DATE) return tr("Date", "التاريخ");
    if (action == ACTION_VERSION) return tr("Version", "الإصدار");
    for (int row = 0; row < LAUNCHER_ROWS; ++row)
        if (launcher_actions[row] == action) return launcher_labels[row][ui.rtl];
    return "";
}

static struct box memory_rect(void) { return windows[WIN_MEMORY].r; }
static struct box terminal_rect(void) { return windows[WIN_TERMINAL].r; }
static struct box document_rect(void) { return windows[WIN_DOCUMENT].r; }

static void close_window(int id)
{
    switch (id) {
    case WIN_MEMORY: set_window(0); break;
    case WIN_TERMINAL: set_terminal(0); break;
    case WIN_DOCUMENT: set_document(0); break;
    case WIN_SETTINGS: set_settings(0); break;
    case WIN_FILES: set_files(0); break;
    default: if (is_ui(id)) set_ui(id, 0); break;
    }
}

/* Lays out one line of the document for drawing and for placing the caret. */
static const struct text_line *document_line(int index)
{
    static struct text_line line;
    static char part[DOCUMENT_LINE_BYTES + 1];
    const struct document_line *l = &doc.line[index];
    const int n = l->end - l->start;
    for (int i = 0; i < n; ++i) part[i] = doc.text[l->start + i];
    part[n] = '\0';
    if (text_layout(&face_ui, part, l->right_to_left ? TEXT_RTL : TEXT_LTR, &line))
        fail("text_layout");
    return &line;
}

static int document_line_x(int index, const struct text_line *line)
{
    const struct box r = document_rect();
    return doc.line[index].right_to_left ? r.x + r.w - DOC_INSET - line->width : r.x + DOC_INSET;
}

/* Puts the caret at the gap between characters that is nearest to the click. */
static void click_document(int x, int y)
{
    const struct box r = document_rect();
    if (box_has(document_keys_box(r, ui.rtl), x, y)) {
        set_document_keys(!doc_arabic_keys);
        return;
    }
    const int row = (y - r.y - TITLE_H - DOC_PAD) / DOC_LINE_H;
    if (picture.width || y < r.y + TITLE_H + DOC_PAD || row >= doc_rows()) return;
    int index = doc_top_line + row;
    if (index >= doc.line_count) index = doc.line_count - 1;
    const struct text_line *line = document_line(index);
    const int left = document_line_x(index, line);
    int nearest = SCREEN_W * 2;
    doc.cursor = doc.line[index].start;
    const int codes = document_codes(&doc, doc.line[index].start, doc.line[index].end);
    const int wrapped = index + 1 < doc.line_count &&
                        doc.line[index + 1].start == doc.line[index].end;
    int at = doc.cursor;
    for (int i = 0; i + wrapped <= codes; ++i) {
        int distance = left + text_caret_x(line, i) - x;
        if (distance < 0) distance = -distance;
        if (distance < nearest) { nearest = distance; at = doc.cursor; }
        document_step(&doc, 1);
    }
    doc.cursor = at;
    debug_value("DESKTOP_DOCUMENT_CURSOR ", (u64)doc.cursor);
}

/* The settings window: every row reads the live subsystem when drawn. */
static void set_settings(int value)
{
    if (!show_window(WIN_SETTINGS, value)) return;
    debug_text(value ? "DESKTOP_SETTINGS_OPEN\n" : "DESKTOP_SETTINGS_CLOSE\n");
}

/* The files window lists one directory of C: or D:. A directory longer than
 * FILES_MAX shows its first FILES_MAX entries and says how many it left out. */
#define FILES_MAX 128
#define FILES_PATH_CHARS TERM_COLS
static struct {
    char name[FAT32_MAX_NAME];
    u8 directory;
    u32 size;
} files_entry[FILES_MAX];
static int files_count, files_skipped, files_failed, files_loaded;
static char files_path[FILES_PATH_CHARS + 1] = "D:\\";

static int files_entry_cb(const struct fat32_dirent *entry, void *user)
{
    (void)user;
    if (entry->attr & FAT32_ATTR_VOLUME_ID) return 0;
    if (str_eq(entry->name, ".") || str_eq(entry->name, "..")) return 0;
    if (files_count == FILES_MAX) { ++files_skipped; return 0; }
    append(files_entry[files_count].name, 0, FAT32_MAX_NAME, entry->name);
    files_entry[files_count].directory = (entry->attr & FAT32_ATTR_DIRECTORY) != 0;
    files_entry[files_count].size = entry->size;
    ++files_count;
    return 0;
}

static void files_load(void)
{
    files_count = files_skipped = 0;
    files_loaded = 1;
    const struct fat32_fs *fs = volume_of(files_path[0]);
    files_failed = !fs || fat32_list_dir(fs, files_path, files_entry_cb, 0) != FAT32_OK;
    debug_text("DESKTOP_FILES_LIST ");
    debug_text(files_path);
    debug_value(files_failed ? " failed entries=" : " entries=", (u64)files_count);
}

static void files_open_drive(char letter)
{
    const char root[4] = {letter, ':', '\\', '\0'};
    append(files_path, 0, sizeof files_path, root);
    files_load();
}

/* "D:\SUB\INNER\" becomes "D:\SUB\"; a drive root stays. */
static void files_up(void)
{
    usize n = 0;
    while (files_path[n]) ++n;
    if (n <= 3) return;
    n -= 1; /* the trailing separator */
    while (n > 3 && files_path[n - 1] != '\\') --n;
    files_path[n] = '\0';
    files_load();
}

static int has_extension(const char *name, const char *upper)
{
    usize n = 0, k = 0;
    while (name[n]) ++n;
    while (upper[k]) ++k;
    if (n < k) return 0;
    for (usize i = 0; i < k; ++i) {
        char c = name[n - k + i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c != upper[i]) return 0;
    }
    return 1;
}

/* A directory opens in place; a program runs; anything else opens in the
 * document window, which decides between a picture and a text. */
static char wanted_program[FILES_PATH_CHARS + 1];
static void run_wanted_program(void)
{
    open_terminal();
    run_win32_file(wanted_program);
}

static void files_activate(int index)
{
    static const struct ui_question question = {
        {"Run this program?", "تشغيل هذا البرنامج؟"},
        {"Run only programs that you trust.", "شغّل فقط ما تثق به من البرامج."}, {"Run", "تشغيل"}};
    if (index < 0 || index >= files_count) return;
    char path[FILES_PATH_CHARS + 1];
    usize used = append(path, 0, sizeof path, files_path);
    used = append(path, used, sizeof path, files_entry[index].name);
    if (files_entry[index].directory) used = append(path, used, sizeof path, "\\");
    if (used >= FILES_PATH_CHARS) {
        debug_text("DESKTOP_FILES_PATH_TOO_LONG\n");
        return;
    }
    if (files_entry[index].directory) {
        append(files_path, 0, sizeof files_path, path);
        files_load();
    } else if (has_extension(path, ".EXE")) {
        append(wanted_program, 0, sizeof wanted_program, path);
        ui_ask(&question, run_wanted_program);
    } else {
        open_file(path);
    }
}

static void set_files(int value)
{
    if (!show_window(WIN_FILES, value)) return;
    if (value && !files_loaded) files_open_drive(disk_ready || !disk_c_ready ? 'D' : 'C');
    debug_text(value ? "DESKTOP_FILES_OPEN\n" : "DESKTOP_FILES_CLOSE\n");
}

/* What the last repair found and did, for the settings window and repair. */
enum repair_network { REPAIR_NO_CARD, REPAIR_NO_LINK, REPAIR_ANSWERS, REPAIR_LEASED, REPAIR_NO_LEASE };
static struct { int done, volumes, added, dropped, unwritten; enum repair_network network; } repaired;

static int count_entry(const struct fat32_dirent *entry, void *user)
{
    (void)entry;
    ++*(u32 *)user;
    return 0;
}

/* A volume whose root cannot be read is let go, so that it is mounted anew. */
static int volume_lost(const struct fat32_fs *fs, const char *root, int *ready)
{
    u32 entries = 0;
    if (!*ready || fat32_list_dir(fs, root, count_entry, &entries) == FAT32_OK) return 0;
    *ready = 0;
    return 1;
}

/* Repair: reads every mounted volume and mounts anew one that fails, mounts
 * any that is missing, writes out what the disks still hold in their caches,
 * and leases an address when the card has none or its gateway is silent. */
static void repair_system(void)
{
    const net_iface_t *nif = net_dev_iface();
    repaired.dropped = volume_lost(&disk, "D:\\", &disk_ready) + volume_lost(&disk_c, "C:\\", &disk_c_ready);
    const int before = disk_ready + disk_c_ready;
    mount_volumes();
    sync_volume_objects();
    repaired.volumes = disk_ready + disk_c_ready;
    repaired.added = repaired.volumes - before;
    repaired.unwritten = !sync_volumes();
    if (!nif) repaired.network = REPAIR_NO_CARD;
    else if (!nif->link_up) repaired.network = REPAIR_NO_LINK;
    else if (nif->ip && nif->gateway && net_dev_ping(nif->gateway, 1U, 1000U) >= 0)
        repaired.network = REPAIR_ANSWERS;
    else repaired.network = net_dev_dhcp() == 0 ? REPAIR_LEASED : REPAIR_NO_LEASE;
    repaired.done = 1;
    if (window_open(WIN_FILES) && (repaired.added || repaired.dropped)) files_load();
    static const char *const network[] = {"no_card", "no_link", "answers", "leased", "no_lease"};
    debug_text("DESKTOP_REPAIR volumes="); debug_number((u64)repaired.volumes);
    debug_text(" added="); debug_number((u64)repaired.added);
    debug_text(" dropped="); debug_number((u64)repaired.dropped);
    debug_text(repaired.unwritten ? " sync=failed network=" : " sync=ok network=");
    debug_line(network[repaired.network]);
}

static const char *repair_network_text(void)
{
    static const char *const text[][2] = {
        {"no network card", "لا بطاقة شبكة"}, {"cable unplugged", "الكابل غير موصول"},
        {"network answers", "الشبكة تجيب"},          {"address leased", "تم الحصول على عنوان"},
        {"no DHCP server", "لا يوجد خادم DHCP"},
    };
    return tr(text[repaired.network][0], text[repaired.network][1]);
}

static usize repair_text(char *out, usize size)
{
    usize used = 0;
    if (repaired.unwritten || repaired.dropped > repaired.added)
        used = append(out, 0, size, tr("Disk failed", "تعطل قرص"));
    else if (!repaired.volumes)
        used = append(out, 0, size, tr("No disk", "لا قرص"));
    else {
        used = append(out, 0, size, repaired.added ? tr("Mounted: ", "تم وصل: ") : tr("Disks read: ", "أقراص مقروءة: "));
        used = append_number(out, used, size, (u64)(repaired.added ? repaired.added : repaired.volumes));
    }
    used = append(out, used, size, tr(", ", "، "));
    return append(out, used, size, repair_network_text());
}

/* repair: the same work, with its result in the terminal, in English. */
static void term_repair(void)
{
    char out[TERM_COLS + 48];
    const int rtl = ui.rtl;
    term_print("repair: reading the volumes, asking the network...");
    repair_system();
    ui.rtl = 0;
    (void)repair_text(out, sizeof out);
    ui.rtl = rtl;
    term_print(out);
}

enum settings_row {
    SET_ROW_THEME, SET_ROW_LANGUAGE, SET_ROW_NETWORK, SET_ROW_WIFI,
    SET_ROW_BLUETOOTH, SET_ROW_STORAGE, SET_ROW_SOUND, SET_ROW_HEALTH
};
#define SET_ROWS (SET_ROW_HEALTH + 1)

static void press_settings(unsigned row)
{
    if (row == SET_ROW_THEME) set_theme(ui.theme == THEME_DARK ? THEME_LIGHT : THEME_DARK);
    else if (row == SET_ROW_LANGUAGE) set_language(!ui.rtl);
    else if (row == SET_ROW_SOUND) {
        audio_dev_set_muted(!audio_dev_muted());
        debug_text(audio_dev_muted() ? "DESKTOP_SOUND muted\n" : "DESKTOP_SOUND on\n");
        save_settings();
    } else if (row == SET_ROW_HEALTH) repair_system();
}

/* A click inside an open window: close it, start a drag, or only raise it. */
static void click_window(int id, int x, int y)
{
    const struct box r = windows[id].r;
    (void)wm_focus(&shell_wm, (uint32_t)id);
    if (box_has(window_close_box(r, ui.rtl), x, y)) {
        if (id == WIN_MEMORY) debug_text("DESKTOP_CLOSE_CLICK\n");
        close_window(id);
    } else if (box_has(window_button_box(r, WINDOW_MAXIMIZE, ui.rtl), x, y)) {
        if (window_mode(id) == WM_MAXIMIZED) restore_window(id);
        else maximize_window(id);
    } else if (box_has(window_button_box(r, WINDOW_MINIMIZE, ui.rtl), x, y)) {
        minimize_window(id);
    } else if (y < r.y + TITLE_H) {
        const int near = x - title_click_x <= DOUBLE_CLICK_SLOP && title_click_x - x <= DOUBLE_CLICK_SLOP &&
                         y - title_click_y <= DOUBLE_CLICK_SLOP && title_click_y - y <= DOUBLE_CLICK_SLOP;
        if (title_click_window == id && near && g_ticks - title_click_tick <= DOUBLE_CLICK_TICKS) {
            title_click_window = WIN_NONE;
            if (window_mode(id) == WM_MAXIMIZED) restore_window(id);
            else maximize_window(id);
            return;
        }
        title_click_window = id;
        title_click_tick = g_ticks;
        title_click_x = x;
        title_click_y = y;
        /* A maximized window fills the workspace and does not move. */
        if (window_mode(id) != WM_NORMAL) return;
        dragging = 1;
        drag_window = id;
        drag_dx = x - r.x;
        drag_dy = y - r.y;
    } else if (id == WIN_DOCUMENT) click_document(x, y);
    else if (is_ui(id)) ui_click(ui_of(id), ui_area(id), x, y, ui.rtl);
}

/* Memory and Terminal keep their tabs; another window has one while open. */
static int has_tab(int id) { return id == WIN_MEMORY || id == WIN_TERMINAL || window_open(id); }

static struct box tab_box(int id)
{
    int count = 0, before = 0;
    for (int k = 0; k < WIN_COUNT; ++k) {
        if (!has_tab(k)) continue;
        before += k < id;
        ++count;
    }
    return layout_tab(before, count, SCREEN_W, SCREEN_H, ui.rtl);
}

/* The window whose tab is at a point, or WIN_NONE. */
static int tab_at(int x, int y)
{
    for (int id = 0; id < WIN_COUNT; ++id)
        if (has_tab(id) && box_has(tab_box(id), x, y)) return id;
    return WIN_NONE;
}

static void open_window(int id)
{
    switch (id) {
    case WIN_MEMORY: open_memory(); break;
    case WIN_TERMINAL: open_terminal(); break;
    case WIN_DOCUMENT: open_document(); break;
    case WIN_SETTINGS: set_settings(1); break;
    case WIN_FILES: set_files(1); break;
    default: if (is_ui(id)) set_ui(id, 1); break;
    }
}

/* The menu of a taskbar tab: open or restore, maximize, minimize, close. */
enum tab_menu_row { TAB_SHOW, TAB_MAXIMIZE, TAB_MINIMIZE, TAB_CLOSE };
_Static_assert(TAB_CLOSE + 1 == TAB_MENU_ROWS, "one tab menu row per command");
static int tab_menu = WIN_NONE;

static struct box tab_menu_box(void)
{
    return layout_tab_menu(tab_box(tab_menu), SCREEN_H, ui.rtl);
}

static int tab_menu_usable(int row)
{
    const int mode = window_mode(tab_menu);
    if (row == TAB_SHOW) return mode != WM_NORMAL;
    if (row == TAB_MAXIMIZE) return mode == WM_NORMAL;
    if (row == TAB_MINIMIZE) return mode == WM_NORMAL || mode == WM_MAXIMIZED;
    return mode >= 0;
}

static void set_tab_menu(int id)
{
    if (tab_menu == id) return;
    tab_menu = id;
    if (id == WIN_NONE) debug_text("DESKTOP_TAB_MENU_CLOSE\n");
    else {
        set_launcher(0);
        set_panel(0);
        debug_value("DESKTOP_TAB_MENU ", (u64)id);
    }
}

static void run_tab_menu(int id, int row)
{
    if (row == TAB_MAXIMIZE) maximize_window(id);
    else if (row == TAB_MINIMIZE) minimize_window(id);
    else if (row == TAB_CLOSE) close_window(id);
    else if (window_open(id)) restore_window(id);
    else open_window(id);
}

/* GUI+Left and GUI+Right: the window at that edge of the screen, its size
 * kept, since the windows are drawn for one size. */
static void move_to_edge(int id, int right)
{
    struct wm_rect r;
    if (id == WIN_NONE) return;
    if (window_mode(id) == WM_MAXIMIZED) restore_window(id);
    if (wm_bounds(&shell_wm, (uint32_t)id, &r) != 0) return;
    r.x = right ? SCREEN_W - r.w : 0;
    if (wm_move(&shell_wm, (uint32_t)id, r) != 0) return;
    sync_window_bounds(id);
    dragging = 0;
    debug_value(right ? "DESKTOP_WINDOW_RIGHT " : "DESKTOP_WINDOW_LEFT ", (u64)id);
}

static void toggle_mic(void)
{
    if (!audio_dev_has_capture()) {
        debug_text("DESKTOP_MIC unavailable\n");
        audio_dev_play_cue(AUDIO_CUE_ERROR);
        show_notice(ui.rtl ? "لا يوجد جهاز التقاط صوت" : "No microphone capture device");
        return;
    }
    const int want = !audio_dev_mic_enabled();
    if (audio_dev_set_mic(want) != 0) {
        debug_text("DESKTOP_MIC failed\n");
        audio_dev_play_cue(AUDIO_CUE_ERROR);
        show_notice(ui.rtl ? "تعذر تشغيل الميكروفون" : "Could not start microphone");
        return;
    }
    debug_text(want ? "DESKTOP_MIC on\n" : "DESKTOP_MIC off\n");
}

static void click_taskbar(int x, int y)
{
    const int id = tab_at(x, y);
    if (id != WIN_NONE) {
        if (id == WIN_MEMORY) debug_text("DESKTOP_TASKBAR_CLICK\n");
        if (top_window() == id) close_window(id);
        else open_window(id);
    } else if (box_has(task_box(TASK_MIC, ui.rtl), x, y)) {
        toggle_mic();
    } else if (box_has(task_box(TASK_THEME, ui.rtl), x, y)) {
        run_action(ACTION_THEME);
    } else if (box_has(task_box(TASK_LANGUAGE, ui.rtl), x, y)) {
        run_action(ACTION_LANGUAGE);
    }
}

#define VOLUME_STEP 10U
#define PANEL_MONTHS_MAX 120 /* ten years either way */

static void click_panel(struct box panel, int x, int y)
{
    for (int after = 0; after < 2; ++after)
        if (box_has(panel_month_box(panel, after, ui.rtl), x, y)) {
            panel_month = clamp(panel_month + (after ? 1 : -1), -PANEL_MONTHS_MAX, PANEL_MONTHS_MAX);
            debug_text(after ? "DESKTOP_PANEL_MONTH next\n" : "DESKTOP_PANEL_MONTH previous\n");
        }
    if (audio_dev_backend() != AUDIO_BACKEND_SILENT) {
        const unsigned volume = audio_dev_volume();
        const bool muted = audio_dev_muted();
        if (box_has(panel_sound_box(panel, 0, ui.rtl), x, y))
            audio_dev_set_volume(volume > VOLUME_STEP ? volume - VOLUME_STEP : 0U);
        else if (box_has(panel_sound_box(panel, 1, ui.rtl), x, y))
            audio_dev_set_volume(volume + VOLUME_STEP < 100U ? volume + VOLUME_STEP : 100U);
        else if (box_has(panel_sound_box(panel, 2, ui.rtl), x, y)) {
            audio_dev_set_muted(!muted);
            debug_text(audio_dev_muted() ? "DESKTOP_SOUND muted\n" : "DESKTOP_SOUND on\n");
        }
        if (volume != audio_dev_volume()) debug_value("DESKTOP_VOLUME ", audio_dev_volume());
        if (volume != audio_dev_volume() || muted != audio_dev_muted()) save_settings();
    }
    if (audio_dev_has_capture()) {
        if (box_has(panel_mic_box(panel, 0, ui.rtl), x, y)) {
            audio_dev_set_mic_monitor(!audio_dev_mic_monitor());
            debug_text(audio_dev_mic_monitor() ? "DESKTOP_MIC_MON on\n" : "DESKTOP_MIC_MON off\n");
        } else if (box_has(panel_mic_box(panel, 1, ui.rtl), x, y)) {
            toggle_mic();
        }
    }
    if (box_has(panel_power_box(panel, 0, ui.rtl), x, y)) request_power(0, 0);
    if (box_has(panel_power_box(panel, 1, ui.rtl), x, y)) request_power(1, 0);
}

/* Minimizes every window, or brings all back when none is showing. */
static void show_desktop(void)
{
    const int hide = top_window() != WIN_NONE;
    for (int id = 0; id < WIN_COUNT; ++id) {
        if (hide) minimize_window(id);
        else if (window_open(id)) restore_window(id);
    }
    debug_text("DESKTOP_SHOW_DESKTOP\n");
}

/* Hit-testing runs from the top of the Z order down: launcher, clock panel,
 * taskbar, windows, desktop icons. */
static void click(int x, int y)
{
    if (tab_menu != WIN_NONE) {
        const int id = tab_menu;
        const struct box menu = tab_menu_box();
        for (int row = 0; row < TAB_MENU_ROWS; ++row)
            if (box_has(tab_menu_row_box(menu, row), x, y) && tab_menu_usable(row)) {
                set_tab_menu(WIN_NONE);
                run_tab_menu(id, row);
                return;
            }
        if (box_has(menu, x, y)) return;
        set_tab_menu(WIN_NONE);
    }
    if (box_has(task_box(TASK_CLOCK, ui.rtl), x, y)) {
        const int open = !panel_open;
        set_launcher(0);
        set_panel(open);
        return;
    }
    if (panel_open) {
        const struct box panel = layout_panel(SCREEN_W, SCREEN_H, ui.rtl);
        if (box_has(panel, x, y)) {
            click_panel(panel, x, y);
            return;
        }
        set_panel(0);
    }
    if (box_has(task_box(TASK_START, ui.rtl), x, y)) {
        set_launcher(!launcher_open);
        return;
    }
    if (launcher_open) {
        const int inside = box_has(layout_launcher_menu(SCREEN_W, SCREEN_H, ui.rtl), x, y);
        for (int row = 0; row < LAUNCHER_ROWS; ++row)
            if (box_has(launcher_row_box(row, ui.rtl), x, y)) {
                set_launcher(0);
                run_action(launcher_actions[row]);
                return;
            }
        if (inside) return;
        set_launcher(0);
    }
    if (y >= TASK_Y) {
        click_taskbar(x, y);
        return;
    }
    for (uint32_t i = shell_wm.count; i--;) {
        const int id = stacked_window(i);
        if (window_visible(id) && box_has(windows[id].r, x, y)) {
            click_window(id, x, y);
            return;
        }
    }
    for (int action = 0; action < ICON_COUNT; ++action)
        if (box_has(icon_tile_box(action, ui.rtl), x, y)) {
            run_action(action);
            return;
        }
}

#define PAL (&palette[ui.theme])
#define UI_BASELINE 21
#define LAUNCHER_BASELINE 22
#define STAMP_BASELINE 13
#define MIB (1024UL * 1024UL)
#define UTF8_LRI "\xe2\x81\xa6"
#define UTF8_PDI "\xe2\x81\xa9"
#define CARET_W 9
#define CARET_H 16
#define CARET_ASCENT 13

static const char *tr(const char *english, const char *arabic)
{
    return ui.rtl ? arabic : english;
}

/* Text that starts at the leading edge of b: left in English, right in Arabic. */
static void text_leading(struct box b, int inset, int baseline, const char *utf8, u32 color)
{
    if (ui.rtl) write_text(&face_ui, b.x + b.w - inset, baseline, ALIGN_RIGHT, utf8, color);
    else write_text(&face_ui, b.x + inset, baseline, ALIGN_LEFT, utf8, color);
}

static void text_centered(struct box b, int baseline, const char *utf8, u32 color)
{
    write_text(&face_ui, b.x + b.w / 2, baseline, ALIGN_CENTER, utf8, color);
}

/* The wallpaper is a flat grid every GRID_PITCH pixels, so it has two kinds
 * of row: a grid line, and background crossed by the vertical lines. Both are
 * rasterized once per theme and copied into each frame. */
static u32 wallpaper_line_row[MAX_SCREEN_W], wallpaper_plain_row[MAX_SCREEN_W];
static int wallpaper_theme = -1;

static void draw_background(void)
{
    if (wallpaper_theme != ui.theme) {
        for (int x = 0; x < SCREEN_W; ++x) {
            wallpaper_line_row[x] = PAL->grid;
            wallpaper_plain_row[x] = x % GRID_PITCH == 0 ? PAL->grid : PAL->bg_desktop;
        }
        wallpaper_theme = ui.theme;
    }
    const int x0 = theme_clip_x0(), x1 = theme_clip_x1(canvas);
    const int y1 = theme_clip_y1(canvas) < TASK_Y ? theme_clip_y1(canvas) : TASK_Y;
    for (int y = theme_clip_y0(); y < y1; ++y) {
        const u32 *row = y % GRID_PITCH == 0 ? wallpaper_line_row : wallpaper_plain_row;
        for (int x = x0; x < x1; ++x) OLIVEC_PIXEL(canvas, x, y) = row[x];
    }
}

/* The mark of a titlebar button, drawn with crisp integer pixels:
 * diagonal X for close, bottom bar for minimize, framed titlebar square
 * for maximize, and overlapping twin squares for restore. */
static void draw_window_button(int id, int button, struct box b, int active, int hover)
{
    const struct box square = {b.x + 6, b.y + 6, 10, 10};
    const u32 ink = button == WINDOW_CLOSE && hover ? THEME_RGB(255U, 255U, 255U)
                  : active ? PAL->text_primary : PAL->text_muted;
    if (button == WINDOW_CLOSE) {
        for (int i = 0; i < 8; ++i) {
            fill(canvas, (struct box){b.x + 7 + i, b.y + 7 + i, 2, 1}, ink);
            fill(canvas, (struct box){b.x + 14 - i, b.y + 7 + i, 2, 1}, ink);
        }
    } else if (button == WINDOW_MINIMIZE) {
        fill(canvas, (struct box){square.x, square.y + 8, 10, 2}, ink);
    } else if (window_mode(id) == WM_MAXIMIZED) {
        frame(canvas, (struct box){square.x + 2, square.y, 8, 8}, ink);
        fill(canvas, (struct box){square.x + 2, square.y, 8, 2}, ink);
        frame(canvas, (struct box){square.x, square.y + 2, 8, 8}, ink);
        fill(canvas, (struct box){square.x, square.y + 2, 8, 2}, ink);
    } else {
        frame(canvas, square, ink);
        fill(canvas, (struct box){square.x, square.y, 10, 2}, ink);
    }
}

static void draw_window_frame(int id, const char *title, const struct desktop_input *input)
{
    const struct box r = windows[id].r;
    const struct box title_bar = window_title_box(r);
    const int active = top_window() == id;
    const int act = window_action(id);
    const u32 title_bg = active ? PAL->accent : PAL->bg_panel;
    const u32 title_ink = active ? PAL->accent_text : PAL->text_muted;
    const u32 close_hover = THEME_RGB(196U, 43U, 28U);
    fill(canvas, r, PAL->bg_surface);
    frame(canvas, r, PAL->border_control);
    fill(canvas, title_bar, title_bg);
    if (!active)
        fill(canvas, (struct box){r.x + 1, r.y + TITLE_H - 1, r.w - 2, 1}, PAL->border_subtle);
    for (int button = 0; button < WINDOW_BUTTONS; ++button) {
        const struct box b = window_button_box(r, button, ui.rtl);
        const int hover = box_has(b, input->x, input->y);
        if (button == WINDOW_CLOSE && hover) {
            fill(canvas, b, close_hover);
            frame(canvas, b, close_hover);
        } else {
            fill(canvas, b, hover ? PAL->bg_surface : PAL->bg_panel);
            frame(canvas, b, PAL->border_control);
            if (hover)
                bevel_sunken(canvas, (struct box){b.x + 1, b.y + 1, b.w - 2, b.h - 2},
                             PAL->border_subtle, PAL->bg_surface);
            else
                bevel_raised(canvas, (struct box){b.x + 1, b.y + 1, b.w - 2, b.h - 2},
                             PAL->bg_surface, PAL->border_subtle);
        }
        draw_window_button(id, button, b, active, hover);
    }
    if (act >= 0) {
        const int ix = ui.rtl ? r.x + r.w - TEXT_INSET - TITLE_ICON : r.x + TEXT_INSET;
        const int iy = r.y + (TITLE_H - TITLE_ICON) / 2;
        icon_draw_at(canvas, act, ix, iy, TITLE_ICON, title_ink);
    }
    text_leading(r, act >= 0 ? TEXT_INSET + TITLE_ICON + 6 : TEXT_INSET,
                 r.y + UI_BASELINE, title, title_ink);
}

static int mono_width(const char *ascii)
{
    static struct text_line line;
    if (!*ascii) return 0;
    if (text_layout(&face_mono, ascii, TEXT_LTR, &line)) fail("text_layout");
    return line.width;
}

/* The terminal is left to right in both languages. */
static void draw_terminal(const struct desktop_input *input)
{
    const struct box r = terminal_rect();
    draw_window_frame(WIN_TERMINAL, tr("Terminal", "الطرفية"), input);
    fill(canvas, (struct box){r.x + 1, r.y + TITLE_H, r.w - 2, r.h - TITLE_H - 1}, PAL->term_bg);
    const int left = r.x + TEXT_INSET;
    int baseline = r.y + TERM_FIRST_BASELINE;
    /* A window that grew may show the oldest line already. */
    const int rows = term_rows(), last = term_count - rows - term_back, first = last > 0 ? last : 0;
    for (int i = first; i < term_count && i < first + rows; ++i, baseline += TERM_LINE)
        if (term_lines[i][0]) {
            const u32 color = after_word(term_lines[i], "hadeed>") ? PAL->term_prompt : PAL->term_fg;
            if (term_is_ascii(term_lines[i]))
                term_text(&face_mono, left, baseline, ALIGN_LEFT, TEXT_LTR, term_lines[i], color);
            else if (term_starts_rtl(term_lines[i])) /* an Arabic line reads from the right edge */
                term_text(&face_ui, r.x + r.w - TEXT_INSET, baseline, ALIGN_RIGHT, TEXT_AUTO,
                          term_lines[i], color);
            else
                term_text(&face_ui, left, baseline, ALIGN_LEFT, TEXT_AUTO, term_lines[i], color);
        }
    write_text_in(&face_mono, left, baseline, ALIGN_LEFT, TEXT_LTR, "hadeed>", PAL->term_prompt);
    const int input_x = left + mono_width("hadeed> ");
    /* A line longer than the window scrolls sideways to keep the caret in it. */
    const int columns = TERM_COLS - 8;
    const int shift = term_edit.caret >= columns ? term_edit.caret - columns + 1 : 0;
    char shown[TERM_COLS + 1];
    append(shown, 0, (usize)columns + 1U, term_edit.text + shift);
    if (shown[0])
        write_text_in(&face_mono, input_x, baseline, ALIGN_LEFT, TEXT_LTR, shown, PAL->term_fg);
    if (top_window() == WIN_TERMINAL && (g_ticks / 50UL) % 2UL == 0UL) {
        shown[term_edit.caret - shift] = '\0';
        /* A block after the text, a bar between two characters. */
        fill(canvas, (struct box){input_x + mono_width(shown), baseline - CARET_ASCENT,
                                  term_edit.caret == term_edit.length ? CARET_W : 2, CARET_H},
             PAL->term_fg);
    }
}

static void draw_picture(struct box body)
{
    const int x0 = body.x + (body.w - (int)picture.width) / 2;
    const int y0 = body.y + (body.h - (int)picture.height) / 2;
    for (int y = 0; y < (int)picture.height; ++y)
        for (int x = 0; x < (int)picture.width; ++x) {
            const u32 color = picture_pixels[y * PICTURE_W + x];
            put(canvas, x0 + x, y0 + y, color, channel(color, 3U));
        }
}

/* Document text comes from the user: characters outside the face show as "?". */
static void draw_document(const struct desktop_input *input)
{
    const struct box r = document_rect();
    const int active = top_window() == WIN_DOCUMENT;
    draw_window_frame(WIN_DOCUMENT, tr("Document", "المستند"), input);
    const struct box footer = {r.x + 1, r.y + r.h - DOC_FOOTER_H - 1, r.w - 2, DOC_FOOTER_H};
    fill(canvas, footer, PAL->bg_panel);
    fill(canvas, (struct box){footer.x, footer.y, footer.w, 1}, PAL->border_subtle);

    char status[128];
    usize used = append(status, 0, sizeof status, UTF8_LRI);
    if (doc_name[0]) {
        used = append(status, used, sizeof status, doc_name);
        used = append(status, used, sizeof status, "  ");
    }
    if (picture.width) {
        used = append_number(status, used, sizeof status, picture.width);
        used = append(status, used, sizeof status, "x");
        used = append_number(status, used, sizeof status, picture.height);
    } else {
        used = append_number(status, used, sizeof status, (u64)doc.length);
        used = append(status, used, sizeof status, "/");
        used = append_number(status, used, sizeof status, DOCUMENT_BYTES);
    }
    append(status, used, sizeof status, UTF8_PDI);
    const struct box keys = document_keys_box(r, ui.rtl);
    text_leading(footer, TEXT_INSET + keys.w, footer.y + DOC_STATUS_BASELINE, status,
                 PAL->text_muted);

    const struct box body = {r.x + 1, r.y + TITLE_H, r.w - 2, r.h - TITLE_H - DOC_FOOTER_H - 1};
    if (picture.width) { draw_picture(body); return; }
    fill(canvas, keys, box_has(keys, input->x, input->y) ? PAL->border_subtle : PAL->bg_surface);
    frame(canvas, keys, PAL->border_control);
    text_centered(keys, keys.y + DOC_KEYS_BASELINE, doc_arabic_keys ? "AR" : "EN",
                  PAL->text_primary);

    u32 ink = PAL->text_primary;
    const int cursor_line = document_cursor_line(&doc);
    for (int row = 0; row < doc_rows() && doc_top_line + row < doc.line_count; ++row) {
        const int index = doc_top_line + row, top = body.y + DOC_PAD + row * DOC_LINE_H;
        const struct text_line *line = document_line(index);
        const int left = document_line_x(index, line);
        text_render(&face_ui, line, left, top + DOC_BASELINE, plot_ink, &ink);
        if (active && index == cursor_line) {
            const int before = document_codes(&doc, doc.line[index].start, doc.cursor);
            fill(canvas, (struct box){left + text_caret_x(line, before) - 1, top + DOC_CARET_TOP,
                                      DOC_CARET_W, DOC_LINE_H - DOC_CARET_TOP}, PAL->accent);
        }
    }
}

static usize append_pci_id(char *out, usize used, usize size, const struct pci_device *d)
{
    used = append(out, used, size, UTF8_LRI);
    used = append_hex(out, used, size, d->vendor, 4U);
    used = append(out, used, size, ":");
    used = append_hex(out, used, size, d->device, 4U);
    return append(out, used, size, UTF8_PDI);
}

/* The network in a few words; 0 when no driver found an adapter. */
static int network_text(char *text, usize size)
{
    usize used;
    if (!net_dev_iface()) {
        append(text, 0, size, tr("No supported adapter", "لا يوجد محول مدعوم"));
        return 0;
    }
    used = append(text, 0, size, UTF8_LRI);
    used = append(text, used, size, net_dev_driver_name());
    used = append(text, used, size, UTF8_PDI " ");
    if (!net_dev_iface()->link_up) {
        append(text, used, size, tr("cable unplugged", "الكابل غير موصول"));
    } else if (!net_dev_iface()->ip) {
        append(text, used, size, tr("no address", "بلا عنوان"));
    } else {
        used = append(text, used, size, UTF8_LRI);
        used = append_ipv4(text, used, size, net_dev_iface()->ip);
        append(text, used, size, UTF8_PDI);
    }
    return 1;
}

/* Every row reads the live subsystem when it is drawn. */
static int settings_row(unsigned row, struct hal_row *out)
{
    static const char *const labels[SET_ROWS][2] = {
        {"Appearance", "المظهر"}, {"Language", "اللغة"},   {"Network", "الشبكة"},
        {"Wi-Fi", "الشبكة اللاسلكية"}, {"Bluetooth", "بلوتوث"}, {"Storage", "التخزين"},
        {"Sound", "الصوت"},      {"Health", "السلامة"},
    };
    char *const text = out->value;
    const usize size = sizeof out->value;
    usize used = 0;
    if (row >= SET_ROWS) return 0;
    out->name = tr(labels[row][0], labels[row][1]);
    out->button = NULL;
    out->muted = 0;
    text[0] = '\0';
    switch (row) {
    case SET_ROW_THEME:
        used = append(text, 0, size,
                      ui.theme == THEME_DARK ? tr("Dark", "داكن") : tr("Light", "فاتح"));
        if (settings_kept != FAT32_OK) append(text, used, size, tr(" (until restart)", " (حتى إعادة التشغيل)"));
        out->button = tr("Switch", "تبديل");
        break;
    case SET_ROW_LANGUAGE:
        append(text, 0, size, ui.rtl ? "العربية" : "English");
        out->button = ui.rtl ? "English" : "العربية";
        break;
    case SET_ROW_NETWORK:
        if (!network_text(text, size)) out->muted = 1;
        break;
    case SET_ROW_WIFI:
    case SET_ROW_BLUETOOTH: {
        const int found = row == SET_ROW_WIFI ? wifi_found : bluetooth_found;
        if (!found) {
            append(text, 0, size, tr("No adapter found", "لم يُعثر على محول"));
            out->muted = 1;
            break;
        }
        used = append(text, 0, size, tr("Found ", "عُثر على "));
        used = append_pci_id(text, used, size,
                             row == SET_ROW_WIFI ? &wifi_adapter : &bluetooth_adapter);
        append(text, used, size, tr(", no driver", "، بلا مشغّل"));
        break;
    }
    case SET_ROW_STORAGE:
        for (int k = 0; k < 2; ++k) {
            const int ready = k ? disk_ready : disk_c_ready;
            used = append(text, used, size, k ? "   " UTF8_LRI "D:" UTF8_PDI " "
                                                     : UTF8_LRI "C:" UTF8_PDI " ");
            used = append(text, used, size, ready ? "FAT32" : tr("none", "لا يوجد"));
        }
        break;
    case SET_ROW_SOUND:
        if (audio_dev_backend() == AUDIO_BACKEND_SILENT) {
            append(text, 0, size, tr("No audio device", "لا يوجد جهاز صوت"));
            out->muted = 1;
            break;
        }
        used = append(text, 0, size, UTF8_LRI);
        used = append(text, used, size,
                      audio_dev_backend() == AUDIO_BACKEND_HDA ? "HDA " : "virtio ");
        used = append_number(text, used, size, audio_dev_volume());
        used = append(text, used, size, "%" UTF8_PDI);
        if (audio_dev_muted()) append(text, used, size, tr(" muted", " مكتوم"));
        out->button = audio_dev_muted() ? tr("Unmute", "إلغاء الكتم") : tr("Mute", "كتم");
        break;
    case SET_ROW_HEALTH:
        if (repaired.done) (void)repair_text(text, size);
        else {
            used = append(text, 0, size, tr("Win32 traps handled: ", "أعطال Win32 المعالجة: "));
            used = append(text, used, size, UTF8_LRI);
            used = append_number(text, used, size, guest_traps);
            append(text, used, size, UTF8_PDI);
        }
        out->button = tr("Repair", "إصلاح");
        break;
    default:
        break;
    }
    return 1;
}

static int memory_row(unsigned row, struct hal_row *out)
{
    u64 value = 0;
    if (row == 0U) { out->name = tr("Usable pages", "صفحات قابلة للاستخدام"); value = usable_pages; }
    else if (row == 1U) { out->name = tr("Free pages", "الصفحات الحرة"); value = free_page_count(); }
    else if (row == 2U) { out->name = tr("Backbuffer", "مخزن الرسم"); value = (BACK_BYTES + MIB - 1UL) / MIB; }
    else if (row == 3U) {
        out->name = tr("Reserved", "المحجوز");
        value = ((1UL << backbuffer_order) * HADEED_PAGE_SIZE + MIB - 1UL) / MIB;
    } else return 0;
    out->button = NULL;
    out->muted = 0;
    /* The number and its unit are one left-to-right run in both languages. */
    usize used = append(out->value, 0, sizeof out->value, UTF8_LRI);
    used = append_number(out->value, used, sizeof out->value, value);
    if (row >= 2U) used = append(out->value, used, sizeof out->value, " MiB");
    append(out->value, used, sizeof out->value, UTF8_PDI);
    return 1;
}

#include "hal.inc"

static void draw_task_item(const struct desktop_input *input, struct box b, const char *label,
                           int active)
{
    const int hover = box_has(b, input->x, input->y);
    fill(canvas, b, active ? PAL->bg_surface : (hover ? PAL->bg_surface : PAL->bg_panel));
    frame(canvas, b, PAL->border_control);
    if (active) {
        bevel_sunken(canvas, (struct box){b.x + 1, b.y + 1, b.w - 2, b.h - 2},
                     PAL->border_subtle, PAL->bg_panel);
        fill(canvas, (struct box){b.x + 1, b.y + b.h - TAB_INDICATOR_H, b.w - 2, TAB_INDICATOR_H},
             PAL->accent);
    } else {
        bevel_raised(canvas, (struct box){b.x + 1, b.y + 1, b.w - 2, b.h - 2},
                     PAL->bg_surface, PAL->border_subtle);
    }
    /* Many tabs are narrow: a long name stops at the tab's edge. */
    const int x0 = theme_clip.x0, y0 = theme_clip.y0, x1 = theme_clip.x1, y1 = theme_clip.y1;
    theme_clip.x0 = b.x + 1 > x0 ? b.x + 1 : x0;
    theme_clip.x1 = b.x + b.w - 1 < x1 ? b.x + b.w - 1 : x1;
    if (theme_clip.x1 > theme_clip.x0) text_centered(b, b.y + UI_BASELINE, label, PAL->text_primary);
    theme_clip.x0 = x0; theme_clip.y0 = y0; theme_clip.x1 = x1; theme_clip.y1 = y1;
}

static const char *window_title(int id)
{
    switch (id) {
    case WIN_MEMORY: return tr("Memory", "الذاكرة");
    case WIN_TERMINAL: return tr("Terminal", "الطرفية");
    case WIN_DOCUMENT: return tr("Document", "المستند");
    case WIN_SETTINGS: return tr("Settings", "الإعدادات");
    case WIN_FILES: return tr("Files", "الملفات");
    default: return ui_title(ui_of(id), ui.rtl);
    }
}

/* Small flat microphone icon for the taskbar tray button; real peak bar when live. */
static void draw_mic_button(const struct desktop_input *input, struct box b)
{
    const int avail = audio_dev_has_capture();
    const int live = avail && audio_dev_mic_enabled();
    const u32 ink = live ? PAL->accent : (avail ? PAL->text_primary : PAL->text_muted);
    const int cx = b.x + b.w / 2;
    const int cy = b.y + b.h / 2;
    fill(canvas, b, (avail && box_has(b, input->x, input->y)) ? PAL->bg_panel : PAL->bg_surface);
    frame(canvas, b, live ? PAL->accent : PAL->border_control);
    /* Capsule, cradle, stem, and base. */
    fill(canvas, (struct box){cx - 3, cy - 8, 6, 9}, ink);
    fill(canvas, (struct box){cx - 5, cy - 2, 2, 4}, ink);
    fill(canvas, (struct box){cx + 3, cy - 2, 2, 4}, ink);
    fill(canvas, (struct box){cx - 5, cy + 2, 10, 2}, ink);
    fill(canvas, (struct box){cx - 1, cy + 4, 2, 3}, ink);
    fill(canvas, (struct box){cx - 4, cy + 7, 8, 2}, ink);
    if (live) {
        const unsigned lvl = audio_dev_mic_level();
        const int bar = (int)((unsigned)(b.w - 4) * lvl / 100U);
        if (bar > 0)
            fill(canvas, (struct box){b.x + 2, b.y + b.h - 3, bar, 2}, PAL->accent);
    } else {
        /* Diagonal slash when mic is off or unavailable (clipped via put). */
        for (int i = -7; i <= 7; ++i)
            put(canvas, cx + i, cy - i, ink, THEME_CHANNEL_MAX);
    }
}

static void draw_taskbar(const struct desktop_input *input)
{
    fill(canvas, layout_taskbar(SCREEN_W, SCREEN_H), PAL->bg_panel);
    fill(canvas, (struct box){0, TASK_Y, SCREEN_W, 1}, PAL->border_control);
    fill(canvas, (struct box){0, TASK_Y + 1, SCREEN_W, 1}, PAL->bg_surface);
    const struct box start = task_box(TASK_START, ui.rtl);
    fill(canvas, start, PAL->accent);
    frame(canvas, start, PAL->border_control);
    bevel_raised(canvas, (struct box){start.x + 1, start.y + 1, start.w - 2, start.h - 2},
                 PAL->accent_text, PAL->border_control);
    {
        /* Small 2x2 window emblem on the leading side of the Start button. */
        const int gx = ui.rtl ? start.x + start.w - 18 : start.x + 8;
        const int gy = start.y + 10;
        for (int r = 0; r < 2; ++r)
            for (int c = 0; c < 2; ++c)
                fill(canvas, (struct box){gx + c * 6, gy + r * 6, 4, 4}, PAL->accent_text);
        const struct box label_box = {ui.rtl ? start.x : start.x + 18, start.y,
                                      start.w - 18, start.h};
        text_centered(label_box, start.y + UI_BASELINE, tr("NATIVE", "حديد"), PAL->accent_text);
    }
    for (int id = 0; id < WIN_COUNT; ++id)
        if (has_tab(id)) draw_task_item(input, tab_box(id), window_title(id), top_window() == id);
    draw_mic_button(input, task_box(TASK_MIC, ui.rtl));
    draw_task_item(input, task_box(TASK_LANGUAGE, ui.rtl), ui.rtl ? "AR" : "EN", 0);
    draw_task_item(input, task_box(TASK_THEME, ui.rtl),
                   ui.theme == THEME_DARK ? tr("Dark", "داكن") : tr("Light", "فاتح"), 0);
    char clock[RTC_TIME_CHARS] = "--:--:--";
    struct rtc_time now;
    if (local_time(&now)) rtc_format_time(&now, clock);
    const struct box tray = layout_tray_box(SCREEN_W, SCREEN_H, ui.rtl);
    fill(canvas, tray, PAL->bg_surface);
    frame(canvas, tray, PAL->border_control);
    bevel_sunken(canvas, (struct box){tray.x + 1, tray.y + 1, tray.w - 2, tray.h - 2},
                 PAL->border_subtle, PAL->bg_panel);
    write_text_in(&face_ui, tray.x + tray.w / 2, tray.y + UI_BASELINE, ALIGN_CENTER, TEXT_LTR,
                  clock, PAL->text_primary);
}

static void draw_launcher(const struct desktop_input *input)
{
    const struct box menu = layout_launcher_menu(SCREEN_W, SCREEN_H, ui.rtl);
    const struct box header = layout_launcher_header(SCREEN_W, SCREEN_H, ui.rtl);
    fill(canvas, menu, PAL->bg_surface);
    frame(canvas, menu, PAL->border_control);
    fill(canvas, header, PAL->accent);
    text_leading(header, TEXT_INSET, header.y + 19, tr("HADEED Desktop", "سطح مكتب حديد"),
                 PAL->accent_text);
    const int active = launcher_active_row();
    if (launcher_query_len) {
        const struct box search = layout_launcher_search(SCREEN_W, SCREEN_H, ui.rtl);
        fill(canvas, search, PAL->bg_surface);
        frame(canvas, search, PAL->accent);
        write_text_in(&face_mono, search.x + TEXT_INSET, search.y + 21, ALIGN_LEFT,
                      TEXT_LTR, launcher_query, PAL->text_primary);
    }
    for (int row = 0; row < LAUNCHER_ROWS; ++row) {
        const struct box b = launcher_row_box(row, ui.rtl);
        const int action = launcher_actions[row];
        const int usable = launcher_usable(row);
        const int hot = row == active || box_has(b, input->x, input->y);
        if (hot) fill(canvas, b, PAL->accent);
        if (action == ACTION_RESTART && !hot)
            fill(canvas, (struct box){b.x, b.y, b.w, 1}, PAL->border_subtle);
        const int command = action == ACTION_THEME || action == ACTION_LANGUAGE ||
                            action == ACTION_RESTART || action == ACTION_POWER_OFF;
        const int ix = ui.rtl ? b.x + b.w - 8 - LAUNCHER_ICON : b.x + 8;
        const int iy = b.y + (b.h - LAUNCHER_ICON) / 2;
        const u32 icon_ink = hot ? PAL->accent_text
                           : !usable ? PAL->text_muted
                           : !command ? PAL->accent : PAL->text_primary;
        const u32 text_ink = hot ? PAL->accent_text
                           : usable ? PAL->text_primary : PAL->text_muted;
        icon_draw_at(canvas, action, ix, iy, LAUNCHER_ICON, icon_ink);
        text_leading(b, TEXT_INSET + LAUNCHER_MARK + LAUNCHER_MARK_GAP, b.y + 21,
                     launcher_labels[row][ui.rtl], text_ink);
    }
}

static void draw_tab_menu(const struct desktop_input *input)
{
    const struct box menu = tab_menu_box();
    const char *labels[TAB_MENU_ROWS] = {
        window_open(tab_menu) ? tr("Restore", "استعادة") : tr("Open", "فتح"),
        tr("Maximize", "تكبير"), tr("Minimize", "تصغير"), tr("Close", "إغلاق"),
    };
    fill(canvas, menu, PAL->bg_surface);
    frame(canvas, menu, PAL->border_control);
    for (int row = 0; row < TAB_MENU_ROWS; ++row) {
        const struct box b = tab_menu_row_box(menu, row);
        const int usable = tab_menu_usable(row);
        const int hot = usable && box_has(b, input->x, input->y);
        if (hot) fill(canvas, b, PAL->accent);
        text_leading(b, TEXT_INSET, b.y + 21, labels[row],
                     hot ? PAL->accent_text : (usable ? PAL->text_primary : PAL->text_muted));
    }
}

static const char *month_name(unsigned month)
{
    static const char *const names[RTC_MONTHS][2] = {
        {"January", "يناير"}, {"February", "فبراير"}, {"March", "مارس"}, {"April", "أبريل"},
        {"May", "مايو"}, {"June", "يونيو"}, {"July", "يوليو"}, {"August", "أغسطس"},
        {"September", "سبتمبر"}, {"October", "أكتوبر"}, {"November", "نوفمبر"},
        {"December", "ديسمبر"}};
    return tr(names[month - 1U][0], names[month - 1U][1]);
}

static void draw_button(const struct desktop_input *input, struct box b, const char *label,
                        int usable)
{
    if (usable && box_has(b, input->x, input->y)) fill(canvas, b, PAL->bg_panel);
    frame(canvas, b, PAL->border_control);
    text_centered(b, b.y + b.h / 2 + 5, label, usable ? PAL->text_primary : PAL->text_muted);
}

static void draw_calendar(const struct desktop_input *input, struct box panel)
{
    static const char *const days[PANEL_WEEK_DAYS][2] = {
        {"Sun", "ح"}, {"Mon", "ن"}, {"Tue", "ث"}, {"Wed", "ر"},
        {"Thu", "خ"}, {"Fri", "ج"}, {"Sat", "س"}};
    struct rtc_time now;
    char text[48];
    if (!local_time(&now)) {
        text_leading(panel, PANEL_PAD, panel.y + 22, tr("The clock cannot be read", "تعذرت قراءة الساعة"),
                     PAL->text_muted);
        return;
    }
    const unsigned months = now.year * RTC_MONTHS + now.month - 1U + (unsigned)panel_month;
    const unsigned year = months / RTC_MONTHS, month = months % RTC_MONTHS + 1U;
    usize used = append(text, 0, sizeof text, month_name(month));
    used = append(text, used, sizeof text, " ");
    append_number(text, used, sizeof text, year);
    text_leading(panel, PANEL_PAD, panel.y + 22, text, PAL->text_primary);
    draw_button(input, panel_month_box(panel, 0, ui.rtl), ui.rtl ? "\xc2\xbb" : "\xc2\xab", 1);
    draw_button(input, panel_month_box(panel, 1, ui.rtl), ui.rtl ? "\xc2\xab" : "\xc2\xbb", 1);
    for (int day = 0; day < PANEL_WEEK_DAYS; ++day) {
        const struct box b = panel_day_box(panel, day, 0, ui.rtl);
        text_centered(b, b.y + 17, tr(days[day][0], days[day][1]), PAL->text_muted);
    }
    const unsigned first = rtc_weekday(year, month, 1U), count = rtc_days_in_month(year, month);
    for (unsigned date = 1U; date <= count; ++date) {
        const unsigned cell = first + date - 1U;
        const struct box b = panel_day_box(panel, (int)(cell % PANEL_WEEK_DAYS),
                                           1 + (int)(cell / PANEL_WEEK_DAYS), ui.rtl);
        const int today = !panel_month && date == now.day;
        if (today) fill(canvas, b, PAL->accent);
        append_number(text, 0, sizeof text, date);
        text_centered(b, b.y + 17, text, today ? PAL->accent_text : PAL->text_primary);
    }
}

static void draw_panel(const struct desktop_input *input)
{
    static const char *const labels[PANEL_ROWS][2] = {
        {"Network", "الشبكة"}, {"Sound", "الصوت"}, {"Mic", "الميكروفون"}, {"USB", "USB"}};
    const struct box panel = layout_panel(SCREEN_W, SCREEN_H, ui.rtl);
    const int sound = audio_dev_backend() != AUDIO_BACKEND_SILENT;
    const int mic_hw = audio_dev_has_capture();
    char text[128];
    fill(canvas, panel, PAL->bg_surface);
    frame(canvas, panel, PAL->border_control);
    draw_calendar(input, panel);
    for (int row = 0; row < PANEL_ROWS; ++row) {
        const struct box b = panel_row_box(panel, row);
        int known = 1;
        fill(canvas, (struct box){b.x, b.y, b.w, 1}, PAL->border_subtle);
        text_leading(b, PANEL_PAD, b.y + 22, tr(labels[row][0], labels[row][1]), PAL->text_muted);
        if (row == 0) {
            known = network_text(text, sizeof text);
        } else if (row == 1) {
            known = sound;
            if (!sound) {
                append(text, 0, sizeof text, tr("No audio device", "لا يوجد جهاز صوت"));
            } else if (audio_dev_muted()) {
                append(text, 0, sizeof text, tr("muted", "مكتوم"));
            } else {
                usize used = append_number(text, 0, sizeof text, audio_dev_volume());
                append(text, used, sizeof text, "%");
            }
        } else if (row == 2) {
            known = mic_hw;
            if (!mic_hw) {
                append(text, 0, sizeof text, tr("No mic", "لا يوجد"));
            } else if (audio_dev_mic_enabled()) {
                usize used = append(text, 0, sizeof text, tr("Live ", "مباشر "));
                used = append_number(text, used, sizeof text, audio_dev_mic_level());
                append(text, used, sizeof text, "%");
            } else {
                append(text, 0, sizeof text, tr("Off", "مغلق"));
            }
        } else if (!xhci_present()) {
            known = 0;
            append(text, 0, sizeof text, tr("No controller", "لا يوجد متحكم"));
        } else {
            usize used = append(text, 0, sizeof text, tr("keyboards ", "لوحات مفاتيح "));
            used = append_number(text, used, sizeof text, xhci_keyboard_count());
            used = append(text, used, sizeof text, tr(", mice ", "، فأرات "));
            append_number(text, used, sizeof text, xhci_mouse_count());
        }
        text_leading(b, PANEL_PAD + PANEL_LABEL_W, b.y + 22, text, known ? PAL->text_primary : PAL->text_muted);
    }
    if (sound) {
        draw_button(input, panel_sound_box(panel, 0, ui.rtl), "-", 1);
        draw_button(input, panel_sound_box(panel, 1, ui.rtl), "+", 1);
        draw_button(input, panel_sound_box(panel, 2, ui.rtl),
                    audio_dev_muted() ? tr("Unmute", "إلغاء الكتم") : tr("Mute", "كتم"), 1);
    }
    if (mic_hw) {
        const struct box mon = panel_mic_box(panel, 0, ui.rtl);
        draw_button(input, mon, tr("Mon", "سماع"), 1);
        if (audio_dev_mic_monitor()) frame(canvas, mon, PAL->accent);
        draw_button(input, panel_mic_box(panel, 1, ui.rtl),
                    audio_dev_mic_enabled() ? tr("Stop", "إيقاف") : tr("Start", "تشغيل"), 1);
    }
    draw_button(input, panel_power_box(panel, 0, ui.rtl), tr("Restart", "إعادة التشغيل"), 1);
    draw_button(input, panel_power_box(panel, 1, ui.rtl), tr("Power off", "إيقاف التشغيل"),
                power_can_off());
}

static void draw_notice(void)
{
    const struct box b = layout_notice(SCREEN_W, ui.rtl);
    fill(canvas, b, PAL->bg_surface);
    frame(canvas, b, PAL->accent);
    text_leading(b, TEXT_INSET, b.y + 25, notice, PAL->text_primary);
}

static inline u32 to_xrgb(u32 color)
{
    /* Olive ABGR -> XRGB8888: swap red and blue in 3 ops. */
    return (color & 0x0000FF00U) | ((color & 0x00FF0000U) >> 16) | ((color & 0x000000FFU) << 16);
}

static inline u64 to_xrgb_pair(u64 pair)
{
    return (pair & 0x0000FF000000FF00ULL) |
           ((pair & 0x00FF000000FF0000ULL) >> 16) |
           ((pair & 0x000000FF000000FFULL) << 16);
}

static void fast_blit_span(volatile u32 *dst, const u32 *src, int count)
{
    int x = 0;
    if (count > 0 && ((((usize)dst) | ((usize)src)) & 7UL) == 0UL) {
        volatile u64 *d64 = (volatile u64 *)(volatile void *)dst;
        const u64 *s64 = (const u64 *)(const void *)src;
        const int pairs = count >> 1;
        for (int i = 0; i < pairs; ++i) d64[i] = to_xrgb_pair(s64[i]);
        x = pairs << 1;
    }
    for (; x < count; ++x) dst[x] = to_xrgb(src[x]);
}

enum { CURSOR_EDGE_ROLE = 1, CURSOR_FILL_ROLE = 2 };

/* The pointer's colour at a screen position, or the finished frame's. */
static u32 composed_pixel(int x, int y)
{
    const struct pixel_icon *art = &icon_cursor;
    const struct box pointer = {cursor_x, cursor_y, art->width, art->height};
    u32 color = canvas.pixels[y * canvas.stride + x];
    if (box_has(pointer, x, y)) {
        const unsigned role = art->pixel[(y - cursor_y) * art->width + x - cursor_x];
        if (role) color = role == CURSOR_FILL_ROLE ? PAL->cursor_fill : PAL->cursor_edge;
    }
    return to_xrgb(color);
}

/* Copies a rectangle to the screen with the pointer already in place, so the
 * pointer never disappears while a frame is being copied. */
static void blit_rect(int x0, int y0, int w, int h)
{
    const int bx0 = x0 < 0 ? 0 : x0;
    const int by0 = y0 < 0 ? 0 : y0;
    const int bx1 = (x0 + w) > (int)SCREEN_W ? (int)SCREEN_W : (x0 + w);
    const int by1 = (y0 + h) > (int)SCREEN_H ? (int)SCREEN_H : (y0 + h);
    if (bx1 <= bx0 || by1 <= by0 || !framebuffer || !framebuffer_stride) return;
    const int cx0 = cursor_x > bx0 ? cursor_x : bx0;
    const int cx1 = (cursor_x + icon_cursor.width) < bx1 ? (cursor_x + icon_cursor.width) : bx1;
    for (int y = by0; y < by1; ++y) {
        volatile u32 *drow = framebuffer + (usize)y * framebuffer_stride;
        const u32 *srow = canvas.pixels + (usize)y * canvas.stride;
        if (y < cursor_y || y >= cursor_y + icon_cursor.height || cx1 <= cx0) {
            fast_blit_span(drow + bx0, srow + bx0, bx1 - bx0);
        } else {
            if (cx0 > bx0) fast_blit_span(drow + bx0, srow + bx0, cx0 - bx0);
            for (int x = cx0; x < cx1; ++x) drow[x] = composed_pixel(x, y);
            if (bx1 > cx1) fast_blit_span(drow + cx1, srow + cx1, bx1 - cx1);
        }
    }
    if (virtio_gpu_active())
        (void)virtio_gpu_flush_rect((uint32_t)bx0, (uint32_t)by0,
                                    (uint32_t)(bx1 - bx0), (uint32_t)(by1 - by0));
}

static void cursor_move(int cx, int cy)
{
    const int old_x = cursor_x, old_y = cursor_y;
    cursor_x = cx;
    cursor_y = cy;
    if (old_x >= 0) blit_rect(old_x, old_y, icon_cursor.width, icon_cursor.height);
    blit_rect(cx, cy, icon_cursor.width, icon_cursor.height);
}

/* Which interactive element the pointer is over; a change needs a redraw. */
static int hover_id(int x, int y)
{
    int id = 1;
    if (ui_asking()) return ui_question_hover(question_box(), x, y, ui.rtl);
    if (tab_menu != WIN_NONE)
        for (int row = 0; row < TAB_MENU_ROWS; ++row)
            if (box_has(tab_menu_row_box(tab_menu_box(), row), x, y)) return -1 - row;
    static const int fixed_slots[] = {TASK_START, TASK_MIC, TASK_LANGUAGE, TASK_THEME};
    for (usize i = 0; i < sizeof fixed_slots / sizeof fixed_slots[0]; ++i, ++id) {
        if (fixed_slots[i] == TASK_MIC && !audio_dev_has_capture()) continue;
        if (box_has(task_box(fixed_slots[i], ui.rtl), x, y)) return id;
    }
    if (tab_at(x, y) != WIN_NONE) return id + tab_at(x, y);
    id += WIN_COUNT;
    for (int row = 0; row < LAUNCHER_ROWS; ++row, ++id)
        if (launcher_open && box_has(launcher_row_box(row, ui.rtl), x, y)) return id;
    if (panel_open) {
        const struct box panel = layout_panel(SCREEN_W, SCREEN_H, ui.rtl);
        for (int k = 0; k < 2; ++k) {
            if (box_has(panel_month_box(panel, k, ui.rtl), x, y)) return id + k;
            if (box_has(panel_power_box(panel, k, ui.rtl), x, y)) return id + 2 + k;
            if (box_has(panel_mic_box(panel, k, ui.rtl), x, y)) return id + 7 + k;
        }
        for (int k = 0; k < 3; ++k)
            if (box_has(panel_sound_box(panel, k, ui.rtl), x, y)) return id + 4 + k;
    }
    id += 9;
    /* Titlebar buttons, topmost window first; each keeps its own value. */
    for (uint32_t i = shell_wm.count; i--;) {
        const int w = stacked_window(i);
        if (!window_visible(w)) continue;
        for (int button = 0; button < WINDOW_BUTTONS; ++button)
            if (box_has(window_button_box(windows[w].r, button, ui.rtl), x, y))
                return id + w * WINDOW_BUTTONS + button;
    }
    id += WIN_COUNT * WINDOW_BUTTONS;
    if (window_open(WIN_DOCUMENT) && box_has(document_keys_box(document_rect(), ui.rtl), x, y)) return id;
    ++id;
    for (int action = 0; action < ICON_COUNT; ++action, ++id)
        if (box_has(icon_tile_box(action, ui.rtl), x, y)) return id;
    /* An application numbers its own buttons, and only the one in front. */
    if (is_ui(top_window())) {
        const int inside = ui_hover(ui_of(top_window()), ui_area(top_window()), x, y, ui.rtl);
        if (inside) return id + inside;
    }
    return 0;
}

/* With a USB controller but no working mouse or keyboard on it, the desktop
 * says what each port answered: such a machine has no other way to tell. */
#define TROUBLE_X 24
#define TROUBLE_Y 220
#define TROUBLE_LINE 20
#define TROUBLE_PORTS 12U

static void draw_usb_trouble(void)
{
    struct xhci_port_info port;
    char line[96];
    int y = TROUBLE_Y;
    if (usb_probe == -1 || (xhci_keyboard_count() && xhci_mouse_count())) return;
    if (xhci_hid_count()) {
        int any_failed = 0;
        for (unsigned i = 0; i < TROUBLE_PORTS && xhci_port_report(i, &port); ++i)
            if (port.state == XHCI_PORT_FAILED) any_failed = 1;
        if (!any_failed) return;
    }
    write_text_in(&face_mono, TROUBLE_X, y, ALIGN_LEFT, TEXT_LTR, usb_controller_state(),
                  PAL->text_primary);
    for (unsigned i = 0; i < TROUBLE_PORTS && xhci_port_report(i, &port); ++i) {
        usb_port_line(line, sizeof line, &port);
        y += TROUBLE_LINE;
        write_text_in(&face_mono, TROUBLE_X, y, ALIGN_LEFT, TEXT_LTR, line, PAL->text_primary);
    }
}

/* The desktop layer: wallpaper, build stamp and icons, behind every window. */
static void draw_desktop(const struct desktop_input *input)
{
    draw_background();
    const struct box stamp = layout_build_stamp(SCREEN_W, SCREEN_H, ui.rtl);
    char size[40];
    usize used = append(size, 0, sizeof size, "HADEED64 ");
    used = append_number(size, used, sizeof size, (u64)SCREEN_W);
    used = append(size, used, sizeof size, "x");
    used = append_number(size, used, sizeof size, (u64)SCREEN_H);
    append(size, used, sizeof size, "x32");
    write_text_in(&face_mono, stamp.x, stamp.y + STAMP_BASELINE, ALIGN_LEFT, TEXT_LTR, size, PAL->text_muted);
    draw_usb_trouble();
    int hovered = -1;
    for (int action = 0; action < ICON_COUNT; ++action) {
        const int over = box_has(icon_tile_box(action, ui.rtl), input->x, input->y);
        if (over) hovered = action;
        icon_draw(canvas, action, ui.rtl, PAL, over);
    }
    if (hovered >= 0 && !launcher_open && !panel_open && tab_menu == WIN_NONE) {
        static struct text_line line;
        const char *label = action_label(hovered);
        if (*label && !text_layout(&face_ui, label, ui.rtl ? TEXT_RTL : TEXT_LTR, &line)) {
            const struct box tile = icon_tile_box(hovered, ui.rtl);
            const int tw = line.width + 16;
            int tx = ui.rtl ? tile.x - tw - 6 : tile.x + tile.w + 6;
            if (tx < 4) tx = 4;
            if (tx + tw > SCREEN_W - 4) tx = SCREEN_W - 4 - tw;
            const struct box tip = {tx, tile.y + (tile.h - 26) / 2, tw, 26};
            fill(canvas, tip, PAL->bg_surface);
            frame(canvas, tip, PAL->accent);
            text_centered(tip, tip.y + 18, label, PAL->text_primary);
        }
    }
}

static void draw_window_id(int id, const struct desktop_input *input)
{
    if (id == WIN_TERMINAL) draw_terminal(input);
    else if (id == WIN_DOCUMENT) draw_document(input);
    else draw_ui(id, input);
}

static void paint_layer(void *ctx, const struct wm_paint *paint)
{
    const struct desktop_input *input = ctx;
    theme_clip_set((struct box){paint->clip.x, paint->clip.y, paint->clip.w, paint->clip.h});
    if (paint->layer == WM_LAYER_DESKTOP) draw_desktop(input);
    else if (paint->layer == WM_LAYER_WINDOW) draw_window_id((int)paint->window_id, input);
    else draw_taskbar(input);
}

/* Redraws one damaged area of the screen and copies it out. The compositor
 * gives each pixel of it to the one layer that shows there, so a window
 * hidden under another is not drawn at all. A plan too large for its table
 * falls back to drawing every layer back to front, clipped to the area. */
static struct wm_paint_plan paint_plan;

static void draw_area(const struct desktop_input *input, struct box damage)
{
    const struct wm_rect area = {damage.x, damage.y, damage.w, damage.h};
    if (wm_composite_plan(&shell_wm, area, &paint_plan) == 0) {
        wm_composite_run(&paint_plan, paint_layer, (void *)input);
    } else {
        debug_text("COMPOSITOR_PLAN_FULL\n");
        theme_clip_set(damage);
        draw_desktop(input);
        for (uint32_t i = 0; i < shell_wm.count; ++i)
            if (window_visible(stacked_window(i))) draw_window_id(stacked_window(i), input);
        draw_taskbar(input);
    }
    /* The launcher opens over windows and taskbar alike. */
    theme_clip_set(damage);
    if (launcher_open) draw_launcher(input);
    if (panel_open) draw_panel(input);
    if (tab_menu != WIN_NONE) draw_tab_menu(input);
    if (notice_shown()) draw_notice();
    if (ui_asking()) draw_question(input);
    theme_clip_open();
    const int old_x = cursor_x, old_y = cursor_y;
    cursor_x = input->x;
    cursor_y = input->y;
    blit_rect(damage.x, damage.y, damage.w, damage.h);
    if (old_x != cursor_x || old_y != cursor_y) {
        if (old_x >= 0) blit_rect(old_x, old_y, icon_cursor.width, icon_cursor.height);
        blit_rect(cursor_x, cursor_y, icon_cursor.width, icon_cursor.height);
    }
}

static struct box welcome_panel_box(void)
{
    return (struct box){SCREEN_W / 2 - 280, 72, 560, SCREEN_H - 180};
}

static struct box welcome_enter_box(void)
{
    return (struct box){SCREEN_W / 2 - 100, SCREEN_H - 170, 200, 44};
}

static int welcome_floor_y(void) { return SCREEN_H - 110; }

static int32_t welcome_fixed(int value) { return (int32_t)(value * 65536); }

static int welcome_unfixed(int32_t value) { return (int)(value / 65536); }

static void welcome_reset_ball(void)
{
    welcome_ball_x = welcome_fixed(190);
    welcome_ball_y = welcome_fixed(SCREEN_H - 170);
    welcome_ball_vx = 0;
    welcome_ball_vy = 0;
    welcome_dragging = 0;
    welcome_flying = 0;
}

static int welcome_isqrt(int value)
{
    int low = 0, high = value < 46341 ? value : 46341;
    while (low < high) {
        const int mid = low + (high - low + 1) / 2;
        if (mid * mid <= value) low = mid;
        else high = mid - 1;
    }
    return low;
}

static void welcome_step_once(void)
{
    const int radius = 14;
    const int floor_y = welcome_floor_y();
    welcome_ball_vy += 1966;
    welcome_ball_x += welcome_ball_vx;
    welcome_ball_y += welcome_ball_vy;
    int bx = welcome_unfixed(welcome_ball_x);
    int by = welcome_unfixed(welcome_ball_y);
    const int tdx = bx - (SCREEN_W - 190), tdy = by - 250;
    if (tdx * tdx + tdy * tdy <= (42 + radius) * (42 + radius)) {
        welcome_hits += 1;
        welcome_score += 100;
        debug_text("DESKTOP_WELCOME_HIT\n");
        welcome_reset_ball();
        return;
    }
    if (by + radius > floor_y) {
        welcome_ball_y = welcome_fixed(floor_y - radius);
        welcome_ball_vy = -(welcome_ball_vy / 2);
        welcome_ball_vx = welcome_ball_vx * 3 / 4;
        by = floor_y - radius;
        if (welcome_ball_vx > -3000 && welcome_ball_vx < 3000 &&
            welcome_ball_vy > -3000 && welcome_ball_vy < 3000) {
            welcome_reset_ball();
            return;
        }
    }
    if (bx - radius < 0) {
        welcome_ball_x = welcome_fixed(radius);
        welcome_ball_vx = -(welcome_ball_vx * 3 / 4);
        bx = radius;
    }
    if (bx + radius > SCREEN_W) {
        welcome_ball_x = welcome_fixed(SCREEN_W - radius);
        welcome_ball_vx = -(welcome_ball_vx * 3 / 4);
        bx = SCREEN_W - radius;
    }
    if (by - radius < 0) {
        welcome_ball_y = welcome_fixed(radius);
        if (welcome_ball_vy < 0) welcome_ball_vy = 0;
    }
    (void)bx;
}

static void welcome_physics(void)
{
    if (!welcome_ball_ready) {
        welcome_reset_ball();
        welcome_ball_ready = 1;
        welcome_last_tick = g_ticks;
        return;
    }
    u64 elapsed = g_ticks >= welcome_last_tick ? g_ticks - welcome_last_tick : 0;
    welcome_last_tick = g_ticks;
    if (elapsed > 5U) elapsed = 5U;
    for (u64 i = 0; i < elapsed && welcome_flying; ++i) welcome_step_once();
}

static void welcome_fill_circle(int cx, int cy, int r, u32 color)
{
    for (int y = cy - r; y <= cy + r; ++y) {
        if (y < 0 || y >= SCREEN_H) continue;
        for (int x = cx - r; x <= cx + r; ++x) {
            if (x < 0 || x >= SCREEN_W) continue;
            const int dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy <= r * r)
                canvas.pixels[y * canvas.stride + x] = color;
        }
    }
}

static void draw_welcome(const struct desktop_input *input)
{
    if (!welcome_ball_ready) {
        welcome_reset_ball();
        welcome_ball_ready = 1;
        welcome_last_tick = g_ticks;
    }
    draw_background();
    const struct box panel = welcome_panel_box();
    fill(canvas, panel, PAL->bg_surface);
    frame(canvas, panel, PAL->border_control);
    text_centered(panel, panel.y + 52, tr("Hadeed", "حديد"), PAL->text_primary);
    char score_text[64];
    usize used = append(score_text, 0, sizeof score_text, tr("Score", "نقاط"));
    used = append(score_text, used, sizeof score_text, ": ");
    used = append_number(score_text, used, sizeof score_text, (u64)welcome_score);
    used = append(score_text, used, sizeof score_text, " / ");
    append_number(score_text, used, sizeof score_text, (u64)welcome_hits);
    text_leading(panel, TEXT_INSET, panel.y + 88, score_text, PAL->text_muted);
    fill(canvas, (struct box){0, welcome_floor_y(), SCREEN_W, 2}, PAL->border_control);
    welcome_fill_circle(SCREEN_W - 190, 250, 42, PAL->accent);
    welcome_fill_circle(SCREEN_W - 190, 250, 28, PAL->bg_surface);
    welcome_fill_circle(SCREEN_W - 190, 250, 14, PAL->accent);
    const int ball_x = welcome_unfixed(welcome_ball_x);
    const int ball_y = welcome_unfixed(welcome_ball_y);
    if (welcome_dragging)
        olivec_line(canvas, 190, SCREEN_H - 170, ball_x, ball_y, PAL->accent);
    welcome_fill_circle(ball_x, ball_y, 14, PAL->text_primary);
    draw_button(input, welcome_enter_box(), tr("Enter", "دخول"), 1);
}

static void draw(const struct desktop_input *input)
{
    if (welcome_open) {
        draw_welcome(input);
        const int old_x = cursor_x, old_y = cursor_y;
        cursor_x = input->x;
        cursor_y = input->y;
        blit_rect(0, 0, SCREEN_W, SCREEN_H);
        if (old_x != cursor_x || old_y != cursor_y) {
            if (old_x >= 0) blit_rect(old_x, old_y, icon_cursor.width, icon_cursor.height);
            blit_rect(cursor_x, cursor_y, icon_cursor.width, icon_cursor.height);
        }
        return;
    }
    draw_area(input, (struct box){0, 0, SCREEN_W, SCREEN_H});
}

/* The half-second step: only the clock, the terminal caret and the memory
 * counts change with time, so only the taskbar and those windows redraw. */
#define PANEL_REFRESH_STEPS 10U /* five seconds */
static void draw_tick(const struct desktop_input *input)
{
    draw_area(input, layout_taskbar(SCREEN_W, SCREEN_H));
    if (window_visible(WIN_TERMINAL)) draw_area(input, terminal_rect());
    if (window_visible(WIN_MEMORY)) draw_area(input, memory_rect());
    /* The network and the date change by themselves, but not often. */
    static unsigned steps;
    if (panel_open && (audio_dev_mic_enabled() || ++steps % PANEL_REFRESH_STEPS == 0U))
        draw_area(input, layout_panel(SCREEN_W, SCREEN_H, ui.rtl));
}

/* Redraws only the overlay or taskbar touched by a hover change, avoiding a
 * full-screen TCG blit when sweeping the mouse over menus or the taskbar. */
static void draw_hover(const struct desktop_input *input, int old_x, int old_y)
{
    if (launcher_open) {
        const struct box menu = layout_launcher_menu(SCREEN_W, SCREEN_H, ui.rtl);
        if (box_has(menu, input->x, input->y) && box_has(menu, old_x, old_y)) {
            draw_area(input, menu);
            return;
        }
    }
    if (tab_menu != WIN_NONE) {
        const struct box menu = tab_menu_box();
        if (box_has(menu, input->x, input->y) && box_has(menu, old_x, old_y)) {
            draw_area(input, menu);
            return;
        }
    }
    if (panel_open) {
        const struct box panel = layout_panel(SCREEN_W, SCREEN_H, ui.rtl);
        if (box_has(panel, input->x, input->y) && box_has(panel, old_x, old_y)) {
            draw_area(input, panel);
            return;
        }
    }
    if (input->y >= TASK_Y && old_y >= TASK_Y) {
        draw_area(input, layout_taskbar(SCREEN_W, SCREEN_H));
        return;
    }
    draw(input);
}

/* Reads the screen back and compares every pixel with the finished frame and
 * the pointer over it, so the mapping and the stride hold for all of it. */
static void check_framebuffer(void)
{
    for (int y = 0; y < SCREEN_H; ++y)
        for (int x = 0; x < SCREEN_W; ++x) {
            if ((framebuffer[(usize)y * framebuffer_stride + x] ^ composed_pixel(x, y)) & 0xffffffU)
                fail("framebuffer_readback");
        }
    debug_text("FRAMEBUFFER_READBACK=PASS\n");
}

extern int compat_self_test(void (*log_fn)(const char *));
extern unsigned int run_baremetal_exclusive_harness(void);
extern int fat32_persist_write(const struct fat32_fs *fs, void (*run)(const char *), void (*log)(const char *));
extern int fat32_persist_verify(const struct fat32_fs *fs, void (*log)(const char *));
extern void fat32_persist_power_off(void);

static int ata_fat32_read(void *ctx, uint64_t lba, uint8_t *buf512)
{
    return ata_read_sectors((const struct ata_device *)ctx, lba, 1U, buf512);
}

/* The boot master is never writable through this path. */
static int ata_fat32_write(void *ctx, uint64_t lba, const uint8_t *buf512)
{
    const struct ata_device *dev = (const struct ata_device *)ctx;
    if (!dev || dev->drive != ATA_DRIVE_SLAVE) return -1;
    return ata_write_sectors(dev, lba, 1U, buf512);
}

static int ata_fat32_flush(void *ctx)
{
    return ata_flush((const struct ata_device *)ctx);
}

/* The IDE slave, the one disk that is writable without the QEMU switch. */
static int mount_ide_slave(void)
{
    if (fat32_mount_rw(&disk, ata_fat32_read, ata_fat32_write, &disk_device,
                       disk_device.sectors) != FAT32_OK) return 0;
    fat32_set_flush(&disk, ata_fat32_flush);
    return 1;
}

static int blk_fat32_read(void *ctx, uint64_t lba, uint8_t *buf)
{
    struct blkdev *dev = ctx;
    return dev->read(dev->ctx, lba, 1U, buf);
}

static int blk_fat32_write(void *ctx, uint64_t lba, const uint8_t *buf)
{
    struct blkdev *dev = ctx;
    return dev->write(dev->ctx, lba, 1U, buf);
}

static int blk_fat32_flush(void *ctx)
{
    struct blkdev *dev = ctx;
    return dev->flush(dev->ctx);
}

/* AHCI and NVMe disks are the machine's own on real hardware, so their
 * volumes are read-only unless QEMU passes this fw_cfg file. The one
 * exception is D: on a partition named HADEED (partition_reader.writable). */
static int blk_writable(const struct blkdev *dev)
{
    return dev->write && dev->flush && fw_cfg_has_file("opt/hadeed/storage-rw");
}

static int mount_whole_disk(struct fat32_fs *fs, struct blkdev *dev)
{
    if (!blk_writable(dev))
        return fat32_mount(fs, blk_fat32_read, dev, dev->sectors) == FAT32_OK;
    if (fat32_mount_rw(fs, blk_fat32_read, blk_fat32_write, dev, dev->sectors) != FAT32_OK)
        return 0;
    fat32_set_flush(fs, blk_fat32_flush);
    return 1;
}

/* A partition as a FAT32 sector source: LBA 0 is the partition's first. */
struct partition_reader {
    struct blkdev *dev;
    u64 first, sectors;
    int writable; /* D: on the partition named HADEED */
};
static struct partition_reader disk_partition;
#define PARTITION_SCAN_MAX 16

static int partition_fat32_read(void *ctx, uint64_t lba, uint8_t *buf)
{
    const struct partition_reader *p = ctx;
    if (lba >= p->sectors) return -1;
    return p->dev->read(p->dev->ctx, p->first + lba, 1U, buf);
}

static int partition_fat32_write(void *ctx, uint64_t lba, const uint8_t *buf)
{
    const struct partition_reader *p = ctx;
    if (lba >= p->sectors || !fat32_range_ok(p->first, p->sectors, p->first + lba, 1U)) return -1;
    return p->dev->write(p->dev->ctx, p->first + lba, 1U, buf);
}

static int partition_fat32_flush(void *ctx)
{
    const struct partition_reader *p = ctx;
    return p->dev->flush(p->dev->ctx);
}

static int mount_partition(struct fat32_fs *fs, struct partition_reader *part)
{
    const int own = part->writable && part->dev->write && part->dev->flush;
    if (!own && !blk_writable(part->dev))
        return fat32_mount(fs, partition_fat32_read, part, part->sectors) == FAT32_OK;
    if (fat32_mount_rw(fs, partition_fat32_read, partition_fat32_write, part, part->sectors) != FAT32_OK)
        return 0;
    fat32_set_flush(fs, partition_fat32_flush);
    if (own) debug_text("DISK_D_WRITABLE HADEED partition\n");
    return 1;
}

/* The GPT type of an EFI System Partition, C12A7328-F81F-11D2-BA4B-
 * 00A0C93EC93B as stored on disk. It holds the machine's boot files, so it
 * never gets a drive letter. */
static int partition_is_esp(const struct partition *p)
{
    static const uint8_t ESP_TYPE_GUID[16] = {
        0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
    };
    for (unsigned i = 0; i < sizeof ESP_TYPE_GUID; ++i)
        if (p->type_guid[i] != ESP_TYPE_GUID[i]) return 0;
    return 1;
}

/* A GPT partition named HADEED is the one its owner made for this system. */
static int partition_is_hadeed(const struct partition *p)
{
    return str_eq(p->name, "HADEED") && !partition_is_esp(p);
}

static int klog_dump_to_hadeed(size_t *out_bytes)
{
    if (*(const volatile u64 *)BOOT_INFO_ADDR != BOOT_INFO_UEFI ||
        !disk_ready || !disk_partition.writable || !disk.write_sector) {
        return -1;
    }
    size_t len = 0U;
    const char *data = klog_data(&len);
    if (!data || len == 0U) return -1;
    if (fat32_write_file(&disk, "BOOTLOG.TXT", 0U, (const uint8_t *)data, len,
                         FAT32_WRITE_CREATE | FAT32_WRITE_TRUNC) != FAT32_OK) {
        return -1;
    }
    if (out_bytes) *out_bytes = len;
    debug_value("KLOG_SAVED bytes=", (u64)len);
    return 0;
}

/* After a UEFI boot the disks are the machine's own: there is no IDE boot
 * image or test volume. Prefer the GPT partition named HADEED first (so an
 * earlier unrelated FAT32 partition cannot shadow p6), then fall back to the
 * first non-ESP FAT32 volume found, and start without D: otherwise. */
static void find_storage_fat32(void)
{
    static struct partition parts[PARTITION_SCAN_MAX];
    for (int i = 0; i < disk_count() && !disk_ready; ++i) {
        struct blkdev *dev = disk_get(i);
        if (!dev || dev->sector_size != 512U) continue;
        const int n = partition_scan(dev, parts, PARTITION_SCAN_MAX);
        for (int k = 0; k < n && !disk_ready; ++k) {
            const struct partition *p = &parts[k];
            if (p->first_lba == 0U || p->last_lba < p->first_lba || p->last_lba >= dev->sectors) continue;
            if (!partition_is_hadeed(p)) continue;
            disk_partition.dev = dev;
            disk_partition.first = p->first_lba;
            disk_partition.sectors = p->last_lba - p->first_lba + 1U;
            disk_partition.writable = 1;
            if (mount_partition(&disk, &disk_partition)) {
                disk_ready = 1;
                volume_dev[0] = dev;
                volume_first[0] = p->first_lba;
                debug_text("DISK_UEFI ");
                debug_text(dev->name);
                debug_value(" partition ", p->index);
            }
        }
    }
    for (int i = 0; i < disk_count() && !disk_ready; ++i) {
        struct blkdev *dev = disk_get(i);
        if (!dev || dev->sector_size != 512U) continue;
        if (mount_whole_disk(&disk, dev)) {
            disk_ready = 1;
            volume_dev[0] = dev;
            volume_first[0] = 0U;
            debug_text("DISK_UEFI ");
            debug_text(dev->name);
            debug_text(" whole\n");
            break;
        }
        const int n = partition_scan(dev, parts, PARTITION_SCAN_MAX);
        for (int k = 0; k < n && !disk_ready; ++k) {
            const struct partition *p = &parts[k];
            if (p->first_lba == 0U || p->last_lba < p->first_lba || p->last_lba >= dev->sectors) continue;
            if (partition_is_esp(p)) { debug_text("DISK_UEFI skip ESP\n"); continue; }
            disk_partition.dev = dev;
            disk_partition.first = p->first_lba;
            disk_partition.sectors = p->last_lba - p->first_lba + 1U;
            disk_partition.writable = partition_is_hadeed(p);
            if (mount_partition(&disk, &disk_partition)) {
                disk_ready = 1;
                volume_dev[0] = dev;
                volume_first[0] = p->first_lba;
                debug_text("DISK_UEFI ");
                debug_text(dev->name);
                debug_value(" partition ", p->index);
            }
        }
    }
}

/* The fixture of fat32-d.img on the IDE slave, read back byte for byte, and the
 * same volume on every other disk. Only for a boot that asks for self-tests:
 * a user's disk has none of these files. */
static void check_storage_fat32(void)
{
    debug_value("DISK_READY_INIT ", (u64)(u32)disk_ready);
    static uint8_t multi_buf[16384];
    struct ata_device master;
    struct fat32_fs fs;

    if (ata_identify(ATA_DRIVE_MASTER, &master) != 0 || master.sectors != DESKTOP_IMAGE_SECTORS) {
        fail("ata_master_identify");
    }
    if (fat32_mount(&fs, ata_fat32_read, &master, master.sectors) != FAT32_ERR_BAD_FS) {
        fail("ata_master_not_fat32");
    }
    if (ata_identify(ATA_DRIVE_SLAVE, &disk_device) == 0 && disk_device.present) {
        uint8_t s0_28[ATA_SECTOR_SIZE], s0_48[ATA_SECTOR_SIZE];
        uint8_t small_buf[64];
        size_t out_sz = 0U;

        if (ata_read_sectors_lba28(&disk_device, 0U, 1U, s0_28) != 0) fail("ata_lba28");
        if (disk_device.lba48) {
            if (ata_read_sectors_lba48(&disk_device, 0ULL, 1U, s0_48) != 0) fail("ata_lba48");
            for (size_t i = 0U; i < ATA_SECTOR_SIZE; ++i) {
                if (s0_28[i] != s0_48[i]) fail("ata_lba28_48_mismatch");
            }
        }
        if (!mount_ide_slave()) {
            fail("fat32_slave_mount");
        }
        if (fat32_read_file(&disk, "D:\\HELLO.TXT", small_buf, sizeof(small_buf), &out_sz) != FAT32_OK ||
            out_sz != 16U) {
            fail("fat32_hello");
        }
        static const char expected_hello[] = "HADEED FAT32 OK\n";
        for (size_t i = 0U; i < 16U; ++i) {
            if (small_buf[i] != (uint8_t)expected_hello[i]) fail("fat32_hello_bytes");
        }
        if (fat32_read_file(&disk, "D:\\SUB\\MULTI.BIN", multi_buf, sizeof(multi_buf), &out_sz) != FAT32_OK ||
            out_sz != sizeof(multi_buf)) {
            fail("fat32_multi");
        }
        for (size_t i = 0U; i < sizeof(multi_buf); ++i) {
            if (multi_buf[i] != (uint8_t)((i * 7U + 3U) & 0xFFU)) fail("fat32_multi_bytes");
        }
        if (fat32_read_file(&disk, "D:\\NOPE.TXT", small_buf, sizeof(small_buf), &out_sz) != FAT32_ERR_NOT_FOUND ||
            fat32_read_file(&disk, "D:\\SUB", small_buf, sizeof(small_buf), &out_sz) != FAT32_ERR_IS_DIR) {
            fail("fat32_negative");
        }
        disk_ready = 1;
        volume_dev[0] = &disk_device;
        volume_first[0] = 0U;
        debug_text("FAT32_SLAVE_TEST=PASS\n");
    }
    debug_value("DISK_READY_AFTER_SLAVE ", (u64)(u32)disk_ready);
    for (int i = 0; i < disk_count(); ++i) {
        struct blkdev *dev = disk_get(i);
        struct fat32_fs bfs;
        uint8_t buf[64];
        size_t sz = 0U;
        if (!dev || dev->sector_size != 512U) continue;
        /* A disk that is not the storage test's own is still a volume: it
         * only does not report PASS. mount_volumes finds partitions. */
        if (!mount_whole_disk(&bfs, dev)) {
            debug_text("BLKDEV_FAT32 ");
            debug_text(dev->name);
            debug_text(" whole disk is not FAT32\n");
            continue;
        }
        static const char want[] = "HADEED FAT32 OK\n";
        int same = fat32_read_file(&bfs, "D:\\HELLO.TXT", buf, sizeof(buf), &sz) == FAT32_OK &&
                   sz == 16U;
        for (size_t k = 0U; same && k < 16U; ++k)
            if (buf[k] != (uint8_t)want[k]) same = 0;
        if (same) {
            debug_text("BLKDEV_FAT32 ");
            debug_text(dev->name);
            debug_text("=PASS\n");
        }
        if (!disk_ready) {
            disk = bfs;
            disk_ready = 1;
            volume_dev[0] = dev;
            volume_first[0] = 0U;
            debug_text("DISK_FALLBACK ");
            debug_text(dev->name);
            debug_text("\n");
        }
    }
}

static struct partition_reader disk_c_partition;

static int volume_source_used(const struct blkdev *dev, u64 first);

struct g4_disk_source {
    struct blkdev *dev;
    uint64_t first_lba;
    uint64_t sectors;
};

static int g4_disk_read_sectors(void *user, uint64_t lba, uint32_t sectors, void *buf)
{
    const struct g4_disk_source *src = (const struct g4_disk_source *)user;
    if (!src || !src->dev || !src->dev->read || !buf || !sectors) return -1;
    if (lba >= src->sectors || (uint64_t)sectors > src->sectors - lba) return -2;
    return src->dev->read(src->dev->ctx, src->first_lba + lba, sectors, buf);
}

static uint64_t g4_sectors_to_bytes(uint64_t sectors)
{
    return (sectors > UINT64_MAX / 512ULL) ? UINT64_MAX : sectors * 512ULL;
}

static int g4_find_disk(struct g4_disk_source *out, struct g4q1_header *hdr)
{
    static struct partition parts[PARTITION_SCAN_MAX];
    const int n_disks = disk_count();
    for (int i = 0; i < n_disks; ++i) {
        struct blkdev *dev = disk_get(i);
        if (!dev || !dev->read || dev->sector_size != 512U || dev->sectors < 8ULL)
            continue;
        if (!volume_source_used(dev, 0U)) {
            struct g4_disk_source cand = { dev, 0ULL, dev->sectors };
            if (g4_probe_header(g4_disk_read_sectors, &cand,
                                g4_sectors_to_bytes(dev->sectors), hdr) == NULL) {
                *out = cand;
                return 1;
            }
        }
        const int n = partition_scan(dev, parts, PARTITION_SCAN_MAX);
        for (int k = 0; k < n && k < PARTITION_SCAN_MAX; ++k) {
            const struct partition *p = &parts[k];
            if (partition_is_esp(p) || volume_source_used(dev, p->first_lba))
                continue;
            if (p->last_lba < p->first_lba) continue;
            const uint64_t psec = p->last_lba - p->first_lba + 1ULL;
            if (psec < 8ULL) continue;
            struct g4_disk_source cand = { dev, p->first_lba, psec };
            if (g4_probe_header(g4_disk_read_sectors, &cand,
                                g4_sectors_to_bytes(psec), hdr) == NULL) {
                *out = cand;
                return 1;
            }
        }
    }
    return 0;
}

static void g4_boot_progress(void *user, uint32_t pos, uint32_t layer, uint32_t n_layers)
{
    (void)user;
    if (layer == 0U || layer == 14U || layer == 29U || layer == 44U || layer + 1U == n_layers) {
        debug_text("G4_PROGRESS pos=");
        debug_number((u64)pos);
        debug_text(" layer=");
        debug_number((u64)(layer + 1U));
        debug_text("/");
        debug_number((u64)n_layers);
        debug_text("\n");
    }
}

static void run_g4_full_boot_test(void)
{
    static struct g4_disk_source g4_src;
    static struct g4q1_header g4_hdr;
    static struct g4_engine_state g4_eng;
    if (!g4_find_disk(&g4_src, &g4_hdr)) {
        fail("g4_disk_not_found");
    }
    debug_text("G4_DISK found=");
    debug_text(g4_src.dev->name);
    debug_text(" lba=");
    debug_number((u64)g4_src.first_lba);
    debug_text(" layers=");
    debug_number((u64)g4_hdr.n_layers);
    debug_text(" file_bytes=");
    debug_number((u64)g4_hdr.file_bytes);
    debug_text("\n");

    const int avx2 = smp_avx2_ready();
    q4_bridge_set_avx2(avx2);
    debug_text("G4_ISA avx2=");
    debug_number((u64)avx2);
    debug_text(" workers=");
    debug_number((u64)smp_worker_count());
    debug_text("\n");

    /* Order 15 = 128 MiB contiguous identity-mapped RAM (>= 72 MiB G4_ARENA_BYTES). */
    const u64 arena_phys = page_alloc(15U);
    if (!arena_phys) fail("g4_arena_oom");

    struct g4_engine_cfg cfg;
    cfg.read_sectors = g4_disk_read_sectors;
    cfg.read_user = &g4_src;
    cfg.disk_bytes = g4_sectors_to_bytes(g4_src.sectors);
    cfg.arena = (void *)(uintptr_t)arena_phys;
    cfg.arena_bytes = HADEED_PAGE_SIZE << 15U;
    cfg.max_layers = fw_cfg_has_file("opt/hadeed/g4-layers-1") ? 1U : g4_hdr.n_layers;
    cfg.progress = g4_boot_progress;
    cfg.progress_user = 0;

    if (g4_engine_init(&g4_eng, &cfg) != 0) {
        page_free(arena_phys, 15U);
        q4_bridge_set_avx2(0);
        fail("g4_engine_init");
    }

    /* Fixed Arabic prompt: "عاصمة السعودية هي" */
    static const uint32_t prompt[5] = { 2U, 236941U, 191780U, 128096U, 15008U };
    uint32_t tok0 = 0U, bits0 = 0U;
    uint32_t tok1 = 0U, bits1 = 0U;
    const u64 t0 = delay_now_ms();
    if (g4_engine_step(&g4_eng, prompt, 5U, &tok0, &bits0) != 0) {
        page_free(arena_phys, 15U);
        q4_bridge_set_avx2(0);
        fail("g4_step0");
    }
    const u64 t1 = delay_now_ms();
    debug_text("G4_TOK0 id=");
    debug_number((u64)tok0);
    debug_text(" ms=");
    debug_number(t1 - t0);
    debug_text(" bytes_read=");
    debug_number((u64)g4_eng.bytes_read);
    debug_text("\n");

    if (!fw_cfg_has_file("opt/hadeed/g4-gen-1")) {
        const u64 t2 = delay_now_ms();
        if (g4_engine_step(&g4_eng, &tok0, 1U, &tok1, &bits1) != 0) {
            page_free(arena_phys, 15U);
            q4_bridge_set_avx2(0);
            fail("g4_step1");
        }
        const u64 t3 = delay_now_ms();
        debug_text("G4_TOK1 id=");
        debug_number((u64)tok1);
        debug_text(" ms=");
        debug_number(t3 - t2);
        debug_text(" bytes_read=");
        debug_number((u64)g4_eng.bytes_read);
        debug_text("\n");
    }

    debug_text("G4_FULL_BOOT ok=1 layers=");
    debug_number((u64)g4_eng.n_layers);
    debug_text(" tok0=");
    debug_number((u64)tok0);
    debug_text(" tok1=");
    debug_number((u64)tok1);
    debug_text("\n");

    page_free(arena_phys, 15U);
    q4_bridge_set_avx2(0);
}

static int volume_source_used(const struct blkdev *dev, u64 first)
{
    return (disk_ready && volume_dev[0] == dev && volume_first[0] == first) ||
           (disk_c_ready && volume_dev[1] == dev && volume_first[1] == first);
}

/* Mounts one source in the first free letter, D: then C:. */
static int mount_source(struct blkdev *dev, u64 first, u64 sectors, int whole, int hadeed)
{
    if (volume_source_used(dev, first)) return 0;
    const int slot = !disk_ready ? 0 : !disk_c_ready ? 1 : -1;
    if (slot < 0) return 0;
    struct fat32_fs *fs = slot ? &disk_c : &disk;
    struct partition_reader *part = slot ? &disk_c_partition : &disk_partition;
    int mounted;
    if (whole) {
        /* On a partitioned disk that finds the first partition only: the scan
         * after this one finds them all. */
        mounted = mount_whole_disk(fs, dev) && fs->part_lba == 0U;
    } else {
        part->dev = dev;
        part->first = first;
        part->sectors = sectors;
        part->writable = hadeed && slot == 0;
        mounted = mount_partition(fs, part);
    }
    if (!mounted) return 0;
    volume_dev[slot] = dev;
    volume_first[slot] = first;
    if (slot) disk_c_ready = 1;
    else disk_ready = 1;
    debug_text(slot ? "DISK_C " : "DISK_D ");
    debug_text(dev->name);
    debug_value(" lba ", first);
    return 1;
}

/* Fills the free drive letters from every block device: a whole-disk FAT32
 * volume, else each GPT or MBR partition. Mounted letters stay as they are,
 * so running it again (the settings Repair button) only adds what is new. */
static void mount_volumes(void)
{
    static struct partition parts[PARTITION_SCAN_MAX];
    if (*(const volatile u64 *)BOOT_INFO_ADDR != BOOT_INFO_UEFI && !disk_ready &&
        ata_identify(ATA_DRIVE_SLAVE, &disk_device) == 0 && disk_device.present &&
        mount_ide_slave()) {
        disk_ready = 1;
        volume_dev[0] = &disk_device;
        volume_first[0] = 0U;
        debug_text("DISK_D ide slave\n");
    }
    for (int i = 0; i < disk_count() && !(disk_ready && disk_c_ready); ++i) {
        struct blkdev *dev = disk_get(i);
        if (!dev || dev->sector_size != 512U) continue;
        if (volume_source_used(dev, 0U) || mount_source(dev, 0U, dev->sectors, 1, 0)) continue;
        const int n = partition_scan(dev, parts, PARTITION_SCAN_MAX);
        for (int k = 0; k < n && k < PARTITION_SCAN_MAX; ++k) {
            const struct partition *p = &parts[k];
            if (p->first_lba == 0U || p->last_lba < p->first_lba || p->last_lba >= dev->sectors) continue;
            if (partition_is_esp(p)) continue;
            (void)mount_source(dev, p->first_lba, p->last_lba - p->first_lba + 1U, 0,
                               partition_is_hadeed(p));
        }
    }
}

/* Wi-Fi is a PCI network controller of the "other" kind or a wireless
 * controller (class 0x0D, 802.11); Bluetooth is wireless subclass 0x11.
 * A USB adapter is not on PCI and is not seen here. */
static void scan_wireless(void)
{
    static struct pci_device devs[64];
    const int n = pci_scan(pci_cfg_read32, 0, devs, 64);
    for (int i = 0; i < n && i < 64; ++i) {
        const struct pci_device *d = &devs[i];
        if (!wifi_found && (pci_kind_of(d) == PCI_WIFI ||
                            (d->class_code == 0x0D && (d->subclass == 0x20 || d->subclass == 0x21 || d->subclass == 0x80)))) {
            wifi_adapter = *d;
            wifi_found = 1;
        }
        if (!bluetooth_found && d->class_code == 0x0D && d->subclass == 0x11) {
            bluetooth_adapter = *d;
            bluetooth_found = 1;
        }
    }
    debug_value("DESKTOP_WIFI_ADAPTERS ", (u64)wifi_found);
    debug_value("DESKTOP_BLUETOOTH_ADAPTERS ", (u64)bluetooth_found);
}

static void check_high_paging(void)
{
    const u64 high_phys = page_alloc(0U);
    volatile u32 *const direct = (volatile u32 *)(usize)high_phys;
    u64 va = 0UL;
    if (high_phys < 0x00400000UL) fail("high_paging_phys_low");
    *direct = 0xCAFEBABEU;
    for (u64 i = 0UL; i < 20UL; ++i) {
        va = PAGING_TEST_VA + i * 0x00200000UL;
        if (map_page_4k(high_phys, va) != 0) fail("high_paging_map");
    }
    volatile u32 *const mapped = (volatile u32 *)(usize)va;
    if (*mapped != 0xCAFEBABEU) fail("high_paging_readback");
    *mapped = 0x12345678U;
    if (*direct != 0x12345678U) fail("high_paging_writeback");
    debug_text("HIGH_PAGING_TEST=PASS\n");
}

static void desktop_llm_parallel(void *user, uint64_t count, uint32_t max_workers,
                                 llm_range_fn fn, void *fn_ctx)
{
    (void)user;
    smp_parallel_for_capped(count, max_workers, fn, fn_ctx);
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
    codec_memory_init();
    boot_stage_mark(6);
    /* QEMU-only: a normal boot does none of the self-tests. */
    const int self_test = fw_cfg_has_file("opt/hadeed/self-test");
    if (self_test) check_high_paging();
    boot_stage_mark(7);
    pci_probe_debug();
    boot_stage_mark(8);
    (void)ahci_probe_debug();
    boot_stage_mark(9);
    (void)nvme_probe_debug();
    (void)virtio_blk_probe_debug();
    boot_stage_mark(10);
    usb_probe = xhci_probe_debug();
    if (virtio_gpu_probe() == 0) {
        /* Dynamically adopt VirtIO-GPU mode when it fits our screen limits;
         * otherwise keep VBE/UEFI GOP fallback. */
        const int gw = (int)virtio_gpu_width();
        const int gh = (int)virtio_gpu_height();
        if (virtio_gpu_framebuffer() != NULL &&
            display_set_resolution(gw, gh) == 0) {
            debug_text("DISPLAY_BACKEND=virtio-gpu\n");
        }
    }
    power_init();
    boot_stage_mark(11);
    if (self_test && compat_self_test(debug_text) != 0) fail("compat_pe_test");
    if (self_test && run_baremetal_exclusive_harness() != 0U) fail("exclusive_harness");
    boot_stage_mark(12);
    native_object_system_init();
    net_dev_set_clock(clock_ms);
    if (net_dev_probe() == 0 && fw_cfg_has_file("opt/hadeed/net-test") &&
        net_dev_self_test() != 0)
        fail("net_self_test");
    if (audio_dev_probe() != AUDIO_BACKEND_SILENT && fw_cfg_has_file("opt/hadeed/audio-tone")) {
        audio_dev_set_volume(50U);
        debug_text("AUDIO_VOLUME percent=50\n");
        if (audio_dev_self_test() != 0)
            fail("audio_self_test");
    }
    boot_stage_mark(13);
    if (*(const volatile u64 *)BOOT_INFO_ADDR == BOOT_INFO_UEFI) find_storage_fat32();
    else if (self_test) check_storage_fat32();
    mount_volumes();
    if (!disk_ready) debug_text("DISK_D none: no FAT32 volume\n");
    load_settings();
    scan_wireless();
    register_pci_objects();
    sync_volume_objects();
    boot_stage_mark(14);
    wm_init(&shell_wm, SCREEN_W, SCREEN_H, TASK_Y);
    wm_ready_flag = 1;
    boot_substage_mark(1);
    start_ui();
    /* Windows start closed; show_window creates each in the WM on first open. */
    for (int id = 0; id < WIN_COUNT; ++id)
        windows[id].r = box_mirror_rtl(windows[id].r, SCREEN_W, ui.rtl);
    document_load(&doc, 0, 0);
    boot_substage_mark(2);
    update_document();
    boot_substage_mark(3);
    if (desktop_input_init(&input, SCREEN_W, SCREEN_H) && !xhci_hid_count()) {
        boot_ps2_failure_mark();
    }
    desktop_state = &input;
    boot_substage_mark(4);
    pic_remap_irq0();
    boot_substage_mark(5);
    {
        uint32_t eax = 1U, ebx = 0U, ecx = 0U, edx = 0U;
        uint64_t hpet_mmio = 0ULL;
        static struct acpi_madt madt;
        const int force_x2apic = fw_cfg_has_file("opt/hadeed/force-x2apic");
        const int corrupt_madt = fw_cfg_has_file("opt/hadeed/corrupt-madt");
        /* QEMU-only: faults of real machines, for smp-boot. */
        const unsigned apic_faults =
            (fw_cfg_has_file("opt/hadeed/lapic-cal-skip-pit") ? APIC_TEST_SKIP_PIT : 0U) |
            (fw_cfg_has_file("opt/hadeed/lapic-timer-dead") ? APIC_TEST_DEAD_TIMER : 0U) |
            (fw_cfg_has_file("opt/hadeed/hpet-stuck") ? APIC_TEST_STUCK_HPET : 0U);
        __asm__ volatile ("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
        if (force_x2apic) (void)apic_enable_x2apic();
        (void)power_read_hpet(&hpet_mmio);
        if ((edx & (1U << 9)) != 0U &&
            power_read_madt_checked(&madt, corrupt_madt) &&
            apic_init_madt(&madt, hpet_mmio, apic_faults) == 0) {
            if (fw_cfg_has_file("opt/hadeed/madt-bad-cpus")) {
                /* The broadcast ID, one that is CPU 0 in 8 bits, one not present. */
                static const struct acpi_madt_cpu bad[] = {
                    {0U, 0xFFU, ACPI_MADT_CPU_ENABLED}, {0U, 0x100U, ACPI_MADT_CPU_ENABLED}, {0U, 9U, 2U}};
                for (unsigned i = 0U; i < 3U && madt.cpu_count < ACPI_MADT_MAX_CPUS; ++i)
                    madt.cpus[madt.cpu_count++] = bad[i];
            }
            desktop_input_irq_enable();
            boot_substage_mark(6);
            (void)smp_boot_aps(&madt, fw_cfg_has_file("opt/hadeed/late-ap"));
            if (smp_worker_count() > 1U) {
                if (smp_self_test() == 0) {
                    llm_set_parallel(desktop_llm_parallel, 0);
                    q4_bridge_set_parallel(desktop_llm_parallel, 0, smp_worker_count());
                }
            }
            if (fw_cfg_has_file("opt/hadeed/q4-bridge-test")) {
                u64 q4_hash = 0UL;
                const u32 nw = smp_worker_count();
                if (q4_bridge_kernel_self_test(nw, &q4_hash) != 0)
                    fail("q4_bridge_test");
                debug_value("Q4_BRIDGE_BOOT ok=1 workers=", (u64)nw);
                debug_value("Q4_BRIDGE_HASH ", q4_hash);
            }
            if (fw_cfg_has_file("opt/hadeed/g4-run-test")) {
                run_g4_full_boot_test();
            }
            if (fw_cfg_has_file("opt/hadeed/stray-vector")) apic_send_self(0x40U);
            boot_substage_mark(7);
        } else {
            desktop_input_irq_enable();
            boot_substage_mark(6);
            pit_init_100hz();
            boot_substage_mark(7);
            debug_text("APIC_MODE pic_fallback=1\n");
        }
    }
    const int ring3_status = user_init();
    boot_substage_mark(8);
    if (ring3_status != 0) debug_value("RING3_INIT_FAILED ", (u64)(-ring3_status));
    boot_stage_mark(15);
    __asm__ volatile ("sti" : : : "memory");
    /* QEMU-only: whether timer interrupts keep coming. */
    if (fw_cfg_has_file("opt/hadeed/tick-test")) {
        delay_ms(200U);
        debug_value("TICKS_IN_200_MS ", g_ticks);
    }
    /* QEMU-only: the ring 3 programs, then the desktop carries on. */
    if (fw_cfg_has_file("opt/hadeed/ring3-test") && user_self_test(debug_line) != 0)
        fail("ring3_test");
    /* QEMU-only: DHCP, DNS over TCP and HTTP against the test forwarders. */
    if (net_dev_iface() && fw_cfg_has_file("opt/hadeed/net-stack-test") &&
        net_dev_stack_test() != 0)
        fail("net_stack_test");
    /* QEMU-only: the two boots of fat32-persist-boot, on a scratch D:. */
    if (fw_cfg_has_file("opt/hadeed/fat32-write")) {
        if (fat32_persist_write(volume_of('D'), term_run, debug_text) != 0) fail("fat32_persist_write");
        fat32_persist_power_off();
    }
    if (fw_cfg_has_file("opt/hadeed/fat32-verify")) {
        if (fat32_persist_verify(volume_of('D'), debug_text) != 0) fail("fat32_persist_verify");
        fat32_persist_power_off();
    }
    draw(&input);
    if (self_test) check_framebuffer();
    last_second = g_ticks / 50UL;
    if (!fw_cfg_has_file("opt/hadeed/audio-tone"))
        audio_dev_play_cue(AUDIO_CUE_BOOT);
    debug_text("HADEED_DESKTOP_READY ");
    debug_number((u64)SCREEN_W);
    debug_text("x");
    debug_number((u64)SCREEN_H);
    debug_text(" olive.c\nUSABLE_PAGES ");
    debug_number(usable_pages);
    debug_text("\nMEMORY_MAPPED_GIB ");
    debug_number(memory_mapped_gib());
    debug_text(" META_PAGES ");
    debug_number(memory_meta_pages());
    debug_text(" NONUSABLE_MAPPED ");
    debug_number(memory_nonusable_mapped_above_1g());
    debug_text("\nBACKBUFFER_BYTES "); debug_number(BACK_BYTES);
    debug_text("\n");
    {
        struct rtc_time boot_time;
        char day[RTC_DATE_CHARS], hms[RTC_TIME_CHARS];
        if (local_time(&boot_time)) {
            rtc_format_date(&boot_time, day);
            rtc_format_time(&boot_time, hms);
            debug_text("DESKTOP_CLOCK "); debug_text(day);
            debug_text(" "); debug_text(hms); debug_text("\n");
        } else {
            debug_text("DESKTOP_CLOCK unavailable\n");
        }
    }
    (void)klog_dump_to_hadeed(0);
    /* QEMU-only: win32-file-boot runs its probes from a scratch D:. */
    if (fw_cfg_has_file("opt/hadeed/win32-file-test")) {
        term_run("win32 D:\\DEL.EXE");
        term_run("win32 D:\\CTL.EXE");
        fat32_persist_power_off();
    }

    /* QEMU-only: power-test, which expects the machine to stop by itself. */
    if (fw_cfg_has_file("opt/hadeed/power-off-test")) request_power(1, 1);
    if (fw_cfg_has_file("opt/hadeed/restart-test")) request_power(0, 1);

    int irq_reported = 0;
    unsigned usb_seen = xhci_generation(), keyboards = xhci_keyboard_count(), mice = xhci_mouse_count();
    for (;;) {
        const int old_x = input.x, old_y = input.y;
        int changed = 0;
        desktop_input_poll(&input);
        if (!irq_reported && desktop_input_irq_count(0) && desktop_input_irq_count(1)) {
            debug_text("PS2_INTERRUPTS=PASS\n");
            irq_reported = 1;
        }
        if (welcome_open) {
            if (!welcome_ball_ready) {
                welcome_reset_ball();
                welcome_ball_ready = 1;
                welcome_last_tick = g_ticks;
            }
            int welcome_changed = 0;
            int enter_close = input.key == DESKTOP_KEY_ENTER;
            for (unsigned i = 0; i < input.text_len; ++i)
                if (input.text[i] == '\n') enter_close = 1;
            if ((input.pressed & 1U) && box_has(welcome_enter_box(), input.x, input.y))
                enter_close = 1;
            if (enter_close) {
                welcome_open = 0;
                welcome_dragging = 0;
                changed = 1;
                debug_text("DESKTOP_WELCOME_CLOSE\n");
                draw(&input);
                last_second = g_ticks / 50UL;
                net_dev_poll();
                audio_dev_pump();
                __asm__ volatile ("sti; hlt" : : : "memory");
                continue;
            }
            if ((input.pressed & 1U) && !welcome_flying && !welcome_dragging) {
                const int bx = welcome_unfixed(welcome_ball_x);
                const int by = welcome_unfixed(welcome_ball_y);
                const int dx = input.x - bx, dy = input.y - by;
                if (dx * dx + dy * dy <= 56 * 56) {
                    welcome_dragging = 1;
                    welcome_changed = 1;
                }
            }
            if (welcome_dragging) {
                if (input.released & 1U) {
                    int dx = 190 - input.x;
                    int dy = (SCREEN_H - 170) - input.y;
                    const int dist = welcome_isqrt(dx * dx + dy * dy);
                    if (dist > 180) {
                        dx = dx * 180 / dist;
                        dy = dy * 180 / dist;
                    }
                    welcome_dragging = 0;
                    welcome_changed = 1;
                    if (dx * dx + dy * dy < 8 * 8) {
                        welcome_reset_ball();
                    } else {
                        welcome_ball_vx = (int32_t)(dx * 3277);
                        welcome_ball_vy = (int32_t)(dy * 3277);
                        welcome_flying = 1;
                    }
                } else {
                    const int hx = 190, hy = SCREEN_H - 170;
                    const int dx = input.x - hx, dy = input.y - hy;
                    int px = input.x, py = input.y;
                    if (dx * dx + dy * dy > 180 * 180) {
                        const int dist = welcome_isqrt(dx * dx + dy * dy);
                        if (dist > 0) {
                            px = hx + dx * 180 / dist;
                            py = hy + dy * 180 / dist;
                        }
                    }
                    px = clamp(px, 14, SCREEN_W - 14);
                    py = clamp(py, 14, SCREEN_H - 14);
                    welcome_ball_x = welcome_fixed(px);
                    welcome_ball_y = welcome_fixed(py);
                    welcome_changed = 1;
                }
            }
            const int was_flying = welcome_flying;
            welcome_physics();
            {
                const int moved = input.x != old_x || input.y != old_y;
                const int over_enter = box_has(welcome_enter_box(), input.x, input.y);
                const int was_over_enter = box_has(welcome_enter_box(), old_x, old_y);
                if (welcome_changed || welcome_dragging || was_flying ||
                    (moved && (over_enter || was_over_enter))) {
                    draw(&input);
                    last_second = g_ticks / 50UL;
                } else if (moved) {
                    cursor_move(input.x, input.y);
                }
            }
            net_dev_poll();
            audio_dev_pump();
            __asm__ volatile ("sti; hlt" : : : "memory");
            continue;
        }
        if (ui_asking() && answer_question(&input)) {
            dragging = 0;
            changed = 1;
        }
        const int launcher_before = launcher_open;
        const int focus = launcher_open ? WIN_NONE : top_window();
        const int editing = focus == WIN_DOCUMENT;
        const int typing = focus == WIN_TERMINAL || editing || takes_keys(focus);
        if (launcher_open && input.text_len) {
            for (unsigned i = 0; i < input.text_len && launcher_open; ++i) launcher_key(input.text[i]);
            changed = 1;
        }
        if (launcher_open && launcher_before) {
            if (input.key == DESKTOP_KEY_DOWN || input.key == DESKTOP_KEY_UP) {
                launcher_step(input.key == DESKTOP_KEY_DOWN ? 1 : -1);
                input.key = DESKTOP_KEY_NONE;
                changed = 1;
            } else if (input.key == DESKTOP_KEY_HOME || input.key == DESKTOP_KEY_END) {
                launcher_selected = input.key == DESKTOP_KEY_HOME ? launcher_first_match()
                                                                  : launcher_last_match();
                if (launcher_selected >= 0) debug_value("DESKTOP_LAUNCHER_SELECT ", (u64)launcher_selected);
                input.key = DESKTOP_KEY_NONE;
                changed = 1;
            } else if (input.key == DESKTOP_KEY_ENTER) {
                const int row = launcher_active_row();
                input.key = DESKTOP_KEY_NONE;
                if (row >= 0) {
                    set_launcher(0);
                    run_action(launcher_actions[row]);
                }
                changed = 1;
            }
        }
        if (typing && input.text_len) {
            for (unsigned i = 0; i < input.text_len; ++i) {
                if (takes_keys(focus)) ui_char(ui_of(focus), input.text[i]);
                else if (editing) document_key(input.text[i]);
                else term_key(input.text[i]);
            }
            if (editing) {
                update_document();
                debug_value("DESKTOP_DOCUMENT_BYTES ", (u64)doc.length);
            }
            changed = 1;
        }
        /* In the document the arrows move the caret, by what is on screen:
         * the left key goes forward in a right-to-left line. */
        if (editing && input.key >= DESKTOP_KEY_LEFT && input.key <= DESKTOP_KEY_DOWN) {
            const int rtl = doc.line[document_cursor_line(&doc)].right_to_left;
            if (input.key == DESKTOP_KEY_LEFT) document_step(&doc, rtl);
            else if (input.key == DESKTOP_KEY_RIGHT) document_step(&doc, !rtl);
            else document_step_line(&doc, input.key == DESKTOP_KEY_DOWN);
            input.key = DESKTOP_KEY_NONE;
            update_document();
            changed = 1;
        }
        const int ctrl = (input.modifiers & INPUT_MOD_CTRL) != 0U;
        if (editing && !picture.width &&
            (input.key == DESKTOP_KEY_HOME || input.key == DESKTOP_KEY_END || input.key == DESKTOP_KEY_DELETE)) {
            const struct document_line line = doc.line[document_cursor_line(&doc)];
            if (input.key == DESKTOP_KEY_HOME) doc.cursor = ctrl ? 0 : line.start;
            else if (input.key == DESKTOP_KEY_END) {
                /* The end of every line but the last is the start of the next. */
                const int last = ctrl || line.end == doc.length;
                doc.cursor = last ? doc.length : line.end;
                if (!last || (!ctrl && line.end > line.start && doc.text[line.end - 1] == '\n'))
                    document_step(&doc, 0);
            } else {
                const int at = doc.cursor;
                document_step(&doc, 1);
                if (doc.cursor != at) { document_backspace(&doc); doc_unsaved = 1; }
                debug_value("DESKTOP_DOCUMENT_BYTES ", (u64)doc.length);
            }
            update_document();
            changed = 1;
        }
        if (focus == WIN_TERMINAL && term_control(input.key, ctrl)) {
            input.key = DESKTOP_KEY_NONE;
            changed = 1;
        }
        if (takes_keys(focus) && tab_menu == WIN_NONE && !panel_open && ui_press(focus, input.key)) {
            input.key = DESKTOP_KEY_NONE;
            changed = 1;
        }
        switch (input.key) {
        case DESKTOP_KEY_MEMORY:
            if (!typing && !launcher_open) { set_window(!window_visible(WIN_MEMORY)); changed = 1; }
            break;
        case DESKTOP_KEY_ESCAPE:
            if (tab_menu != WIN_NONE) set_tab_menu(WIN_NONE);
            else if (launcher_open) set_launcher(0);
            else if (panel_open) set_panel(0);
            else close_window(top_window());
            changed = 1;
            break;
        case DESKTOP_KEY_ALT_TAB:
            set_launcher(0);
            cycle_window();
            changed = 1;
            break;
        case DESKTOP_KEY_CTRL_ALT_T:
            set_launcher(0);
            debug_text("DESKTOP_CTRL_ALT_T\n");
            open_terminal();
            changed = 1;
            break;
        case DESKTOP_KEY_MAXIMIZE:
            if (top_window() != WIN_NONE) { maximize_window(top_window()); changed = 1; }
            break;
        case DESKTOP_KEY_MINIMIZE:
            if (top_window() != WIN_NONE) {
                if (window_mode(top_window()) == WM_MAXIMIZED) restore_window(top_window());
                else minimize_window(top_window());
                changed = 1;
            }
            break;
        case DESKTOP_KEY_EDGE_LEFT:
        case DESKTOP_KEY_EDGE_RIGHT:
            move_to_edge(top_window(), input.key == DESKTOP_KEY_EDGE_RIGHT);
            changed = 1;
            break;
        case DESKTOP_KEY_NEW:
            if (editing) { new_document(); changed = 1; }
            break;
        case DESKTOP_KEY_SAVE:
            if (editing) { save_document(); changed = 1; }
            break;
        case DESKTOP_KEY_START:
            set_tab_menu(WIN_NONE);
            set_launcher(!launcher_open);
            changed = 1;
            break;
        case DESKTOP_KEY_CLOSE:
            close_window(top_window());
            changed = 1;
            break;
        case DESKTOP_KEY_SHOW_DESKTOP:
            set_launcher(0);
            set_panel(0);
            show_desktop();
            changed = 1;
            break;
        case DESKTOP_KEY_FILES:
            set_launcher(0);
            set_files(1);
            changed = 1;
            break;
        case DESKTOP_KEY_INPUT_LANGUAGE:
            if (editing) { set_document_keys(!doc_arabic_keys); changed = 1; }
            break;
        case DESKTOP_KEY_LEFT: input.x -= 12; break;
        case DESKTOP_KEY_RIGHT: input.x += 12; break;
        case DESKTOP_KEY_UP: input.y -= 12; break;
        case DESKTOP_KEY_DOWN: input.y += 12; break;
        case DESKTOP_KEY_ENTER:
            if (!typing && !launcher_query_len && launcher_before == launcher_open) {
                click(input.x, input.y);
                changed = 1;
            }
            break;
        default: break;
        }
        if (input.x < 0) input.x = 0;
        if (input.y < 0) input.y = 0;
        if (input.x >= (int)SCREEN_W) input.x = SCREEN_W - 1;
        if (input.y >= (int)SCREEN_H) input.y = SCREEN_H - 1;
        if (input.pressed & 1U) { click(input.x, input.y); changed = 1; }
        if (input.pressed & 2U) { set_tab_menu(tab_at(input.x, input.y)); changed = 1; }
        if (dragging && ((input.buttons | input.released) & 1U)) {
            struct box *w = &windows[drag_window].r;
            const int x = clamp(input.x - drag_dx, 0, SCREEN_W - w->w);
            const int y = clamp(input.y - drag_dy, 0, TASK_Y - w->h);
            if (x != w->x || y != w->y) {
                w->x = x;
                w->y = y;
                if (wm_move(&shell_wm, (uint32_t)drag_window,
                            (struct wm_rect){w->x, w->y, w->w, w->h}) != 0)
                    fail("wm_move");
                changed = 1;
            }
        }
        if (input.released & 1U) dragging = 0;
        if (notice_shown() && g_ticks >= notice_end) { notice_end = 0UL; changed = 1; }
        if (usb_seen != xhci_generation()) {
            const unsigned k = xhci_keyboard_count(), n = xhci_mouse_count();
            show_notice(k > keyboards ? tr("USB keyboard connected", "وُصلت لوحة مفاتيح USB")
                      : n > mice ? tr("USB mouse connected", "وُصلت فأرة USB")
                      : k < keyboards ? tr("USB keyboard removed", "أُزيلت لوحة مفاتيح USB")
                      : n < mice ? tr("USB mouse removed", "أُزيلت فأرة USB")
                      : tr("A USB port changed; no driver for the device",
                           "تغير منفذ USB، ولا مشغّل للجهاز"));
            usb_seen = xhci_generation();
            keyboards = k;
            mice = n;
            changed = 1;
        }
        /* Half-second steps: the clock and the terminal caret. */
        const u64 second = g_ticks / 50UL;
        const int moved = input.x != old_x || input.y != old_y;
        if (changed) {
            draw(&input);
            last_second = second;
        } else if (moved && hover_id(input.x, input.y) != hover_id(old_x, old_y)) {
            draw_hover(&input, old_x, old_y);
            last_second = second;
        } else if (second != last_second) {
            draw_tick(&input);
            last_second = second;
        } else if (moved) {
            cursor_move(input.x, input.y);
        }
        net_dev_poll();
        audio_dev_pump();
        if (!desktop_input_pending())
            __asm__ volatile ("sti; hlt" : : : "memory");
    }
}
