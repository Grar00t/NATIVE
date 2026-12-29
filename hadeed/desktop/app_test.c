/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Host test of the desktop's input queue and decoders, document model and
 * picture decoders. */
#include "document.h"
#include "input_decode.h"
#include "input_ring.h"
#include "media.h"
#include "pe_info.h"
#include "saved_settings.h"
#include "layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "DESKTOP_APP_TEST=FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static unsigned long seed = 2463534242UL;
static unsigned long draw(unsigned long below)
{
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    return seed % below;
}

static void ring_test(void)
{
    static struct input_ring ring;
    unsigned short v;
    ring.head = ring.tail = 0U - 3U; /* the counters wrap during the test */
    CHECK(!input_ring_pop(&ring, &v));
    for (unsigned i = 0; i < INPUT_RING_SIZE; ++i) input_ring_push(&ring, (unsigned short)i);
    CHECK(!ring.overrun);
    input_ring_push(&ring, 9999U);
    CHECK(ring.overrun);
    for (unsigned i = 0; i < INPUT_RING_SIZE; ++i) CHECK(input_ring_pop(&ring, &v) && v == i);
    CHECK(!input_ring_pop(&ring, &v));
}

/* Every code point is 10 px wide. */
static int ten(void *context, const char *utf8, int bytes, int rtl)
{
    (void)context; (void)rtl;
    int n = 0;
    for (int i = 0; i < bytes; ++i) n += ((unsigned char)utf8[i] & 0xc0U) != 0x80U;
    return n * 10;
}

static struct document doc;

static void load(const char *s, int width, int neutral)
{
    CHECK(document_load(&doc, (const unsigned char *)s, strlen(s)) == 0);
    document_layout(&doc, width, neutral, ten, NULL);
}

static int line_is(int i, const char *s, int rtl)
{
    const int n = doc.line[i].end - doc.line[i].start;
    return i < doc.line_count && n == (int)strlen(s) &&
           !memcmp(doc.text + doc.line[i].start, s, (size_t)n) && doc.line[i].right_to_left == rtl;
}

/* Feeds PS/2 set 1 bytes and returns how many key events they queued. */
static unsigned ps2_bytes(struct input_queue *q, const unsigned char *b, unsigned n)
{
    const unsigned before = input_queue_key_count(q);
    for (unsigned i = 0; i < n; ++i) input_queue_ps2_key(q, b[i]);
    return input_queue_key_count(q) - before;
}

static struct input_key_event pop_key(struct input_queue *q)
{
    struct input_key_event e;
    CHECK(input_queue_pop_key(q, &e));
    return e;
}

/* Types one key on PS/2 and returns the character its press produced. */
static char ps2_type(struct input_queue *q, unsigned char make)
{
    const unsigned char b[2] = {make, (unsigned char)(make | 0x80U)};
    CHECK(ps2_bytes(q, b, 2) == 2);
    const struct input_key_event down = pop_key(q);
    const struct input_key_event up = pop_key(q);
    CHECK(down.down && !up.down && down.usage == up.usage && input_key_char(&up) == 0);
    return input_key_char(&down);
}

