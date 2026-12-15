/* Polling i8042/PS/2 input for the HADEED desktop. See ../LICENSE. */
#include "input.h"

typedef unsigned char input_u8;

#define INPUT_DATA_PORT 0x60U
#define INPUT_STATUS_PORT 0x64U
#define INPUT_POLL_LIMIT 500000U
#define INPUT_BATCH_BYTES 256U
#define INPUT_OUTPUT_FULL 0x01U
#define INPUT_WRITE_BUSY 0x02U
#define INPUT_AUX_DATA 0x20U
#define INPUT_BAD_DATA 0xc0U

static unsigned input_width, input_height;
static input_u8 mouse_packet[3];
static unsigned mouse_phase;
static unsigned keyboard_extended, keyboard_skip, keyboard_held, keyboard_shift;

/* Scancode set 1 to US ASCII, without and with Shift. 0 = no character. */
static const char ascii_plain[0x3a + 1] =
    "\0\0" "1234567890-=" "\b\0" "qwertyuiop[]" "\n\0" "asdfghjkl;'`" "\0\\" "zxcvbnm,./" "\0*\0 ";
static const char ascii_shift[0x3a + 1] =
    "\0\0" "!@#$%^&*()_+" "\b\0" "QWERTYUIOP{}" "\n\0" "ASDFGHJKL:\"~" "\0|" "ZXCVBNM<>?" "\0*\0 ";

static void text_push(struct desktop_input *state, char c)
{
    if (state->text_len < sizeof state->text) state->text[state->text_len++] = c;
}

static input_u8 input_in(unsigned short port)
{
    input_u8 value;
    __asm__ volatile ("inb %1, %0" : "=a" (value) : "Nd" (port));
    return value;
}

static void input_out(unsigned short port, input_u8 value)
{
    __asm__ volatile ("outb %0, %1" : : "a" (value), "Nd" (port) : "memory");
}

static int input_write(unsigned short port, input_u8 value)
{
    for (unsigned i = 0U; i < INPUT_POLL_LIMIT; ++i) {
        if (!(input_in(INPUT_STATUS_PORT) & INPUT_WRITE_BUSY)) {
            input_out(port, value);
            return 0;
        }
        __asm__ volatile ("pause");
    }
    return -1;
}

/* Used only during device initialization. Discard stale bytes from the other
 * channel rather than confusing a mouse reply with a keyboard scancode. */
static int input_reply(unsigned auxiliary, input_u8 *value)
{
    for (unsigned i = 0U; i < INPUT_POLL_LIMIT; ++i) {
        const unsigned status = input_in(INPUT_STATUS_PORT);
        if (status & INPUT_OUTPUT_FULL) {
            const input_u8 byte = input_in(INPUT_DATA_PORT);
            if (status & INPUT_BAD_DATA) continue;
            if (!!(status & INPUT_AUX_DATA) == !!auxiliary) {
                *value = byte;
                return 0;
            }
        }
        __asm__ volatile ("pause");
    }
    return -1;
}

static int device_command(unsigned auxiliary, input_u8 command)
{
    for (unsigned retry = 0U; retry < 3U; ++retry) {
        if (auxiliary && input_write(INPUT_STATUS_PORT, 0xd4U)) return -1;
        if (input_write(INPUT_DATA_PORT, command)) return -1;
        for (unsigned n = 0U; n < 16U; ++n) {
            input_u8 reply;
            if (input_reply(auxiliary, &reply)) return -1;
            if (reply == 0xfaU) return 0;
            if (reply == 0xfeU) break;
        }
    }
    return -1;
}

static void mouse_byte(struct desktop_input *state, input_u8 byte)
{
    if (mouse_phase == 0U && !(byte & 0x08U)) return;
    mouse_packet[mouse_phase++] = byte;
    if (mouse_phase != 3U) return;
    mouse_phase = 0U;
    if (mouse_packet[0] & 0xc0U) return;

    /* PS/2 motion is signed 9-bit, not signed 8-bit: +200 is valid. */
    const int dx = (int)mouse_packet[1] - ((mouse_packet[0] & 0x10U) ? 256 : 0);
    const int dy = (int)mouse_packet[2] - ((mouse_packet[0] & 0x20U) ? 256 : 0);
    const unsigned buttons = mouse_packet[0] & 7U;
    state->x += dx;
    state->y -= dy;
    if (state->x < 0) state->x = 0;
    if (state->y < 0) state->y = 0;
    if ((unsigned)state->x >= input_width) state->x = (int)input_width - 1;
    if ((unsigned)state->y >= input_height) state->y = (int)input_height - 1;
    state->pressed |= buttons & ~state->buttons;
    state->released |= state->buttons & ~buttons;
    state->buttons = buttons;
}

