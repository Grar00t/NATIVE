#include "apic.h"
#include "xhci.h"
/* Interrupt driven i8042/PS/2 input for the HADEED desktop. See ../LICENSE. */
#include "input.h"
#include "input_decode.h"
#include "input_ring.h"

typedef unsigned char input_u8;

#define INPUT_DATA_PORT 0x60U
#define INPUT_STATUS_PORT 0x64U
#define INPUT_POLL_LIMIT 500000U
#define INPUT_BATCH_BYTES 256U
#define INPUT_OUTPUT_FULL 0x01U
#define INPUT_WRITE_BUSY 0x02U
#define INPUT_AUX_DATA 0x20U
#define INPUT_BAD_DATA 0xc0U

#define INPUT_RING_AUX 0x100U
#define INPUT_RING_BAD 0x200U
#define KEYBOARD_IRQ 1U
#define MOUSE_IRQ 12U
#define IRQ_VECTOR_BASE 32U
#define PIC_MASTER_MASK 0x21U
#define PIC_SLAVE_MASK 0xa1U

static struct input_ring ring;
static struct input_queue queue;
static unsigned irq_count[2]; /* keyboard, mouse */

static unsigned input_width, input_height;
static unsigned ps2_present;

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

int desktop_input_init(struct desktop_input *state,
                       unsigned width, unsigned height)
{
    input_u8 config, response;
    if (!state || !width || !height || width > 32768U || height > 32768U)
        return -1;
    ps2_present = 0U;
    input_width = width;
    input_height = height;
    state->x = (int)(width / 2U);
    state->y = (int)(height / 2U);
    state->buttons = state->pressed = state->released = 0U;
    state->key = DESKTOP_KEY_NONE;
    state->modifiers = state->locks = 0U;
    state->text_len = 0U;
    state->event_count = 0U;
    /* USB keyboards feed the queue even when there is no PS/2 controller. */
    input_queue_init(&queue, 0U);

    if (input_write(INPUT_STATUS_PORT, 0xadU) ||
        input_write(INPUT_STATUS_PORT, 0xa7U)) return -1;
    for (unsigned i = 0U; i < INPUT_BATCH_BYTES; ++i) {
        if (!(input_in(INPUT_STATUS_PORT) & INPUT_OUTPUT_FULL)) break;
        (void)input_in(INPUT_DATA_PORT);
    }
    if (input_write(INPUT_STATUS_PORT, 0x20U) || input_reply(0U, &config))
        return -1;

    /* Enable both clocks and interrupts, and translate keyboard set 2 to set 1
     * in the controller. The PIC masks both lines until desktop_input_irq_enable. */
    config = (input_u8)((config & (input_u8)~0x30U) | 0x43U);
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
    ps2_present = 1U;
    return 0;
}

/* Moves every waiting controller byte to the ring. Interrupts must be off. */
static void controller_drain(void)
{
    if (!ps2_present) return;
    for (unsigned i = 0U; i < INPUT_BATCH_BYTES; ++i) {
        const unsigned status = input_in(INPUT_STATUS_PORT);
        if (!(status & INPUT_OUTPUT_FULL)) return;
        unsigned value = input_in(INPUT_DATA_PORT);
        if (status & INPUT_AUX_DATA) value |= INPUT_RING_AUX;
        if (status & INPUT_BAD_DATA) value |= INPUT_RING_BAD;
        input_ring_push(&ring, (unsigned short)value);
    }
}

extern void pic_send_eoi(unsigned char irq);
extern void desktop_irq1(void);
extern void desktop_irq12(void);
void desktop_input_irq(unsigned irq);

void desktop_input_irq(unsigned irq)
{
    controller_drain();
    unsigned *count = &irq_count[irq == MOUSE_IRQ];
    __atomic_store_n(count, *count + 1U, __ATOMIC_RELAXED);
    if (apic_is_active()) lapic_eoi();
    else pic_send_eoi((unsigned char)irq);
}

unsigned desktop_input_irq_count(int mouse)
{
    return __atomic_load_n(&irq_count[!!mouse], __ATOMIC_RELAXED);
}

struct __attribute__((packed)) table_register { unsigned short limit; unsigned long base; };
struct gate { unsigned short low, selector, flags, middle; unsigned high, zero; };
_Static_assert(sizeof(struct gate) == 16U, "long mode interrupt gate size");

static void gate_point(unsigned irq, void (*handler)(void))
{
    struct table_register table;
    __asm__ volatile ("sidt %0" : "=m" (table));
    struct gate *gate = (struct gate *)table.base + IRQ_VECTOR_BASE + irq;
    const unsigned long address = (unsigned long)handler;
    gate->low = (unsigned short)address;
    gate->middle = (unsigned short)(address >> 16);
    gate->high = (unsigned)(address >> 32);
}

