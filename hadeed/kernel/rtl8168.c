/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/* Realtek RTL8168H gigabit Ethernet, polled. Realtek publishes no manual for
 * this chip; register numbers, the order of the start sequence and the values
 * whose meaning is unknown are facts taken from the Linux r8169 driver. */
#include "rtl8168.h"

#include "delay.h"
#include "hw_io.h"
#include "memory.h"
#include "virtual_map.h"

#define RTL_MMIO_PAGES 1U
#define RTL_MMIO_BAR 2U

#define REG_MAC 0x00U
#define REG_MULTICAST 0x08U
#define REG_TX_RING 0x20U
#define REG_COMMAND 0x37U
#define REG_TX_POLL 0x38U
#define REG_INTERRUPT_MASK 0x3cU
#define REG_INTERRUPT_STATUS 0x3eU
#define REG_TX_CONFIG 0x40U
#define REG_RX_CONFIG 0x44U
#define REG_LOCK 0x50U
#define REG_CONFIG2 0x53U
#define REG_CONFIG5 0x56U
#define REG_PHY_STATUS 0x6cU
#define REG_PLL 0x6fU
#define REG_ERI_DATA 0x70U
#define REG_ERI_ADDRESS 0x74U
#define REG_MAC_OCP 0xb0U
#define REG_PHY_OCP 0xb8U
#define REG_DLLPR 0xd0U
#define REG_MCU 0xd3U
#define REG_RX_MAX 0xdaU
#define REG_CPLUS 0xe0U
#define REG_MITIGATE 0xe2U
#define REG_RX_RING 0xe4U
#define REG_TX_MAX 0xecU
#define REG_MISC 0xf0U
#define REG_MISC_1 0xf2U

#define COMMAND_TX 0x04U
#define COMMAND_RX 0x08U
#define COMMAND_RESET 0x10U
#define TX_POLL_NORMAL 0x40U
#define LOCK_OPEN 0xc0U
#define LOCK_CLOSED 0x00U
#define CONFIG2_CLKREQ 0x80U
#define CONFIG5_ASPM 0x01U
#define PLL_ON 0xc0U
#define PHY_LINK 0x02U
#define DLLPR_PFM_AND_10M_SAVE 0xc0U
#define MISC1_PFM_D3COLD 0x40U
#define MCU_LINK_LIST_READY 0x02U
#define MCU_FIFOS_EMPTY 0x30U
#define MCU_OUT_OF_BAND 0x80U
#define MISC_RX_GATED (1U << 19)
#define CPLUS_KEEP 0x2003U
#define TX_MAX_UNITS 0x27U
#define TX_FIFO_AUTO (1U << 7)
#define TX_FIFO_EMPTY (1U << 11)
#define TX_CONFIG ((3U << 24) | (7U << 8) | TX_FIFO_AUTO)
#define RX_ACCEPT_MINE 0x02U
#define RX_ACCEPT_BROADCAST 0x08U
#define RX_CONFIG ((1U << 15) | (1U << 14) | (1U << 11) | (7U << 8))

/* The chip version sits in TX_CONFIG. */
#define XID(tx_config) (((tx_config) >> 20) & 0x7cfU)
#define XID_8168H 0x541U

#define FLAG_BUSY 0x80000000U
#define ERI_ALL_BYTES (0xfU << 12)
#define ERI_LOW_BYTE (0x1U << 12)
#define ERI_LOW_WORD (0x3U << 12)
#define ERI_MAC_LOW 0xe0U
#define ERI_MAC_HIGH 0xe4U

/* Standard PHY registers appear at this OCP base, two bytes apart. */
#define PHY_BASE 0xa400U
#define PHY_CONTROL 0U
#define PHY_CONTROL_NEGOTIATE 0x1200U /* enable and restart */

#define OWNED_BY_CHIP 0x80000000U
#define END_OF_RING 0x40000000U
#define FIRST_PART 0x20000000U
#define LAST_PART 0x10000000U
#define RX_ERROR 0x00200000U
#define LENGTH_MASK 0x3fffU
#define FCS_BYTES 4U