static void keyboard_test(void)
{
    static struct input_queue q;
    struct input_key_event e;
    input_queue_init(&q, 0U);

    /* Make and break codes; a held key repeats. */
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x1e, 0x1e, 0x9e}, 3) == 3);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_A && e.down && !e.repeat && input_key_char(&e) == 'a');
    e = pop_key(&q); CHECK(e.repeat && input_key_char(&e) == 'a');
    e = pop_key(&q); CHECK(!e.down && input_key_char(&e) == 0);
    /* A break code for a key that is not down is dropped. */
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x9f}, 1) == 0);

    /* Extended keys and the fake shift around them. */
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xe0, 0x2a, 0xe0, 0x4b, 0xe0, 0xcb, 0xe0, 0xaa}, 8) == 2);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_LEFT && e.modifiers == 0 &&
                          input_key_command(&e) == DESKTOP_KEY_LEFT);
    e = pop_key(&q); CHECK(!e.down && input_key_command(&e) == DESKTOP_KEY_NONE);
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xe0, 0x1c, 0xe0, 0x9c}, 4) == 2);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_KP_ENTER && input_key_char(&e) == '\n' &&
                          input_key_command(&e) == DESKTOP_KEY_ENTER);
    (void)pop_key(&q);

    /* Shift, and both shifts released in either order. */
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x2a, 0x36}, 2) == 2);
    (void)pop_key(&q); e = pop_key(&q); CHECK(e.modifiers == (INPUT_MOD_LEFT_SHIFT | INPUT_MOD_RIGHT_SHIFT));
    CHECK(ps2_type(&q, 0x02) == '!' && ps2_type(&q, 0x1e) == 'A' && ps2_type(&q, 0x35) == '?');
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xaa}, 1) == 1);
    e = pop_key(&q); CHECK(e.modifiers == INPUT_MOD_RIGHT_SHIFT);
    CHECK(ps2_type(&q, 0x28) == '"');
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xb6}, 1) == 1);
    e = pop_key(&q); CHECK(e.modifiers == 0);
    CHECK(ps2_type(&q, 0x28) == '\'' && ps2_type(&q, 0x0e) == '\b' && ps2_type(&q, 0x39) == ' ');

    /* Caps Lock toggles on each press, not on repeats, and only for letters;
     * Shift inverts it. */
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x3a, 0x3a, 0xba}, 3) == 3);
    e = pop_key(&q); CHECK(e.locks == INPUT_LOCK_CAPS);
    e = pop_key(&q); CHECK(e.repeat && e.locks == INPUT_LOCK_CAPS);
    (void)pop_key(&q);
    CHECK(ps2_type(&q, 0x1e) == 'A' && ps2_type(&q, 0x02) == '1');
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x2a}, 1) == 1); (void)pop_key(&q);
    CHECK(ps2_type(&q, 0x1e) == 'a' && ps2_type(&q, 0x02) == '!');
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xaa, 0x3a, 0xba}, 3) == 3);
    (void)pop_key(&q); e = pop_key(&q); CHECK(e.locks == 0); (void)pop_key(&q);

    /* Num Lock: keypad 4 moves the pointer when off and types when on. */
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x4b}, 1) == 1);
    e = pop_key(&q); CHECK(input_key_char(&e) == 0 && input_key_command(&e) == DESKTOP_KEY_LEFT);
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xcb, 0x45, 0xc5}, 3) == 3);
    (void)pop_key(&q); e = pop_key(&q); CHECK(e.locks == INPUT_LOCK_NUM); (void)pop_key(&q);
    CHECK(ps2_type(&q, 0x4b) == '4' && ps2_type(&q, 0x53) == '.' && ps2_type(&q, 0x37) == '*');
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x4b}, 1) == 1);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_NONE);
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xcb}, 1) == 1); (void)pop_key(&q);

    /* Pause is six bytes with no break code: one press and one release. */
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xe1, 0x1d, 0x45, 0xe1, 0x9d, 0xc5}, 6) == 2);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_PAUSE && e.down);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_PAUSE && !e.down);
    CHECK(ps2_type(&q, 0x1e) == 'a');

    /* Commands: Alt+Tab and Ctrl+Alt+T once per press, no text while Ctrl or
     * Alt is held, M once per press, arrows on every repeat. */
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x38, 0x0f, 0x0f, 0x8f}, 4) == 4);
    (void)pop_key(&q);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_ALT_TAB && input_key_char(&e) == 0);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_NONE);
    (void)pop_key(&q);
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xe0, 0x1d, 0x14, 0x94, 0xe0, 0x9d, 0xb8}, 7) == 5);
    (void)pop_key(&q);
    e = pop_key(&q); CHECK(e.modifiers == (INPUT_MOD_RIGHT_CTRL | INPUT_MOD_LEFT_ALT) &&
                          input_key_command(&e) == DESKTOP_KEY_CTRL_ALT_T && input_key_char(&e) == 0);
    (void)pop_key(&q); (void)pop_key(&q);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_LEFT_ALT && !e.down && e.modifiers == 0);
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x0f}, 1) == 1);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_TAB && input_key_char(&e) == 0);
    CHECK(ps2_bytes(&q, (const unsigned char[]){0x8f, 0x32, 0x32, 0xb2, 0xe0, 0x48, 0xe0, 0x48}, 8) == 6);
    (void)pop_key(&q);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_MEMORY && input_key_char(&e) == 'm');
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_NONE && input_key_char(&e) == 'm');
    (void)pop_key(&q);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_UP);
    e = pop_key(&q); CHECK(e.repeat && input_key_command(&e) == DESKTOP_KEY_UP);
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xe0, 0xc8}, 2) == 1); (void)pop_key(&q);

    /* Window and terminal shortcuts. */
    static const struct { unsigned char held[2], code; unsigned command; } shortcuts[] = {
        {{0, 0x38}, 0x3e, DESKTOP_KEY_CLOSE},             /* Alt+F4 */
        {{0xe0, 0x5b}, 0x20, DESKTOP_KEY_SHOW_DESKTOP},   /* GUI+D */
        {{0xe0, 0x5b}, 0x12, DESKTOP_KEY_FILES},          /* GUI+E */
        {{0xe0, 0x5b}, 0x39, DESKTOP_KEY_INPUT_LANGUAGE}, /* GUI+Space */
        {{0, 0x1d}, 0x2e, DESKTOP_KEY_LINE_CANCEL},       /* Ctrl+C */
        {{0, 0x1d}, 0x16, DESKTOP_KEY_LINE_ERASE},        /* Ctrl+U */
        {{0, 0x1d}, 0x26, DESKTOP_KEY_CLEAR},             /* Ctrl+L */
        {{0, 0x1d}, 0x1e, DESKTOP_KEY_LINE_START},        /* Ctrl+A */
        {{0, 0x1d}, 0x12, DESKTOP_KEY_END},               /* Ctrl+E */
        {{0, 0x1d}, 0x25, DESKTOP_KEY_LINE_CUT},          /* Ctrl+K */
        {{0, 0x1d}, 0x13, DESKTOP_KEY_SEARCH},            /* Ctrl+R */
        {{0, 0x1d}, 0x1f, DESKTOP_KEY_SAVE},              /* Ctrl+S */
        {{0, 0x1d}, 0x31, DESKTOP_KEY_NEW},               /* Ctrl+N */
        {{0, 0x1d}, 0x0f, DESKTOP_KEY_NONE},              /* Ctrl+Tab */
        {{0, 0x2a}, 0x3e, DESKTOP_KEY_NONE},              /* Shift+F4 */
        {{0, 0x2a}, 0x26, DESKTOP_KEY_NONE},              /* Shift+L */
    };
    for (unsigned i = 0; i < sizeof shortcuts / sizeof shortcuts[0]; ++i) {
        const unsigned char *held = shortcuts[i].held, code = shortcuts[i].code;
        int alone = 0;
        if (held[0]) (void)ps2_bytes(&q, held, 2); else (void)ps2_bytes(&q, held + 1, 1);
        e = pop_key(&q); CHECK(!input_key_tap(&alone, &e));
        (void)ps2_bytes(&q, &code, 1);
        e = pop_key(&q); CHECK(input_key_command(&e) == shortcuts[i].command);
        CHECK(!input_key_tap(&alone, &e));
        (void)ps2_bytes(&q, (const unsigned char[]){(unsigned char)(code | 0x80U)}, 1);
        e = pop_key(&q); CHECK(!input_key_tap(&alone, &e));
        const unsigned char up[] = {held[0], (unsigned char)(held[1] | 0x80U)};
        if (held[0]) (void)ps2_bytes(&q, up, 2); else (void)ps2_bytes(&q, up + 1, 1);
        e = pop_key(&q); CHECK(!e.down && !input_key_tap(&alone, &e));
    }
    /* GUI by itself, also when held long enough to repeat. */
    int alone = 0;
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xe0, 0x5b, 0xe0, 0x5b, 0xe0, 0xdb}, 6) == 3);
    e = pop_key(&q); CHECK(!input_key_tap(&alone, &e));
    e = pop_key(&q); CHECK(!input_key_tap(&alone, &e));
    e = pop_key(&q); CHECK(input_key_tap(&alone, &e));

    /* GUI+Up and GUI+Down are window commands, once per press; GUI+Left moves
     * the window, not the pointer. */
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xe0, 0x5b, 0xe0, 0x48, 0xe0, 0x48, 0xe0, 0xc8,
                                               0xe0, 0x50, 0xe0, 0xd0, 0xe0, 0x4b, 0xe0, 0xcb,
                                               0xe0, 0xdb}, 18) == 9);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_LEFT_GUI && e.modifiers == INPUT_MOD_LEFT_GUI);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_MAXIMIZE && input_key_char(&e) == 0);
    e = pop_key(&q); CHECK(e.repeat && input_key_command(&e) == DESKTOP_KEY_NONE);
    (void)pop_key(&q);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_MINIMIZE);
    (void)pop_key(&q);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_EDGE_LEFT);
    (void)pop_key(&q); (void)pop_key(&q);
    CHECK(ps2_bytes(&q, (const unsigned char[]){0xe0, 0x48, 0xe0, 0xc8}, 4) == 2);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_UP);
    (void)pop_key(&q);

    /* A resync forgets a dangling prefix: 0x4b is then keypad 4 (Num Lock is
     * still on), not the Left arrow. */
    input_queue_ps2_key(&q, 0xe0);
    input_queue_ps2_resync(&q, 0);
    CHECK(ps2_type(&q, 0x4b) == '4' && !input_queue_pop_key(&q, &e));

    /* A full queue counts what it drops and keeps the key state right. */
    input_queue_init(&q, INPUT_LOCK_NUM | 0x80U);
    CHECK(q.locks == INPUT_LOCK_NUM);
    for (unsigned i = 0; i < INPUT_KEY_QUEUE + 3U; ++i) input_queue_ps2_key(&q, 0x1e);
    CHECK(input_queue_key_space(&q) == 0 && q.key_dropped == 3);
    while (input_queue_pop_key(&q, &e)) {}
    input_queue_ps2_key(&q, 0x9e);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_A && !e.down);
}

