/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * kernel/rtl8168.c against a model of the chip: the indirect register
 * spaces with their busy flags, reset, both rings and the receive gate. The
 * model is written from the same reference as the driver, so it proves the
 * driver's logic and not that the real chip behaves this way. */
#include "rtl8168.h"
#include "delay.h"
#include "memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(x) do { if (!(x)) { ++failures; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

struct desc { uint32_t status, extra; uint64_t address; };
static uint8_t r[256];
static uint32_t eri[0x1000 / 4], xid;
static uint16_t mac_ocp[0x8000], phy_ocp[0x8000];
static int stuck_reset, stuck_eri_read, stuck_eri_write, reset_seen, gate_seen, mac_in_eri, waited, enabled_without_rings;
static uint8_t sent[2048];
static unsigned sent_length, sent_count, tx_at, rx_at;

static uint32_t get(uint32_t off, unsigned n) { uint32_t v = 0; memcpy(&v, r + off, n); return v; }
static void put(uint32_t off, uint32_t v, unsigned n) { memcpy(r + off, &v, n); }

uint32_t rtl_test_read(uint32_t off, unsigned n)
{
    CHECK(off % n == 0 && off + n <= sizeof r);
    if (off == 0x40) return get(0x40, 4) | xid << 20 | 1U << 11;
    if (off == 0xd3) return (get(0xd3, 1) & 0x80U) | 0x32U;
    return get(off, n);
}

static struct desc *ring(uint32_t off)
{
    return (struct desc *)(uintptr_t)((uint64_t)get(off + 4, 4) << 32 | get(off, 4));
}

void rtl_test_write(uint32_t off, uint32_t v, unsigned n)
{
    CHECK(off % n == 0 && off + n <= sizeof r);
    put(off, v, n);
    if (off == 0x37 && (v & 0x10U)) { ++reset_seen; if (!stuck_reset) put(0x37, 0, 1); }
    if (off == 0x37 && (v & 0x0cU) && (!ring(0x20) || !ring(0xe4))) enabled_without_rings = 1;
    if (off == 0xf0 && (v & 1U << 19)) gate_seen = 1;
    if (off == 0x74) {
        const uint32_t a = (v & 0xfffU) / 4, bytes = v >> 12 & 0xfU;
        if (v >> 31) {
            if (!stuck_eri_write) {
                for (unsigned i = 0; i < 4; ++i)
                    if (bytes >> i & 1U) ((uint8_t *)&eri[a])[i] = r[0x70 + i];
                put(0x74, v & 0x7fffffffU, 4);
            }
        } else {
            if (!stuck_eri_read) {
                put(0x70, eri[a], 4);
                put(0x74, v | 0x80000000U, 4);
            }
        }
    }
    if (off == 0xb0 || off == 0xb8) {
        uint16_t *space = off == 0xb0 ? mac_ocp : phy_ocp;
        const uint32_t reg = v >> 16 & 0x7fffU;
        CHECK(v >> 31 || !(v & 0xffffU)); /* even register addresses, no stray data */
        if (v >> 31) { space[reg] = (uint16_t)v; put(off, v & 0x7fffffffU, 4); }
        else put(off, space[reg] | (off == 0xb8 ? 0x80000000U : 0U), 4);
    }
    if (off == 0x38 && (v & 0x40U) && (r[0x37] & 4U)) {
        for (struct desc *d; (d = ring(0x20) + tx_at)->status >> 31;) {
            CHECK((d->status & 0x30000000U) == 0x30000000U);
            sent_length = d->status & 0x3fffU;
            memcpy(sent, (void *)(uintptr_t)d->address, sent_length);
            ++sent_count;
            tx_at = d->status & 0x40000000U ? 0 : tx_at + 1;
            d->status &= 0x7fffffffU;
        }
    }
}

/* A frame from the wire: 1 when the chip had a buffer for it. */
static int receive(const uint8_t *frame, unsigned n, uint32_t flags)
{
    if (!(r[0x37] & 8U) || (get(0xf0, 4) & 1U << 19)) return 0;
    struct desc *d = ring(0xe4) + rx_at;
    if (!(d->status >> 31)) return 0;
    CHECK((d->status & 0x3fffU) >= n + 4U);
    memcpy((void *)(uintptr_t)d->address, frame, n);
    const uint32_t end = d->status & 0x40000000U;
    d->status = end | flags | (n + 4U);
    rx_at = end ? 0 : rx_at + 1;
    return 1;
}

