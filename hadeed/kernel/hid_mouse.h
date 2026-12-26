/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Finds the buttons and the relative X and Y of a USB mouse in its HID report
 * descriptor, and reads them from a report. No hardware access and no
 * allocation: tests/hid_mouse_test.c links this file on the host. */
#ifndef HADEED_HID_MOUSE_H
#define HADEED_HID_MOUSE_H

#include <stdint.h>

#define HID_TABLET_MAX 32767

struct hid_mouse_layout {
    uint8_t report_id;    /* 0 when reports carry no ID byte */
    uint8_t buttons;      /* 0 to 3: left, right, middle */
    uint8_t x_bits, y_bits;
    uint16_t button_bit, x_bit, y_bit;  /* from the start of the report */
    int32_t x_min, x_max, y_min, y_max; /* populated for absolute tablets */
};

/* 1 when the descriptor describes a relative pointer this code can read. */
int hid_mouse_parse(const uint8_t *descriptor, unsigned length, struct hid_mouse_layout *out);
/* 1 when the report belongs to the layout and holds all its fields. */
int hid_mouse_decode(const struct hid_mouse_layout *layout, const uint8_t *report,
                     unsigned length, int *dx, int *dy, unsigned *buttons);

/* 1 when the descriptor describes an absolute pointer (e.g. USB tablet). */
int hid_tablet_parse(const uint8_t *descriptor, unsigned length, struct hid_mouse_layout *out);
/* Decodes absolute pointer coordinates normalized to 0..HID_TABLET_MAX. */
int hid_tablet_decode(const struct hid_mouse_layout *layout, const uint8_t *report,
                      unsigned length, int *abs_x, int *abs_y, unsigned *buttons);

#endif