static void usb_keyboard_test(void)
{
    static struct input_queue q;
    struct input_hid_keyboard kbd = {0};
    struct input_key_event e;
    input_queue_init(&q, 0U);

    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0, 0, 0x04}, 8);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_A && e.down && input_key_char(&e) == 'a');
    CHECK(!input_queue_pop_key(&q, &e));
    /* The same report again changes nothing: USB has no typematic repeat. */
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0, 0, 0x04}, 8);
    CHECK(input_queue_key_count(&q) == 0);
    /* Shift and B in one report: Shift is applied first. */
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0x02, 0, 0x04, 0x05}, 8);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_LEFT_SHIFT && e.down);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_B && input_key_char(&e) == 'B');
    /* Keys may move between slots: B stays down, A goes up. */
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0x02, 0, 0x05}, 8);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_A && !e.down);
    CHECK(input_queue_key_count(&q) == 0);
    /* Six keys and then rollover: no key changes, modifiers still do. */
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0x02, 0, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a}, 8);
    CHECK(input_queue_key_count(&q) == 5);
    while (input_queue_pop_key(&q, &e)) CHECK(e.down && !e.repeat);
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0, 0, 1, 1, 1, 1, 1, 1}, 8);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_LEFT_SHIFT && !e.down);
    CHECK(input_queue_key_count(&q) == 0);
    /* Release everything: key releases come before modifier releases. */
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0x11, 0, 0x05}, 8);
    CHECK(input_queue_key_count(&q) == 7);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_LEFT_CTRL && e.down);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_RIGHT_CTRL && e.down);
    for (unsigned i = 0; i < 5; ++i) { e = pop_key(&q); CHECK(!e.down && e.usage >= 0x06 && e.usage <= 0x0a); }
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0}, 8);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_B && !e.down && e.modifiers == INPUT_MOD_CTRL);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_LEFT_CTRL && !e.down);
    e = pop_key(&q); CHECK(e.usage == INPUT_USAGE_RIGHT_CTRL && !e.down && e.modifiers == 0);
    /* Worst case report fits the documented bound. */
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0xff, 0, 4, 5, 6, 7, 8, 9}, 8);
    CHECK(input_queue_key_count(&q) == 14);
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0, 0, 10, 11, 12, 13, 14, 15}, 8);
    CHECK(input_queue_key_count(&q) == 14 + INPUT_HID_REPORT_EVENTS);
    while (input_queue_pop_key(&q, &e)) {}
    /* A duplicated usage in one report is one press. */
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0}, 8);
    while (input_queue_pop_key(&q, &e)) {}
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0, 0, 0x2c, 0x2c}, 8);
    e = pop_key(&q); CHECK(input_key_char(&e) == ' ' && !input_queue_pop_key(&q, &e));
    /* USB Ctrl and Alt with a PS/2 T: both keyboards share modifiers. */
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[8]){0x05}, 8);
    while (input_queue_pop_key(&q, &e)) {}
    input_queue_ps2_key(&q, 0x14);
    e = pop_key(&q); CHECK(input_key_command(&e) == DESKTOP_KEY_CTRL_ALT_T);
    /* Short or missing reports are ignored. */
    input_queue_hid_keyboard(&q, &kbd, (const unsigned char[2]){0, 0}, 2);
    input_queue_hid_keyboard(&q, NULL, (const unsigned char[8]){0}, 8);
    CHECK(input_queue_key_count(&q) == 0);
}

static struct input_mouse_packet pop_mouse(struct input_queue *q)
{
    struct input_mouse_packet p;
    CHECK(input_queue_pop_mouse(q, &p));
    return p;
}

