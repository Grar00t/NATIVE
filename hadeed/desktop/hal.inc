/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * Included by main.c: the hardware abstraction layer of ui/ (ui/hal.h) over
 * the desktop's canvas, fonts, FAT32 volumes and drivers, and the windows of
 * the C++ applications. */

static u32 hal_color(enum hal_ink ink)
{
    switch (ink) {
    case HAL_SURFACE: return PAL->bg_surface;
    case HAL_PANEL: return PAL->bg_panel;
    case HAL_BORDER: return PAL->border_subtle;
    case HAL_BORDER_STRONG: return PAL->border_control;
    case HAL_MUTED: return PAL->text_muted;
    case HAL_ACCENT: return PAL->accent;
    case HAL_ACCENT_TEXT: return PAL->accent_text;
    default: return PAL->text_primary;
    }
}

static void hal_fill(struct hal_box b, enum hal_ink ink)
{
    fill(canvas, (struct box){b.x, b.y, b.w, b.h}, hal_color(ink));
}

/* The clip of the area being painted; an application's clip only narrows it. */
static struct { int x0, y0, x1, y1; } hal_area;

static void hal_clip(const struct hal_box *b)
{
    int x0 = hal_area.x0, y0 = hal_area.y0, x1 = hal_area.x1, y1 = hal_area.y1;
    if (b) {
        if (b->x > x0) x0 = b->x;
        if (b->y > y0) y0 = b->y;
        if (b->x + b->w < x1) x1 = b->x + b->w;
        if (b->y + b->h < y1) y1 = b->y + b->h;
        if (x1 < x0) x1 = x0;
        if (y1 < y0) y1 = y0;
    }
    theme_clip_set((struct box){x0, y0, x1 - x0, y1 - y0});
}

/* An application's text may hold a file's bytes: a character without a glyph
 * shows as "?", and text too long for one line is not drawn. */
static const struct text_line *hal_line(enum hal_font font, const char *utf8)
{
    static struct text_line line;
    return text_layout(font == HAL_FONT_UI ? &face_ui : &face_mono, utf8, TEXT_AUTO, &line) ? NULL : &line;
}

static int hal_text_width(enum hal_font font, const char *utf8)
{
    const struct text_line *line = hal_line(font, utf8);
    return line ? line->width : 0;
}

static void hal_text(enum hal_font font, int x, int baseline, enum hal_align align, const char *utf8,
                     enum hal_ink ink)
{
    const struct text_line *line = hal_line(font, utf8);
    u32 color = hal_color(ink);
    if (!line) return;
    if (align == HAL_CENTER) x -= line->width / 2;
    else if (align == HAL_RIGHT) x -= line->width;
    text_render(font == HAL_FONT_UI ? &face_ui : &face_mono, line, x, baseline, plot_ink, &color);
}

static enum hal_file hal_read_file(const char *name, void *bytes, size_t capacity, size_t *size)
{
    char path[TERM_COLS + 4];
    const struct fat32_fs *fs = drive_path(name, path, sizeof path);
    const int rc = fs ? fat32_read_file(fs, path, bytes, capacity, size) : FAT32_ERR_READ_ONLY;
    return rc == FAT32_OK ? HAL_FILE_OK : rc == FAT32_ERR_NOT_FOUND ? HAL_FILE_MISSING
         : rc == FAT32_ERR_TOO_LARGE ? HAL_FILE_TOO_LARGE : HAL_FILE_FAILED;
}

static enum hal_file hal_write_file(const char *name, const void *bytes, size_t size)
{
    char path[TERM_COLS + 4];
    const struct fat32_fs *fs = drive_path(name, path, sizeof path);
    return fs && fat32_write_file(fs, path, 0U, bytes, size, FAT32_WRITE_CREATE | FAT32_WRITE_TRUNC) == FAT32_OK
         ? HAL_FILE_OK : HAL_FILE_FAILED;
}

static usize append_size(char *out, usize used, usize size, u64 bytes)
{
    const int gib = bytes >= 10UL * 1024UL * MIB;
    used = append_number(out, used, size, bytes / (gib ? 1024UL * MIB : MIB));
    return append(out, used, size, gib ? " GiB" : " MiB");
}

