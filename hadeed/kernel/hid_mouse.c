/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "hid_mouse.h"

/* Short item: tag in bits 7..4, type in 3..2, data size in 1..0. */
#define ITEM_LONG 0xfeU
#define ITEM_KEY(byte) ((byte) & 0xfcU)
#define ITEM_INPUT 0x80U
#define ITEM_OUTPUT 0x90U
#define ITEM_FEATURE 0xb0U
#define ITEM_COLLECTION 0xa0U
#define ITEM_END_COLLECTION 0xc0U
#define ITEM_USAGE_PAGE 0x04U
#define ITEM_REPORT_SIZE 0x74U
#define ITEM_REPORT_ID 0x84U
#define ITEM_REPORT_COUNT 0x94U
#define ITEM_LOGICAL_MIN 0x14U
#define ITEM_LOGICAL_MAX 0x24U
#define ITEM_PUSH 0xa4U
#define ITEM_POP 0xb4U
#define ITEM_USAGE 0x08U
#define ITEM_USAGE_MIN 0x18U
#define ITEM_USAGE_MAX 0x28U

#define INPUT_CONSTANT 0x01U
#define INPUT_VARIABLE 0x02U
#define INPUT_RELATIVE 0x04U

#define PAGE_DESKTOP 0x01U
#define PAGE_BUTTON 0x09U
#define USAGE_X 0x30U
#define USAGE_Y 0x31U

#define USAGE_LIST 16U
#define FIELD_COUNT_MAX 256U
#define FIELD_BITS_MAX 32U
#define REPORT_BITS_MAX 512U
#define AXIS_BITS_MAX 16U

struct parser {
    uint32_t page, size, count;
    int32_t log_min, log_max;
    uint32_t max_raw;
    unsigned max_bytes;
    int have_min, have_max;
    uint32_t usage[USAGE_LIST], usages;
    uint32_t usage_min, usage_max;
    int have_range;
    uint32_t bit;
};

static int32_t item_signed(uint32_t value, unsigned bytes)
{
    if (!bytes) return 0;
    if (bytes >= 4U) return (int32_t)value;
    const uint32_t sign = 1U << (bytes * 8U - 1U);
    return (int32_t)(value ^ sign) - (int32_t)sign;
}

static uint32_t field_usage(const struct parser *p, uint32_t index)
{
    if (p->have_range) {
        const uint32_t usage = p->usage_min + index;
        return usage <= p->usage_max ? usage : p->usage_max;
    }
    if (!p->usages) return 0;
    return p->usage[index < p->usages ? index : p->usages - 1U];
}

static void take_field(struct hid_mouse_layout *out, const struct parser *p,
                       uint32_t usage, uint32_t flags, uint32_t bit, uint32_t size, int absolute)
{
    const uint32_t page = usage >> 16, id = usage & 0xffffU;
    const int is_rel = (flags & INPUT_RELATIVE) != 0U;
    if (page == PAGE_BUTTON && size == 1U) {
        if (id == 1U && !out->buttons) {
            out->button_bit = (uint16_t)bit;
            out->buttons = 1;
        } else if (out->buttons && out->buttons < 3U && id == out->buttons + 1U &&
                   bit == (uint32_t)out->button_bit + out->buttons) {
            ++out->buttons;
        }
    } else if (page == PAGE_DESKTOP && (absolute ? !is_rel : is_rel) && size >= 2U &&
               size <= AXIS_BITS_MAX) {
        const int32_t lo = p->have_min ? p->log_min : 0;
        const int32_t hi = p->have_max ? p->log_max : (int32_t)((1U << size) - 1U);
        if (id == USAGE_X && !out->x_bits) {
            out->x_bit = (uint16_t)bit;
            out->x_bits = (uint8_t)size;
            out->x_min = lo;
            out->x_max = hi;
        } else if (id == USAGE_Y && !out->y_bits) {
            out->y_bit = (uint16_t)bit;
            out->y_bits = (uint8_t)size;
            out->y_min = lo;
            out->y_max = hi;
        }
    }
}