static void mouse_test(void)
{
    static struct input_queue q;
    struct input_mouse_packet p;
    input_queue_init(&q, 0U);

    /* Bytes before a packet start are skipped; y is turned to screen rows. */
    const unsigned char packets[] = {
        0x00, 0x05,          /* noise without bit 3 */
        0x08, 5, 3,          /* right 5, up 3 */
        0x38, 0x38, 0xc8,    /* 9-bit negative: left 200, down 56 */
    };
    for (unsigned i = 0; i < sizeof packets; ++i) input_queue_ps2_mouse(&q, packets[i]);
    p = pop_mouse(&q); CHECK(p.dx == 5 - 200 && p.dy == -3 + 56 && p.buttons == 0 && !p.edge);
    CHECK(!input_queue_pop_mouse(&q, &p));
    /* Overflow packets carry no usable motion. */
    for (unsigned i = 0; i < 3; ++i) input_queue_ps2_mouse(&q, (const unsigned char[]){0x48, 9, 9}[i]);
    CHECK(input_queue_mouse_count(&q) == 0);
    /* A resync drops a partial packet. */
    input_queue_ps2_mouse(&q, 0x08);
    input_queue_ps2_resync(&q, 1);
    for (unsigned i = 0; i < 3; ++i) input_queue_ps2_mouse(&q, (const unsigned char[]){0x09, 1, 0}[i]);
    p = pop_mouse(&q); CHECK(p.buttons == 1 && p.edge && p.dx == 1);

    /* Motion joins motion, but never the packet of a click. */
    input_queue_hid_mouse(&q, (const unsigned char[3]){1, 2, 2}, 3);
    input_queue_hid_mouse(&q, (const unsigned char[3]){0, 0, 0}, 3);
    input_queue_hid_mouse(&q, (const unsigned char[3]){0, 3, 0xfe}, 3);
    input_queue_hid_mouse(&q, (const unsigned char[3]){0, 4, 0}, 3);
    CHECK(input_queue_mouse_count(&q) == 3);
    p = pop_mouse(&q); CHECK(p.buttons == 1 && !p.edge && p.dx == 2 && p.dy == 2);
    p = pop_mouse(&q); CHECK(p.buttons == 0 && p.edge && p.dx == 0);
    p = pop_mouse(&q); CHECK(!p.edge && p.dx == 7 && p.dy == -2);
    input_queue_hid_mouse(&q, (const unsigned char[3]){1, 0x14, 0xf6}, 3);
    p = pop_mouse(&q); CHECK(p.buttons == 1 && p.edge && p.dx == 20 && p.dy == -10);

    /* A full queue folds further clicks into the last packet and counts them;
     * the final button state is still delivered. */
    input_queue_init(&q, 0U);
    for (unsigned i = 0; i < INPUT_MOUSE_QUEUE + 4U; ++i)
        input_queue_hid_mouse(&q, (const unsigned char[3]){(unsigned char)(i & 1U), 1, 0}, 3);
    CHECK(input_queue_mouse_count(&q) == INPUT_MOUSE_QUEUE && q.mouse_merged == 4);
    unsigned packets_seen = 0; int total = 0;
    while (input_queue_pop_mouse(&q, &p)) { ++packets_seen; total += p.dx; }
    CHECK(packets_seen == INPUT_MOUSE_QUEUE && total == (int)INPUT_MOUSE_QUEUE + 4 && p.buttons == 1);
    input_queue_hid_mouse(&q, (const unsigned char[2]){1, 1}, 2);
    CHECK(input_queue_mouse_count(&q) == 0);

    /* Every button edge (left bit 0, right bit 1, middle bit 2) stops the
     * poll before later motion: the click keeps its coordinates and the
     * later motion stays queued for the next poll. */
    for (unsigned bit = 0U; bit < 3U; ++bit) {
        const unsigned buttons = 1U << bit;
        static struct input_queue pq;
        struct desktop_input s = {0};
        input_queue_init(&pq, 0U);
        s.x = 100; s.y = 100;
        input_queue_mouse(&pq, 10, 5, buttons);
        input_queue_mouse(&pq, 50, 50, buttons);
        s.pressed = s.released = 0U;
        input_queue_drain_mouse(&pq, &s, SCREEN_W, SCREEN_H);
        CHECK(s.x == 110 && s.y == 105 && s.pressed == buttons && s.buttons == buttons);
        CHECK(input_queue_mouse_count(&pq) == 1U);
        s.pressed = s.released = 0U;
        input_queue_drain_mouse(&pq, &s, SCREEN_W, SCREEN_H);
        CHECK(s.x == 160 && s.y == 155 && s.pressed == 0U && input_queue_mouse_count(&pq) == 0U);
        input_queue_mouse(&pq, 1, 1, 0U);
        input_queue_mouse(&pq, 50, 50, 0U);
        s.pressed = s.released = 0U;
        input_queue_drain_mouse(&pq, &s, SCREEN_W, SCREEN_H);
        CHECK(s.x == 161 && s.y == 156 && s.released == buttons && s.buttons == 0U);
        CHECK(input_queue_mouse_count(&pq) == 1U);
    }
    /* Absolute tablet packets map cleanly to physical screen coordinates and
     * coalesce by replacing rather than accumulating. */
    {
        static struct input_queue aq;
        struct desktop_input s = {0};
        input_queue_init(&aq, 0U);
        input_queue_mouse_abs(&aq, 1000, 2000, 0U);
        input_queue_mouse_abs(&aq, INPUT_ABS_MAX, 0, 0U);
        CHECK(input_queue_mouse_count(&aq) == 1U);
        input_queue_drain_mouse(&aq, &s, SCREEN_W, SCREEN_H);
        CHECK(s.x == SCREEN_W - 1 && s.y == 0);
        input_queue_mouse_abs(&aq, 0, INPUT_ABS_MAX, 1U);
        s.pressed = s.released = 0U;
        input_queue_drain_mouse(&aq, &s, SCREEN_W, SCREEN_H);
        CHECK(s.x == 0 && s.y == SCREEN_H - 1 && s.pressed == 1U && s.buttons == 1U);
        input_queue_mouse_abs(&aq, 16384, 16384, 0U);
        s.pressed = s.released = 0U;
        input_queue_drain_mouse(&aq, &s, SCREEN_W, SCREEN_H);
        CHECK(s.x == 511 && s.y == 383 && s.released == 1U && s.buttons == 0U);
    }
}

static int same_box(struct box a, struct box b)
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

static int overlap(struct box a, struct box b)
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

static int inside_box(struct box inner, struct box outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.w > 0 && inner.h > 0 &&
           inner.x + inner.w <= outer.x + outer.w && inner.y + inner.h <= outer.y + outer.h;
}

/* Taskbar, launcher, build stamp and icons at the boot size and two wider
 * ones, in both directions. */
