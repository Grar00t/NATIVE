/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * USB keyboards and mice on the root ports of one xHCI controller. Section
 * numbers refer to the xHCI 1.2 specification. Waits use the time stamp
 * counter: a loop count that is long enough under an emulator is far too
 * short on a real processor. Devices behind a hub are not reached. */
#include "xhci.h"
#include "delay.h"
#include "dma.h"
#include "hid_mouse.h"
#include "hw_io.h"
#include "input_decode.h"
#include "memory.h"
#include "virtual_map.h"
#include "pci.h"
#include <stddef.h>

#define XHCI_PAGES 16U
#define XHCI_BYTES (XHCI_PAGES * 4096U)
#define PCI_LIST 32
#define RING_TRBS 256U
#define TRB_BYTES 16U
#define MAX_HID 8U
#define MAX_SLOTS 32U
#define MAX_PORTS 64U
#define MAX_SCRATCHPADS 512U
#define CONFIG_BYTES 512U
#define DESCRIPTOR_BYTES 512U

/* Capability registers. */
#define CAP_HCSPARAMS1 0x04U
#define CAP_HCSPARAMS2 0x08U
#define CAP_HCCPARAMS1 0x10U
#define CAP_DBOFF 0x14U
#define CAP_RTSOFF 0x18U
#define HCC1_AC64 0x1U
#define HCC1_CONTEXT_64 0x4U

/* Extended capability 1: the BIOS handoff (7.1). */
#define EXT_LEGACY 1U
#define LEGACY_BIOS_OWNED (1U << 16)
#define LEGACY_OS_OWNED (1U << 24)
#define LEGACY_CONTROL 4U
#define LEGACY_SMI_ENABLES 0x0000e011U
#define LEGACY_SMI_EVENTS (7U << 29)

/* Operational registers. */
#define OP_USBCMD 0x00U
#define OP_USBSTS 0x04U
#define OP_CRCR 0x18U
#define OP_DCBAAP 0x30U
#define OP_CONFIG 0x38U
#define OP_PORTSC(port) (0x400U + (port) * 0x10U)
#define CMD_RUN 0x1U
#define CMD_RESET 0x2U
#define STS_HALTED 0x1U
#define STS_EVENTS 0x18U
#define STS_NOT_READY (1U << 11)

/* PORTSC (5.4.8). Bit 1 disables the port when written as 1 and the change
 * bits clear, so a write starts from PORT_KEEP, never from the value read. */
#define PORT_CONNECTED 0x1U
#define PORT_ENABLED 0x2U
#define PORT_RESET 0x10U
#define PORT_POWER 0x200U
#define PORT_KEEP 0x0e00c200U
#define PORT_CONNECT_CHANGE (1U << 17)
#define PORT_CHANGES 0x00fe0000U
#define PORT_SPEED(sc) (((sc) >> 10) & 0xfU)

/* Runtime registers of interrupter 0. */
#define RT_IMAN 0x20U
#define RT_ERSTSZ 0x28U
#define RT_ERSTBA 0x30U
#define RT_ERDP 0x38U
#define ERDP_BUSY 0x8U

#define TRB_CYCLE 0x1U
#define TRB_TOGGLE 0x2U
#define TRB_INTERRUPT 0x20U
#define TRB_IMMEDIATE 0x40U
#define TRB_IN (1U << 16)
#define TRB_TYPE(type) ((uint32_t)(type) << 10)
enum trb_type {
    TRB_NORMAL = 1, TRB_SETUP = 2, TRB_DATA = 3, TRB_STATUS = 4, TRB_LINK = 6,
    TRB_ENABLE_SLOT = 9, TRB_DISABLE_SLOT = 10, TRB_ADDRESS = 11, TRB_CONFIGURE = 12,
    TRB_EVALUATE = 13, TRB_RESET_ENDPOINT = 14, TRB_STOP_ENDPOINT = 15, TRB_SET_DEQUEUE = 16,
    EVENT_TRANSFER = 32, EVENT_COMMAND = 33, EVENT_PORT = 34
};
enum completion { CODE_TIMEOUT = 0, CODE_SUCCESS = 1, CODE_SHORT = 13, CODE_STOPPED = 26 };

enum usb_speed { SPEED_FULL = 1, SPEED_LOW = 2, SPEED_HIGH = 3, SPEED_SUPER = 4 };
enum endpoint_type { EP_CONTROL = 4, EP_INTERRUPT_IN = 7 };

/* Milliseconds. USB 2.0 7.1.7 asks for 100 of debounce, 10 of recovery after
 * a reset and 2 after SET_ADDRESS; slow devices get more. */
#define WAIT_CONTROLLER 1000U
#define WAIT_COMMAND 1000U
#define WAIT_CONTROL 500U
#define WAIT_PORT_RESET 500U
#define SETTLE_CONTROLLER_RESET 2U
#define SETTLE_CONNECT 200U
#define SETTLE_PORT_RESET 20U
#define SETTLE_ADDRESS 10U
#define SETTLE_RETRY 100U
#define ATTACH_TRIES 3U