#define RX_COUNT 32U
#define TX_COUNT 16U
#define FRAME_MIN 60U
#define RX_FRAME_LIMIT 1536U
#define WAIT_MS 20U

typedef struct {
    uint32_t status;
    uint32_t extra;
    uint64_t address;
} rtl_desc_t;
_Static_assert(sizeof(rtl_desc_t) == 16U, "rtl8168 descriptor");
_Static_assert(RX_FRAME_LIMIT <= NET_RING_BUFFER_BYTES, "a frame fits its buffer");

#ifdef HADEED_HOST_TEST
/* tests/rtl8168_test.c models the chip behind these. */
extern uint32_t rtl_test_read(uint32_t off, unsigned bytes);
extern void rtl_test_write(uint32_t off, uint32_t v, unsigned bytes);
static uint8_t rd8(uint32_t off) { return (uint8_t)rtl_test_read(off, 1U); }
static uint16_t rd16(uint32_t off) { return (uint16_t)rtl_test_read(off, 2U); }
static uint32_t rd32(uint32_t off) { return rtl_test_read(off, 4U); }
static void wr8(uint32_t off, uint8_t v) { rtl_test_write(off, v, 1U); }
static void wr16(uint32_t off, uint16_t v) { rtl_test_write(off, v, 2U); }
static void wr32(uint32_t off, uint32_t v) { rtl_test_write(off, v, 4U); }
#else
#define AT(type, off) (*(volatile type *)(regs + (off)))
static volatile uint8_t *regs;
static uint8_t rd8(uint32_t off) { return AT(uint8_t, off); }
static uint16_t rd16(uint32_t off) { return AT(uint16_t, off); }
static uint32_t rd32(uint32_t off) { return AT(uint32_t, off); }
static void wr8(uint32_t off, uint8_t v) { AT(uint8_t, off) = v; }
static void wr16(uint32_t off, uint16_t v) { AT(uint16_t, off) = v; }
static void wr32(uint32_t off, uint32_t v) { AT(uint32_t, off) = v; }
#endif

static net_ring_buf_t rx_ring;
static net_ring_buf_t tx_ring;
static bool running;

/* Waits, up to WAIT_MS, for the bits of a register to read as value. */
static bool wait32(uint32_t off, uint32_t bits, uint32_t value)
{
    for (uint32_t ms = 0; ms < WAIT_MS; ++ms) {
        if ((rd32(off) & bits) == value) return true;
        delay_ms(1U);
    }
    return (rd32(off) & bits) == value;
}

static bool wait8(uint32_t off, uint8_t bits, uint8_t value)
{
    for (uint32_t ms = 0; ms < WAIT_MS; ++ms) {
        if ((rd8(off) & bits) == value) return true;
        delay_ms(1U);
    }
    return (rd8(off) & bits) == value;
}

/* ---- the chip's three indirect register spaces */

static bool eri_write(uint32_t address, uint32_t bytes, uint32_t v)
{
    wr32(REG_ERI_DATA, v);
    wr32(REG_ERI_ADDRESS, FLAG_BUSY | bytes | address);
    return wait32(REG_ERI_ADDRESS, FLAG_BUSY, 0U);
}

static bool eri_read_checked(uint32_t address, uint32_t *out)
{
    wr32(REG_ERI_ADDRESS, ERI_ALL_BYTES | address);
    if (!wait32(REG_ERI_ADDRESS, FLAG_BUSY, FLAG_BUSY)) {
        return false;
    }
    if (out) *out = rd32(REG_ERI_DATA);
    return true;
}

static uint32_t eri_read(uint32_t address)
{
    uint32_t v = 0xffffffffU;
    (void)eri_read_checked(address, &v);
    return v;
}

static void eri_change(uint32_t address, uint32_t clear, uint32_t set)
{
    uint32_t v = 0U;
    if (!eri_read_checked(address, &v)) {
        return;
    }
    (void)eri_write(address, ERI_ALL_BYTES, (v & ~clear) | set);
}