static void layout_test(void)
{
    /* The boot geometry is exactly the one check.cpp probes. */
    CHECK(TASK_Y == 730 && TASK_H == 38);
    CHECK(same_box(layout_taskbar(SCREEN_W, SCREEN_H), (struct box){0, 730, 1024, 38}));
    static const struct box boot_slots[TASK_SLOT_COUNT] = {
        {4, 734, 104, 30}, {748, 734, 32, 30}, {784, 734, 44, 30},
        {832, 734, 88, 30}, {924, 734, 96, 30},
    };
    CHECK(same_box(layout_tab(0, 2, SCREEN_W, SCREEN_H, 0), (struct box){112, 734, 144, 30}));
    CHECK(same_box(layout_tab(2, 3, SCREEN_W, SCREEN_H, 0), (struct box){408, 734, 144, 30}));
    CHECK(same_box(layout_tab(2, 3, SCREEN_W, SCREEN_H, 1), (struct box){472, 734, 144, 30}));
    CHECK(same_box(layout_tab(3, 3, SCREEN_W, SCREEN_H, 0), (struct box){0, 0, 0, 0}));
    for (int slot = 0; slot < TASK_SLOT_COUNT; ++slot) {
        CHECK(same_box(task_box(slot, 0), boot_slots[slot]));
        CHECK(same_box(task_box(slot, 1), box_mirror_rtl(boot_slots[slot], SCREEN_W, 1)));
    }
    CHECK(same_box(layout_launcher_menu(SCREEN_W, SCREEN_H, 0), (struct box){0, 298, 220, 432}));
    CHECK(same_box(launcher_row_box(0, 0), (struct box){8, 332, 204, 30}));
    CHECK(same_box(launcher_row_box(4, 1), (struct box){1024 - 8 - 204, 452, 204, 30}));
    CHECK(same_box(layout_build_stamp(SCREEN_W, SCREEN_H, 0), (struct box){812, 702, 200, 16}));
    CHECK(same_box(layout_task_box(TASK_SLOT_COUNT, SCREEN_W, SCREEN_H, 0), (struct box){0, 0, 0, 0}));

    static const struct { int w, h; } sizes[] = {{1024, 768}, {1280, 720}, {1366, 768}, {1920, 1080}};
    for (unsigned k = 0; k < sizeof sizes / sizeof sizes[0]; ++k) {
        const int fw = sizes[k].w, fh = sizes[k].h;
        const struct box bar = layout_taskbar(fw, fh), work = layout_workspace(fw, fh);
        CHECK(bar.y == fh - 38 && bar.h == 38 && bar.w == fw && work.h == bar.y);
        for (int rtl = 0; rtl < 2; ++rtl) {
            for (int a = 0; a < TASK_SLOT_COUNT; ++a) {
                const struct box b = layout_task_box(a, fw, fh, rtl);
                CHECK(inside_box(b, bar) && b.y == bar.y + TASK_ITEM_INSET);
                CHECK(same_box(box_mirror_rtl(box_mirror_rtl(b, fw, 1), fw, 1), b));
                CHECK(same_box(b, box_mirror_rtl(layout_task_box(a, fw, fh, !rtl), fw, 1)));
                for (int c = a + 1; c < TASK_SLOT_COUNT; ++c)
                    CHECK(!overlap(b, layout_task_box(c, fw, fh, rtl)));
            }
            /* However many the tabs, they stay apart from each other and from
             * the start button and the tray. */
            for (int count = 1; count <= 9; ++count)
                for (int a = 0; a < count; ++a) {
                    const struct box b = layout_tab(a, count, fw, fh, rtl);
                    CHECK(inside_box(b, bar) && b.w >= 64 && b.w <= TASK_TAB_W);
                    for (int c = 0; c < TASK_SLOT_COUNT; ++c)
                        CHECK(!overlap(b, layout_task_box(c, fw, fh, rtl)));
                    if (a) CHECK(!overlap(b, layout_tab(a - 1, count, fw, fh, rtl)));
                }
            /* The tray keeps its distance from the trailing edge. */
            const struct box clock = layout_task_box(TASK_CLOCK, fw, fh, rtl);
            CHECK(rtl ? clock.x == 4 : clock.x + clock.w == fw - 4);
            const struct box menu = layout_launcher_menu(fw, fh, rtl);
            CHECK(menu.y + menu.h == bar.y && inside_box(menu, work));
            CHECK(rtl ? menu.x + menu.w == fw : menu.x == 0);
            for (int row = 0; row < LAUNCHER_ROWS; ++row)
                CHECK(inside_box(layout_launcher_row(row, fw, fh, rtl), menu));
            const struct box panel = layout_panel(fw, fh, rtl);
            CHECK(inside_box(panel, work) && inside_box(layout_notice(fw, rtl), work));
            struct box parts[PANEL_WEEK_DAYS * (PANEL_WEEKS + 1) + 9];
            int n = 0;
            for (int row = 0; row <= PANEL_WEEKS; ++row)
                for (int day = 0; day < PANEL_WEEK_DAYS; ++day)
                    parts[n++] = panel_day_box(panel, day, row, rtl);
            for (int b = 0; b < 2; ++b) parts[n++] = panel_month_box(panel, b, rtl);
            for (int b = 0; b < 2; ++b) parts[n++] = panel_power_box(panel, b, rtl);
            for (int b = 0; b < 3; ++b) {
                parts[n] = panel_sound_box(panel, b, rtl);
                CHECK(inside_box(parts[n], panel_row_box(panel, 1)));
                ++n;
            }
            for (int b = 0; b < 2; ++b) {
                parts[n] = panel_mic_box(panel, b, rtl);
                CHECK(inside_box(parts[n], panel_row_box(panel, 2)));
                ++n;
            }
            for (int a = 0; a < n; ++a) {
                CHECK(inside_box(parts[a], panel));
                for (int c = a + 1; c < n; ++c) CHECK(!overlap(parts[a], parts[c]));
            }
            CHECK((panel_day_box(panel, 0, 1, rtl).x > panel_day_box(panel, 6, 1, rtl).x) == rtl);
            const struct box stamp = layout_build_stamp(fw, fh, rtl);
            CHECK(inside_box(stamp, work));
            for (int a = 0; a < 13; ++a) {
                const struct box icon = layout_icon_tile(a, fw, rtl);
                CHECK(inside_box(icon, work) && !overlap(icon, stamp));
                if (a < 6) CHECK(!overlap(icon, menu));
                for (int c = a + 1; c < 13; ++c) CHECK(!overlap(icon, layout_icon_tile(c, fw, rtl)));
            }
        }
    }
    /* Narrow 320px viewport check (RTL ar-SA and LTR en): no overlap or overflow. */
    {
        const int fw = 320, fh = 480;
        const struct box bar = layout_taskbar(fw, fh), work = layout_workspace(fw, fh);
        CHECK(bar.w == 320 && bar.h == TASKBAR_H && work.h == fh - TASKBAR_H);
        for (int rtl = 0; rtl < 2; ++rtl) {
            for (int a = 0; a < TASK_SLOT_COUNT; ++a) {
                const struct box b = layout_task_box(a, fw, fh, rtl);
                CHECK(inside_box(b, bar));
                CHECK(same_box(b, box_mirror_rtl(layout_task_box(a, fw, fh, !rtl), fw, 1)));
                for (int c = a + 1; c < TASK_SLOT_COUNT; ++c)
                    CHECK(!overlap(b, layout_task_box(c, fw, fh, rtl)));
            }
            for (int count = 1; count <= 2; ++count)
                for (int a = 0; a < count; ++a) {
                    const struct box b = layout_tab(a, count, fw, fh, rtl);
                    CHECK(inside_box(b, bar) && b.w > 0);
                    for (int c = 0; c < TASK_SLOT_COUNT; ++c)
                        CHECK(!overlap(b, layout_task_box(c, fw, fh, rtl)));
                    if (a) CHECK(!overlap(b, layout_tab(a - 1, count, fw, fh, rtl)));
                }
            const struct box notice = layout_notice(fw, rtl);
            CHECK(inside_box(notice, work));
            const struct box menu = layout_launcher_menu(fw, fh, rtl);
            CHECK(inside_box(menu, work));
            for (int row = 0; row < LAUNCHER_ROWS; ++row)
                CHECK(inside_box(layout_launcher_row(row, fw, fh, rtl), menu));
            const struct box panel = layout_panel(fw, fh, rtl);
            CHECK(inside_box(panel, work));
            for (int row = 0; row <= PANEL_WEEKS; ++row)
                for (int day = 0; day < PANEL_WEEK_DAYS; ++day)
                    CHECK(inside_box(panel_day_box(panel, day, row, rtl), panel));
        }
    }
    /* At boot no icon lies under a window's first position, in either
     * direction. */
    static const struct box windows_ltr[] = {
        {WINDOW_X, WINDOW_Y, 400, 302} /* ui/memory.xml */, {TERM_X, TERM_Y, TERM_W, TERM_H},
        {DOC_X, DOC_Y, DOC_W, DOC_H},
    };
    for (int rtl = 0; rtl < 2; ++rtl)
        for (unsigned w = 0; w < sizeof windows_ltr / sizeof windows_ltr[0]; ++w) {
            const struct box win = box_mirror_rtl(windows_ltr[w], SCREEN_W, rtl);
            CHECK(inside_box(win, layout_workspace(SCREEN_W, SCREEN_H)));
            for (int a = 0; a < 13; ++a) CHECK(!overlap(layout_icon_tile(a, SCREEN_W, rtl), win));
        }
}

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, unsigned long v) { put16(p, (unsigned)(v & 0xffff)); put16(p + 2, (unsigned)(v >> 16)); }

