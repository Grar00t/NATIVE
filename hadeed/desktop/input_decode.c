/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Keyboard and mouse decoding shared by PS/2 and USB boot devices. Scan code
 * tables follow the IBM PC set 1 layout and the USB HID Usage Tables,
 * Keyboard/Keypad page (0x07). */
#include "input_decode.h"

/* Set 1 make codes without a prefix. 0 = no key. */
static const unsigned char set1_plain[0x59] = {
    [0x01] = INPUT_USAGE_ESCAPE,
    [0x02] = INPUT_USAGE_1, [0x03] = INPUT_USAGE_2, [0x04] = INPUT_USAGE_3,
    [0x05] = INPUT_USAGE_4, [0x06] = INPUT_USAGE_5, [0x07] = INPUT_USAGE_6,
    [0x08] = INPUT_USAGE_7, [0x09] = INPUT_USAGE_8, [0x0a] = INPUT_USAGE_9,
    [0x0b] = INPUT_USAGE_0, [0x0c] = INPUT_USAGE_MINUS, [0x0d] = INPUT_USAGE_EQUAL,
    [0x0e] = INPUT_USAGE_BACKSPACE, [0x0f] = INPUT_USAGE_TAB,
    [0x10] = INPUT_USAGE_Q, [0x11] = INPUT_USAGE_W, [0x12] = INPUT_USAGE_E,
    [0x13] = INPUT_USAGE_R, [0x14] = INPUT_USAGE_T, [0x15] = INPUT_USAGE_Y,
    [0x16] = INPUT_USAGE_U, [0x17] = INPUT_USAGE_I, [0x18] = INPUT_USAGE_O,
    [0x19] = INPUT_USAGE_P, [0x1a] = INPUT_USAGE_LEFT_BRACKET,
    [0x1b] = INPUT_USAGE_RIGHT_BRACKET, [0x1c] = INPUT_USAGE_ENTER,
    [0x1d] = INPUT_USAGE_LEFT_CTRL,
    [0x1e] = INPUT_USAGE_A, [0x1f] = INPUT_USAGE_S, [0x20] = INPUT_USAGE_D,
    [0x21] = INPUT_USAGE_F, [0x22] = INPUT_USAGE_G, [0x23] = INPUT_USAGE_H,
    [0x24] = INPUT_USAGE_J, [0x25] = INPUT_USAGE_K, [0x26] = INPUT_USAGE_L,
    [0x27] = INPUT_USAGE_SEMICOLON, [0x28] = INPUT_USAGE_APOSTROPHE,
    [0x29] = INPUT_USAGE_GRAVE, [0x2a] = INPUT_USAGE_LEFT_SHIFT,
    [0x2b] = INPUT_USAGE_BACKSLASH,
    [0x2c] = INPUT_USAGE_Z, [0x2d] = INPUT_USAGE_X, [0x2e] = INPUT_USAGE_C,
    [0x2f] = INPUT_USAGE_V, [0x30] = INPUT_USAGE_B, [0x31] = INPUT_USAGE_N,
    [0x32] = INPUT_USAGE_M, [0x33] = INPUT_USAGE_COMMA, [0x34] = INPUT_USAGE_PERIOD,
    [0x35] = INPUT_USAGE_SLASH, [0x36] = INPUT_USAGE_RIGHT_SHIFT,
    [0x37] = INPUT_USAGE_KP_STAR, [0x38] = INPUT_USAGE_LEFT_ALT,
    [0x39] = INPUT_USAGE_SPACE, [0x3a] = INPUT_USAGE_CAPS_LOCK,
    [0x3b] = INPUT_USAGE_F1, [0x3c] = INPUT_USAGE_F2, [0x3d] = INPUT_USAGE_F3,
    [0x3e] = INPUT_USAGE_F4, [0x3f] = INPUT_USAGE_F5, [0x40] = INPUT_USAGE_F6,
    [0x41] = INPUT_USAGE_F7, [0x42] = INPUT_USAGE_F8, [0x43] = INPUT_USAGE_F9,
    [0x44] = INPUT_USAGE_F10, [0x45] = INPUT_USAGE_NUM_LOCK,
    [0x46] = INPUT_USAGE_SCROLL_LOCK,
    [0x47] = INPUT_USAGE_KP_7, [0x48] = INPUT_USAGE_KP_8, [0x49] = INPUT_USAGE_KP_9,
    [0x4a] = INPUT_USAGE_KP_MINUS,
    [0x4b] = INPUT_USAGE_KP_4, [0x4c] = INPUT_USAGE_KP_5, [0x4d] = INPUT_USAGE_KP_6,
    [0x4e] = INPUT_USAGE_KP_PLUS,
    [0x4f] = INPUT_USAGE_KP_1, [0x50] = INPUT_USAGE_KP_2, [0x51] = INPUT_USAGE_KP_3,
    [0x52] = INPUT_USAGE_KP_0, [0x53] = INPUT_USAGE_KP_PERIOD,
    [0x56] = INPUT_USAGE_NON_US_BACKSLASH,
    [0x57] = INPUT_USAGE_F11, [0x58] = INPUT_USAGE_F12
};

