/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include <stdio.h>
#include <string.h>

#include "win32_input.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "WIN32_INPUT_TEST=FAIL line=%d\n", __LINE__); return 1; } } while (0)

static long long pt(int x, int y)
{
    return (long long)(((unsigned)(unsigned short)(short)y << 16) | (unsigned)(unsigned short)(short)x);
}

int main(void)
{
    struct win32_input_state st = { 0, 0, 0 };
    struct desktop_input in;
    struct win32_input_event ev[WIN32_INPUT_MAX_EVENTS];
    unsigned dropped = 99U;
    memset(&in, 0, sizeof in);

    /* The first poll only records where the pointer is. */
    in.x = 100; in.y = 200;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, &dropped) == 0U && dropped == 0U);
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 0U);

    /* Motion, then a press at the new point. */
    in.x = 110; in.y = 205; in.buttons = 1U; in.pressed = 1U;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 2U);
    CHECK(ev[0].msg == WIN32_INPUT_WM_MOUSEMOVE && ev[0].wparam == 1U && ev[0].lparam == pt(110, 205));
    CHECK(ev[1].msg == WIN32_INPUT_WM_LBUTTONDOWN && ev[1].wparam == 1U && ev[1].lparam == pt(110, 205));

    /* Release without motion: no move message. */
    in.buttons = 0U; in.pressed = 0U; in.released = 1U;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 1U);
    CHECK(ev[0].msg == WIN32_INPUT_WM_LBUTTONUP && ev[0].wparam == 0U);
    in.released = 0U;

    /* Typed text: shift wraps only the characters that need it. */
    memcpy(in.text, "aB!\n", 4); in.text_len = 4U;
    const unsigned n = win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL);
    static const unsigned want[][2] = {
        { WIN32_INPUT_WM_KEYDOWN, 'A' }, { WIN32_INPUT_WM_KEYUP, 'A' },
        { WIN32_INPUT_WM_KEYDOWN, 0x10 }, { WIN32_INPUT_WM_KEYDOWN, 'B' },
        { WIN32_INPUT_WM_KEYUP, 'B' }, { WIN32_INPUT_WM_KEYUP, 0x10 },
        { WIN32_INPUT_WM_KEYDOWN, 0x10 }, { WIN32_INPUT_WM_KEYDOWN, '1' },
        { WIN32_INPUT_WM_KEYUP, '1' }, { WIN32_INPUT_WM_KEYUP, 0x10 },
        { WIN32_INPUT_WM_KEYDOWN, 0x0D }, { WIN32_INPUT_WM_KEYUP, 0x0D },
    };
    CHECK(n == sizeof want / sizeof want[0]);
    for (unsigned i = 0; i < n; ++i) CHECK(ev[i].msg == want[i][0] && ev[i].wparam == want[i][1]);
    in.text_len = 0U;

    /* Escape closes the focused window. */
    in.key = DESKTOP_KEY_ESCAPE;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 1U &&
          ev[0].msg == WIN32_INPUT_WM_CLOSE);
    in.key = DESKTOP_KEY_NONE;

    /* A short buffer keeps the first events and counts the rest. */
    memcpy(in.text, "XYZ", 3); in.text_len = 3U;
    CHECK(win32_input_translate(&st, &in, ev, 5U, &dropped) == 5U && dropped == 7U);

    /* Every OEM key round-trips to its character in both shift states. */
    int shift = 0;
    CHECK(win32_input_vk_for_char('/', &shift) == 0xBFU && !shift);
    CHECK(win32_input_vk_for_char('?', &shift) == 0xBFU && shift);
    CHECK(win32_input_vk_for_char('"', &shift) == 0xDEU && shift);
    CHECK(win32_input_vk_for_char('\t', &shift) == 0U);

    puts("WIN32_INPUT_TEST=PASS");
    return 0;
}