#define USB_CLASS_HID 3U
#define USB_PROTOCOL_KEYBOARD 1U
#define USB_PROTOCOL_MOUSE 2U
#define DESC_DEVICE 1U
#define DESC_CONFIG 2U
#define DESC_INTERFACE 4U
#define DESC_ENDPOINT 5U
#define DESC_HID 0x21U
#define DESC_REPORT 0x22U
#define REQ_GET_DESCRIPTOR 6U
#define REQ_SET_CONFIGURATION 9U
#define HID_SET_IDLE 0x0aU
#define HID_SET_PROTOCOL 0x0bU
#define TO_HOST 0x80U
#define TO_INTERFACE 0x01U
#define CLASS_INTERFACE 0x21U
#define KEYBOARD_REPORT 8U

struct ring {
    uint64_t phys;
    unsigned enqueue;
    uint32_t cycle;
};

struct hid {
    int active;
    int halted;             /* the interrupt endpoint needs a reset */
    unsigned port, slot, dci, kind;
    unsigned report_bytes;  /* size of each transfer: one full packet */
    struct ring control, interrupt;
    uint64_t input_phys, device_phys, data_phys, report_phys;
    struct input_hid_keyboard keyboard;
    int have_layout;        /* 1 = relative report protocol, 2 = absolute tablet */
    struct hid_mouse_layout layout;
};

/* The interface of a configuration this driver can use. */
struct hid_interface {
    unsigned config, number, protocol, endpoint, packet, interval, report_descriptor;
    int is_boot;
};

static volatile uint32_t *regs;
static unsigned op_off, db_off, rt_off, context_bytes, port_count;
static int xhci_dma64;
static uint64_t dcbaa_phys, event_phys;
static struct ring commands;
static unsigned event_dequeue;
static uint32_t event_cycle;
static struct hid hids[MAX_HID];
static struct xhci_port_info ports[MAX_PORTS];
static unsigned generation;
static uint64_t changed_ports, change_deadline;
static int keyboard_seen, mouse_seen;

static uint32_t rd(unsigned off) { return regs[off / 4U]; }
static void wr(unsigned off, uint32_t v) { regs[off / 4U] = v; }
static void wr64(unsigned off, uint64_t v)
{
    wr(off, (uint32_t)v);
    wr(off + 4U, (uint32_t)(v >> 32));
}
static void fence(void) { __asm__ volatile("mfence" : : : "memory"); }
static void *at(uint64_t phys) { return (void *)(uintptr_t)phys; }

static void zero(void *memory, size_t bytes)
{
    volatile uint8_t *p = memory;
    while (bytes--) *p++ = 0;
}

static uint64_t zeroed_page(void)
{
    return dma_alloc_pages_below(0U, xhci_dma64 ? HADEED_DMA_LIMIT_64BIT : HADEED_DMA_LIMIT_32BIT);
}

/* Waits until the bits of a register are all set (value) or all clear. */
static int wait_bits(unsigned off, uint32_t bits, uint32_t value, uint32_t ms)
{
    const uint64_t end = delay_deadline(ms);
    do {
        if ((rd(off) & bits) == value) return 1;
        __asm__ volatile("pause");
    } while (!delay_passed(end));
    return (rd(off) & bits) == value;
}

/* ------------------------------------------------------------------ rings */

static uint32_t *ring_trb(const struct ring *r, unsigned index)
{
    return at(r->phys + index * TRB_BYTES);
}

static int ring_init(struct ring *r)
{
    r->phys = zeroed_page();
    r->enqueue = 0;
    r->cycle = TRB_CYCLE;
    if (!r->phys) return 0;
    uint32_t *link = ring_trb(r, RING_TRBS - 1U);
    link[0] = (uint32_t)r->phys;
    link[1] = (uint32_t)(r->phys >> 32);
    /* The cycle bit is given to the link when the ring first wraps. */
    link[3] = TRB_TYPE(TRB_LINK) | TRB_TOGGLE;
    return 1;
}

static void ring_push(struct ring *r, uint64_t parameter, uint32_t status, uint32_t control)
{
    uint32_t *t = ring_trb(r, r->enqueue);
    t[0] = (uint32_t)parameter;
    t[1] = (uint32_t)(parameter >> 32);
    t[2] = status;
    fence();
    t[3] = control | r->cycle;
    if (++r->enqueue == RING_TRBS - 1U) {
        fence();
        ring_trb(r, RING_TRBS - 1U)[3] = TRB_TYPE(TRB_LINK) | TRB_TOGGLE | r->cycle;
        r->enqueue = 0;
        r->cycle ^= TRB_CYCLE;
    }
}

static void doorbell(unsigned slot, unsigned target)
{
    fence();
    wr(db_off + slot * 4U, target);
}

/* ----------------------------------------------------------------- events */

struct event {
    unsigned type, code, slot, endpoint, residual;
};

static void queue_report(struct hid *h)
{
    ring_push(&h->interrupt, h->report_phys, h->report_bytes,
              TRB_TYPE(TRB_NORMAL) | TRB_INTERRUPT);
    doorbell(h->slot, h->dci);
}