/* Set 1 make codes after 0xe0. The fake shifts 0xe0 0x2a and 0xe0 0x36 that
 * surround Print Screen and the grey keys map to 0 and are dropped. */
static unsigned char set1_extended(unsigned code)
{
    switch (code) {
    case 0x1c: return INPUT_USAGE_KP_ENTER;
    case 0x1d: return INPUT_USAGE_RIGHT_CTRL;
    case 0x35: return INPUT_USAGE_KP_SLASH;
    case 0x37: return INPUT_USAGE_PRINT_SCREEN;
    case 0x38: return INPUT_USAGE_RIGHT_ALT;
    case 0x46: return INPUT_USAGE_PAUSE; /* Ctrl+Break */
    case 0x47: return INPUT_USAGE_HOME;
    case 0x48: return INPUT_USAGE_UP;
    case 0x49: return INPUT_USAGE_PAGE_UP;
    case 0x4b: return INPUT_USAGE_LEFT;
    case 0x4d: return INPUT_USAGE_RIGHT;
    case 0x4f: return INPUT_USAGE_END;
    case 0x50: return INPUT_USAGE_DOWN;
    case 0x51: return INPUT_USAGE_PAGE_DOWN;
    case 0x52: return INPUT_USAGE_INSERT;
    case 0x53: return INPUT_USAGE_DELETE;
    case 0x5b: return INPUT_USAGE_LEFT_GUI;
    case 0x5c: return INPUT_USAGE_RIGHT_GUI;
    case 0x5d: return INPUT_USAGE_APPLICATION;
    default: return 0U;
    }
}

void input_queue_init(struct input_queue *queue, unsigned locks)
{
    unsigned char *p = (unsigned char *)queue;
    for (unsigned long i = 0; i < sizeof *queue; ++i) p[i] = 0U;
    queue->locks = locks & (INPUT_LOCK_CAPS | INPUT_LOCK_NUM | INPUT_LOCK_SCROLL);
}

unsigned input_queue_key_count(const struct input_queue *queue)
{
    return queue->key_head - queue->key_tail;
}

unsigned input_queue_key_space(const struct input_queue *queue)
{
    return INPUT_KEY_QUEUE - input_queue_key_count(queue);
}

unsigned input_queue_mouse_count(const struct input_queue *queue)
{
    return queue->mouse_head - queue->mouse_tail;
}

static int key_is_down(const struct input_queue *queue, unsigned usage)
{
    return (queue->down[usage >> 3] >> (usage & 7U)) & 1U;
}

/* Applies one physical transition to the shared key state and queues the
 * resulting event. A release of a key that is not down is dropped: it
 * follows a resync or a second keyboard and has nothing to undo. */