/* What the driver needs from the kernel. */
void delay_ms(uint32_t ms) { waited += (int)ms; }
uint64_t dma_alloc_pages(uint32_t order)
{
    void *p = NULL;
    if (posix_memalign(&p, 4096, 4096UL << order)) return 0;
    memset(p, 0, 4096UL << order);
    return (uint64_t)(uintptr_t)p;
}
int map_mmio_pages_4k(u64 p, u64 v, usize n) { (void)p; (void)v; (void)n; return 0; }
int pci_bar_mmio(const struct pci_device *d, unsigned i, uint64_t *out)
{
    (void)d;
    CHECK(i == 2);
    *out = 0xa3604000U;
    return 0;
}
uint32_t pci_cfg_read32(void *c, uint8_t b, uint8_t d, uint8_t f, uint8_t o)
{ (void)c; (void)b; (void)d; (void)f; (void)o; return 0; }
void pci_cfg_write32(void *c, uint8_t b, uint8_t d, uint8_t f, uint8_t o, uint32_t v)
{ (void)c; (void)b; (void)d; (void)f; (void)o; (void)v; }
int pci_enable_device(pci_cfg_read_fn a, pci_cfg_write_fn b, void *c, const struct pci_device *d)
{ (void)a; (void)b; (void)c; (void)d; return 0; }

static unsigned got_count;
static size_t got_length;
static uint8_t got_first;
net_rx_kind_t net_input(net_iface_t *iface, const uint8_t *frame, size_t n)
{
    (void)iface;
    ++got_count;
    got_length = n;
    got_first = frame[0];
    return (net_rx_kind_t)0;
}

static void power_on(void)
{
    memset(r, 0, sizeof r);
    memset(eri, 0, sizeof eri);
    xid = 0x541;
    tx_at = rx_at = 0;
    stuck_reset = stuck_eri_read = stuck_eri_write = reset_seen = gate_seen = enabled_without_rings = 0;
    put(0xd3, 0x80, 1);         /* the management firmware owns the chip */
    put(0x56, 0x01, 1); put(0x53, 0x80, 1);
    if (mac_in_eri) { eri[0xe0 / 4] = 0x7ed35ed8U; eri[0xe4 / 4] = 0xe324U; }
    else { put(0, 0x7ed35ed8U, 4); put(4, 0xe324U, 4); }
}

