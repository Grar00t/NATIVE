/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/* VirtIO 1.0 legacy interface (section 4.1.4.8) for the network device. */
#include "virtio_net.h"

#include "hw_io.h"
#include "memory.h"
#include "virtio_pci.h"

#define VIO_DEVICE_FEATURES 0x00U
#define VIO_GUEST_FEATURES 0x04U
#define VIO_QUEUE_PFN 0x08U
#define VIO_QUEUE_SIZE 0x0cU
#define VIO_QUEUE_SELECT 0x0eU
#define VIO_QUEUE_NOTIFY 0x10U
#define VIO_DEVICE_STATUS 0x12U
#define VIO_NET_MAC 0x14U
#define VIO_NET_STATUS 0x1aU

#define STATUS_ACKNOWLEDGE 1U
#define STATUS_DRIVER 2U
#define STATUS_DRIVER_OK 4U
#define STATUS_FAILED 0x80U

#define NET_F_MAC (1U << 5)
#define NET_F_STATUS (1U << 16)
#define NET_S_LINK_UP 1U

#define VRING_DESC_F_WRITE 2U
#define VRING_ALIGN 4096U
#define VRING_MAX 256U
#define RX_QUEUE 0U
#define TX_QUEUE 1U
#define RX_BUFFERS 32U
#define TX_BUFFERS 16U
#define NET_HDR_LEN 10U

typedef struct {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} vring_desc_t;

typedef struct {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
} vring_avail_t;

typedef struct {
    uint32_t id;
    uint32_t len;
} vring_used_elem_t;

typedef struct {
    uint16_t flags;
    uint16_t idx;
    vring_used_elem_t ring[];
} vring_used_t;

typedef struct {
    net_ring_buf_t ring;
    volatile vring_desc_t *desc;
    volatile vring_avail_t *avail;
    volatile vring_used_t *used;
    uint16_t size;
    uint16_t last_used;
} virtqueue_t;

_Static_assert(sizeof(vring_desc_t) == 16U, "virtq descriptor");

static uint16_t io_base;
static bool has_status;
static virtqueue_t rxq;
static virtqueue_t txq;

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1U) & ~(a - 1U);
}

static int queue_setup(virtqueue_t *q, uint16_t index, uint16_t buffers,
                       uint32_t buffer_order)
{
    hw_outw((uint16_t)(io_base + VIO_QUEUE_SELECT), index);
    const uint16_t size = hw_inw((uint16_t)(io_base + VIO_QUEUE_SIZE));
    if (size == 0U || size > VRING_MAX || (size & (size - 1U)) || size < buffers)
        return -1;
    const uint32_t avail_off = 16U * size;
    const uint32_t used_off = align_up(avail_off + 6U + 2U * size, VRING_ALIGN);
    const uint32_t total = used_off + align_up(6U + 8U * size, VRING_ALIGN);
    uint32_t order = 0;
    while ((4096U << order) < total)
        ++order;
    const uint64_t phys = dma_alloc_pages(order);
    q->ring.buffers_phys = dma_alloc_pages(buffer_order);
    if (!phys || !q->ring.buffers_phys || phys >= (1ULL << 44))
        return -2;
    q->ring.desc_phys = phys;
    q->ring.desc = (volatile void *)(usize)phys;
    q->ring.buffers = (uint8_t *)(usize)q->ring.buffers_phys;
    q->ring.count = buffers;
    q->ring.next = 0U;
    q->ring.in_flight = 0U;
    q->desc = (volatile vring_desc_t *)(usize)phys;
    q->avail = (volatile vring_avail_t *)(usize)(phys + avail_off);
    q->used = (volatile vring_used_t *)(usize)(phys + used_off);
    q->size = size;
    q->last_used = 0U;
    for (uint16_t i = 0; i < buffers; ++i) {
        q->desc[i].addr = q->ring.buffers_phys + (uint64_t)i * NET_RING_BUFFER_BYTES;
        q->desc[i].len = NET_RING_BUFFER_BYTES;
        q->desc[i].flags = 0U;
        q->desc[i].next = 0U;
    }
    hw_outl((uint16_t)(io_base + VIO_QUEUE_PFN), (uint32_t)(phys >> 12));
    return 0;
}

static void avail_push(virtqueue_t *q, uint16_t desc_index)
{
    q->avail->ring[q->avail->idx % q->size] = desc_index;
    hw_barrier();
    q->avail->idx = (uint16_t)(q->avail->idx + 1U);
    hw_barrier();
}