static void key_transition(struct input_queue *queue, unsigned usage, unsigned down)
{
    if (usage == INPUT_USAGE_NONE || usage > 0xffU) return;
    const unsigned was_down = (unsigned)key_is_down(queue, usage);
    if (!down && !was_down) return;
    const unsigned char bit = (unsigned char)(1U << (usage & 7U));
    if (down) queue->down[usage >> 3] |= bit;
    else queue->down[usage >> 3] &= (unsigned char)~bit;
    if (usage >= INPUT_USAGE_LEFT_CTRL && usage <= INPUT_USAGE_RIGHT_GUI)
        queue->modifiers = queue->down[INPUT_USAGE_LEFT_CTRL >> 3];
    if (down && !was_down) {
        if (usage == INPUT_USAGE_CAPS_LOCK) queue->locks ^= INPUT_LOCK_CAPS;
        else if (usage == INPUT_USAGE_NUM_LOCK) queue->locks ^= INPUT_LOCK_NUM;
        else if (usage == INPUT_USAGE_SCROLL_LOCK) queue->locks ^= INPUT_LOCK_SCROLL;
    }
    if (!input_queue_key_space(queue)) {
        ++queue->key_dropped;
        return;
    }
    struct input_key_event *event = &queue->key[queue->key_head & (INPUT_KEY_QUEUE - 1U)];
    event->usage = (unsigned char)usage;
    event->down = (unsigned char)!!down;
    event->repeat = (unsigned char)(down && was_down);
    event->modifiers = (unsigned char)queue->modifiers;
    event->locks = (unsigned char)queue->locks;
    ++queue->key_head;
}

/* Pause has no break code: it reports press and release together. */
static void key_tap(struct input_queue *queue, unsigned usage)
{
    key_transition(queue, usage, 1U);
    key_transition(queue, usage, 0U);
}

void input_queue_ps2_key(struct input_queue *queue, unsigned char byte)
{
    if (queue->ps2_skip) {
        --queue->ps2_skip;
        return;
    }
    if (byte == 0xe1U) {
        /* Pause: e1 1d 45 e1 9d c5, six bytes and no break code. */
        queue->ps2_skip = 5U;
        queue->ps2_prefix = 0U;
        key_tap(queue, INPUT_USAGE_PAUSE);
        return;
    }
    if (byte == 0xe0U) {
        queue->ps2_prefix = 0xe0U;
        return;
    }
    const unsigned code = byte & 0x7fU;
    const unsigned usage = queue->ps2_prefix ? set1_extended(code)
                         : code < sizeof set1_plain ? set1_plain[code] : 0U;
    queue->ps2_prefix = 0U;
    key_transition(queue, usage, !(byte & 0x80U));
}

void input_queue_ps2_resync(struct input_queue *queue, int mouse)
{
    if (mouse) queue->ps2_mouse_phase = 0U;
    else queue->ps2_prefix = queue->ps2_skip = 0U;
}

static void mouse_push_kind(struct input_queue *queue, int dx, int dy, unsigned buttons,
                            unsigned char absolute)
{
    buttons &= 7U;
    const unsigned edge = buttons != queue->mouse_buttons;
    queue->mouse_buttons = (unsigned char)buttons;
    const unsigned count = input_queue_mouse_count(queue);
    if (count) {
        struct input_mouse_packet *last =
            &queue->mouse[(queue->mouse_head - 1U) & (INPUT_MOUSE_QUEUE - 1U)];
        /* Motion with unchanged buttons joins the packet before it, unless
         * that packet carries a click: the click must keep its position. */
        const int same_mode = last->absolute == absolute;
        const int join = !edge && !last->edge && same_mode;
        if (join || count == INPUT_MOUSE_QUEUE) {
            if (!join) ++queue->mouse_merged;
            if (absolute) {
                last->dx = dx;
                last->dy = dy;
                last->absolute = 1U;
            } else if (last->absolute) {
                last->dx = dx;
                last->dy = dy;
                last->absolute = 0U;
            } else {
                last->dx += dx;
                last->dy += dy;
            }
            last->buttons = (unsigned char)buttons;
            last->edge = (unsigned char)(last->edge | edge);
            return;
        }
    }
    struct input_mouse_packet *packet =
        &queue->mouse[queue->mouse_head & (INPUT_MOUSE_QUEUE - 1U)];
    packet->dx = dx;
    packet->dy = dy;
    packet->buttons = (unsigned char)buttons;
    packet->edge = (unsigned char)edge;
    packet->absolute = absolute;
    ++queue->mouse_head;
}