/* A minimal PE32+: one .text section with the entry point in its raw data. */
#define PE_FIXTURE_BYTES 0x400U
static void pe_fixture(unsigned char *f)
{
    memset(f, 0, PE_FIXTURE_BYTES);
    f[0] = 'M'; f[1] = 'Z';
    put32(f + 0x3c, 0x40);
    memcpy(f + 0x40, "PE\0\0", 4);
    put16(f + 0x44, 0x8664);          /* machine */
    put16(f + 0x46, 1);               /* sections */
    put16(f + 0x54, 240);             /* optional header size */
    unsigned char *opt = f + 0x58;
    put16(opt, 0x20b);
    put32(opt + 16, 0x1000);          /* entry */
    put32(opt + 24, 0x40000000UL); put32(opt + 28, 0x1); /* image base 0x140000000 */
    put32(opt + 56, 0x2000);          /* image size */
    put32(opt + 60, 0x200);           /* headers size */
    put16(opt + 68, 3);               /* console */
    unsigned char *sec = opt + 240;
    memcpy(sec, ".text", 5);
    put32(sec + 8, 0x100);            /* virtual size */
    put32(sec + 12, 0x1000);          /* virtual address */
    put32(sec + 16, 0x200);           /* raw size */
    put32(sec + 20, 0x200);           /* raw pointer */
}

static void pe_info_test(void)
{
    static unsigned char f[PE_FIXTURE_BYTES], g[PE_FIXTURE_BYTES];
    struct pe_info info;
    pe_fixture(f);
    CHECK(pe_info_read(f, sizeof f, &info) == PE_INFO_OK);
    CHECK(info.machine == 0x8664 && info.section_count == 1 && info.entry_rva == 0x1000 &&
          info.image_base == 0x140000000ULL && info.image_size == 0x2000 &&
          info.headers_size == 0x200 && info.subsystem == 3 && info.entry_in_file);
    CHECK(!strcmp(pe_info_machine_name(info.machine), "x86-64") && pe_info_machine_name(0x14c) == NULL);
    CHECK(!strcmp(pe_info_subsystem_name(3), "console") && !strcmp(pe_info_subsystem_name(9), "other"));
    /* Every truncation that cuts the headers is refused; one that cuts only
     * the raw data leaves the entry point outside the file. */
    const size_t table_end = 0x58 + 240 + 40;
    for (size_t n = 0; n < sizeof f; ++n) {
        const int status = pe_info_read(f, n, &info);
        if (n < table_end) CHECK(status != PE_INFO_OK);
        else CHECK(status == PE_INFO_OK && info.entry_in_file == (n >= 0x201));
    }
    struct { size_t at; unsigned value, width; int status; } damage[] = {
        {0, 'X', 1, PE_INFO_NO_MZ},
        {0x3c, 0x10, 4, PE_INFO_BAD_NT_OFFSET},
        {0x3c, 0x3f0, 4, PE_INFO_BAD_NT_OFFSET},
        {0x41, 'X', 1, PE_INFO_NO_PE},
        {0x58, 0x10b, 2, PE_INFO_NOT_PE32_PLUS},
        {0x54, 100, 2, PE_INFO_NOT_PE32_PLUS},
        {0x46, 0, 2, PE_INFO_BAD_SECTIONS},
        {0x46, PE_INFO_MAX_SECTIONS + 1, 2, PE_INFO_BAD_SECTIONS},
        {0x46, 20, 2, PE_INFO_BAD_SECTIONS},
    };
    for (unsigned i = 0; i < sizeof damage / sizeof damage[0]; ++i) {
        memcpy(g, f, sizeof g);
        if (damage[i].width == 1) g[damage[i].at] = (unsigned char)damage[i].value;
        else if (damage[i].width == 2) put16(g + damage[i].at, damage[i].value);
        else put32(g + damage[i].at, damage[i].value);
        CHECK(pe_info_read(g, sizeof g, &info) == damage[i].status);
        CHECK(strcmp(pe_info_status_text(damage[i].status), "ok") != 0);
    }
    memcpy(g, f, sizeof g); put32(g + 0x3c, 0xffffffffUL);
    CHECK(pe_info_read(g, sizeof g, &info) == PE_INFO_BAD_NT_OFFSET);
    memcpy(g, f, sizeof g); put32(g + 0x58 + 16, 0x5000);
    CHECK(pe_info_read(g, sizeof g, &info) == PE_INFO_OK && !info.entry_in_file);
    CHECK(pe_info_read(NULL, 0, &info) != PE_INFO_OK && pe_info_read(f, sizeof f, NULL) != PE_INFO_OK);
    /* Random damage to the headers never reads outside the buffer. */
    for (unsigned round = 0; round < 20000; ++round) {
        memcpy(g, f, sizeof g);
        for (unsigned k = 0; k < 4; ++k) g[draw(table_end)] = (unsigned char)draw(256);
        (void)pe_info_read(g, draw(sizeof g + 1), &info);
    }
}