static void take_report(struct hid *h, unsigned length, struct input_queue *queue)
{
    const uint8_t *r = at(h->report_phys);
    if (h->kind == USB_PROTOCOL_KEYBOARD) {
        if (!keyboard_seen) {
            keyboard_seen = 1;
            hw_debug_str("XHCI_KBD_REPORT usage=");
            hw_debug_hex(length >= 3U ? r[2] : 0U, 2);
            hw_debug_str("\n");
        }
        if (queue && input_queue_key_space(queue) >= INPUT_HID_REPORT_EVENTS)
            input_queue_hid_keyboard(queue, &h->keyboard, r,
                                     length < KEYBOARD_REPORT ? length : KEYBOARD_REPORT);
        return;
    }
    if (!mouse_seen) {
        mouse_seen = 1;
        hw_debug_str("XHCI_MOUSE_REPORT dx=");
        hw_debug_hex(length >= 2U ? r[1] : 0U, 2);
        hw_debug_str("\n");
    }
    if (!queue) return;
    if (h->have_layout == 2) {
        int ax, ay;
        unsigned buttons;
        if (hid_tablet_decode(&h->layout, r, length, &ax, &ay, &buttons))
            input_queue_mouse_abs(queue, ax, ay, buttons);
    } else if (h->have_layout == 1) {
        int dx, dy;
        unsigned buttons;
        if (hid_mouse_decode(&h->layout, r, length, &dx, &dy, &buttons))
            input_queue_mouse(queue, dx, dy, buttons);
    } else {
        input_queue_hid_mouse(queue, r, length);
    }
}

static void take_transfer(const struct event *e, struct input_queue *queue)
{
    for (unsigned i = 0; i < MAX_HID; ++i) {
        struct hid *h = &hids[i];
        if (!h->active || h->slot != e->slot || h->dci != e->endpoint) continue;
        if (e->code == CODE_SUCCESS || e->code == CODE_SHORT) {
            const unsigned left = e->residual < h->report_bytes ? e->residual : h->report_bytes;
            if (left < h->report_bytes) take_report(h, h->report_bytes - left, queue);
            queue_report(h);
        } else if (e->code < CODE_STOPPED || e->code > CODE_STOPPED + 2) {
            h->halted = 1; /* repaired by xhci_poll_input, outside the event */
        }
        return;
    }
}

/* Takes one event off the ring; 0 when there is none. */
static int next_event(struct event *e, struct input_queue *queue)
{
    const volatile uint32_t *t = at(event_phys + event_dequeue * TRB_BYTES);
    const uint32_t control = t[3];
    if ((control & TRB_CYCLE) != event_cycle) return 0;
    fence();
    *e = (struct event){(control >> 10) & 0x3fU, t[2] >> 24, control >> 24,
                        (control >> 16) & 0x1fU, t[2] & 0xffffffU};
    if (e->type == EVENT_PORT) {
        const unsigned port = (t[0] >> 24) - 1U;
        if (port < port_count) {
            changed_ports |= 1ULL << port;
            change_deadline = delay_deadline(SETTLE_CONNECT);
        }
    } else if (e->type == EVENT_TRANSFER) {
        take_transfer(e, queue);
    }
    if (++event_dequeue == RING_TRBS) {
        event_dequeue = 0;
        event_cycle ^= TRB_CYCLE;
    }
    wr64(rt_off + RT_ERDP, (event_phys + event_dequeue * TRB_BYTES) | ERDP_BUSY);
    wr(op_off + OP_USBSTS, STS_EVENTS);
    return 1;
}

static unsigned wait_event(struct event *e, unsigned type, unsigned slot, unsigned endpoint,
                           uint32_t ms)
{
    const uint64_t end = delay_deadline(ms);
    do {
        while (next_event(e, NULL))
            if (e->type == type &&
                (type == EVENT_COMMAND || (e->slot == slot && e->endpoint == endpoint)))
                return e->code;
        __asm__ volatile("pause");
    } while (!delay_passed(end));
    return CODE_TIMEOUT;
}

static unsigned command(uint64_t parameter, uint32_t control, unsigned *slot)
{
    struct event e;
    ring_push(&commands, parameter, 0U, control);
    doorbell(0U, 0U);
    const unsigned code = wait_event(&e, EVENT_COMMAND, 0U, 0U, WAIT_COMMAND);
    if (slot && code == CODE_SUCCESS) *slot = e.slot;
    return code;
}

/* Makes a stopped or halted endpoint usable again and drops what was queued
 * on it (4.6.8, 4.6.10). */
static int repair_endpoint(unsigned slot, unsigned dci, struct ring *r, int halted)
{
    const uint32_t target = slot << 24 | dci << 16;
    (void)command(0U, TRB_TYPE(halted ? TRB_RESET_ENDPOINT : TRB_STOP_ENDPOINT) | target, NULL);
    return command((r->phys + r->enqueue * TRB_BYTES) | r->cycle,
                   TRB_TYPE(TRB_SET_DEQUEUE) | target, NULL) == CODE_SUCCESS;
}

