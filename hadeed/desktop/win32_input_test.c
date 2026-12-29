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

    /* Keys: a press, its repeat and its release are three messages. */
    in.events[0] = (struct desktop_key_event){INPUT_USAGE_A, 1, 0, 0, 0};
    in.events[1] = (struct desktop_key_event){INPUT_USAGE_A, 1, 1, 0, 0};
    in.events[2] = (struct desktop_key_event){INPUT_USAGE_A, 0, 0, 0, 0};
    in.events[3] = (struct desktop_key_event){INPUT_USAGE_ESCAPE, 1, 0, 0, 0};
    in.event_count = 4U;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, &dropped) == 4U && dropped == 0U);
    CHECK(ev[0].msg == WIN32_INPUT_WM_KEYDOWN && ev[0].wparam == 'A' && ev[0].lparam == 1);
    CHECK(ev[1].msg == WIN32_INPUT_WM_KEYDOWN && ev[1].lparam == (1LL | 1LL << 30));
    CHECK(ev[2].msg == WIN32_INPUT_WM_KEYUP && ev[2].lparam == (1LL | 3LL << 30));
    CHECK(ev[3].msg == WIN32_INPUT_WM_KEYDOWN && ev[3].wparam == 0x1BU);

    /* Alt+F4 arrives as system keys; the arrow is an extended key. */
    in.events[0] = (struct desktop_key_event){INPUT_USAGE_LEFT_ALT, 1, 0, INPUT_MOD_LEFT_ALT, 0};
    in.events[1] = (struct desktop_key_event){INPUT_USAGE_F4, 1, 0, INPUT_MOD_LEFT_ALT, 0};
    in.events[2] = (struct desktop_key_event){INPUT_USAGE_LEFT_ALT, 0, 0, 0, 0};
    in.events[3] = (struct desktop_key_event){INPUT_USAGE_LEFT, 1, 0, 0, 0};
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 4U);
    CHECK(ev[0].msg == WIN32_INPUT_WM_SYSKEYDOWN && ev[0].wparam == 0x12U);
    CHECK(ev[1].msg == WIN32_INPUT_WM_SYSKEYDOWN && ev[1].wparam == 0x73U && (ev[1].lparam & 1LL << 29));
    CHECK(ev[2].msg == WIN32_INPUT_WM_SYSKEYUP && ev[2].wparam == 0x12U);
    CHECK(ev[3].msg == WIN32_INPUT_WM_KEYDOWN && ev[3].wparam == 0x25U && (ev[3].lparam & 1LL << 24));

    /* A short buffer keeps the first events and counts the rest. */
    CHECK(win32_input_translate(&st, &in, ev, 3U, &dropped) == 3U && dropped == 1U);
    in.event_count = 0U;

    /* The keypad follows Num Lock; no two keys of a US layout share a code by mistake. */
    CHECK(win32_input_vk(INPUT_USAGE_KP_7, INPUT_LOCK_NUM) == 0x67U && win32_input_vk(INPUT_USAGE_KP_7, 0U) == 0x24U);
    CHECK(win32_input_vk(INPUT_USAGE_KP_0, INPUT_LOCK_NUM) == 0x60U && win32_input_vk(INPUT_USAGE_KP_0, 0U) == 0x2DU);
    CHECK(win32_input_vk(INPUT_USAGE_SLASH, 0U) == 0xBFU && win32_input_vk(INPUT_USAGE_GRAVE, 0U) == 0xC0U);
    CHECK(win32_input_vk(INPUT_USAGE_CAPS_LOCK, 0U) == 0x14U && win32_input_vk(INPUT_USAGE_F12, 0U) == 0x7BU);
    CHECK(win32_input_vk(INPUT_USAGE_UP, 0U) == 0x26U && win32_input_vk(INPUT_USAGE_DELETE, 0U) == 0x2EU);
    CHECK(win32_input_vk(INPUT_USAGE_NONE, 0U) == 0U);
    unsigned char seen[256] = {0};
    for (unsigned u = INPUT_USAGE_A; u <= INPUT_USAGE_UP; ++u) {
        const unsigned vk = win32_input_vk(u, 0U);
        if (vk == 0U) continue;
        CHECK(vk < 256U && !seen[vk]);
        seen[vk] = 1;
    }

    /* Right button: down/up carry MK_RBUTTON (0x02) the same way left does. */
    in.event_count = 0U; in.buttons = 2U; in.pressed = 2U; in.released = 0U;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 1U);
    CHECK(ev[0].msg == WIN32_INPUT_WM_RBUTTONDOWN && ev[0].msg == 0x0204U && ev[0].wparam == 0x02U && ev[0].lparam == pt(110, 205));
    in.buttons = 0U; in.pressed = 0U; in.released = 2U;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 1U);
    CHECK(ev[0].msg == WIN32_INPUT_WM_RBUTTONUP && ev[0].msg == 0x0205U && ev[0].wparam == 0U && ev[0].lparam == pt(110, 205));
    in.released = 0U;

    /* Middle button: down/up reach Win32 as 0x0207/0x0208 with MK_MBUTTON
     * (0x10) in wParam, and a move while held carries MK_MBUTTON too. */
    CHECK(WIN32_INPUT_WM_MBUTTONDOWN == 0x0207U && WIN32_INPUT_WM_MBUTTONUP == 0x0208U);
    CHECK(WIN32_INPUT_MAX_EVENTS == 7U + DESKTOP_KEY_EVENTS);
    in.buttons = 4U; in.pressed = 4U; in.released = 0U;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 1U);
    CHECK(ev[0].msg == WIN32_INPUT_WM_MBUTTONDOWN && ev[0].wparam == 0x10U && ev[0].lparam == pt(110, 205));
    in.pressed = 0U; in.x = 115; in.y = 206;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 1U);
    CHECK(ev[0].msg == WIN32_INPUT_WM_MOUSEMOVE && ev[0].wparam == 0x10U && ev[0].lparam == pt(115, 206));
    in.buttons = 0U; in.released = 4U;
    CHECK(win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL) == 1U);
    CHECK(ev[0].msg == WIN32_INPUT_WM_MBUTTONUP && ev[0].wparam == 0U && ev[0].lparam == pt(115, 206));
    in.released = 0U; in.x = 110; in.y = 205;
    (void)win32_input_translate(&st, &in, ev, WIN32_INPUT_MAX_EVENTS, NULL);

    puts("WIN32_INPUT_TEST=PASS");
    return 0;
}