int virtio_net_init(const struct pci_device *d, uint8_t mac[NET_MAC_LEN])
{
    if (!d || !mac || !(d->bar[0] & 1U))
        return -1;
    const uint32_t subsystem = pci_cfg_read32(0, d->bus, d->dev, d->fn, 0x2cU) >> 16;
    if (subsystem != VIRTIO_SUBSYSTEM_NET)
        return -1;
    /* I/O and memory decode, bus master, INTx off: the legacy BAR is I/O. */
    const uint32_t cmd = pci_cfg_read32(0, d->bus, d->dev, d->fn, 0x04U) & 0xffffU;
    pci_cfg_write32(0, d->bus, d->dev, d->fn, 0x04U, cmd | 0x1U | 0x2U | 0x4U | 0x400U);
    io_base = (uint16_t)(d->bar[0] & ~3U);

    hw_outb((uint16_t)(io_base + VIO_DEVICE_STATUS), 0U);
    hw_outb((uint16_t)(io_base + VIO_DEVICE_STATUS), STATUS_ACKNOWLEDGE);
    hw_outb((uint16_t)(io_base + VIO_DEVICE_STATUS), STATUS_ACKNOWLEDGE | STATUS_DRIVER);
    const uint32_t offered = hw_inl((uint16_t)(io_base + VIO_DEVICE_FEATURES));
    const uint32_t wanted = offered & (NET_F_MAC | NET_F_STATUS);
    if (!(wanted & NET_F_MAC)) {
        hw_outb((uint16_t)(io_base + VIO_DEVICE_STATUS), STATUS_FAILED);
        return -2;
    }
    hw_outl((uint16_t)(io_base + VIO_GUEST_FEATURES), wanted);
    has_status = (wanted & NET_F_STATUS) != 0U;
    for (unsigned i = 0; i < NET_MAC_LEN; ++i)
        mac[i] = hw_inb((uint16_t)(io_base + VIO_NET_MAC + i));

    if (queue_setup(&rxq, RX_QUEUE, RX_BUFFERS, 4U) ||
        queue_setup(&txq, TX_QUEUE, TX_BUFFERS, 3U)) {
        hw_outb((uint16_t)(io_base + VIO_DEVICE_STATUS), STATUS_FAILED);
        return -3;
    }
    for (uint16_t i = 0; i < RX_BUFFERS; ++i) {
        rxq.desc[i].flags = VRING_DESC_F_WRITE;
        avail_push(&rxq, i);
    }
    hw_outb((uint16_t)(io_base + VIO_DEVICE_STATUS),
            STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_DRIVER_OK);
    hw_outw((uint16_t)(io_base + VIO_QUEUE_NOTIFY), RX_QUEUE);
    return 0;
}

static void tx_reclaim(void)
{
    while (txq.last_used != txq.used->idx) {
        hw_barrier();
        txq.last_used = (uint16_t)(txq.last_used + 1U);
        if (txq.ring.in_flight)
            --txq.ring.in_flight;
    }
}

static int virtio_net_poll(net_iface_t *iface)
{
    if (!io_base)
        return 0;
    int frames = 0;
    bool reposted = false;
    while (rxq.last_used != rxq.used->idx) {
        hw_barrier();
        const volatile vring_used_elem_t *e = &rxq.used->ring[rxq.last_used % rxq.size];
        const uint32_t id = e->id, len = e->len;
        rxq.last_used = (uint16_t)(rxq.last_used + 1U);
        if (id >= RX_BUFFERS)
            continue;
        if (len > NET_HDR_LEN && len - NET_HDR_LEN <= NET_FRAME_MAX)
            (void)net_input(iface, rxq.ring.buffers + id * NET_RING_BUFFER_BYTES + NET_HDR_LEN,
                            len - NET_HDR_LEN);
        else
            ++iface->rx_dropped;
        avail_push(&rxq, (uint16_t)id);
        reposted = true;
        ++frames;
    }
    if (reposted)
        hw_outw((uint16_t)(io_base + VIO_QUEUE_NOTIFY), RX_QUEUE);
    tx_reclaim();
    return frames;
}

static int virtio_net_transmit(void *ctx, const uint8_t *frame, size_t len)
{
    (void)ctx;
    if (!io_base || !frame || len > NET_FRAME_MAX)
        return -1;
    for (uint32_t i = 0; i < 1000000U && txq.ring.in_flight >= TX_BUFFERS; ++i)
        tx_reclaim();
    if (txq.ring.in_flight >= TX_BUFFERS)
        return -2;
    const uint16_t slot = txq.ring.next;
    uint8_t *buf = txq.ring.buffers + (uint32_t)slot * NET_RING_BUFFER_BYTES;
    for (unsigned i = 0; i < NET_HDR_LEN; ++i)
        buf[i] = 0U;
    for (size_t i = 0; i < len; ++i)
        buf[NET_HDR_LEN + i] = frame[i];
    txq.desc[slot].len = (uint32_t)(NET_HDR_LEN + len);
    txq.desc[slot].flags = 0U;
    txq.ring.next = (uint16_t)((slot + 1U) % TX_BUFFERS);
    ++txq.ring.in_flight;
    avail_push(&txq, slot);
    hw_outw((uint16_t)(io_base + VIO_QUEUE_NOTIFY), TX_QUEUE);
    return 0;
}