/* A control transfer through data_phys. The completion code. */
static unsigned control(struct hid *h, unsigned type, unsigned request, unsigned value,
                        unsigned index, unsigned length)
{
    const int in = (type & TO_HOST) != 0U;
    const uint64_t setup = (uint64_t)type | (uint64_t)request << 8 | (uint64_t)value << 16 |
                           (uint64_t)index << 32 | (uint64_t)length << 48;
    const uint32_t stage = length ? (in ? 3U : 2U) << 16 : 0U;
    struct event e;
    ring_push(&h->control, setup, 8U, TRB_TYPE(TRB_SETUP) | TRB_IMMEDIATE | stage);
    if (length)
        ring_push(&h->control, h->data_phys, length, TRB_TYPE(TRB_DATA) | (in ? TRB_IN : 0U));
    ring_push(&h->control, 0U, 0U,
              TRB_TYPE(TRB_STATUS) | TRB_INTERRUPT | (length && in ? 0U : TRB_IN));
    doorbell(h->slot, 1U);
    const unsigned code = wait_event(&e, EVENT_TRANSFER, h->slot, 1U, WAIT_CONTROL);
    if (code != CODE_SUCCESS && code != CODE_SHORT)
        (void)repair_endpoint(h->slot, 1U, &h->control, code != CODE_TIMEOUT);
    return code == CODE_SHORT ? CODE_SUCCESS : code;
}

/* --------------------------------------------------------------- contexts */

static uint32_t *input_context(const struct hid *h, unsigned index)
{
    return at(h->input_phys + index * context_bytes);
}

static void slot_context(const struct hid *h, unsigned speed, unsigned last_dci)
{
    uint32_t *c = input_context(h, 1U);
    c[0] = speed << 20 | last_dci << 27;
    c[1] = (h->port + 1U) << 16;
}

static void endpoint_context(uint32_t *c, enum endpoint_type type, unsigned packet,
                             unsigned interval, const struct ring *r)
{
    const uint32_t payload = type == EP_CONTROL ? 0U : packet;
    c[0] = interval << 16;
    c[1] = packet << 16 | (uint32_t)type << 3 | 3U << 1;
    c[2] = (uint32_t)r->phys | r->cycle;
    c[3] = (uint32_t)(r->phys >> 32);
    c[4] = payload << 16 | (type == EP_CONTROL ? 8U : packet);
}

/* The exponent of the polling period in units of 125 us (table 6-12). */
static unsigned interval_exponent(unsigned speed, unsigned interval)
{
    if (speed >= SPEED_HIGH) return interval ? (interval > 16U ? 15U : interval - 1U) : 0U;
    unsigned exponent = 3;
    while (exponent < 10U && (2U << exponent) <= interval * 8U) ++exponent;
    return exponent;
}

/* ----------------------------------------------------------------- attach */

static int fail(unsigned port, enum xhci_step step, unsigned code)
{
    ports[port].state = XHCI_PORT_FAILED;
    ports[port].step = (uint8_t)step;
    ports[port].code = (int16_t)code;
    hw_debug_str("XHCI_PORT_FAIL port=");
    hw_debug_dec(port + 1U);
    hw_debug_str(" step=");
    hw_debug_dec(step);
    hw_debug_str(" code=");
    hw_debug_dec(code);
    hw_debug_str("\n");
    return -1;
}

/* Gives back the slot and memory. When the controller does not confirm that
 * it is done with the slot the memory stays allocated. */
static void release(struct hid *h)
{
    h->active = 0;
    if (h->slot) {
        if (command(0U, TRB_TYPE(TRB_DISABLE_SLOT) | h->slot << 24, NULL) != CODE_SUCCESS) return;
        ((volatile uint64_t *)at(dcbaa_phys))[h->slot] = 0;
        h->slot = 0;
    }
    const uint64_t pages[] = {h->input_phys, h->device_phys, h->data_phys, h->report_phys,
                              h->control.phys, h->interrupt.phys};
    for (unsigned i = 0; i < sizeof pages / sizeof pages[0]; ++i)
        if (pages[i]) page_free(pages[i], 0U);
}

/* Resets a port and leaves it enabled. The PORTSC value, or 0. */
static uint32_t reset_port(unsigned port)
{
    const unsigned sc = op_off + OP_PORTSC(port);
    uint32_t v = rd(sc);
    /* A SuperSpeed link enables its port by itself. */
    if (!(PORT_SPEED(v) >= SPEED_SUPER && (v & PORT_ENABLED))) {
        wr(sc, (v & PORT_KEEP) | PORT_CHANGES);
        wr(sc, (rd(sc) & PORT_KEEP) | PORT_RESET);
        if (!wait_bits(sc, PORT_RESET, 0U, WAIT_PORT_RESET) ||
            !wait_bits(sc, PORT_ENABLED, PORT_ENABLED, WAIT_PORT_RESET)) return 0;
    }
    delay_ms(SETTLE_PORT_RESET);
    v = rd(sc);
    wr(sc, (v & PORT_KEEP) | PORT_CHANGES);
    return (v & PORT_CONNECTED) && (v & PORT_ENABLED) ? v : 0U;
}

/* Finds the first keyboard, boot mouse, or report-protocol HID pointer
 * (such as QEMU's usb-tablet, subclass 0 / protocol 0) with an interrupt IN. */
