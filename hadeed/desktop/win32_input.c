/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "win32_input.h"

#define MK_LBUTTON 0x01U
#define MK_RBUTTON 0x02U
#define MK_SHIFT   0x04U
#define MK_CONTROL 0x08U
#define MK_MBUTTON 0x10U

struct sink {
    struct win32_input_event *out;
    unsigned cap;
    unsigned n;
    unsigned dropped;
};

static void emit(struct sink *s, unsigned msg, unsigned long long wp, long long lp)
{
    if (s->n < s->cap) {
        s->out[s->n].msg = msg;
        s->out[s->n].wparam = wp;
        s->out[s->n].lparam = lp;
        ++s->n;
    } else {
        ++s->dropped;
    }
}

static long long pack_point(int x, int y)
{
    return (long long)(((unsigned)(unsigned short)(short)y << 16) | (unsigned)(unsigned short)(short)x);
}

unsigned win32_input_vk(unsigned usage, unsigned locks)
{
    /* From INPUT_USAGE_ENTER to INPUT_USAGE_SLASH. */
    static const unsigned char symbols[] = {
        0x0D, 0x1B, 0x08, 0x09, 0x20, 0xBD, 0xBB, 0xDB, 0xDD, 0xDC, 0, 0xBA, 0xDE, 0xC0, 0xBC, 0xBE, 0xBF, 0x14
    };
    /* From INPUT_USAGE_PRINT_SCREEN to INPUT_USAGE_KP_ENTER. */
    static const unsigned char keys[] = {
        0x2C, 0x91, 0x13, 0x2D, 0x24, 0x21, 0x2E, 0x23, 0x22, 0x27, 0x25, 0x28, 0x26, 0x90, 0x6F, 0x6A, 0x6D, 0x6B, 0x0D
    };
    /* The keypad from 1 to the point without Num Lock. */
    static const unsigned char pad[] = { 0x23, 0x28, 0x22, 0x25, 0x0C, 0x27, 0x24, 0x26, 0x21, 0x2D, 0x2E };
    static const unsigned char modifiers[] = { 0x11, 0x10, 0x12, 0x5B, 0x11, 0x10, 0x12, 0x5C };
    if (usage >= INPUT_USAGE_A && usage <= INPUT_USAGE_Z) return 'A' + usage - INPUT_USAGE_A;
    if (usage >= INPUT_USAGE_1 && usage <= INPUT_USAGE_9) return '1' + usage - INPUT_USAGE_1;
    if (usage == INPUT_USAGE_0) return '0';
    if (usage >= INPUT_USAGE_ENTER && usage <= INPUT_USAGE_CAPS_LOCK) return symbols[usage - INPUT_USAGE_ENTER];
    if (usage >= INPUT_USAGE_F1 && usage <= INPUT_USAGE_F12) return 0x70U + usage - INPUT_USAGE_F1;
    if (usage >= INPUT_USAGE_PRINT_SCREEN && usage <= INPUT_USAGE_KP_ENTER) return keys[usage - INPUT_USAGE_PRINT_SCREEN];
    if (usage >= INPUT_USAGE_KP_1 && usage <= INPUT_USAGE_KP_PERIOD) {
        if (!(locks & INPUT_LOCK_NUM)) return pad[usage - INPUT_USAGE_KP_1];
        return usage == INPUT_USAGE_KP_0 ? 0x60U : usage == INPUT_USAGE_KP_PERIOD ? 0x6EU : 0x61U + usage - INPUT_USAGE_KP_1;
    }
    if (usage == INPUT_USAGE_NON_US_BACKSLASH) return 0xE2U;
    if (usage == INPUT_USAGE_APPLICATION) return 0x5DU;
    if (usage >= INPUT_USAGE_LEFT_CTRL && usage <= INPUT_USAGE_RIGHT_GUI) return modifiers[usage - INPUT_USAGE_LEFT_CTRL];
    return 0U;
}

/* Keys a PC keyboard sends with the extended prefix. */
static int extended(unsigned usage)
{
    return (usage >= INPUT_USAGE_INSERT && usage <= INPUT_USAGE_UP) || usage == INPUT_USAGE_KP_SLASH ||
           usage == INPUT_USAGE_KP_ENTER || usage == INPUT_USAGE_RIGHT_CTRL || usage == INPUT_USAGE_RIGHT_ALT;
}

unsigned win32_input_translate(struct win32_input_state *st, const struct desktop_input *in,
                               struct win32_input_event *out, unsigned cap, unsigned *dropped)
{
    struct sink s = { out, cap, 0U, 0U };
    const long long at = pack_point(in->x, in->y);
    const unsigned held = ((in->buttons & 1U) ? MK_LBUTTON : 0U) | ((in->buttons & 2U) ? MK_RBUTTON : 0U) |
                          ((in->buttons & 4U) ? MK_MBUTTON : 0U) |
                          ((in->modifiers & INPUT_MOD_SHIFT) ? MK_SHIFT : 0U) | ((in->modifiers & INPUT_MOD_CTRL) ? MK_CONTROL : 0U);

    if (!st->have_position || in->x != st->last_x || in->y != st->last_y) {
        if (st->have_position) emit(&s, WIN32_INPUT_WM_MOUSEMOVE, held, at);
        st->last_x = in->x;
        st->last_y = in->y;
        st->have_position = 1;
    }
    if (in->pressed & 1U) emit(&s, WIN32_INPUT_WM_LBUTTONDOWN, held | MK_LBUTTON, at);
    if (in->pressed & 2U) emit(&s, WIN32_INPUT_WM_RBUTTONDOWN, held | MK_RBUTTON, at);
    if (in->pressed & 4U) emit(&s, WIN32_INPUT_WM_MBUTTONDOWN, held | MK_MBUTTON, at);
    if (in->released & 1U) emit(&s, WIN32_INPUT_WM_LBUTTONUP, held & ~MK_LBUTTON, at);
    if (in->released & 2U) emit(&s, WIN32_INPUT_WM_RBUTTONUP, held & ~MK_RBUTTON, at);
    if (in->released & 4U) emit(&s, WIN32_INPUT_WM_MBUTTONUP, held & ~MK_MBUTTON, at);

    for (unsigned i = 0; i < in->event_count && i < DESKTOP_KEY_EVENTS; ++i) {
        const struct desktop_key_event *e = &in->events[i];
        const unsigned vk = win32_input_vk(e->usage, e->locks);
        if (vk == 0U) continue;
        /* Repeat count 1, bit 24 extended, bit 29 Alt, bit 30 was down, bit 31 released. */
        const int alt = (e->modifiers & INPUT_MOD_ALT) && !(e->modifiers & INPUT_MOD_CTRL);
        const int sys = alt || (vk == 0x12U && !e->down);
        const unsigned bits = 1U | (extended(e->usage) ? 1U << 24 : 0U) | (alt ? 1U << 29 : 0U) |
                              (e->repeat || !e->down ? 1U << 30 : 0U) | (e->down ? 0U : 1U << 31);
        emit(&s, e->down ? (sys ? WIN32_INPUT_WM_SYSKEYDOWN : WIN32_INPUT_WM_KEYDOWN)
                         : (sys ? WIN32_INPUT_WM_SYSKEYUP : WIN32_INPUT_WM_KEYUP), vk, (long long)bits);
    }
    if (dropped) *dropped = s.dropped;
    return s.n;
}