static bool virtio_net_link_up(void)
{
    if (!io_base)
        return false;
    return !has_status ||
           (hw_inw((uint16_t)(io_base + VIO_NET_STATUS)) & NET_S_LINK_UP) != 0U;
}

const net_driver_t virtio_net_driver = {"virtio-net", virtio_net_poll,
                                        virtio_net_transmit, virtio_net_link_up};

/* ---- Modern VirtIO 1.0 PCI (1af4:1041) network device ---- */

#define NET_HDR_V1_LEN 12U

static virtio_pci_dev_t g_mod_dev;
static virtio_queue_t g_mod_rxq;
static virtio_queue_t g_mod_txq;
static uint8_t *g_mod_rx_bufs;
static uint64_t g_mod_rx_phys;
static uint8_t *g_mod_tx_bufs;
static uint64_t g_mod_tx_phys;
static bool g_mod_ready;
static bool g_mod_has_status;
static uint16_t g_mod_rx_desc[RX_BUFFERS];
static uint16_t g_mod_tx_in_flight;
static uint16_t g_mod_tx_next;
static uint16_t g_mod_tx_desc[TX_BUFFERS];
static bool g_mod_tx_busy[TX_BUFFERS];

static int mod_find_slot(uint32_t id)
{
    for (uint16_t i = 0U; i < RX_BUFFERS; ++i) {
        if (g_mod_rx_desc[i] == id) return (int)i;
    }
    return -1;
}

static void mod_tx_reclaim(void)
{
    uint32_t id = 0U, len = 0U;
    while (virtio_vq_pop_used(&g_mod_txq, &id, &len) == 1) {
        for (uint16_t i = 0U; i < TX_BUFFERS; ++i) {
            if (g_mod_tx_busy[i] && g_mod_tx_desc[i] == id) {
                g_mod_tx_busy[i] = false;
                if (g_mod_tx_in_flight > 0U) --g_mod_tx_in_flight;
                break;
            }
        }
        virtio_vq_free_chain(&g_mod_txq, (uint16_t)id);
    }
}

int virtio_net_modern_init(const struct pci_device *d, uint8_t mac[NET_MAC_LEN])
{
    if (!d || !mac) return -1;
    if (virtio_pci_device_type(d) != VIRTIO_DEV_NET) return -1;

    const uint64_t required = VIRTIO_F_VERSION_1 | (uint64_t)NET_F_MAC;
    const uint64_t wanted = required | (uint64_t)NET_F_STATUS;
    if (virtio_pci_init(&g_mod_dev, d, wanted, required) != 0)
        return -2;

    g_mod_has_status = (g_mod_dev.features & (uint64_t)NET_F_STATUS) != 0ULL;
    for (uint32_t i = 0U; i < NET_MAC_LEN; ++i) {
        if (virtio_pci_dev_r8(&g_mod_dev, i, &mac[i]) != 0) {
            virtio_pci_fail(&g_mod_dev);
            return -3;
        }
    }

    g_mod_rx_phys = dma_alloc_pages(4U); /* 64 KiB = 32 * 2048 */
    g_mod_tx_phys = dma_alloc_pages(3U); /* 32 KiB = 16 * 2048 */
    if (!g_mod_rx_phys || !g_mod_tx_phys) {
        virtio_pci_fail(&g_mod_dev);
        return -4;
    }
    g_mod_rx_bufs = (uint8_t *)(usize)g_mod_rx_phys;
    g_mod_tx_bufs = (uint8_t *)(usize)g_mod_tx_phys;

    if (virtio_pci_queue_setup(&g_mod_dev, &g_mod_rxq, RX_QUEUE, RX_BUFFERS) != 0 ||
        virtio_pci_queue_setup(&g_mod_dev, &g_mod_txq, TX_QUEUE, TX_BUFFERS) != 0) {
        virtio_pci_fail(&g_mod_dev);
        return -5;
    }

    for (uint16_t i = 0U; i < RX_BUFFERS; ++i) {
        uint16_t idx = 0U;
        if (virtio_vq_alloc_desc(&g_mod_rxq, &idx) != 0) {
            virtio_pci_fail(&g_mod_dev);
            return -6;
        }
        g_mod_rxq.desc[idx].addr = g_mod_rx_phys + (uint64_t)i * NET_RING_BUFFER_BYTES;
        g_mod_rxq.desc[idx].len = NET_RING_BUFFER_BYTES;
        g_mod_rxq.desc[idx].flags = VIRTIO_VRING_DESC_F_WRITE;
        g_mod_rxq.desc[idx].next = 0U;
        g_mod_rx_desc[i] = idx;
        virtio_vq_push(&g_mod_rxq, idx);
    }

    for (uint16_t i = 0U; i < TX_BUFFERS; ++i) g_mod_tx_busy[i] = false;
    g_mod_tx_in_flight = 0U;
    g_mod_tx_next = 0U;
    g_mod_ready = true;
    virtio_pci_driver_ok(&g_mod_dev);
    virtio_vq_kick(&g_mod_rxq);
    return 0;
}