static int find_hid(const uint8_t *d, unsigned total, struct hid_interface *out)
{
    struct hid_interface now = {0}, fallback = {0};
    int usable = 0, have_fallback = 0, is_boot = 0;
    for (unsigned off = 0; off + 2U <= total;) {
        const unsigned length = d[off], type = d[off + 1U];
        if (length < 2U || off + length > total) break;
        if (type == DESC_INTERFACE && length >= 9U) {
            now = (struct hid_interface){0};
            now.config = d[5];
            now.number = d[off + 2U];
            now.protocol = d[off + 7U];
            is_boot = d[off + 3U] == 0U && d[off + 5U] == USB_CLASS_HID && d[off + 6U] == 1U &&
                      (now.protocol == USB_PROTOCOL_KEYBOARD || now.protocol == USB_PROTOCOL_MOUSE);
            const int is_tablet = d[off + 3U] == 0U && d[off + 5U] == USB_CLASS_HID &&
                                  d[off + 6U] == 0U && now.protocol == 0U;
            now.is_boot = is_boot;
            if (is_tablet) now.protocol = USB_PROTOCOL_MOUSE;
            usable = is_boot || is_tablet;
        } else if (usable && type == DESC_HID && length >= 9U && d[off + 6U] == DESC_REPORT) {
            now.report_descriptor = d[off + 7U] | (unsigned)d[off + 8U] << 8;
        } else if (usable && type == DESC_ENDPOINT && length >= 7U && (d[off + 2U] & TO_HOST) &&
                   (d[off + 3U] & 3U) == 3U) {
            now.endpoint = d[off + 2U] & 0xfU;
            now.packet = (d[off + 4U] | (unsigned)d[off + 5U] << 8) & 0x7ffU;
            now.interval = d[off + 6U];
            if (now.endpoint && now.packet) {
                if (is_boot) {
                    *out = now;
                    return 1;
                }
                if (now.report_descriptor && !have_fallback) {
                    fallback = now;
                    have_fallback = 1;
                }
            }
        }
        off += length;
    }
    if (have_fallback) {
        *out = fallback;
        return 1;
    }
    return 0;
}

/* Boot protocol for keyboards. A mouse or tablet stays in report protocol
 * when its report descriptor can be parsed. Non-boot interfaces that are not
 * a mouse or tablet are rejected (returns 0). */
static int select_protocol(struct hid *h, const struct hid_interface *f)
{
    if (f->protocol == USB_PROTOCOL_MOUSE && f->report_descriptor &&
        f->report_descriptor <= DESCRIPTOR_BYTES) {
        zero(at(h->data_phys), f->report_descriptor);
        if (control(h, TO_HOST | TO_INTERFACE, REQ_GET_DESCRIPTOR, DESC_REPORT << 8, f->number,
                    f->report_descriptor) == CODE_SUCCESS) {
            if (hid_mouse_parse(at(h->data_phys), f->report_descriptor, &h->layout)) {
                h->have_layout = 1;
                return 1;
            }
            if (hid_tablet_parse(at(h->data_phys), f->report_descriptor, &h->layout)) {
                h->have_layout = 2;
                return 1;
            }
        }
    }
    if (!f->is_boot) return 0;
    (void)control(h, CLASS_INTERFACE, HID_SET_PROTOCOL, 0U, f->number, 0U);
    (void)control(h, CLASS_INTERFACE, HID_SET_IDLE, 0U, f->number, 0U);
    return 1;
}

/* Takes the device on an enabled port as far as its first report request.
 * 1 for a keyboard or mouse, 0 for another working device, -1 on failure. */