static void mouse_push(struct input_queue *queue, int dx, int dy, unsigned buttons)
{
    mouse_push_kind(queue, dx, dy, buttons, 0U);
}

void input_queue_ps2_mouse(struct input_queue *queue, unsigned char byte)
{
    /* Bit 3 of the first byte is always set: use it to find packet starts. */
    if (queue->ps2_mouse_phase == 0U && !(byte & 0x08U)) return;
    queue->ps2_mouse_packet[queue->ps2_mouse_phase++] = byte;
    if (queue->ps2_mouse_phase != 3U) return;
    queue->ps2_mouse_phase = 0U;
    const unsigned char head = queue->ps2_mouse_packet[0];
    if (head & 0xc0U) return; /* overflow: the motion is not meaningful */
    /* Motion is signed 9-bit, the sign in the first byte: +200 is valid. */
    const int dx = (int)queue->ps2_mouse_packet[1] - ((head & 0x10U) ? 256 : 0);
    const int dy = (int)queue->ps2_mouse_packet[2] - ((head & 0x20U) ? 256 : 0);
    mouse_push(queue, dx, -dy, head & 7U); /* PS/2 counts y upwards */
}

void input_queue_hid_mouse(struct input_queue *queue,
                           const unsigned char *report, unsigned len)
{
    if (!report || len < 3U) return;
    mouse_push(queue, (int)(signed char)report[1], (int)(signed char)report[2],
               report[0] & 7U);
}

void input_queue_mouse(struct input_queue *queue, int dx, int dy, unsigned buttons)
{
    mouse_push_kind(queue, dx, dy, (unsigned char)(buttons & 7U), 0U);
}

void input_queue_mouse_abs(struct input_queue *queue, int abs_x, int abs_y, unsigned buttons)
{
    mouse_push_kind(queue, abs_x, abs_y, (unsigned char)(buttons & 7U), 1U);
}

static int report_has(const unsigned char *keys, unsigned count, unsigned usage)
{
    for (unsigned i = 0; i < count; ++i)
        if (keys[i] == usage) return 1;
    return 0;
}

void input_queue_hid_keyboard(struct input_queue *queue,
                              struct input_hid_keyboard *device,
                              const unsigned char *report, unsigned len)
{
    if (!device || !report || len < 3U) return;
    const unsigned char modifiers = report[0];
    const unsigned count = len - 2U < 6U ? len - 2U : 6U;
    unsigned char keys[6] = {0};
    int rollover = 0;
    for (unsigned i = 0; i < count; ++i) {
        keys[i] = report[2U + i];
        if (keys[i] >= INPUT_USAGE_ERROR_ROLLOVER && keys[i] <= INPUT_USAGE_ERROR_UNDEFINED)
            rollover = 1;
    }
    /* Order: modifier presses, key releases, key presses, modifier releases,
     * so Ctrl+T in one report is seen as Ctrl down before T. */
    for (unsigned bit = 0; bit < 8U; ++bit)
        if ((modifiers & ~device->modifiers) & (1U << bit))
            key_transition(queue, INPUT_USAGE_LEFT_CTRL + bit, 1U);
    if (!rollover) {
        for (unsigned i = 0; i < 6U; ++i)
            if (device->keys[i] > INPUT_USAGE_ERROR_UNDEFINED &&
                !report_has(keys, count, device->keys[i]))
                key_transition(queue, device->keys[i], 0U);
        for (unsigned i = 0; i < count; ++i)
            if (keys[i] > INPUT_USAGE_ERROR_UNDEFINED &&
                !report_has(device->keys, 6U, keys[i]) &&
                !report_has(keys, i, keys[i]))
                key_transition(queue, keys[i], 1U);
        for (unsigned i = 0; i < 6U; ++i) device->keys[i] = keys[i];
    }
    for (unsigned bit = 0; bit < 8U; ++bit)
        if ((device->modifiers & ~modifiers) & (1U << bit))
            key_transition(queue, INPUT_USAGE_LEFT_CTRL + bit, 0U);
    device->modifiers = modifiers;
}