static void mac_ocp_write(uint32_t reg, uint32_t v)
{
    wr32(REG_MAC_OCP, FLAG_BUSY | reg << 15 | v);
}

static void mac_ocp_change(uint32_t reg, uint32_t clear, uint32_t set)
{
    wr32(REG_MAC_OCP, reg << 15);
    mac_ocp_write(reg, ((rd32(REG_MAC_OCP) & 0xffffU) & ~clear) | set);
}

static void phy_write(uint32_t reg, uint32_t v)
{
    wr32(REG_PHY_OCP, FLAG_BUSY | (PHY_BASE + reg * 2U) << 15 | v);
    (void)wait32(REG_PHY_OCP, FLAG_BUSY, 0U);
}

/* ---- start */

/* Takes the chip out of the mode where its own management firmware owns the
 * FIFOs, with the receiver gated off meanwhile. */
static void leave_out_of_band(void)
{
    wr32(REG_MISC, rd32(REG_MISC) | MISC_RX_GATED);
    delay_ms(2U);
    (void)wait32(REG_TX_CONFIG, TX_FIFO_EMPTY, TX_FIFO_EMPTY);
    (void)wait8(REG_MCU, MCU_FIFOS_EMPTY, MCU_FIFOS_EMPTY);
    wr8(REG_COMMAND, (uint8_t)(rd8(REG_COMMAND) & ~(COMMAND_TX | COMMAND_RX)));
    delay_ms(1U);
    wr8(REG_MCU, (uint8_t)(rd8(REG_MCU) & ~MCU_OUT_OF_BAND));
    mac_ocp_change(0xe8deU, 1U << 14, 0U);
    (void)wait8(REG_MCU, MCU_LINK_LIST_READY, MCU_LINK_LIST_READY);
    mac_ocp_change(0xe8deU, 0U, 1U << 15);
    (void)wait8(REG_MCU, MCU_LINK_LIST_READY, MCU_LINK_LIST_READY);
}

/* Values from the reference driver for this chip version. */
static void tune(void)
{
    eri_write(0xc8U, ERI_ALL_BYTES, 0x00080002U); /* receive FIFO */
    eri_write(0xe8U, ERI_ALL_BYTES, 0x00100006U); /* transmit FIFO */
    eri_write(0xccU, ERI_LOW_BYTE, 0x38U);        /* pause thresholds */
    eri_write(0xd0U, ERI_LOW_BYTE, 0x48U);
    eri_change(0xdcU, 1U, 0U);                    /* packet filter reset */
    eri_change(0xdcU, 0U, 1U);
    eri_change(0xdcU, 0U, 0x1cU);
    eri_write(0x5f0U, ERI_LOW_WORD, 0x4f87U);
    wr32(REG_MISC, rd32(REG_MISC) & ~MISC_RX_GATED);
    eri_write(0xc0U, ERI_LOW_WORD, 0U);
    eri_write(0xb8U, ERI_LOW_WORD, 0U);
    wr8(REG_DLLPR, (uint8_t)(rd8(REG_DLLPR) & ~DLLPR_PFM_AND_10M_SAVE));
    wr8(REG_MISC_1, (uint8_t)(rd8(REG_MISC_1) & ~MISC1_PFM_D3COLD));
    eri_change(0x1b0U, 1U << 12, 0U);
    mac_ocp_change(0xe056U, 0x00f0U, 0U);
    mac_ocp_change(0xe052U, 0x6000U, 0x8008U);
    mac_ocp_change(0xe0d6U, 0x01ffU, 0x017fU);
    mac_ocp_change(0xd420U, 0x0fffU, 0x047fU);
    mac_ocp_write(0xe63eU, 1U);
    mac_ocp_write(0xe63eU, 0U);
    mac_ocp_write(0xc094U, 0U);
    mac_ocp_write(0xc09eU, 0U);
}

static bool usable_mac(const uint8_t *mac)
{
    unsigned any = 0;
    for (unsigned i = 0; i < NET_MAC_LEN; ++i) any |= mac[i];
    return any && !(mac[0] & 1U);
}