static int attach_device(struct hid *h, unsigned speed)
{
    const unsigned port = h->port;
    const uint8_t *d;
    unsigned packet = speed >= SPEED_SUPER ? 512U : speed == SPEED_HIGH ? 64U : 8U, code;
    h->input_phys = zeroed_page();
    h->device_phys = zeroed_page();
    h->data_phys = zeroed_page();
    h->report_phys = zeroed_page();
    if (!ring_init(&h->control) || !ring_init(&h->interrupt) || !h->input_phys ||
        !h->device_phys || !h->data_phys || !h->report_phys)
        return fail(port, XHCI_STEP_MEMORY, 0U);
    d = at(h->data_phys);

    code = command(0U, TRB_TYPE(TRB_ENABLE_SLOT), &h->slot);
    if (code != CODE_SUCCESS || !h->slot) return fail(port, XHCI_STEP_SLOT, code);
    ((volatile uint64_t *)at(dcbaa_phys))[h->slot] = h->device_phys;
    slot_context(h, speed, 1U);
    endpoint_context(input_context(h, 2U), EP_CONTROL, packet, 0U, &h->control);
    input_context(h, 0U)[1] = 3U; /* add the slot and endpoint 0 */
    code = command(h->input_phys, TRB_TYPE(TRB_ADDRESS) | h->slot << 24, NULL);
    if (code != CODE_SUCCESS) return fail(port, XHCI_STEP_ADDRESS, code);
    delay_ms(SETTLE_ADDRESS);

    /* Byte 7 of the first 8 is the real packet size of endpoint 0. */
    code = control(h, TO_HOST, REQ_GET_DESCRIPTOR, DESC_DEVICE << 8, 0U, 8U);
    if (code != CODE_SUCCESS) return fail(port, XHCI_STEP_DEVICE, code);
    if (speed == SPEED_FULL && d[7] > packet && d[7] <= 64U) {
        packet = d[7];
        zero(at(h->input_phys), 4096U);
        endpoint_context(input_context(h, 2U), EP_CONTROL, packet, 0U, &h->control);
        input_context(h, 0U)[1] = 2U;
        code = command(h->input_phys, TRB_TYPE(TRB_EVALUATE) | h->slot << 24, NULL);
        if (code != CODE_SUCCESS) return fail(port, XHCI_STEP_DEVICE, code);
    }
    code = control(h, TO_HOST, REQ_GET_DESCRIPTOR, DESC_DEVICE << 8, 0U, 18U);
    if (code != CODE_SUCCESS) return fail(port, XHCI_STEP_DEVICE, code);
    ports[port].vendor = (uint16_t)(d[8] | d[9] << 8);
    ports[port].product = (uint16_t)(d[10] | d[11] << 8);
    hw_debug_str("XHCI_DEVICE port=");
    hw_debug_dec(port + 1U);
    hw_debug_str(" speed=");
    hw_debug_dec(speed);
    hw_debug_str(" vid=");
    hw_debug_hex(ports[port].vendor, 4);
    hw_debug_str(" pid=");
    hw_debug_hex(ports[port].product, 4);
    hw_debug_str("\n");

    code = control(h, TO_HOST, REQ_GET_DESCRIPTOR, DESC_CONFIG << 8, 0U, 9U);
    if (code != CODE_SUCCESS) return fail(port, XHCI_STEP_CONFIG, code);
    unsigned total = d[2] | (unsigned)d[3] << 8;
    if (total > CONFIG_BYTES) total = CONFIG_BYTES;
    if (total < 9U) return fail(port, XHCI_STEP_CONFIG, code);
    code = control(h, TO_HOST, REQ_GET_DESCRIPTOR, DESC_CONFIG << 8, 0U, total);
    if (code != CODE_SUCCESS) return fail(port, XHCI_STEP_CONFIG, code);
    struct hid_interface f;
    if (!find_hid(d, total, &f)) return 0;

    h->kind = f.protocol;
    h->dci = f.endpoint * 2U + 1U;
    h->report_bytes = f.packet;
    zero(at(h->input_phys), 4096U);
    slot_context(h, speed, h->dci);
    endpoint_context(input_context(h, h->dci + 1U), EP_INTERRUPT_IN, f.packet,
                     interval_exponent(speed, f.interval), &h->interrupt);
    input_context(h, 0U)[1] = 1U | 1U << h->dci;
    code = command(h->input_phys, TRB_TYPE(TRB_CONFIGURE) | h->slot << 24, NULL);
    if (code != CODE_SUCCESS) return fail(port, XHCI_STEP_ENDPOINT, code);
    code = control(h, 0U, REQ_SET_CONFIGURATION, f.config, 0U, 0U);
    if (code != CODE_SUCCESS) return fail(port, XHCI_STEP_SELECT, code);
    return select_protocol(h, &f);
}

static void attach_port(unsigned port)
{
    struct hid *h = NULL;
    for (unsigned i = 0; i < MAX_HID && !h; ++i)
        /* A slot number left behind means the controller still uses it. */
        if (!hids[i].active && !hids[i].slot) h = &hids[i];
    if (!h) return;
    for (unsigned attempt = 0; attempt < ATTACH_TRIES; ++attempt) {
        if (attempt) delay_ms(SETTLE_RETRY);
        if (!(rd(op_off + OP_PORTSC(port)) & PORT_CONNECTED)) {
            ports[port].state = XHCI_PORT_EMPTY;
            break;
        }
        const uint32_t sc = reset_port(port);
        if (!sc) {
            ports[port].speed = (uint8_t)PORT_SPEED(rd(op_off + OP_PORTSC(port)));
            (void)fail(port, XHCI_STEP_RESET, 0U);
            continue;
        }
        const unsigned speed = PORT_SPEED(sc);
        ports[port].speed = (uint8_t)speed;
        zero(h, sizeof *h);
        h->port = port;
        const int result = attach_device(h, speed);
        if (result > 0) {
            const int keyboard = h->kind == USB_PROTOCOL_KEYBOARD;
            h->active = 1;
            ports[port].state = keyboard ? XHCI_PORT_KEYBOARD : XHCI_PORT_MOUSE;
            ports[port].step = XHCI_STEP_NONE;
            hw_debug_str(keyboard ? "XHCI_HID keyboard\n"
                                  : h->have_layout == 2 ? "XHCI_HID tablet\n"
                                  : h->have_layout == 1 ? "XHCI_HID mouse\n"
                                                        : "XHCI_HID mouse boot protocol\n");
            queue_report(h);
            break;
        }
        release(h);
        if (result == 0) {
            ports[port].state = XHCI_PORT_OTHER;
            ports[port].step = XHCI_STEP_NONE;
            break;
        }
        if (h->slot) break;
    }
    ++generation;
}

