#ifndef HADEED_DESKTOP_INPUT_H
#define HADEED_DESKTOP_INPUT_H

/* Commands the desktop acts on, derived from physical keys by
 * input_key_command (input_decode.c). */
enum desktop_key {
    DESKTOP_KEY_NONE,
    DESKTOP_KEY_MEMORY,
    DESKTOP_KEY_ESCAPE,
    DESKTOP_KEY_LEFT,
    DESKTOP_KEY_RIGHT,
    DESKTOP_KEY_UP,
    DESKTOP_KEY_DOWN,
    DESKTOP_KEY_ENTER,
    DESKTOP_KEY_ALT_TAB,
    DESKTOP_KEY_CTRL_ALT_T,
    /* GUI+Up maximizes the focused window; GUI+Down restores a maximized one
     * and minimizes a normal one. */
    DESKTOP_KEY_MAXIMIZE,
    DESKTOP_KEY_MINIMIZE,
    DESKTOP_KEY_START,         /* GUI pressed and released on its own */
    DESKTOP_KEY_CLOSE,         /* Alt+F4 */
    DESKTOP_KEY_SHOW_DESKTOP,  /* GUI+D */
    DESKTOP_KEY_FILES,         /* GUI+E */
    DESKTOP_KEY_INPUT_LANGUAGE,/* GUI+Space */
    DESKTOP_KEY_LINE_CANCEL,   /* Ctrl+C */
    DESKTOP_KEY_LINE_ERASE,    /* Ctrl+U */
    DESKTOP_KEY_CLEAR,         /* Ctrl+L */
    DESKTOP_KEY_LINE_START,    /* Ctrl+A */
    DESKTOP_KEY_LINE_CUT,      /* Ctrl+K */
    DESKTOP_KEY_SEARCH,        /* Ctrl+R */
    DESKTOP_KEY_SAVE,          /* Ctrl+S */
    DESKTOP_KEY_NEW,           /* Ctrl+N */
    DESKTOP_KEY_TAB,
    DESKTOP_KEY_HOME,
    DESKTOP_KEY_END,           /* also Ctrl+E */
    DESKTOP_KEY_DELETE,
    DESKTOP_KEY_PAGE_UP,
    DESKTOP_KEY_PAGE_DOWN,
    DESKTOP_KEY_EDGE_LEFT,     /* GUI+Left */
    DESKTOP_KEY_EDGE_RIGHT     /* GUI+Right */
};

/* Physical keys, numbered as usages of the USB HID Keyboard/Keypad page
 * (0x07). The USB boot report carries these numbers directly and PS/2 scan
 * code set 1 is translated to them, so both keyboards share one key space. */
enum input_usage {
    INPUT_USAGE_NONE = 0x00,
    INPUT_USAGE_ERROR_ROLLOVER = 0x01,
    INPUT_USAGE_POST_FAIL = 0x02,
    INPUT_USAGE_ERROR_UNDEFINED = 0x03,
    INPUT_USAGE_A = 0x04, INPUT_USAGE_B, INPUT_USAGE_C, INPUT_USAGE_D,
    INPUT_USAGE_E, INPUT_USAGE_F, INPUT_USAGE_G, INPUT_USAGE_H,
    INPUT_USAGE_I, INPUT_USAGE_J, INPUT_USAGE_K, INPUT_USAGE_L,
    INPUT_USAGE_M, INPUT_USAGE_N, INPUT_USAGE_O, INPUT_USAGE_P,
    INPUT_USAGE_Q, INPUT_USAGE_R, INPUT_USAGE_S, INPUT_USAGE_T,
    INPUT_USAGE_U, INPUT_USAGE_V, INPUT_USAGE_W, INPUT_USAGE_X,
    INPUT_USAGE_Y, INPUT_USAGE_Z,
    INPUT_USAGE_1 = 0x1e, INPUT_USAGE_2, INPUT_USAGE_3, INPUT_USAGE_4,
    INPUT_USAGE_5, INPUT_USAGE_6, INPUT_USAGE_7, INPUT_USAGE_8,
    INPUT_USAGE_9, INPUT_USAGE_0,
    INPUT_USAGE_ENTER = 0x28,
    INPUT_USAGE_ESCAPE = 0x29,
    INPUT_USAGE_BACKSPACE = 0x2a,
    INPUT_USAGE_TAB = 0x2b,
    INPUT_USAGE_SPACE = 0x2c,
    INPUT_USAGE_MINUS = 0x2d,
    INPUT_USAGE_EQUAL = 0x2e,
    INPUT_USAGE_LEFT_BRACKET = 0x2f,
    INPUT_USAGE_RIGHT_BRACKET = 0x30,
    INPUT_USAGE_BACKSLASH = 0x31,
    INPUT_USAGE_SEMICOLON = 0x33,
    INPUT_USAGE_APOSTROPHE = 0x34,
    INPUT_USAGE_GRAVE = 0x35,
    INPUT_USAGE_COMMA = 0x36,
    INPUT_USAGE_PERIOD = 0x37,
    INPUT_USAGE_SLASH = 0x38,
    INPUT_USAGE_CAPS_LOCK = 0x39,
    INPUT_USAGE_F1 = 0x3a, INPUT_USAGE_F2, INPUT_USAGE_F3, INPUT_USAGE_F4,
    INPUT_USAGE_F5, INPUT_USAGE_F6, INPUT_USAGE_F7, INPUT_USAGE_F8,
    INPUT_USAGE_F9, INPUT_USAGE_F10, INPUT_USAGE_F11, INPUT_USAGE_F12,
    INPUT_USAGE_PRINT_SCREEN = 0x46,
    INPUT_USAGE_SCROLL_LOCK = 0x47,
    INPUT_USAGE_PAUSE = 0x48,
    INPUT_USAGE_INSERT = 0x49,
    INPUT_USAGE_HOME = 0x4a,
    INPUT_USAGE_PAGE_UP = 0x4b,
    INPUT_USAGE_DELETE = 0x4c,
    INPUT_USAGE_END = 0x4d,
    INPUT_USAGE_PAGE_DOWN = 0x4e,
    INPUT_USAGE_RIGHT = 0x4f,
    INPUT_USAGE_LEFT = 0x50,
    INPUT_USAGE_DOWN = 0x51,
    INPUT_USAGE_UP = 0x52,
    INPUT_USAGE_NUM_LOCK = 0x53,
    INPUT_USAGE_KP_SLASH = 0x54,
    INPUT_USAGE_KP_STAR = 0x55,
    INPUT_USAGE_KP_MINUS = 0x56,
    INPUT_USAGE_KP_PLUS = 0x57,
    INPUT_USAGE_KP_ENTER = 0x58,
    INPUT_USAGE_KP_1 = 0x59, INPUT_USAGE_KP_2, INPUT_USAGE_KP_3,
    INPUT_USAGE_KP_4, INPUT_USAGE_KP_5, INPUT_USAGE_KP_6,
    INPUT_USAGE_KP_7, INPUT_USAGE_KP_8, INPUT_USAGE_KP_9,
    INPUT_USAGE_KP_0 = 0x62,
    INPUT_USAGE_KP_PERIOD = 0x63,
    INPUT_USAGE_NON_US_BACKSLASH = 0x64,
    INPUT_USAGE_APPLICATION = 0x65,
    INPUT_USAGE_LEFT_CTRL = 0xe0,
    INPUT_USAGE_LEFT_SHIFT = 0xe1,
    INPUT_USAGE_LEFT_ALT = 0xe2,
    INPUT_USAGE_LEFT_GUI = 0xe3,
    INPUT_USAGE_RIGHT_CTRL = 0xe4,
    INPUT_USAGE_RIGHT_SHIFT = 0xe5,
    INPUT_USAGE_RIGHT_ALT = 0xe6,
    INPUT_USAGE_RIGHT_GUI = 0xe7
};

