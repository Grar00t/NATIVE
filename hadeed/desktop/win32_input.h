/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Turns one desktop input poll into the window messages a Win32 guest reads
 * from PeekMessage and GetMessage. Mouse messages carry screen coordinates
 * (user32 routes them to the window under the point); typed characters
 * become WM_KEYDOWN/WM_KEYUP pairs of US-layout virtual keys, with VK_SHIFT
 * pressed around the ones that need it, so TranslateMessage gives back the
 * same character; Escape becomes WM_CLOSE for the focused window. */
#ifndef HADEED_DESKTOP_WIN32_INPUT_H
#define HADEED_DESKTOP_WIN32_INPUT_H

#include "input.h"

#define WIN32_INPUT_WM_CLOSE       0x0010U
#define WIN32_INPUT_WM_KEYDOWN     0x0100U
#define WIN32_INPUT_WM_KEYUP       0x0101U
#define WIN32_INPUT_WM_MOUSEMOVE   0x0200U
#define WIN32_INPUT_WM_LBUTTONDOWN 0x0201U
#define WIN32_INPUT_WM_LBUTTONUP   0x0202U
#define WIN32_INPUT_WM_RBUTTONDOWN 0x0204U
#define WIN32_INPUT_WM_RBUTTONUP   0x0205U

/* Most messages one poll can produce: a move, two button edges each way,
 * four per typed character and the close. */
#define WIN32_INPUT_MAX_EVENTS (5U + 4U * 32U + 1U)

struct win32_input_event {
    unsigned msg;
    unsigned long long wparam;
    long long lparam;
};

/* Pointer position already reported, so only real motion is sent. */
struct win32_input_state {
    int last_x;
    int last_y;
    int have_position;
};

/* Writes the messages for one poll to out (cap entries) and returns how many.
 * Entries past cap are dropped and counted in *dropped when it is not NULL. */
unsigned win32_input_translate(struct win32_input_state *st, const struct desktop_input *in,
                               struct win32_input_event *out, unsigned cap, unsigned *dropped);

/* The US-layout virtual key for a typed character and whether it needs
 * shift, or 0 when the character has no key. */
unsigned win32_input_vk_for_char(char c, int *shift);

#endif
