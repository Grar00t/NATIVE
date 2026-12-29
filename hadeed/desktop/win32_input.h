/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Turns one desktop input poll into the window messages a Win32 guest reads
 * from PeekMessage and GetMessage. Mouse messages carry screen coordinates
 * (user32 routes them to the window under the point). Keyboard messages come
 * from the physical keys, press and release, as virtual keys of a US layout;
 * with Alt held they are the WM_SYSKEY ones. */
#ifndef HADEED_DESKTOP_WIN32_INPUT_H
#define HADEED_DESKTOP_WIN32_INPUT_H

#include "input.h"

#define WIN32_INPUT_WM_KEYDOWN     0x0100U
#define WIN32_INPUT_WM_KEYUP       0x0101U
#define WIN32_INPUT_WM_SYSKEYDOWN  0x0104U
#define WIN32_INPUT_WM_SYSKEYUP    0x0105U
#define WIN32_INPUT_WM_MOUSEMOVE   0x0200U
#define WIN32_INPUT_WM_LBUTTONDOWN 0x0201U
#define WIN32_INPUT_WM_LBUTTONUP   0x0202U
#define WIN32_INPUT_WM_RBUTTONDOWN 0x0204U
#define WIN32_INPUT_WM_RBUTTONUP   0x0205U
#define WIN32_INPUT_WM_MBUTTONDOWN 0x0207U
#define WIN32_INPUT_WM_MBUTTONUP   0x0208U

/* Most messages one poll can produce: a move, three button edges each way and
 * one per key event. */
#define WIN32_INPUT_MAX_EVENTS (7U + DESKTOP_KEY_EVENTS)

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

/* The virtual key of a physical key, or 0. The keypad gives digits with Num
 * Lock on and arrows without. */
unsigned win32_input_vk(unsigned usage, unsigned locks);

#endif