/* The processor's own name, from CPUID leaves 80000002 to 80000004. */
static void cpu_name(char out[49])
{
    u32 r[4] = {0x80000000U, 0, 0, 0};
    usize used = 0;
    __asm__ volatile ("cpuid" : "+a"(r[0]), "=b"(r[1]), "+c"(r[2]), "=d"(r[3]));
    out[0] = '\0';
    if (r[0] < 0x80000004U) return;
    for (u32 leaf = 0x80000002U; leaf <= 0x80000004U; ++leaf) {
        r[0] = leaf;
        r[2] = 0;
        __asm__ volatile ("cpuid" : "+a"(r[0]), "=b"(r[1]), "+c"(r[2]), "=d"(r[3]));
        for (int i = 0; i < 16; ++i) {
            const char c = (char)(r[i / 4] >> (i % 4 * 8));
            /* It is padded with spaces in front, or inside. */
            if (c > ' ' && c <= '~') out[used++] = c;
            else if (c == ' ' && used && out[used - 1] != ' ') out[used++] = c;
        }
    }
    out[used] = '\0';
}

static usize append_port_devices(char *out, usize used, usize size, unsigned count, const char *one)
{
    if (!count) return used;
    used = append(out, used, size, ", ");
    used = append_number(out, used, size, count);
    return append(out, used, size, one);
}

/* The machine as the drivers see it now; nothing here is a fixed answer. */
static int hal_device(unsigned index, struct hal_device *d)
{
    char *const t = d->detail;
    const usize n = sizeof d->detail;
    usize used = 0;
    d->working = 1;
#define DEVICE(name) (append(d->kind, 0, sizeof d->kind, name), t[0] = '\0')
    if (index == 0U) {
        char name[49];
        DEVICE("Processor");
        cpu_name(name);
        append(t, 0, n, name[0] ? name : "x86-64, without a name");
        return 1;
    }
    if (index == 1U) {
        DEVICE("Memory");
        used = append_size(t, 0, n, usable_pages * HADEED_PAGE_SIZE);
        used = append(t, used, n, " usable, ");
        used = append_size(t, used, n, free_page_count() * HADEED_PAGE_SIZE);
        append(t, used, n, " free");
        return 1;
    }
    if (index == 2U) {
        DEVICE("Display");
        used = append_number(t, 0, n, (u64)SCREEN_W);
        used = append(t, used, n, " x ");
        used = append_number(t, used, n, (u64)SCREEN_H);
        append(t, used, n, ", drawn by the processor; no GPU driver");
        return 1;
    }
    index -= 3U;
    if (index < (unsigned)disk_count()) {
        const struct blkdev *dev = disk_get((int)index);
        DEVICE("Disk");
        used = append(t, 0, n, dev->name);
        used = append(t, used, n, ", ");
        used = append_size(t, used, n, dev->sectors * dev->sector_size);
        if (!dev->write) append(t, used, n, ", read only");
        return 1;
    }
    index -= (unsigned)disk_count();
    for (int k = 0; k < 2; ++k) {
        const struct fat32_fs *fs = volume_of(k ? 'D' : 'C');
        if (!fs || index--) continue;
        DEVICE(k ? "Volume D:" : "Volume C:");
        used = append(t, 0, n, "FAT32, ");
        used = append_size(t, used, n, fs->total_sectors * 512UL);
        append(t, used, n, fs->write_sector ? ", writable" : ", read only");
        return 1;
    }
    if (index == 0U) {
        const net_iface_t *net = net_dev_iface();
        DEVICE("Network");
        d->working = net != NULL;
        if (!net) { append(t, 0, n, "no supported card found"); return 1; }
        used = append(t, 0, n, net_dev_driver_name());
        for (int i = 0; i < (int)NET_MAC_LEN; ++i) {
            used = append(t, used, n, i ? ":" : ", ");
            used = append_hex(t, used, n, net->mac[i], 2U);
        }
        used = append(t, used, n, net->link_up ? ", " : ", cable unplugged");
        if (net->link_up && net->ip) (void)append_ipv4(t, used, n, net->ip);
        else if (net->link_up) append(t, used, n, "no address");
        return 1;
    }
    if (index == 1U || index == 2U) {
        const int found = index == 1U ? wifi_found : bluetooth_found;
        const struct pci_device *p = index == 1U ? &wifi_adapter : &bluetooth_adapter;
        DEVICE(index == 1U ? "Wi-Fi" : "Bluetooth");
        d->working = 0;
        if (!found) { append(t, 0, n, "no PCI adapter found"); return 1; }
        used = append(t, 0, n, "adapter ");
        used = append_hex(t, used, n, p->vendor, 4U);
        used = append(t, used, n, ":");
        used = append_hex(t, used, n, p->device, 4U);
        append(t, used, n, ", no driver");
        return 1;
    }
    if (index == 3U) {
        DEVICE("Sound");
        d->working = audio_dev_backend() != AUDIO_BACKEND_SILENT;
        if (!d->working) { append(t, 0, n, "no supported device found"); return 1; }
        used = append(t, 0, n, audio_dev_backend() == AUDIO_BACKEND_HDA ? "HD Audio, volume " : "virtio, volume ");
        used = append_number(t, used, n, audio_dev_volume());
        append(t, used, n, audio_dev_muted() ? "%, muted" : "%");
        return 1;
    }
    if (index == 4U) {
        DEVICE("Clock");
        char zone[RTC_ZONE_CHARS];
        struct rtc_time now;
        d->working = local_time(&now);
        if (!d->working) { append(t, 0, n, "the CMOS clock is not readable"); return 1; }
        rtc_format_zone(zone_minutes, zone);
        used = append(t, 0, n, "CMOS clock, shown as ");
        append(t, used, n, zone);
        return 1;
    }
    if (index == 5U) {
        DEVICE("Power");
        d->working = power_can_off();
        append(t, 0, n, d->working ? "ACPI restart and power off" : "restart only; ACPI gives no way to power off");
        return 1;
    }
    if (index == 6U) {
        DEVICE("USB");
        d->working = xhci_present();
        used = append(t, 0, n, usb_controller_state());
        used = append_port_devices(t, used, n, xhci_keyboard_count(), " keyboard");
        (void)append_port_devices(t, used, n, xhci_mouse_count(), " mouse");
        return 1;
    }
    struct xhci_port_info port;
    if (!xhci_port_report(index - 7U, &port)) return 0;
    DEVICE("USB port");
    d->working = port.state == XHCI_PORT_KEYBOARD || port.state == XHCI_PORT_MOUSE;
    usb_port_line(t, n, &port);
    return 1;
#undef DEVICE
}