/* A port reported a change: drop a device that left, take one that came. */
static void check_port(unsigned port, struct input_queue *queue)
{
    const unsigned sc = op_off + OP_PORTSC(port);
    const uint32_t v = rd(sc);
    wr(sc, (v & PORT_KEEP) | PORT_CHANGES);
    if (!(v & PORT_CONNECT_CHANGE) &&
        !!(v & PORT_CONNECTED) == (ports[port].state != XHCI_PORT_EMPTY)) return;
    for (unsigned i = 0; i < MAX_HID; ++i) {
        struct hid *h = &hids[i];
        if (!h->active || h->port != port) continue;
        static const uint8_t none[KEYBOARD_REPORT];
        if (h->kind == USB_PROTOCOL_KEYBOARD)
            input_queue_hid_keyboard(queue, &h->keyboard, none, sizeof none);
        else
            input_queue_mouse(queue, 0, 0, 0U);
        release(h);
    }
    ports[port].state = XHCI_PORT_EMPTY;
    ++generation;
    hw_debug_str(v & PORT_CONNECTED ? "XHCI_PLUG port=" : "XHCI_UNPLUG port=");
    hw_debug_dec(port + 1U);
    hw_debug_str("\n");
    if (v & PORT_CONNECTED) attach_port(port);
}

/* ------------------------------------------------------------- controller */

/* Takes the controller from the firmware, whose system management code may
 * still be driving it for its own USB keyboard. */
static void take_from_firmware(uint32_t hcc1)
{
    unsigned off = (hcc1 >> 16) * 4U;
    while (off && off + 8U <= XHCI_BYTES) {
        const uint32_t v = rd(off);
        if ((v & 0xffU) == EXT_LEGACY) {
            wr(off, v | LEGACY_OS_OWNED);
            const int given = wait_bits(off, LEGACY_BIOS_OWNED, 0U, WAIT_CONTROLLER);
            if (!given) wr(off, (rd(off) | LEGACY_OS_OWNED) & ~LEGACY_BIOS_OWNED);
            wr(off + LEGACY_CONTROL,
               (rd(off + LEGACY_CONTROL) & ~LEGACY_SMI_ENABLES) | LEGACY_SMI_EVENTS);
            hw_debug_str(given ? "XHCI_HANDOFF ok\n" : "XHCI_HANDOFF forced\n");
            return;
        }
        const unsigned next = ((v >> 8) & 0xffU) * 4U;
        if (!next) return;
        off += next;
    }
}

static int reset_controller(void)
{
    wr(op_off + OP_USBCMD, rd(op_off + OP_USBCMD) & ~CMD_RUN);
    if (!wait_bits(op_off + OP_USBSTS, STS_HALTED, STS_HALTED, WAIT_CONTROLLER)) {
        hw_debug_str("XHCI_HALT_TIMEOUT\n");
    }
    wr(op_off + OP_USBCMD, CMD_RESET);
    /* Intel controllers hang when a register is read right after this. */
    delay_ms(SETTLE_CONTROLLER_RESET);
    return wait_bits(op_off + OP_USBCMD, CMD_RESET, 0U, WAIT_CONTROLLER) &&
           wait_bits(op_off + OP_USBSTS, STS_NOT_READY, 0U, WAIT_CONTROLLER);
}

/* Pages the controller asks for as its own memory (4.20). */
static int give_scratchpads(uint32_t hcs2)
{
    const unsigned count = ((hcs2 >> 21) & 0x1fU) << 5 | ((hcs2 >> 27) & 0x1fU);
    if (!count) return 1;
    if (count > MAX_SCRATCHPADS) return 0;
    const uint64_t list = zeroed_page();
    if (!list) return 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint64_t page = zeroed_page();
        if (!page) return 0;
        ((uint64_t *)at(list))[i] = page;
    }
    ((uint64_t *)at(dcbaa_phys))[0] = list;
    return 1;
}

static int start_controller(uint32_t hcs1, uint32_t hcs2)
{
    const unsigned slots = (hcs1 & 0xffU) < MAX_SLOTS ? hcs1 & 0xffU : MAX_SLOTS;
    const uint64_t segments = zeroed_page();
    dcbaa_phys = zeroed_page();
    event_phys = zeroed_page();
    if (!segments || !dcbaa_phys || !event_phys || !ring_init(&commands) ||
        !give_scratchpads(hcs2)) return 0;
    event_dequeue = 0;
    event_cycle = TRB_CYCLE;
    ((uint64_t *)at(segments))[0] = event_phys;
    ((uint64_t *)at(segments))[1] = RING_TRBS;
    fence();
    wr(op_off + OP_CONFIG, slots);
    wr64(op_off + OP_DCBAAP, dcbaa_phys);
    wr64(op_off + OP_CRCR, commands.phys | TRB_CYCLE);
    wr(rt_off + RT_ERSTSZ, 1U);
    wr64(rt_off + RT_ERDP, event_phys | ERDP_BUSY);
    wr64(rt_off + RT_ERSTBA, segments);
    wr(rt_off + RT_IMAN, 1U); /* polled: clear pending, leave interrupts off */
    wr(op_off + OP_USBSTS, STS_EVENTS);
    wr(op_off + OP_USBCMD, CMD_RUN);
    return wait_bits(op_off + OP_USBSTS, STS_HALTED, 0U, WAIT_CONTROLLER);
}

