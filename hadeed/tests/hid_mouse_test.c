/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * kernel/hid_mouse.c against real and broken report descriptors. */
#include "hid_mouse.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(x) do { if (!(x)) { ++failures; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

/* USB mouse 10c4:0005: 5 buttons, 16-bit X and Y, 8-bit wheel, no ID. */
static const uint8_t wide[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05,
    0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x16, 0x01, 0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02,
    0x81, 0x06, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0};
/* Report ID 2, 3 buttons, 12-bit X and Y, then a consumer report with ID 3. */
static const uint8_t packed[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x02, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x95, 0x08,
    0x75, 0x01, 0x81, 0x02, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x75, 0x0c, 0x95, 0x02, 0x81, 0x06,
    0xc0, 0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x00, 0xc0};
/* A tablet: absolute X and Y. */
static const uint8_t absolute[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x30, 0x09, 0x31, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, 0xc0};

int main(void)
{
    struct hid_mouse_layout l;
    int dx = 0, dy = 0;
    unsigned buttons = 0;
    CHECK(hid_mouse_parse(wide, sizeof wide, &l));
    CHECK(l.report_id == 0 && l.buttons == 3 && l.button_bit == 0);
    CHECK(l.x_bit == 8 && l.x_bits == 16 && l.y_bit == 24 && l.y_bits == 16);
    const uint8_t moved[] = {0x02, 0xfe, 0xff, 0x2c, 0x01, 0x00};
    CHECK(hid_mouse_decode(&l, moved, sizeof moved, &dx, &dy, &buttons));
    CHECK(dx == -2 && dy == 300 && buttons == 2);
    CHECK(!hid_mouse_decode(&l, moved, 4, &dx, &dy, &buttons));

    CHECK(hid_mouse_parse(packed, sizeof packed, &l));
    CHECK(l.report_id == 2 && l.buttons == 3 && l.button_bit == 8);
    CHECK(l.x_bit == 16 && l.x_bits == 12 && l.y_bit == 28 && l.y_bits == 12);
    const uint8_t with_id[] = {0x02, 0x01, 0xff, 0x5f, 0x00}, other_id[] = {0x03, 0x01, 0x00, 0x00, 0x00};
    CHECK(hid_mouse_decode(&l, with_id, sizeof with_id, &dx, &dy, &buttons));
    CHECK(dx == -1 && dy == 5 && buttons == 1);
    CHECK(!hid_mouse_decode(&l, other_id, sizeof other_id, &dx, &dy, &buttons));
    CHECK(!hid_mouse_decode(&l, with_id, 0, &dx, &dy, &buttons));

    CHECK(!hid_mouse_parse(absolute, sizeof absolute, &l));
    CHECK(!hid_mouse_parse(wide, 0, &l));

    /* Absolute tablet descriptors: minimal and QEMU's 74-byte usb-tablet. */
    CHECK(hid_tablet_parse(absolute, sizeof absolute, &l));
    CHECK(l.x_bit == 0 && l.x_bits == 16 && l.y_bit == 16 && l.y_bits == 16);
    static const uint8_t qemu_tablet[] = {
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
        0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01,
        0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f,
        0x35, 0x00, 0x46, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
        0x05, 0x01, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x35, 0x00, 0x45, 0x00,
        0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0};
    CHECK(!hid_mouse_parse(qemu_tablet, sizeof qemu_tablet, &l));
    CHECK(hid_tablet_parse(qemu_tablet, sizeof qemu_tablet, &l));
    CHECK(l.report_id == 0 && l.buttons == 3 && l.button_bit == 0);
    CHECK(l.x_bit == 8 && l.x_bits == 16 && l.y_bit == 24 && l.y_bits == 16);
    CHECK(l.x_min == 0 && l.x_max == 32767 && l.y_min == 0 && l.y_max == 32767);
    const uint8_t tab_center[] = {0x01, 0x00, 0x40, 0xff, 0x7f, 0x00};
    CHECK(hid_tablet_decode(&l, tab_center, sizeof tab_center, &dx, &dy, &buttons));
    CHECK(dx == 16384 && dy == 32767 && buttons == 1);
    CHECK(!hid_tablet_decode(&l, tab_center, 4, &dx, &dy, &buttons));

    /* Truncated and damaged descriptors: any answer, no read out of bounds.
     * Each input is a heap block of its exact size for the sanitizer. */
    srand(1);
    for (int round = 0; round < 200000; ++round) {
        const uint8_t *from = round & 1 ? wide : packed;
        const size_t full = round & 1 ? sizeof wide : sizeof packed;
        const size_t n = (size_t)rand() % full + 1U;
        uint8_t *bad = malloc(n);
        if (!bad) return 2;
        memcpy(bad, from, n);
        for (int k = rand() % 4; k; --k) bad[(size_t)rand() % n] = (uint8_t)rand();
        if (hid_mouse_parse(bad, (unsigned)n, &l)) {
            const size_t m = (size_t)rand() % 9U + 1U;
            uint8_t *report = malloc(m);
            if (!report) return 2;
            memset(report, rand(), m);
            (void)hid_mouse_decode(&l, report, (unsigned)m, &dx, &dy, &buttons);
            free(report);
        }
        free(bad);
    }
    printf("hid-mouse-test: %s\n", failures ? "FAILED" : "passed");
    return failures != 0;
}
