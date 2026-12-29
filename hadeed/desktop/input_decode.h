/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Keyboard and mouse decoding shared by the PS/2 controller and USB boot
 * devices. Producers turn PS/2 scan codes, PS/2 mouse bytes and USB boot
 * reports into key events and mouse packets in fixed queues; the desktop
 * poll consumes them. Producers and the consumer run in the same context
 * (desktop_input_poll), so the queues need no atomics. No allocation and no
 * hardware access: the hosted app test links this file as is. */
#ifndef HADEED_INPUT_DECODE_H
#define HADEED_INPUT_DECODE_H

#include "input.h"

#define INPUT_KEY_QUEUE 64U
#define INPUT_MOUSE_QUEUE 64U
_Static_assert((INPUT_KEY_QUEUE & (INPUT_KEY_QUEUE - 1U)) == 0U, "key queue size is a power of two");
_Static_assert((INPUT_MOUSE_QUEUE & (INPUT_MOUSE_QUEUE - 1U)) == 0U, "mouse queue size is a power of two");

/* Most key events one USB boot report can produce: eight modifier changes,
 * six releases and six presses. */
#define INPUT_HID_REPORT_EVENTS 20U
/* Most key events one PS/2 byte can produce (Pause: press and release). */
#define INPUT_PS2_BYTE_EVENTS 2U

struct input_key_event {
    unsigned char usage;     /* enum input_usage */
    unsigned char down;      /* 1 press, 0 release */
    unsigned char repeat;    /* press of a key already down (typematic) */
    unsigned char modifiers; /* INPUT_MOD_* after this event */
    unsigned char locks;     /* INPUT_LOCK_* after this event */
};

/* dy grows downwards, as screen rows do. When absolute is set, dx and dy are
 * normalized screen coordinates in 0..INPUT_ABS_MAX. edge is set when buttons
 * differ from the packet before, so the consumer can stop at each click. */
#define INPUT_ABS_MAX 32767
struct input_mouse_packet {
    int dx, dy;
    unsigned char buttons;
    unsigned char edge;
    unsigned char absolute;
};

/* Per USB keyboard: the last accepted boot report. */
struct input_hid_keyboard {
    unsigned char modifiers;
    unsigned char keys[6];
};

struct input_queue {
    struct input_key_event key[INPUT_KEY_QUEUE];
    struct input_mouse_packet mouse[INPUT_MOUSE_QUEUE];
    unsigned key_head, key_tail;
    unsigned mouse_head, mouse_tail;
    unsigned key_dropped;   /* events lost to a full key queue */
    unsigned mouse_merged;  /* button edges folded into a full queue */
    /* Every physical key that is down, one bit per usage, from all
     * keyboards together. */
    unsigned char down[32];
    unsigned modifiers, locks;
    /* Producer button state, for edge detection. */
    unsigned char mouse_buttons;
    /* PS/2 scan code set 1 state. */
    unsigned char ps2_prefix;  /* 0xe0 after that prefix, else 0 */
    unsigned char ps2_skip;    /* bytes of a Pause sequence still to drop */
    /* PS/2 mouse packet assembly. */
    unsigned char ps2_mouse_phase;
    unsigned char ps2_mouse_packet[3];
};

void input_queue_init(struct input_queue *queue, unsigned locks);

unsigned input_queue_key_space(const struct input_queue *queue);
unsigned input_queue_key_count(const struct input_queue *queue);
unsigned input_queue_mouse_count(const struct input_queue *queue);

/* One byte of PS/2 scan code set 1, as the i8042 translates set 2. */
void input_queue_ps2_key(struct input_queue *queue, unsigned char byte);
/* One byte of a standard three byte PS/2 mouse packet. */
void input_queue_ps2_mouse(struct input_queue *queue, unsigned char byte);
/* Forgets a partial scan code (mouse == 0) or mouse packet (mouse != 0)
 * after the controller lost or garbled a byte. */
void input_queue_ps2_resync(struct input_queue *queue, int mouse);

/* A USB boot keyboard report of len bytes (8 for a boot device). Reports
 * that signal rollover keep the previous keys and update only modifiers.
 * The caller makes sure INPUT_HID_REPORT_EVENTS slots are free. */
void input_queue_hid_keyboard(struct input_queue *queue,
                              struct input_hid_keyboard *device,
                              const unsigned char *report, unsigned len);
/* Pointer movement and buttons (bit 0 left, 1 right, 2 middle) already read
 * from a report. */
void input_queue_mouse(struct input_queue *queue, int dx, int dy, unsigned buttons);
/* Absolute pointer coordinates in 0..INPUT_ABS_MAX and buttons (bits 0..2). */
void input_queue_mouse_abs(struct input_queue *queue, int abs_x, int abs_y, unsigned buttons);
/* A USB boot mouse report: buttons, dx, dy (signed bytes). */
void input_queue_hid_mouse(struct input_queue *queue,
                           const unsigned char *report, unsigned len);

int input_queue_pop_key(struct input_queue *queue, struct input_key_event *event);
int input_queue_pop_mouse(struct input_queue *queue, struct input_mouse_packet *packet);

/* Applies queued mouse packets to state in order, clamping the pointer to
 * width by height after each packet, and stops at the first button edge in
 * bits 0..2 so the motion queued after it stays for the next poll. The
 * caller resets state->pressed and state->released before calling, as
 * desktop_input_poll does; the edges of this drain accumulate into them. */
static inline void input_queue_drain_mouse(struct input_queue *queue,
                                           struct desktop_input *state,
                                           unsigned width, unsigned height)
{
    struct input_mouse_packet packet;
    while (input_queue_pop_mouse(queue, &packet)) {
        if (packet.absolute) {
            const int ax = packet.dx < 0 ? 0 : packet.dx > INPUT_ABS_MAX ? INPUT_ABS_MAX : packet.dx;
            const int ay = packet.dy < 0 ? 0 : packet.dy > INPUT_ABS_MAX ? INPUT_ABS_MAX : packet.dy;
            state->x = width > 1U ? (int)((unsigned long)ax * (width - 1U) / INPUT_ABS_MAX) : 0;
            state->y = height > 1U ? (int)((unsigned long)ay * (height - 1U) / INPUT_ABS_MAX) : 0;
        } else {
            state->x += packet.dx;
            state->y += packet.dy;
        }
        if (state->x < 0) state->x = 0;
        if (state->y < 0) state->y = 0;
        if ((unsigned)state->x >= width) state->x = (int)width - 1;
        if ((unsigned)state->y >= height) state->y = (int)height - 1;
        state->pressed |= packet.buttons & ~state->buttons;
        state->released |= state->buttons & ~packet.buttons;
        state->buttons = packet.buttons;
        if ((state->pressed | state->released) & 7U) break;
    }
}

/* US layout character for a press, honouring Shift, Caps Lock and Num Lock:
 * printable ASCII, '\b' or '\n'; 0 for releases, keys with no character
 * and presses while Ctrl, Alt or GUI is held. */
char input_key_char(const struct input_key_event *event);
/* The desktop command for a press, or DESKTOP_KEY_NONE. Arrow keys (and the
 * keypad arrows with Num Lock off) repeat; the other commands fire once per
 * physical press. While GUI is held only GUI+Up and GUI+Down mean anything. */
unsigned input_key_command(const struct input_key_event *event);
/* 1 when the event releases a GUI key that was pressed with no other key in
 * between. *alone starts at 0 and is kept by the caller. */
int input_key_tap(int *alone, const struct input_key_event *event);

#endif