int xhci_probe_debug(void)
{
    struct pci_device devices[PCI_LIST], *d = NULL;
    uint64_t bar = 0;
    const int found = pci_scan(pci_cfg_read32, NULL, devices, PCI_LIST);
    for (int i = 0; i < found && i < PCI_LIST && !d; ++i)
        if (pci_kind_of(&devices[i]) == PCI_XHCI) d = &devices[i];
    if (!d) {
        hw_debug_str("XHCI_NONE\n");
        return -1;
    }
    if (pci_bar_mmio(d, 0, &bar) ||
        pci_enable_device(pci_cfg_read32, pci_cfg_write32, NULL, d)) {
        hw_debug_str("XHCI_ENABLE_FAIL\n");
        return -2;
    }
    if (map_mmio_pages_4k(bar & ~0xfffUL, XHCI_VA, XHCI_PAGES)) {
        hw_debug_str("XHCI_MAP_FAIL\n");
        return -2;
    }
    regs = (volatile uint32_t *)(uintptr_t)(XHCI_VA + (bar & 0xfffU));
    op_off = rd(0U) & 0xffU;
    const uint32_t hcs1 = rd(CAP_HCSPARAMS1), hcs2 = rd(CAP_HCSPARAMS2);
    const uint32_t hcc1 = rd(CAP_HCCPARAMS1);
    port_count = hcs1 >> 24 < MAX_PORTS ? hcs1 >> 24 : MAX_PORTS;
    context_bytes = hcc1 & HCC1_CONTEXT_64 ? 64U : 32U;
    xhci_dma64 = (hcc1 & HCC1_AC64) != 0U;
    db_off = rd(CAP_DBOFF) & ~3U;
    rt_off = rd(CAP_RTSOFF) & ~0x1fU;
    hw_debug_str("XHCI_HBA ports=");
    hw_debug_dec(port_count);
    hw_debug_str(" ctx=");
    hw_debug_dec(context_bytes);
    hw_debug_str("\n");
    hw_debug_str(xhci_dma64 ? "XHCI DMA64=1\n" : "XHCI DMA64=0\n");
    if (db_off + (MAX_SLOTS + 1U) * 4U > XHCI_BYTES || rt_off + 0x40U > XHCI_BYTES ||
        op_off + OP_PORTSC(port_count) > XHCI_BYTES) {
        hw_debug_str("XHCI_LAYOUT_FAIL\n");
        regs = NULL;
        return -2;
    }
    take_from_firmware(hcc1);
    if (!reset_controller() || !start_controller(hcs1, hcs2)) {
        hw_debug_str("XHCI_START_FAIL\n");
        regs = NULL;
        return -3;
    }
    for (unsigned port = 0; port < port_count; ++port) {
        const unsigned sc = op_off + OP_PORTSC(port);
        ports[port].port = (uint8_t)(port + 1U);
        if (!(rd(sc) & PORT_POWER)) wr(sc, (rd(sc) & PORT_KEEP) | PORT_POWER);
    }
    delay_ms(SETTLE_CONNECT);
    for (unsigned port = 0; port < port_count; ++port)
        if (rd(op_off + OP_PORTSC(port)) & PORT_CONNECTED) attach_port(port);
    hw_debug_str("XHCI_HID_COUNT ");
    hw_debug_dec(xhci_hid_count());
    hw_debug_str(xhci_hid_count() ? "\nXHCI_TEST=PASS\n" : "\n");
    return xhci_hid_count() ? 0 : -6;
}

int xhci_present(void) { return regs != NULL; }
unsigned xhci_generation(void) { return generation; }

static unsigned count_kind(unsigned kind)
{
    unsigned n = 0;
    for (unsigned i = 0; i < MAX_HID; ++i) n += hids[i].active && hids[i].kind == kind;
    return n;
}

unsigned xhci_keyboard_count(void) { return count_kind(USB_PROTOCOL_KEYBOARD); }
unsigned xhci_mouse_count(void) { return count_kind(USB_PROTOCOL_MOUSE); }
unsigned xhci_hid_count(void) { return xhci_keyboard_count() + xhci_mouse_count(); }

int xhci_port_report(unsigned index, struct xhci_port_info *out)
{
    for (unsigned port = 0; port < port_count; ++port) {
        if (ports[port].state == XHCI_PORT_EMPTY || index--) continue;
        *out = ports[port];
        return 1;
    }
    return 0;
}

void xhci_poll_input(struct input_queue *queue)
{
    if (!regs || !queue) return;
    /* Stop while a whole report might not fit: unread events wait in the
     * event ring and the device holds further reports. */
    struct event e;
    for (unsigned i = 0; i < RING_TRBS && input_queue_key_space(queue) >= INPUT_HID_REPORT_EVENTS;
         ++i)
        if (!next_event(&e, queue)) break;
    for (unsigned i = 0; i < MAX_HID; ++i) {
        struct hid *h = &hids[i];
        if (!h->active || !h->halted) continue;
        h->halted = 0;
        if (repair_endpoint(h->slot, h->dci, &h->interrupt, 1)) queue_report(h);
    }
    if (!changed_ports || !delay_passed(change_deadline) ||
        input_queue_key_space(queue) < INPUT_HID_REPORT_EVENTS) return;
    const uint64_t changed = changed_ports;
    changed_ports = 0;
    for (unsigned port = 0; port < port_count; ++port)
        if (changed >> port & 1U) check_port(port, queue);
}

void xhci_stop(void)
{
    if (!regs) return;
    wr(op_off + OP_USBCMD, 0U);
    (void)wait_bits(op_off + OP_USBSTS, STS_HALTED, STS_HALTED, WAIT_CONTROL);
    regs = NULL;
}
