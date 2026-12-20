/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/* Intel 82540EM, polled, legacy descriptors (8254x developer's manual). */
#include "e1000.h"

#include "hw_io.h"
#include "memory.h"

#define E1000_VA 0xffff800106000000UL
#define E1000_MMIO_PAGES 32U

#define REG_CTRL 0x0000U
#define REG_STATUS 0x0008U
#define REG_EERD 0x0014U
#define REG_ICR 0x00c0U
#define REG_IMC 0x00d8U
#define REG_RCTL 0x0100U
#define REG_TCTL 0x0400U
#define REG_TIPG 0x0410U
#define REG_RDBAL 0x2800U
#define REG_RDBAH 0x2804U
#define REG_RDLEN 0x2808U
#define REG_RDH 0x2810U
#define REG_RDT 0x2818U
#define REG_TDBAL 0x3800U
#define REG_TDBAH 0x3804U
#define REG_TDLEN 0x3808U
#define REG_TDH 0x3810U
#define REG_TDT 0x3818U
#define REG_MTA 0x5200U
#define REG_RAL0 0x5400U
#define REG_RAH0 0x5404U

#define CTRL_ASDE (1U << 5)
#define CTRL_SLU (1U << 6)
#define CTRL_RST (1U << 26)
#define STATUS_LU (1U << 1)
#define EERD_START 1U
#define EERD_DONE (1U << 4)
#define RAH_AV (1U << 31)
#define RCTL_EN (1U << 1)
#define RCTL_BAM (1U << 15)
#define RCTL_SECRC (1U << 26)
#define TCTL_EN (1U << 1)
#define TCTL_PSP (1U << 3)
#define TCTL_CT (0x10U << 4)
#define TCTL_COLD (0x40U << 12)
#define TIPG_DEFAULT (10U | (8U << 10) | (6U << 20))

#define RX_DD 0x01U
#define RX_EOP 0x02U
#define TX_CMD_EOP 0x01U
#define TX_CMD_IFCS 0x02U
#define TX_CMD_RS 0x08U
#define TX_DD 0x01U

#define RX_COUNT 32U
#define TX_COUNT 8U
#define SPIN_LIMIT 1000000U

typedef struct {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t status;
    uint8_t errors;
    uint16_t special;
} e1000_rx_desc_t;

typedef struct {
    uint64_t addr;
    uint16_t length;
    uint8_t cso;
    uint8_t cmd;
    uint8_t status;
    uint8_t css;
    uint16_t special;
} e1000_tx_desc_t;

_Static_assert(sizeof(e1000_rx_desc_t) == 16U, "e1000 rx descriptor");
_Static_assert(sizeof(e1000_tx_desc_t) == 16U, "e1000 tx descriptor");

static volatile uint32_t *regs;
static net_ring_buf_t rx_ring;
static net_ring_buf_t tx_ring;

static uint32_t rd(uint32_t off)
{
    return regs[off / 4U];
}

static void wr(uint32_t off, uint32_t v)
{
    regs[off / 4U] = v;
}

static uint16_t eeprom_read(uint8_t word)
{
    wr(REG_EERD, ((uint32_t)word << 8) | EERD_START);
    for (uint32_t i = 0; i < SPIN_LIMIT; ++i) {
        const uint32_t v = rd(REG_EERD);
        if (v & EERD_DONE)
            return (uint16_t)(v >> 16);
    }
    return 0xffffU;
}

static bool ring_alloc(net_ring_buf_t *ring, uint16_t count, uint32_t buffer_order)
{
    ring->desc_phys = dma_alloc_pages(0U);
    ring->buffers_phys = dma_alloc_pages(buffer_order);
    if (!ring->desc_phys || !ring->buffers_phys)
        return false;
    ring->desc = (volatile void *)(usize)ring->desc_phys;
    ring->buffers = (uint8_t *)(usize)ring->buffers_phys;
    ring->count = count;
    ring->next = 0U;
    ring->in_flight = 0U;
    return true;
}