/* Modifier bits, laid out as byte 0 of the USB boot keyboard report:
 * bit n is usage 0xe0 + n. */
#define INPUT_MOD_LEFT_CTRL   0x01U
#define INPUT_MOD_LEFT_SHIFT  0x02U
#define INPUT_MOD_LEFT_ALT    0x04U
#define INPUT_MOD_LEFT_GUI    0x08U
#define INPUT_MOD_RIGHT_CTRL  0x10U
#define INPUT_MOD_RIGHT_SHIFT 0x20U
#define INPUT_MOD_RIGHT_ALT   0x40U
#define INPUT_MOD_RIGHT_GUI   0x80U
#define INPUT_MOD_CTRL  (INPUT_MOD_LEFT_CTRL | INPUT_MOD_RIGHT_CTRL)
#define INPUT_MOD_SHIFT (INPUT_MOD_LEFT_SHIFT | INPUT_MOD_RIGHT_SHIFT)
#define INPUT_MOD_ALT   (INPUT_MOD_LEFT_ALT | INPUT_MOD_RIGHT_ALT)
#define INPUT_MOD_GUI   (INPUT_MOD_LEFT_GUI | INPUT_MOD_RIGHT_GUI)

/* Lock bits. They are kept in software: no LED command is sent. */
#define INPUT_LOCK_CAPS   0x01U
#define INPUT_LOCK_NUM    0x02U
#define INPUT_LOCK_SCROLL 0x04U

/* Button bits follow the PS/2 packet: left=1, right=2, middle=4.
 * pressed/released contain all transitions observed in the current poll. */
#define DESKTOP_KEY_EVENTS 32U
struct desktop_input {
    int x, y;
    unsigned buttons;
    unsigned pressed;
    unsigned released;
    unsigned key;
    /* Modifier and lock bits after the last key event of this poll. */
    unsigned modifiers;
    unsigned locks;
    /* Characters typed since the last poll: printable ASCII, '\b' for
     * Backspace and '\n' for Enter. text_len is reset by each poll. */
    char text[32];
    unsigned text_len;
    /* The physical key events behind this poll, in order: releases too, which
     * text and key leave out. */
    struct desktop_key_event {
        unsigned char usage;     /* enum input_usage */
        unsigned char down;
        unsigned char repeat;
        unsigned char modifiers; /* after the event */
        unsigned char locks;
    } events[DESKTOP_KEY_EVENTS];
    unsigned event_count;
};

int desktop_input_init(struct desktop_input *state,
                       unsigned width, unsigned height);
void desktop_input_set_bounds(struct desktop_input *state,
                              unsigned width, unsigned height);
/* Routes IRQ1 and IRQ12 to the input queue. Call with interrupts off, after
 * idt_install and pic_remap_irq0. */
void desktop_input_irq_enable(void);
/* Interrupts taken so far from the keyboard (0) or the mouse (1). */
unsigned desktop_input_irq_count(int mouse);
/* 1 when buffered key or mouse bytes remain to be drained without sleeping. */
int desktop_input_pending(void);
void desktop_input_poll(struct desktop_input *state);

#endif