int input_queue_pop_key(struct input_queue *queue, struct input_key_event *event)
{
    if (queue->key_tail == queue->key_head) return 0;
    *event = queue->key[queue->key_tail & (INPUT_KEY_QUEUE - 1U)];
    ++queue->key_tail;
    return 1;
}

int input_queue_pop_mouse(struct input_queue *queue, struct input_mouse_packet *packet)
{
    if (queue->mouse_tail == queue->mouse_head) return 0;
    *packet = queue->mouse[queue->mouse_tail & (INPUT_MOUSE_QUEUE - 1U)];
    ++queue->mouse_tail;
    return 1;
}

/* Usages 0x1e..0x38 without and with Shift. 0 = no character. The extra
 * byte holds the literal's terminator. */
static const char us_plain[0x38 - 0x1e + 2] =
    "1234567890" "\n\0\b\0 " "-=[]\\\0;'`,./";
static const char us_shift[0x38 - 0x1e + 2] =
    "!@#$%^&*()" "\n\0\b\0 " "_+{}|\0:\"~<>?";
static const char us_keypad[INPUT_USAGE_KP_PERIOD - INPUT_USAGE_KP_1 + 2] = "1234567890.";

char input_key_char(const struct input_key_event *event)
{
    if (!event || !event->down) return 0;
    if (event->modifiers & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_GUI)) return 0;
    const unsigned usage = event->usage;
    const unsigned shift = !!(event->modifiers & INPUT_MOD_SHIFT);
    if (usage >= INPUT_USAGE_A && usage <= INPUT_USAGE_Z) {
        const unsigned upper = shift ^ !!(event->locks & INPUT_LOCK_CAPS);
        return (char)((upper ? 'A' : 'a') + (int)(usage - INPUT_USAGE_A));
    }
    if (usage >= INPUT_USAGE_1 && usage <= INPUT_USAGE_SLASH)
        return (shift ? us_shift : us_plain)[usage - INPUT_USAGE_1];
    switch (usage) {
    case INPUT_USAGE_NON_US_BACKSLASH: return shift ? '|' : '\\';
    case INPUT_USAGE_KP_SLASH: return '/';
    case INPUT_USAGE_KP_STAR: return '*';
    case INPUT_USAGE_KP_MINUS: return '-';
    case INPUT_USAGE_KP_PLUS: return '+';
    case INPUT_USAGE_KP_ENTER: return '\n';
    default: break;
    }
    if (usage >= INPUT_USAGE_KP_1 && usage <= INPUT_USAGE_KP_PERIOD &&
        (event->locks & INPUT_LOCK_NUM))
        return us_keypad[usage - INPUT_USAGE_KP_1];
    return 0;
}

int input_key_tap(int *alone, const struct input_key_event *event)
{
    const int gui = event->usage == INPUT_USAGE_LEFT_GUI || event->usage == INPUT_USAGE_RIGHT_GUI;
    if (event->down) {
        if (!event->repeat) *alone = gui;
        return 0;
    }
    const int tapped = gui && *alone;
    *alone = 0;
    return tapped;
}

static unsigned arrow_command(unsigned usage, unsigned locks)
{
    switch (usage) {
    case INPUT_USAGE_LEFT: return DESKTOP_KEY_LEFT;
    case INPUT_USAGE_RIGHT: return DESKTOP_KEY_RIGHT;
    case INPUT_USAGE_UP: return DESKTOP_KEY_UP;
    case INPUT_USAGE_DOWN: return DESKTOP_KEY_DOWN;
    case INPUT_USAGE_HOME: return DESKTOP_KEY_HOME;
    case INPUT_USAGE_END: return DESKTOP_KEY_END;
    case INPUT_USAGE_DELETE: return DESKTOP_KEY_DELETE;
    case INPUT_USAGE_PAGE_UP: return DESKTOP_KEY_PAGE_UP;
    case INPUT_USAGE_PAGE_DOWN: return DESKTOP_KEY_PAGE_DOWN;
    default: break;
    }
    if (locks & INPUT_LOCK_NUM) return DESKTOP_KEY_NONE;
    switch (usage) {
    case INPUT_USAGE_KP_4: return DESKTOP_KEY_LEFT;
    case INPUT_USAGE_KP_6: return DESKTOP_KEY_RIGHT;
    case INPUT_USAGE_KP_8: return DESKTOP_KEY_UP;
    case INPUT_USAGE_KP_2: return DESKTOP_KEY_DOWN;
    case INPUT_USAGE_KP_7: return DESKTOP_KEY_HOME;
    case INPUT_USAGE_KP_1: return DESKTOP_KEY_END;
    case INPUT_USAGE_KP_PERIOD: return DESKTOP_KEY_DELETE;
    case INPUT_USAGE_KP_9: return DESKTOP_KEY_PAGE_UP;
    case INPUT_USAGE_KP_3: return DESKTOP_KEY_PAGE_DOWN;
    default: return DESKTOP_KEY_NONE;
    }
}

