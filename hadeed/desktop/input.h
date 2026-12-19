#ifndef HADEED_DESKTOP_INPUT_H
#define HADEED_DESKTOP_INPUT_H

enum desktop_key {
    DESKTOP_KEY_NONE,
    DESKTOP_KEY_MEMORY,
    DESKTOP_KEY_ESCAPE,
    DESKTOP_KEY_LEFT,
    DESKTOP_KEY_RIGHT,
    DESKTOP_KEY_UP,
    DESKTOP_KEY_DOWN,
    DESKTOP_KEY_ENTER,
    DESKTOP_KEY_CTRL,
    DESKTOP_KEY_ALT,
    DESKTOP_KEY_ALT_TAB,
    DESKTOP_KEY_CTRL_ALT_T
};

/* Button bits follow the PS/2 packet: left=1, right=2, middle=4.
 * pressed/released contain all transitions observed in the current poll. */
struct desktop_input {
    int x, y;
    unsigned buttons;
    unsigned pressed;
    unsigned released;
    unsigned key;
    /* Characters typed since the last poll: printable ASCII, '\b' for
     * Backspace and '\n' for Enter. text_len is reset by each poll. */
    char text[32];
    unsigned text_len;
};

int desktop_input_init(struct desktop_input *state,
                       unsigned width, unsigned height);
/* Routes IRQ1 and IRQ12 to the input queue. Call with interrupts off, after
 * idt_install and pic_remap_irq0. */
void desktop_input_irq_enable(void);
/* Interrupts taken so far from the keyboard (0) or the mouse (1). */
unsigned desktop_input_irq_count(int mouse);
void desktop_input_poll(struct desktop_input *state);

#endif