void desktop_input_irq_enable(void)
{
    gate_point(KEYBOARD_IRQ, desktop_irq1);
    gate_point(MOUSE_IRQ, desktop_irq12);
    if (apic_is_active()) {
        (void)apic_route_isa_irq(KEYBOARD_IRQ, (uint8_t)(IRQ_VECTOR_BASE + KEYBOARD_IRQ));
        (void)apic_route_isa_irq(MOUSE_IRQ, (uint8_t)(IRQ_VECTOR_BASE + MOUSE_IRQ));
    } else {
        /* Line 2 of the master carries every interrupt of the slave. */
        input_out(PIC_MASTER_MASK, input_in(PIC_MASTER_MASK) & (input_u8)~0x06U);
        input_out(PIC_SLAVE_MASK, input_in(PIC_SLAVE_MASK) & (input_u8)~0x10U);
    }
}

/* Decodes waiting controller bytes into the queue while it has room. A byte
 * left in the byte ring is decoded by a later poll, in order. */
static void decode_ps2(void)
{
    unsigned short value;
    if (__atomic_exchange_n(&ring.overrun, 0U, __ATOMIC_ACQ_REL)) {
        input_queue_ps2_resync(&queue, 0);
        input_queue_ps2_resync(&queue, 1);
    }
    for (unsigned i = 0U; i < INPUT_BATCH_BYTES &&
                          input_queue_key_space(&queue) >= INPUT_PS2_BYTE_EVENTS &&
                          input_ring_pop(&ring, &value); ++i) {
        if (value & INPUT_RING_BAD) input_queue_ps2_resync(&queue, !!(value & INPUT_RING_AUX));
        else if (value & INPUT_RING_AUX) input_queue_ps2_mouse(&queue, (input_u8)value);
        else input_queue_ps2_key(&queue, (input_u8)value);
    }
}

static int gui_alone;

int desktop_input_pending(void)
{
    const unsigned head = __atomic_load_n(&ring.head, __ATOMIC_ACQUIRE);
    const unsigned tail = __atomic_load_n(&ring.tail, __ATOMIC_RELAXED);
    return head != tail ||
           (ps2_present && (input_in(INPUT_STATUS_PORT) & INPUT_OUTPUT_FULL)) ||
           input_queue_key_count(&queue) || input_queue_mouse_count(&queue);
}

void desktop_input_set_bounds(struct desktop_input *state,
                              unsigned width, unsigned height)
{
    input_width = width ? width : 1U;
    input_height = height ? height : 1U;
    if (state) {
        if (state->x >= (int)input_width) state->x = (int)input_width - 1;
        if (state->y >= (int)input_height) state->y = (int)input_height - 1;
        if (state->x < 0) state->x = 0;
        if (state->y < 0) state->y = 0;
    }
}

void desktop_input_poll(struct desktop_input *state)
{
    unsigned long flags;
    struct input_key_event event;
    if (!state || !input_width || !input_height) return;
    state->pressed = state->released = 0U;
    state->key = DESKTOP_KEY_NONE;
    state->text_len = 0U;
    state->event_count = 0U;
    /* The lines are edge triggered: a byte that was waiting before they were
     * unmasked raises no interrupt and would block the ones after it. */
    __asm__ volatile ("pushfq; popq %0; cli" : "=r" (flags) : : "memory");
    controller_drain();
    __asm__ volatile ("pushq %0; popfq" : : "r" (flags) : "memory", "cc");
    decode_ps2();
    xhci_poll_input(&queue);

    /* Deliver the position of each button edge before applying the
     * motion queued after it. */
    input_queue_drain_mouse(&queue, state, input_width, input_height);

    /* One command per poll: the rest stay queued, in order, for the next. */
    while (state->key == DESKTOP_KEY_NONE && state->text_len < sizeof state->text &&
           state->event_count < DESKTOP_KEY_EVENTS &&
           input_queue_pop_key(&queue, &event)) {
        state->modifiers = event.modifiers;
        state->locks = event.locks;
        state->events[state->event_count++] = (struct desktop_key_event){
            event.usage, event.down, event.repeat, event.modifiers, event.locks};
        const char c = input_key_char(&event);
        if (c) state->text[state->text_len++] = c;
        const unsigned command = input_key_command(&event);
        const int tapped = input_key_tap(&gui_alone, &event);
        if (command != DESKTOP_KEY_NONE) state->key = command;
        else if (tapped) state->key = DESKTOP_KEY_START;
    }
}