static bool read_mac(uint8_t *mac)
{
    uint32_t low = eri_read(ERI_MAC_LOW), high = eri_read(ERI_MAC_HIGH);
    for (unsigned source = 0; source < 2U; ++source) {
        for (unsigned i = 0; i < 4U; ++i) mac[i] = (uint8_t)(low >> (8U * i));
        mac[4] = (uint8_t)high;
        mac[5] = (uint8_t)(high >> 8);
        if (usable_mac(mac)) return true;
        low = rd32(REG_MAC);
        high = rd32(REG_MAC + 4U);
    }
    return false;
}

static bool ring_alloc(net_ring_buf_t *ring, uint16_t count, uint32_t buffer_order)
{
    if (!ring->desc_phys) ring->desc_phys = dma_alloc_pages(0U);
    if (!ring->buffers_phys) ring->buffers_phys = dma_alloc_pages(buffer_order);
    if (!ring->desc_phys || !ring->buffers_phys) return false;
    ring->desc = (volatile void *)(uintptr_t)ring->desc_phys;
    ring->buffers = (uint8_t *)(uintptr_t)ring->buffers_phys;
    ring->count = count;
    ring->next = 0U;
    volatile rtl_desc_t *d = ring->desc;
    for (uint32_t i = 0; i < count; ++i) {
        d[i].address = ring->buffers_phys + (uint64_t)i * NET_RING_BUFFER_BYTES;
        d[i].extra = 0U;
        d[i].status = i + 1U == count ? END_OF_RING : 0U;
    }
    return true;
}

static void give_receive_buffer(volatile rtl_desc_t *d)
{
    const uint32_t end = d->status & END_OF_RING;
    d->extra = 0U;
    hw_barrier();
    d->status = OWNED_BY_CHIP | end | NET_RING_BUFFER_BYTES;
}

static void write_ring(uint32_t off, uint64_t phys)
{
    wr32(off + 4U, (uint32_t)(phys >> 32));
    wr32(off, (uint32_t)phys);
}

int rtl8168_init(const struct pci_device *d, uint8_t mac[NET_MAC_LEN])
{
    uint64_t bar = 0;
    if (!d || !mac || pci_bar_mmio(d, RTL_MMIO_BAR, &bar) ||
        pci_enable_device(pci_cfg_read32, pci_cfg_write32, 0, d))
        return -1;
    if (map_mmio_pages_4k(bar & ~0xfffUL, RTL_VA, RTL_MMIO_PAGES)) return -2;
#ifndef HADEED_HOST_TEST
    regs = (volatile uint8_t *)(uintptr_t)(RTL_VA + (bar & 0xfffU));
#endif
    if (XID(rd32(REG_TX_CONFIG)) != XID_8168H) return -3;

    wr16(REG_INTERRUPT_MASK, 0U);
    leave_out_of_band();
    wr8(REG_COMMAND, COMMAND_RESET);
    if (!wait8(REG_COMMAND, COMMAND_RESET, 0U)) return -4;
    wr16(REG_INTERRUPT_STATUS, 0xffffU);
    if (!read_mac(mac)) return -5;
    if (!ring_alloc(&rx_ring, RX_COUNT, 4U) || !ring_alloc(&tx_ring, TX_COUNT, 3U)) return -6;
    for (uint32_t i = 0; i < RX_COUNT; ++i)
        give_receive_buffer((volatile rtl_desc_t *)rx_ring.desc + i);

    /* An earlier system may have left the PHY powered down. */
    wr8(REG_PLL, rd8(REG_PLL) | PLL_ON);
    eri_change(0x1a8U, 0U, 0xfc000000U);
    phy_write(PHY_CONTROL, PHY_CONTROL_NEGOTIATE);

    wr8(REG_LOCK, LOCK_OPEN);
    /* PCIe link power saving stays off: with it some boards lose the card. */
    wr8(REG_CONFIG5, (uint8_t)(rd8(REG_CONFIG5) & ~CONFIG5_ASPM));
    wr8(REG_CONFIG2, (uint8_t)(rd8(REG_CONFIG2) & ~CONFIG2_CLKREQ));
    wr32(REG_MAC + 4U, (uint32_t)mac[4] | (uint32_t)mac[5] << 8);
    wr32(REG_MAC, (uint32_t)mac[0] | (uint32_t)mac[1] << 8 | (uint32_t)mac[2] << 16 |
                      (uint32_t)mac[3] << 24);
    wr16(REG_CPLUS, rd16(REG_CPLUS) & CPLUS_KEEP); /* no checksum or VLAN offload */
    wr8(REG_TX_MAX, TX_MAX_UNITS);
    tune();
    wr16(REG_MITIGATE, 0U);
    wr16(REG_RX_MAX, RX_FRAME_LIMIT);
    hw_barrier();
    write_ring(REG_TX_RING, tx_ring.desc_phys);
    write_ring(REG_RX_RING, rx_ring.desc_phys);
    wr8(REG_LOCK, LOCK_CLOSED);
    (void)rd8(REG_COMMAND); /* the writes above reach the chip first */

    wr8(REG_COMMAND, COMMAND_TX | COMMAND_RX);
    wr32(REG_RX_CONFIG, RX_CONFIG);
    wr32(REG_TX_CONFIG, TX_CONFIG);
    wr32(REG_MULTICAST + 4U, 0U);
    wr32(REG_MULTICAST, 0U);
    wr32(REG_RX_CONFIG, RX_CONFIG | RX_ACCEPT_BROADCAST | RX_ACCEPT_MINE);
    running = true;
    return 0;
}