static void document_test(void)
{
    load("", 100, 1);
    CHECK(doc.line_count == 1 && line_is(0, "", 1) && document_cursor_line(&doc) == 0);
    load("one two three", 80, 1);
    CHECK(doc.line_count == 2 && line_is(0, "one two ", 0) && line_is(1, "three", 0));
    load("abcdefghijkl", 50, 0); /* a word wider than the line is split */
    CHECK(doc.line_count == 3 && line_is(0, "abcde", 0) && line_is(2, "kl", 0));
    load("abc", 1, 0); /* always at least one character */
    CHECK(doc.line_count == 3);
    load("1 \xd9\x85 a\n\nb \xd9\x85\n7", 1000, 1); /* first strong character decides */
    CHECK(doc.line_count == 4 && doc.line[0].right_to_left && line_is(1, "", 1) &&
          !doc.line[2].right_to_left && line_is(3, "7", 1));
    load("a\n", 100, 0);
    CHECK(doc.line_count == 2 && line_is(1, "", 0));

    CHECK(document_load(&doc, (const unsigned char *)"\xef\xbb\xbf" "a\tb\r\0\x01\xff" "c", 11) == 0);
    CHECK(!strcmp(doc.text, "a b\xef\xbf\xbd" "c") && doc.length == 7);
    CHECK(document_load(&doc, (const unsigned char *)"\xd9", 1) == 0 && doc.length == 3);

    load("", 100, 0);
    const char *typed = "hgsglh"; /* keys for alsalam without its last letter */
    for (int i = 0; typed[i]; ++i) CHECK(!document_insert_arabic_key(&doc, typed[i]));
    CHECK(!strcmp(doc.text, "\xd8\xa7\xd9\x84\xd8\xb3\xd9\x84\xd9\x85\xd8\xa7"));
    document_backspace(&doc);
    document_backspace(&doc);
    CHECK(!strcmp(doc.text, "\xd8\xa7\xd9\x84\xd8\xb3\xd9\x84") && doc.cursor == 8);
    document_insert_arabic_key(&doc, 'b'); /* one key, two letters */
    CHECK(doc.length == 12);
    document_insert_arabic_key(&doc, 'Q'); /* a vowel mark: nothing */
    document_insert_arabic_key(&doc, '7');
    CHECK(doc.length == 13 && doc.text[12] == '7');

    load("ab\xd8\xa8" "c\nxy\nlonger", 1000, 0);
    for (int i = 0; i < 4; ++i) document_step(&doc, 1);
    CHECK(doc.cursor == 5);
    document_step_line(&doc, 1);
    CHECK(doc.cursor == 8); /* clamped to the short line */
    document_step_line(&doc, 1);
    CHECK(doc.cursor == 11);
    document_step_line(&doc, 1);
    CHECK(doc.cursor == 11);
    document_step_line(&doc, 0);
    document_step_line(&doc, 0);
    CHECK(doc.cursor == 2 && document_cursor_line(&doc) == 0);
    load("aa bbbb", 40, 0); /* up from the end of a wrapped line leaves that line */
    doc.cursor = doc.length;
    CHECK(doc.line_count == 2);
    document_step_line(&doc, 0);
    CHECK(document_cursor_line(&doc) == 0);
    document_step_line(&doc, 1);
    CHECK(document_cursor_line(&doc) == 1);

    /* The buffer fills to its last byte and then refuses. */
    document_load(&doc, NULL, 0);
    while (doc.length < DOCUMENT_BYTES) CHECK(!document_insert(&doc, 'x'));
    CHECK(document_insert(&doc, 'x') == -1 && document_insert_arabic_key(&doc, 'b') == -1);
    document_backspace(&doc);
    CHECK(document_insert(&doc, 0x628U) == -1 && doc.length == DOCUMENT_BYTES - 1);
    static unsigned char big[DOCUMENT_BYTES + 1];
    memset(big, '\n', sizeof big);
    CHECK(document_load(&doc, big, sizeof big) == 1 && doc.length == DOCUMENT_BYTES);
    document_layout(&doc, 100, 0, ten, NULL);
    CHECK(doc.line_count == DOCUMENT_BYTES + 1);
}

/* Random edits keep the cursor on a boundary and the lines a partition. */
static void document_sweep(void)
{
    static const unsigned codes[] = {'a', ' ', '\n', '7', 0x628U, 0x644U, 0x627U, 0x20acU, 0x1f600U};
    document_load(&doc, NULL, 0);
    for (int i = 0; i < 60000; ++i) {
        switch (draw(8)) {
        case 0: document_backspace(&doc); break;
        case 1: document_step(&doc, 0); break;
        case 2: document_step(&doc, 1); break;
        case 3: document_step_line(&doc, (int)draw(2)); break;
        default: document_insert(&doc, codes[draw(sizeof codes / sizeof *codes)]); break;
        }
        if (draw(600) == 0) document_load(&doc, NULL, 0);
        document_layout(&doc, 10 + (int)draw(300), (int)draw(2), ten, NULL);
        CHECK(doc.cursor >= 0 && doc.cursor <= doc.length && doc.text[doc.length] == '\0');
        CHECK(((unsigned char)doc.text[doc.cursor] & 0xc0U) != 0x80U);
        int at = 0;
        for (int k = 0; k < doc.line_count; ++k) {
            CHECK(doc.line[k].start == at && doc.line[k].end >= at);
            at = doc.line[k].end;
            if (k + 1 < doc.line_count && doc.text[at] == '\n' ) ++at;
        }
        CHECK(at == doc.length);
    }
}

#define W 5U
#define H 2U
#define STRIDE 24U
/* Every QOI operation once: RGB, run, index, diff, luma, RGBA. */
static const unsigned char qoi[] = {
    'q','o','i','f', 0,0,0,5, 0,0,0,2, 4,0,
    0xfe, 100,50,20,        /* 100 50 20 255 */
    0xc1,                   /* two more of it */
    0x40 | 3<<4 | 1<<2 | 2, /* +1 -1 0: 101 49 20 */
    0x80 | (32+10), (8+3)<<4 | (8-2), /* green +10, red +13, blue +8: 114 59 28 */
    0xff, 1,2,3,4,          /* 1 2 3 4 */
    (100*3 + 50*5 + 20*7 + 255*11) % 64, /* 100 50 20 255 again */
    0xc2,                   /* three more */
    0,0,0,0,0,0,0,1};