static void keyboard_byte(struct desktop_input *state, input_u8 byte)
{
    if (keyboard_skip) {
        --keyboard_skip;
        return;
    }
    if (byte == 0xe1U) {
        keyboard_skip = 5U; /* Set-1 Pause sequence has six bytes. */
        keyboard_extended = 0U;
        return;
    }
    if (byte == 0xe0U) {
        keyboard_extended = 1U;
        return;
    }

    const unsigned released = byte & 0x80U;
    const unsigned code = byte & 0x7fU;
    unsigned key = DESKTOP_KEY_NONE;
    if (!keyboard_extended && (code == 0x2aU || code == 0x36U)) {
        keyboard_shift = !released;
        keyboard_extended = 0U;
        return;
    }
    /* Typed characters repeat with the keyboard's typematic rate. */
    if (!released && code < 0x3aU && (!keyboard_extended || code == 0x1cU)) {
        const char c = (keyboard_shift ? ascii_shift : ascii_plain)[code];
        if (c) text_push(state, c);
    }
    if (!keyboard_extended && code == 0x32U) key = DESKTOP_KEY_MEMORY;
    else if (!keyboard_extended && code == 0x01U) key = DESKTOP_KEY_ESCAPE;
    else if (code == 0x1cU) key = DESKTOP_KEY_ENTER;
    else if (keyboard_extended && code == 0x4bU) key = DESKTOP_KEY_LEFT;
    else if (keyboard_extended && code == 0x4dU) key = DESKTOP_KEY_RIGHT;
    else if (keyboard_extended && code == 0x48U) key = DESKTOP_KEY_UP;
    else if (keyboard_extended && code == 0x50U) key = DESKTOP_KEY_DOWN;
    keyboard_extended = 0U;

    if (key == DESKTOP_KEY_NONE) return;
    const unsigned mask = 1U << key;
    if (released) {
        keyboard_held &= ~mask;
        return;
    }
    /* Arrow typematic repeats move the cursor. M/Enter/Escape fire once per
     * physical press so holding M does not repeatedly open/close the window. */
    if (!(keyboard_held & mask) ||
        (key >= DESKTOP_KEY_LEFT && key <= DESKTOP_KEY_DOWN)) {
        state->key = key;
    }
    keyboard_held |= mask;
}

int desktop_input_init(struct desktop_input *state,
                       unsigned width, unsigned height)
{
    input_u8 config, response;
    if (!state || !width || !height || width > 32768U || height > 32768U)
        return -1;
    input_width = width;
    input_height = height;
    state->x = (int)(width / 2U);
    state->y = (int)(height / 2U);
    state->buttons = state->pressed = state->released = 0U;
    state->key = DESKTOP_KEY_NONE;
    state->text_len = 0U;
    mouse_phase = keyboard_extended = keyboard_skip = keyboard_held = keyboard_shift = 0U;

    if (input_write(INPUT_STATUS_PORT, 0xadU) ||
        input_write(INPUT_STATUS_PORT, 0xa7U)) return -1;
    for (unsigned i = 0U; i < INPUT_BATCH_BYTES; ++i) {
        if (!(input_in(INPUT_STATUS_PORT) & INPUT_OUTPUT_FULL)) break;
        (void)input_in(INPUT_DATA_PORT);
    }
    if (input_write(INPUT_STATUS_PORT, 0x20U) || input_reply(0U, &config))
        return -1;

    /* IRQ1/IRQ12 are disabled here and remain masked in the PIC. Enable both
     * clocks and translate keyboard set 2 to set 1 in the controller. */
    config = (input_u8)((config & (input_u8)~0x33U) | 0x40U);
    if (input_write(INPUT_STATUS_PORT, 0x60U) ||
        input_write(INPUT_DATA_PORT, config) ||
        input_write(INPUT_STATUS_PORT, 0xaeU) ||
        input_write(INPUT_STATUS_PORT, 0xa8U)) return -1;

    if (device_command(0U, 0xf5U) || device_command(0U, 0xf0U) ||
        device_command(0U, 0x02U)) return -1;

    /* F6 alone need not reset a negotiated wheel protocol. Reset and check
     * BAT plus ID=0 before consuming three-byte packets. */
    if (device_command(1U, 0xffU) || input_reply(1U, &response) ||
        response != 0xaaU || input_reply(1U, &response) || response != 0x00U ||
        device_command(1U, 0xf6U) || device_command(1U, 0xf4U) ||
        device_command(0U, 0xf4U)) return -1;
    return 0;
}

void desktop_input_poll(struct desktop_input *state)
{
    if (!state || !input_width || !input_height) return;
    state->pressed = state->released = 0U;
    state->key = DESKTOP_KEY_NONE;
    state->text_len = 0U;
    for (unsigned i = 0U; i < INPUT_BATCH_BYTES; ++i) {
        const unsigned status = input_in(INPUT_STATUS_PORT);
        if (!(status & INPUT_OUTPUT_FULL)) break;
        const input_u8 byte = input_in(INPUT_DATA_PORT);
        if (status & INPUT_BAD_DATA) {
            if (status & INPUT_AUX_DATA) mouse_phase = 0U;
            else keyboard_extended = keyboard_skip = 0U;
            continue;
        }
        if (status & INPUT_AUX_DATA) {
            mouse_byte(state, byte);
            /* Deliver the position of each primary-button edge before
             * consuming later motion/release bytes from the controller. */
            if ((state->pressed | state->released) & 1U) break;
        } else keyboard_byte(state, byte);
    }
}