/* ---- traffic */

static int rtl8168_poll(net_iface_t *iface)
{
    if (!running) return 0;
    volatile rtl_desc_t *ring = rx_ring.desc;
    int frames = 0;
    for (; frames < (int)RX_COUNT; ++frames) {
        volatile rtl_desc_t *d = &ring[rx_ring.next];
        const uint32_t status = d->status;
        if (status & OWNED_BY_CHIP) break;
        hw_barrier();
        const uint32_t whole = FIRST_PART | LAST_PART, length = status & LENGTH_MASK;
        if ((status & whole) == whole && !(status & RX_ERROR) && length > FCS_BYTES &&
            length - FCS_BYTES <= NET_FRAME_MAX)
            (void)net_input(iface, rx_ring.buffers + (uint32_t)rx_ring.next * NET_RING_BUFFER_BYTES,
                            length - FCS_BYTES);
        else
            ++iface->rx_dropped;
        give_receive_buffer(d);
        rx_ring.next = (uint16_t)((rx_ring.next + 1U) % RX_COUNT);
    }
    return frames;
}

static int rtl8168_transmit(void *ctx, const uint8_t *frame, size_t length)
{
    (void)ctx;
    if (!running || !frame || length > NET_FRAME_MAX) return -1;
    volatile rtl_desc_t *d = (volatile rtl_desc_t *)tx_ring.desc + tx_ring.next;
    for (uint32_t ms = 0; (d->status & OWNED_BY_CHIP) && ms < WAIT_MS; ++ms) delay_ms(1U);
    if (d->status & OWNED_BY_CHIP) return -2;
    uint8_t *buffer = tx_ring.buffers + (uint32_t)tx_ring.next * NET_RING_BUFFER_BYTES;
    size_t n = 0;
    for (; n < length; ++n) buffer[n] = frame[n];
    for (; n < FRAME_MIN; ++n) buffer[n] = 0U;
    d->extra = 0U;
    hw_barrier();
    d->status = OWNED_BY_CHIP | (d->status & END_OF_RING) | FIRST_PART | LAST_PART | (uint32_t)n;
    hw_barrier();
    tx_ring.next = (uint16_t)((tx_ring.next + 1U) % TX_COUNT);
    wr8(REG_TX_POLL, TX_POLL_NORMAL);
    return 0;
}

static bool rtl8168_link_up(void)
{
    return running && (rd8(REG_PHY_STATUS) & PHY_LINK);
}

const net_driver_t rtl8168_driver = {"rtl8168", rtl8168_poll, rtl8168_transmit, rtl8168_link_up};