static const unsigned char want[W * H][4] = {
    {100,50,20,255},{100,50,20,255},{100,50,20,255},{101,49,20,255},{114,59,28,255},
    {1,2,3,4},{100,50,20,255},{100,50,20,255},{100,50,20,255},{100,50,20,255}};

static void expect(const unsigned char *data, size_t size, enum media_result result)
{
    /* Exact allocations let AddressSanitizer see any access outside them. */
    unsigned char *copy = malloc(size ? size : 1U), *out = malloc(STRIDE * H);
    CHECK(copy && out);
    memcpy(copy, data, size);
    memset(out, 0xee, STRIDE * H);
    struct media_surface s = {out, STRIDE * H, STRIDE, 9, 9};
    CHECK(media_decode(copy, size, &s) == result);
    CHECK(result ? !s.width && !s.height : s.width == W && s.height == H);
    for (unsigned y = 0; y < H; ++y) {
        for (unsigned i = W * 4U; i < STRIDE; ++i) CHECK(out[y * STRIDE + i] == 0xee);
        for (unsigned x = 0; !result && x < W; ++x)
            CHECK(!memcmp(out + y * STRIDE + x * 4U, want[y * W + x], 4U));
    }
    free(copy);
    free(out);
}

static void media_test(void)
{
    unsigned char bad[sizeof qoi + 1];
    CHECK(!strcmp(media_probe(qoi, sizeof qoi)->name, "QOI") && !media_probe(NULL, 0));
    expect(qoi, sizeof qoi, MEDIA_OK);
    for (size_t n = 0; n < sizeof qoi; ++n) expect(qoi, n, n < 4U ? MEDIA_UNKNOWN : MEDIA_MALFORMED);
    memcpy(bad, qoi, sizeof qoi);
    bad[sizeof qoi] = 0;
    expect(bad, sizeof bad, MEDIA_MALFORMED);     /* a byte after the end marker */
    bad[11] = 1;
    expect(bad, sizeof qoi, MEDIA_MALFORMED);     /* more pixels than the header says */
    bad[11] = 3;
    expect(bad, sizeof qoi, MEDIA_TOO_LARGE);     /* one row too many */
    bad[11] = 2; bad[7] = 7;
    expect(bad, sizeof qoi, MEDIA_TOO_LARGE);     /* a row wider than the stride */
    bad[7] = 0;
    expect(bad, sizeof qoi, MEDIA_MALFORMED);
    memset(bad + 4, 0xff, 8);
    expect(bad, sizeof qoi, MEDIA_TOO_LARGE);

    unsigned char ppm[64];
    size_t n = (size_t)sprintf((char *)ppm, "P6 # comment\n%u %u\n255\n", W, H), header = n;
    unsigned char alpha_free[W * H][4];
    for (unsigned i = 0; i < W * H; ++i)
        for (unsigned k = 0; k < 4U; ++k) {
            alpha_free[i][k] = k == 3U ? 255U : want[i][k];
            if (k < 3U) ppm[n++] = want[i][k];
        }
    unsigned char out[W * H * 4U];
    struct media_surface s = {out, sizeof out, W * 4U, 0, 0};
    CHECK(media_decode(ppm, n, &s) == MEDIA_OK && !memcmp(out, alpha_free, sizeof out));
    for (size_t k = 3; k < n; ++k) {
        unsigned char *copy = malloc(k);
        CHECK(copy);
        memcpy(copy, ppm, k);
        CHECK(media_decode(copy, k, &s) != MEDIA_OK);
        free(copy);
    }
    ppm[header - 2U] = '4'; /* a maximum of 254 is not supported */
    CHECK(media_decode(ppm, n, &s) == MEDIA_MALFORMED);

    /* Damaged data never reads or writes out of bounds. */
    for (int i = 0; i < 100000; ++i) {
        unsigned char *copy = malloc(sizeof qoi), *pixels = malloc(STRIDE * H);
        CHECK(copy && pixels);
        memcpy(copy, qoi, sizeof qoi);
        for (unsigned long k = 1 + draw(4); k; --k)
            copy[4 + draw(sizeof qoi - 4U)] = (unsigned char)draw(256);
        struct media_surface noise = {pixels, STRIDE * H, STRIDE, 0, 0};
        (void)media_decode(copy, 4U + draw(sizeof qoi - 3U), &noise);
        free(copy);
        free(pixels);
    }
}

static void settings_test(void)
{
    char text[SETTINGS_CHARS];
    const struct saved_settings kept = {1, 1, -720, 100, 1}, first = {0, 1, 180, 70, 0};
    struct saved_settings s = first;
    size_t n = settings_format(kept, text);
    CHECK(n < sizeof text && !memcmp(text, "dark=1\narabic=1\nzone=-720\nvolume=100\nmuted=1\n", n));
    settings_parse(&s, text, n);
    CHECK(!memcmp(&s, &kept, sizeof s));
    /* Damaged, foreign and out-of-range lines change nothing. */
    static const char bad[] = "dark=2\narabic=\nzone=99999\nzone=-721\nvolume=101\nvolume=5x\nmuted=-\n=1\ndark\n\r\n";
    s = first;
    settings_parse(&s, bad, sizeof bad - 1U);
    CHECK(!memcmp(&s, &first, sizeof s));
    /* CRLF ends, no newline at the end, one good line among bad ones. */
    settings_parse(&s, "x\r\nzone=330\r\ndark=1", 19U);
    CHECK(s.zone == 330 && s.dark == 1 && s.arabic == 1 && s.volume == 70);
    for (int i = 0; i < 20000; ++i) {
        char *noise = malloc(n);
        CHECK(noise != NULL);
        memcpy(noise, text, n);
        for (int k = 0; k < 4; ++k) noise[draw(n)] = (char)draw(256U);
        settings_parse(&s, noise, draw(n + 1U));
        CHECK(s.zone >= SETTINGS_ZONE_MIN && s.zone <= SETTINGS_ZONE_MAX && s.volume >= 0 && s.volume <= 100);
        free(noise);
    }
}

int main(void)
{
    settings_test();
    ring_test();
    keyboard_test();
    usb_keyboard_test();
    mouse_test();
    layout_test();
    pe_info_test();
    document_test();
    document_sweep();
    media_test();
    puts("DESKTOP_APP_TEST=PASS input_decode=3 layout_sizes=5 damaged_pe=20000 edits=60000 damaged_pictures=100000");
    return 0;
}