static int parse_pointer(const uint8_t *d, unsigned length, struct hid_mouse_layout *out,
                         int absolute)
{
    struct parser p = {0};
    struct hid_mouse_layout found = {0};
    for (unsigned at = 0; at < length;) {
        const uint8_t head = d[at++];
        if (head == ITEM_LONG) return 0;
        const unsigned bytes = (head & 3U) == 3U ? 4U : head & 3U;
        if (bytes > length - at) return 0;
        uint32_t value = 0;
        for (unsigned i = 0; i < bytes; ++i) value |= (uint32_t)d[at + i] << (8U * i);
        at += bytes;
        /* A usage without its own page belongs to the current one. */
        const uint32_t usage = bytes == 4U ? value : p.page << 16 | (value & 0xffffU);
        switch (ITEM_KEY(head)) {
        case ITEM_USAGE_PAGE: p.page = value & 0xffffU; break;
        case ITEM_REPORT_SIZE: p.size = value; break;
        case ITEM_REPORT_COUNT: p.count = value; break;
        case ITEM_LOGICAL_MIN:
            p.log_min = item_signed(value, bytes);
            p.have_min = 1;
            if (p.have_max)
                p.log_max = p.log_min >= 0 ? (int32_t)p.max_raw : item_signed(p.max_raw, p.max_bytes);
            break;
        case ITEM_LOGICAL_MAX:
            /* HID Logical Maximum is unsigned when Logical Minimum is >= 0
             * (e.g. 0x7fff or 0xffff encoded as 2 bytes). */
            p.max_raw = value;
            p.max_bytes = bytes;
            p.log_max = (p.have_min && p.log_min >= 0) ? (int32_t)value : item_signed(value, bytes);
            p.have_max = 1;
            break;
        case ITEM_REPORT_ID:
            if (found.x_bits && found.y_bits) {
                if (absolute && (found.x_max <= found.x_min || found.y_max <= found.y_min))
                    return 0;
                *out = found;
                return 1;
            }
            if (!value || value > 0xffU) return 0;
            found = (struct hid_mouse_layout){0};
            found.report_id = (uint8_t)value;
            p.bit = 8;
            break;
        case ITEM_PUSH:
        case ITEM_POP:
            return 0;
        case ITEM_USAGE:
            if (p.usages < USAGE_LIST) p.usage[p.usages++] = usage;
            break;
        case ITEM_USAGE_MIN: p.usage_min = usage; break;
        case ITEM_USAGE_MAX: p.usage_max = usage; p.have_range = 1; break;
        case ITEM_INPUT:
            if (p.count > FIELD_COUNT_MAX || p.size > FIELD_BITS_MAX ||
                p.bit + p.count * p.size > REPORT_BITS_MAX) return 0;
            if (!(value & INPUT_CONSTANT) && (value & INPUT_VARIABLE))
                for (uint32_t i = 0; i < p.count; ++i)
                    take_field(&found, &p, field_usage(&p, i), value, p.bit + i * p.size,
                               p.size, absolute);
            p.bit += p.count * p.size;
            p.usages = 0; p.have_range = 0;
            break;
        case ITEM_OUTPUT:
        case ITEM_FEATURE:
        case ITEM_COLLECTION:
        case ITEM_END_COLLECTION:
            p.usages = 0; p.have_range = 0;
            break;
        default: break;
        }
    }
    if (!found.x_bits || !found.y_bits) return 0;
    if (absolute && (found.x_max <= found.x_min || found.y_max <= found.y_min)) return 0;
    *out = found;
    return 1;
}

int hid_mouse_parse(const uint8_t *d, unsigned length, struct hid_mouse_layout *out)
{
    return parse_pointer(d, length, out, 0);
}

int hid_tablet_parse(const uint8_t *d, unsigned length, struct hid_mouse_layout *out)
{
    return parse_pointer(d, length, out, 1);
}

static uint32_t read_bits(const uint8_t *report, unsigned bit, unsigned count)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < count; ++i)
        value |= (uint32_t)((report[(bit + i) >> 3] >> ((bit + i) & 7U)) & 1U) << i;
    return value;
}

static int read_signed(const uint8_t *report, unsigned bit, unsigned count)
{
    const uint32_t value = read_bits(report, bit, count), sign = 1U << (count - 1U);
    return (int)(value ^ sign) - (int)sign;
}

static int scale_axis(int32_t raw, int32_t lo, int32_t hi)
{
    if (hi <= lo) return 0;
    if (raw < lo) raw = lo;
    if (raw > hi) raw = hi;
    return (int)((((int64_t)raw - (int64_t)lo) * HID_TABLET_MAX) / ((int64_t)hi - (int64_t)lo));
}

int hid_tablet_decode(const struct hid_mouse_layout *l, const uint8_t *report,
                      unsigned length, int *abs_x, int *abs_y, unsigned *buttons)
{
    const unsigned bits = length * 8U;
    if (l->report_id && (!length || report[0] != l->report_id)) return 0;
    if ((unsigned)l->x_bit + l->x_bits > bits || (unsigned)l->y_bit + l->y_bits > bits ||
        (unsigned)l->button_bit + l->buttons > bits) return 0;
    const int32_t raw_x = l->x_min < 0 ? (int32_t)read_signed(report, l->x_bit, l->x_bits)
                                       : (int32_t)read_bits(report, l->x_bit, l->x_bits);
    const int32_t raw_y = l->y_min < 0 ? (int32_t)read_signed(report, l->y_bit, l->y_bits)
                                       : (int32_t)read_bits(report, l->y_bit, l->y_bits);
    *abs_x = scale_axis(raw_x, l->x_min, l->x_max);
    *abs_y = scale_axis(raw_y, l->y_min, l->y_max);
    *buttons = read_bits(report, l->button_bit, l->buttons);
    return 1;
}

int hid_mouse_decode(const struct hid_mouse_layout *l, const uint8_t *report,
                     unsigned length, int *dx, int *dy, unsigned *buttons)
{
    const unsigned bits = length * 8U;
    if (l->report_id && (!length || report[0] != l->report_id)) return 0;
    if ((unsigned)l->x_bit + l->x_bits > bits || (unsigned)l->y_bit + l->y_bits > bits ||
        (unsigned)l->button_bit + l->buttons > bits) return 0;
    *dx = read_signed(report, l->x_bit, l->x_bits);
    *dy = read_signed(report, l->y_bit, l->y_bits);
    *buttons = read_bits(report, l->button_bit, l->buttons);
    return 1;
}