static int hal_row(enum hal_page page, unsigned index, int arabic, struct hal_row *out)
{
    (void)arabic; /* tr() goes by the same setting */
    return page == HAL_PAGE_SETTINGS ? settings_row(index, out) : memory_row(index, out);
}

static void hal_press(enum hal_page page, unsigned index)
{
    if (page == HAL_PAGE_SETTINGS) press_settings(index);
}

static void hal_folder(struct hal_folder *out)
{
    *out = (struct hal_folder){files_path, files_count, files_skipped, files_failed, disk_c_ready, disk_ready};
}

static int hal_entry(unsigned index, struct hal_entry *out)
{
    if (index >= (unsigned)files_count) return 0;
    *out = (struct hal_entry){files_entry[index].name, files_entry[index].size, files_entry[index].directory};
    return 1;
}

static void hal_browse(enum hal_browse what, unsigned index)
{
    if (what == HAL_BROWSE_C) files_open_drive('C');
    else if (what == HAL_BROWSE_D) files_open_drive('D');
    else if (what == HAL_BROWSE_UP) files_up();
    else files_activate((int)index);
}

static void hal_log(const char *line)
{
    debug_text("DESKTOP_UI "); debug_line(line);
}

/* Scaled by nearest pixel; put() keeps it inside the clip. */
static void hal_picture(struct hal_box b, const unsigned *pixels, int w, int h)
{
    if (w <= 0 || h <= 0 || b.w <= 0 || b.h <= 0) return;
    for (int y = 0; y < b.h; ++y) {
        const unsigned *const row = pixels + (size_t)(y * h / b.h) * (size_t)w;
        for (int x = 0; x < b.w; ++x) {
            const u32 pixel = row[x * w / b.w];
            put(canvas, b.x + x, b.y + y, pixel, pixel >> (3U * THEME_CHANNEL_BITS));
        }
    }
}

static const struct hal machine_hal = {
    hal_fill, hal_clip, hal_text_width, hal_text, hal_read_file, hal_write_file, hal_device,
    hal_row, hal_press, hal_folder, hal_entry, hal_browse, clock_ms, hal_log, hal_picture,
    hadeed_image_decode, hadeed_html_text, hadeed_zip_entry, hadeed_zip_read,
};

