/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "win32_input.h"

#define VK_BACK    0x08U
#define VK_RETURN  0x0DU
#define VK_SHIFT   0x10U
#define VK_SPACE   0x20U
#define MK_LBUTTON 0x01U
#define MK_RBUTTON 0x02U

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

unsigned win32_input_vk_for_char(char c, int *shift)
{
    static const char plain[] = "-=[]\\;',./`";
    static const char shifted[] = "_+{}|:\"<>?~";
    static const unsigned char oem[] = { 0xBD, 0xBB, 0xDB, 0xDD, 0xDC, 0xBA, 0xDE, 0xBC, 0xBE, 0xBF, 0xC0 };
    static const char digit_shift[] = ")!@#$%^&*(";
    *shift = 0;
    if (c >= 'a' && c <= 'z') return (unsigned)(c - 'a' + 'A');
    if (c >= 'A' && c <= 'Z') { *shift = 1; return (unsigned)c; }
    if (c >= '0' && c <= '9') return (unsigned)c;
    if (c == ' ') return VK_SPACE;
    if (c == '\n') return VK_RETURN;
    if (c == '\b') return VK_BACK;
    for (unsigned i = 0; i < 10U; ++i)
        if (digit_shift[i] == c) { *shift = 1; return '0' + i; }
    for (unsigned i = 0; i < sizeof oem; ++i) {
        if (plain[i] == c) return oem[i];
        if (shifted[i] == c) { *shift = 1; return oem[i]; }
    }
    return 0U;
}

unsigned win32_input_translate(struct win32_input_state *st, const struct desktop_input *in,
                               struct win32_input_event *out, unsigned cap, unsigned *dropped)
{
    struct sink s = { out, cap, 0U, 0U };
    const long long at = pack_point(in->x, in->y);
    const unsigned held = ((in->buttons & 1U) ? MK_LBUTTON : 0U) | ((in->buttons & 2U) ? MK_RBUTTON : 0U);

    if (!st->have_position || in->x != st->last_x || in->y != st->last_y) {
        if (st->have_position) emit(&s, WIN32_INPUT_WM_MOUSEMOVE, held, at);
        st->last_x = in->x;
        st->last_y = in->y;
        st->have_position = 1;
    }
    if (in->pressed & 1U) emit(&s, WIN32_INPUT_WM_LBUTTONDOWN, held | MK_LBUTTON, at);
    if (in->pressed & 2U) emit(&s, WIN32_INPUT_WM_RBUTTONDOWN, held | MK_RBUTTON, at);
    if (in->released & 1U) emit(&s, WIN32_INPUT_WM_LBUTTONUP, held & ~MK_LBUTTON, at);
    if (in->released & 2U) emit(&s, WIN32_INPUT_WM_RBUTTONUP, held & ~MK_RBUTTON, at);

    for (unsigned i = 0; i < in->text_len && i < sizeof in->text; ++i) {
        int shift = 0;
        const unsigned vk = win32_input_vk_for_char(in->text[i], &shift);
        if (vk == 0U) continue;
        if (shift) emit(&s, WIN32_INPUT_WM_KEYDOWN, VK_SHIFT, 1);
        emit(&s, WIN32_INPUT_WM_KEYDOWN, vk, 1);
        emit(&s, WIN32_INPUT_WM_KEYUP, vk, 1);
        if (shift) emit(&s, WIN32_INPUT_WM_KEYUP, VK_SHIFT, 1);
    }
    if (in->key == DESKTOP_KEY_ESCAPE) emit(&s, WIN32_INPUT_WM_CLOSE, 0U, 0);
    if (dropped) *dropped = s.dropped;
    return s.n;
}