int e1000_init(const struct pci_device *d, uint8_t mac[NET_MAC_LEN])
{
    uint64_t bar = 0;
    if (!d || !mac || pci_bar_mmio(d, 0U, &bar) ||
        pci_enable_device(pci_cfg_read32, pci_cfg_write32, 0, d))
        return -1;
    if (map_mmio_pages_4k(bar & ~0xfffUL, E1000_VA, E1000_MMIO_PAGES))
        return -2;
    regs = (volatile uint32_t *)(usize)(E1000_VA + (bar & 0xfffU));

    wr(REG_IMC, 0xffffffffU);
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_RST);
    for (uint32_t i = 0; i < 1000U; ++i)
        hw_io_delay();
    for (uint32_t i = 0; i < SPIN_LIMIT && (rd(REG_CTRL) & CTRL_RST); ++i) {
    }
    if (rd(REG_CTRL) & CTRL_RST)
        return -3;
    wr(REG_IMC, 0xffffffffU);
    (void)rd(REG_ICR);
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_SLU | CTRL_ASDE);

    uint32_t ral = rd(REG_RAL0), rah = rd(REG_RAH0);
    if (!(rah & RAH_AV) || (ral == 0U && (rah & 0xffffU) == 0U)) {
        const uint16_t w0 = eeprom_read(0), w1 = eeprom_read(1), w2 = eeprom_read(2);
        ral = (uint32_t)w0 | ((uint32_t)w1 << 16);
        rah = (uint32_t)w2;
    }
    for (unsigned i = 0; i < 4U; ++i)
        mac[i] = (uint8_t)(ral >> (i * 8U));
    mac[4] = (uint8_t)rah;
    mac[5] = (uint8_t)(rah >> 8);
    if ((mac[0] & 1U) || (ral == 0U && (rah & 0xffffU) == 0U))
        return -4;
    wr(REG_RAL0, ral);
    wr(REG_RAH0, (rah & 0xffffU) | RAH_AV);
    for (uint32_t i = 0; i < 128U; ++i)
        wr(REG_MTA + i * 4U, 0U);

    if (!ring_alloc(&rx_ring, RX_COUNT, 4U) || !ring_alloc(&tx_ring, TX_COUNT, 2U))
        return -5;
    volatile e1000_rx_desc_t *rx = (volatile e1000_rx_desc_t *)rx_ring.desc;
    for (uint32_t i = 0; i < RX_COUNT; ++i) {
        rx[i].addr = rx_ring.buffers_phys + (uint64_t)i * NET_RING_BUFFER_BYTES;
        rx[i].status = 0U;
    }
    volatile e1000_tx_desc_t *tx = (volatile e1000_tx_desc_t *)tx_ring.desc;
    for (uint32_t i = 0; i < TX_COUNT; ++i) {
        tx[i].addr = tx_ring.buffers_phys + (uint64_t)i * NET_RING_BUFFER_BYTES;
        tx[i].status = TX_DD;
    }
    hw_barrier();

    wr(REG_RDBAL, (uint32_t)rx_ring.desc_phys);
    wr(REG_RDBAH, (uint32_t)(rx_ring.desc_phys >> 32));
    wr(REG_RDLEN, RX_COUNT * (uint32_t)sizeof(e1000_rx_desc_t));
    wr(REG_RDH, 0U);
    wr(REG_RDT, RX_COUNT - 1U);
    wr(REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);

    wr(REG_TDBAL, (uint32_t)tx_ring.desc_phys);
    wr(REG_TDBAH, (uint32_t)(tx_ring.desc_phys >> 32));
    wr(REG_TDLEN, TX_COUNT * (uint32_t)sizeof(e1000_tx_desc_t));
    wr(REG_TDH, 0U);
    wr(REG_TDT, 0U);
    wr(REG_TIPG, TIPG_DEFAULT);
    wr(REG_TCTL, TCTL_EN | TCTL_PSP | TCTL_CT | TCTL_COLD);
    return 0;
}

static int e1000_poll(net_iface_t *iface)
{
    if (!regs)
        return 0;
    volatile e1000_rx_desc_t *rx = (volatile e1000_rx_desc_t *)rx_ring.desc;
    int frames = 0;
    for (uint32_t budget = RX_COUNT; budget; --budget) {
        volatile e1000_rx_desc_t *dsc = &rx[rx_ring.next];
        if (!(dsc->status & RX_DD))
            break;
        hw_barrier();
        if ((dsc->status & RX_EOP) && dsc->errors == 0U && dsc->length <= NET_FRAME_MAX)
            (void)net_input(iface,
                            rx_ring.buffers + (uint32_t)rx_ring.next * NET_RING_BUFFER_BYTES,
                            dsc->length);
        else
            ++iface->rx_dropped;
        dsc->status = 0U;
        hw_barrier();
        wr(REG_RDT, rx_ring.next);
        rx_ring.next = (uint16_t)((rx_ring.next + 1U) % RX_COUNT);
        ++frames;
    }
    return frames;
}

static int e1000_transmit(void *ctx, const uint8_t *frame, size_t len)
{
    (void)ctx;
    if (!regs || !frame || len > NET_FRAME_MAX)
        return -1;
    volatile e1000_tx_desc_t *dsc =
        &((volatile e1000_tx_desc_t *)tx_ring.desc)[tx_ring.next];
    for (uint32_t i = 0; i < SPIN_LIMIT && !(dsc->status & TX_DD); ++i) {
    }
    if (!(dsc->status & TX_DD))
        return -2;
    uint8_t *buf = tx_ring.buffers + (uint32_t)tx_ring.next * NET_RING_BUFFER_BYTES;
    for (size_t i = 0; i < len; ++i)
        buf[i] = frame[i];
    dsc->length = (uint16_t)len;
    dsc->cso = 0U;
    dsc->css = 0U;
    dsc->special = 0U;
    dsc->cmd = TX_CMD_EOP | TX_CMD_IFCS | TX_CMD_RS;
    dsc->status = 0U;
    hw_barrier();
    tx_ring.next = (uint16_t)((tx_ring.next + 1U) % TX_COUNT);
    wr(REG_TDT, tx_ring.next);
    return 0;
}

static bool e1000_link_up(void)
{
    return regs && (rd(REG_STATUS) & STATUS_LU);
}

const net_driver_t e1000_driver = {"e1000", e1000_poll, e1000_transmit, e1000_link_up};