unsigned input_key_command(const struct input_key_event *event)
{
    if (!event || !event->down) return DESKTOP_KEY_NONE;
    if (event->modifiers & INPUT_MOD_GUI) {
        if (event->repeat) return DESKTOP_KEY_NONE;
        if (event->usage == INPUT_USAGE_UP) return DESKTOP_KEY_MAXIMIZE;
        if (event->usage == INPUT_USAGE_DOWN) return DESKTOP_KEY_MINIMIZE;
        if (event->usage == INPUT_USAGE_LEFT) return DESKTOP_KEY_EDGE_LEFT;
        if (event->usage == INPUT_USAGE_RIGHT) return DESKTOP_KEY_EDGE_RIGHT;
        if (event->usage == INPUT_USAGE_D) return DESKTOP_KEY_SHOW_DESKTOP;
        if (event->usage == INPUT_USAGE_E) return DESKTOP_KEY_FILES;
        if (event->usage == INPUT_USAGE_SPACE) return DESKTOP_KEY_INPUT_LANGUAGE;
        return DESKTOP_KEY_NONE;
    }
    const unsigned arrow = arrow_command(event->usage, event->locks);
    if (arrow != DESKTOP_KEY_NONE) return arrow;
    /* Holding M must not open and close the memory window repeatedly. */
    if (event->repeat) return DESKTOP_KEY_NONE;
    const unsigned ctrl = event->modifiers & INPUT_MOD_CTRL;
    const unsigned alt = event->modifiers & INPUT_MOD_ALT;
    if (ctrl && !alt) {
        if (event->usage == INPUT_USAGE_C) return DESKTOP_KEY_LINE_CANCEL;
        if (event->usage == INPUT_USAGE_U) return DESKTOP_KEY_LINE_ERASE;
        if (event->usage == INPUT_USAGE_L) return DESKTOP_KEY_CLEAR;
        if (event->usage == INPUT_USAGE_A) return DESKTOP_KEY_LINE_START;
        if (event->usage == INPUT_USAGE_E) return DESKTOP_KEY_END;
        if (event->usage == INPUT_USAGE_K) return DESKTOP_KEY_LINE_CUT;
        if (event->usage == INPUT_USAGE_R) return DESKTOP_KEY_SEARCH;
        if (event->usage == INPUT_USAGE_S) return DESKTOP_KEY_SAVE;
        if (event->usage == INPUT_USAGE_N) return DESKTOP_KEY_NEW;
    }
    switch (event->usage) {
    case INPUT_USAGE_F4: return alt && !ctrl ? DESKTOP_KEY_CLOSE : DESKTOP_KEY_NONE;
    case INPUT_USAGE_TAB: return ctrl ? DESKTOP_KEY_NONE : alt ? DESKTOP_KEY_ALT_TAB : DESKTOP_KEY_TAB;
    case INPUT_USAGE_T: return alt && ctrl ? DESKTOP_KEY_CTRL_ALT_T : DESKTOP_KEY_NONE;
    case INPUT_USAGE_M: return DESKTOP_KEY_MEMORY;
    case INPUT_USAGE_ESCAPE: return DESKTOP_KEY_ESCAPE;
    case INPUT_USAGE_ENTER:
    case INPUT_USAGE_KP_ENTER: return DESKTOP_KEY_ENTER;
    default: return DESKTOP_KEY_NONE;
    }
}