int main(void)
{
    static const uint8_t want[6] = {0xd8, 0x5e, 0xd3, 0x7e, 0x24, 0xe3};
    const struct pci_device card = {.vendor = 0x10ec, .device = 0x8168};
    static net_iface_t iface;
    uint8_t mac[6], frame[1514];
    for (unsigned i = 0; i < sizeof frame; ++i) frame[i] = (uint8_t)(i * 7U + 1U);

    /* Another chip with the same PCI id is left alone. */
    power_on(); xid = 0x4c0;
    CHECK(rtl8168_init(&card, mac) == -3 && !reset_seen && !gate_seen);
    CHECK(!rtl8168_driver.link_up() && rtl8168_driver.transmit(0, frame, 60) == -1);
    power_on(); stuck_reset = 1;
    CHECK(rtl8168_init(&card, mac) == -4);
    power_on(); put(0, 0, 4); put(4, 0, 4);
    CHECK(rtl8168_init(&card, mac) == -5);

    /* Negative control: stuck ERI read times out without hanging or clobbering
     * ERI registers (fails MAC read when MAC is only in ERI; falls back to MMIO
     * MAC and skips blind eri_change writes when MMIO MAC is present). */
    mac_in_eri = 1;
    power_on();
    stuck_eri_read = 1;
    waited = 0;
    CHECK(rtl8168_init(&card, mac) == -5 && waited >= 40 && waited <= 100);

    mac_in_eri = 0;
    power_on();
    eri[0xdc / 4] = 0x12345678U;
    eri[0x1a8 / 4] = 0x11223344U;
    stuck_eri_read = 1;
    waited = 0;
    CHECK(rtl8168_init(&card, mac) == 0 && !memcmp(mac, want, 6) && waited >= 40);
    CHECK(eri[0xdc / 4] == 0x12345678U && eri[0x1a8 / 4] == 0x11223344U);

    /* Negative control: stuck ERI write times out cleanly without hanging. */
    mac_in_eri = 0;
    power_on();
    stuck_eri_write = 1;
    waited = 0;
    CHECK(rtl8168_init(&card, mac) == 0 && !memcmp(mac, want, 6) && waited >= 20);
    CHECK(eri[0xc8 / 4] == 0U);

    for (mac_in_eri = 0; mac_in_eri < 2; ++mac_in_eri) {
        power_on();
        CHECK(rtl8168_init(&card, mac) == 0 && !memcmp(mac, want, 6) && !memcmp(r, want, 6));
        CHECK(reset_seen == 1 && gate_seen && !(get(0xf0, 4) & 1U << 19));
        CHECK(!enabled_without_rings && (r[0x37] & 0x0cU) == 0x0cU && r[0x50] == 0);
        CHECK(!(r[0xd3] & 0x80U) && !(r[0x56] & 1U) && !(r[0x53] & 0x80U));
        CHECK((get(0x44, 4) & 0x3fU) == 0x0aU && get(0x3c, 2) == 0);
        CHECK((mac_ocp[0xe8de / 2] & 0xc000U) == 0x8000U && phy_ocp[0xa400 / 2] == 0x1200U);
        CHECK(eri[0xc8 / 4] == 0x00080002U && (eri[0xdc / 4] & 0x1dU) == 0x1dU);
    }
    CHECK(!rtl8168_driver.link_up());
    put(0x6c, 0x12, 1);
    CHECK(rtl8168_driver.link_up());

    /* Three times round the transmit ring, short frames padded with zeros. */
    for (unsigned i = 0; i < 48; ++i) {
        const unsigned n = i % 3 == 0 ? 42U : i % 3 == 1 ? 60U : 1514U;
        CHECK(rtl8168_driver.transmit(0, frame, n) == 0 && sent_count == i + 1U);
        CHECK(sent_length == (n < 60U ? 60U : n) && !memcmp(sent, frame, n));
        for (unsigned k = n; k < 60U; ++k) CHECK(sent[k] == 0);
    }
    CHECK(rtl8168_driver.transmit(0, frame, 1515) == -1);
    /* A chip that stops sending: the ring fills, then calls fail in time. */
    put(0x37, 0x08, 1);
    for (unsigned i = 0; i < 16; ++i) CHECK(rtl8168_driver.transmit(0, frame, 60) == 0);
    waited = 0;
    CHECK(rtl8168_driver.transmit(0, frame, 60) == -2 && waited > 0 && waited <= 100);
    put(0x37, 0x0c, 1);

    /* Receive: in order, round the ring, and a full ring drained at once. */
    CHECK(rtl8168_driver.poll(&iface) == 0);
    for (unsigned i = 0; i < 100; ++i) {
        frame[0] = (uint8_t)i;
        CHECK(receive(frame, 60U + i, 0x30000000U));
        CHECK(rtl8168_driver.poll(&iface) == 1 && got_count == i + 1U);
        CHECK(got_length == 60U + i && got_first == (uint8_t)i);
    }
    unsigned filled = 0;
    while (receive(frame, 1514, 0x30000000U)) ++filled;
    CHECK(filled == 32 && rtl8168_driver.poll(&iface) == 32 && got_count == 132 && got_length == 1514);
    /* Errors, pieces and impossible lengths are dropped and their buffers
     * given back. */
    CHECK(receive(frame, 60, 0x30200000U) && receive(frame, 60, 0x20000000U) && receive(frame, 0, 0x30000000U));
    CHECK(rtl8168_driver.poll(&iface) == 3 && got_count == 132 && iface.rx_dropped == 3);
    CHECK(receive(frame, 60, 0x30000000U) && rtl8168_driver.poll(&iface) == 1 && got_count == 133);
    printf("rtl8168-test: %s\n", failures ? "FAILED" : "passed");
    return failures != 0;
}