/* ---- the windows of the applications */

static void start_ui(void)
{
    if (ui_start(&machine_hal) != 0) fail("ui_layout");
    for (int id = 0; id < WIN_COUNT; ++id) {
        if (!is_ui(id)) continue;
        ui_size(ui_of(id), &windows[id].r.w, &windows[id].r.h);
        windows[id].r.w += 2;
        windows[id].r.h += TITLE_H + 1;
    }
}

static void set_ui(int id, int value)
{
    if (!show_window(id, value)) return;
    debug_text(value ? "DESKTOP_UI_OPEN " : "DESKTOP_UI_CLOSE ");
    debug_line(ui_title(ui_of(id), 0));
}

static void hal_begin(void)
{
    hal_area.x0 = theme_clip.x0;
    hal_area.y0 = theme_clip.y0;
    hal_area.x1 = theme_clip.x1;
    hal_area.y1 = theme_clip.y1;
}

static void draw_ui(int id, const struct desktop_input *input)
{
    const int active = top_window() == id;
    draw_window_frame(id, ui_title(ui_of(id), ui.rtl), input);
    hal_begin();
    ui_draw(ui_of(id), ui_area(id), input->x, input->y, active, ui.rtl);
    hal_clip(NULL);
}

/* A key of the keyboard for the application in front. 1 when it is used up. */
static int ui_press(int id, unsigned key)
{
    static const signed char map[] = {
        [DESKTOP_KEY_LEFT] = UI_KEY_LEFT + 1, [DESKTOP_KEY_RIGHT] = UI_KEY_RIGHT + 1,
        [DESKTOP_KEY_UP] = UI_KEY_UP + 1, [DESKTOP_KEY_DOWN] = UI_KEY_DOWN + 1,
        [DESKTOP_KEY_LINE_START] = UI_KEY_HOME + 1,
        [DESKTOP_KEY_HOME] = UI_KEY_HOME + 1, [DESKTOP_KEY_END] = UI_KEY_END + 1,
        [DESKTOP_KEY_DELETE] = UI_KEY_DELETE + 1, [DESKTOP_KEY_PAGE_UP] = UI_KEY_PAGE_UP + 1,
        [DESKTOP_KEY_PAGE_DOWN] = UI_KEY_PAGE_DOWN + 1, [DESKTOP_KEY_TAB] = UI_KEY_TAB + 1,
        [DESKTOP_KEY_ESCAPE] = UI_KEY_ESCAPE + 1, [DESKTOP_KEY_SAVE] = UI_KEY_SAVE + 1,
        [DESKTOP_KEY_NEW] = UI_KEY_NEW + 1,
    };
    if (key >= sizeof map || !map[key]) return 0;
    if (ui_command(ui_of(id), (enum ui_key)(map[key] - 1))) return 1;
    /* An arrow it has no use for does not move the pointer instead. */
    return key >= DESKTOP_KEY_LEFT && key <= DESKTOP_KEY_DOWN;
}

/* ---- the question over everything */
static struct hal_box question_box(void) { return ui_question_box(SCREEN_W, SCREEN_H); }

static void draw_question(const struct desktop_input *input)
{
    hal_begin();
    ui_question_draw(question_box(), input->x, input->y, ui.rtl);
    hal_clip(NULL);
}

/* Gives the question all keys and clicks and leaves none to the desktop. 1
 * when there were any. */
static int answer_question(struct desktop_input *input)
{
    const int any = input->text_len || input->key != DESKTOP_KEY_NONE || input->pressed;
    for (unsigned i = 0; i < input->text_len && ui_asking(); ++i) ui_question_char(input->text[i]);
    if (ui_asking()) {
        if (input->key == DESKTOP_KEY_ESCAPE) ui_question_command(UI_KEY_ESCAPE);
        else if (input->key == DESKTOP_KEY_TAB) ui_question_command(UI_KEY_TAB);
        else if (input->key == DESKTOP_KEY_LEFT) ui_question_command(UI_KEY_LEFT);
        else if (input->key == DESKTOP_KEY_RIGHT) ui_question_command(UI_KEY_RIGHT);
    }
    if (ui_asking() && (input->pressed & 1U))
        ui_question_click(question_box(), input->x, input->y, ui.rtl);
    input->text_len = 0;
    input->key = DESKTOP_KEY_NONE;
    input->pressed = 0;
    return any;
}