static int virtio_net_modern_poll(net_iface_t *iface)
{
    if (!g_mod_ready) return 0;
    int frames = 0;
    bool reposted = false;
    uint32_t id = 0U, len = 0U;
    while (virtio_vq_pop_used(&g_mod_rxq, &id, &len) == 1) {
        const int slot = mod_find_slot(id);
        if (slot < 0) {
            virtio_vq_free_chain(&g_mod_rxq, (uint16_t)id);
            continue;
        }
        if (len > NET_HDR_V1_LEN && len - NET_HDR_V1_LEN <= NET_FRAME_MAX) {
            (void)net_input(iface,
                            g_mod_rx_bufs + (uint32_t)slot * NET_RING_BUFFER_BYTES + NET_HDR_V1_LEN,
                            len - NET_HDR_V1_LEN);
        } else {
            ++iface->rx_dropped;
        }
        g_mod_rxq.desc[id].len = NET_RING_BUFFER_BYTES;
        g_mod_rxq.desc[id].flags = VIRTIO_VRING_DESC_F_WRITE;
        virtio_vq_push(&g_mod_rxq, (uint16_t)id);
        reposted = true;
        ++frames;
    }
    if (reposted) virtio_vq_kick(&g_mod_rxq);
    mod_tx_reclaim();
    return frames;
}

static int virtio_net_modern_transmit(void *ctx, const uint8_t *frame, size_t len)
{
    (void)ctx;
    if (!g_mod_ready || !frame || len > NET_FRAME_MAX) return -1;
    for (uint32_t i = 0U; i < 1000000U && g_mod_tx_in_flight >= TX_BUFFERS; ++i)
        mod_tx_reclaim();
    if (g_mod_tx_in_flight >= TX_BUFFERS) return -2;

    uint16_t slot = g_mod_tx_next;
    for (uint16_t tried = 0U; tried < TX_BUFFERS && g_mod_tx_busy[slot]; ++tried)
        slot = (uint16_t)((slot + 1U) % TX_BUFFERS);
    if (g_mod_tx_busy[slot]) return -2;

    uint16_t idx = 0U;
    if (virtio_vq_alloc_desc(&g_mod_txq, &idx) != 0) return -2;

    uint8_t *buf = g_mod_tx_bufs + (uint32_t)slot * NET_RING_BUFFER_BYTES;
    for (unsigned i = 0U; i < NET_HDR_V1_LEN; ++i) buf[i] = 0U;
    for (size_t i = 0U; i < len; ++i) buf[NET_HDR_V1_LEN + i] = frame[i];

    g_mod_txq.desc[idx].addr = g_mod_tx_phys + (uint64_t)slot * NET_RING_BUFFER_BYTES;
    g_mod_txq.desc[idx].len = (uint32_t)(NET_HDR_V1_LEN + len);
    g_mod_txq.desc[idx].flags = 0U;
    g_mod_txq.desc[idx].next = 0U;
    g_mod_tx_desc[slot] = idx;
    g_mod_tx_busy[slot] = true;
    g_mod_tx_next = (uint16_t)((slot + 1U) % TX_BUFFERS);
    ++g_mod_tx_in_flight;
    virtio_vq_submit(&g_mod_txq, idx);
    return 0;
}

static bool virtio_net_modern_link_up(void)
{
    if (!g_mod_ready) return false;
    if (!g_mod_has_status) return true;
    uint16_t st = 0U;
    if (virtio_pci_dev_r16(&g_mod_dev, 6U, &st) != 0) return false;
    return (st & NET_S_LINK_UP) != 0U;
}

const net_driver_t virtio_net_modern_driver = {"virtio-net-modern", virtio_net_modern_poll,
                                               virtio_net_modern_transmit,
                                               virtio_net_modern_link_up};
