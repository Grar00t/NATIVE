/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/* VirtIO 1.0+ modern PCI transport (section 4.1.4), polling mode. */
#include "virtio_pci.h"

#include "dma.h"
#include "hw_io.h"
#include "memory.h"

/* Single 512-entry 4 KiB leaf table (2 MiB window), free after HDA_VA (0x07). */
#define VIRTIO_PCI_VA_BASE   0xffff800108000000UL
#define VIRTIO_PCI_MAX_PAGES 512UL
#define VIRTIO_PCI_MAX_MAPS  64U

#define COMMON_DEV_FEAT_SEL    0x00U
#define COMMON_DEV_FEAT        0x04U
#define COMMON_DRV_FEAT_SEL    0x08U
#define COMMON_DRV_FEAT        0x0cU
#define COMMON_NUM_QUEUES      0x12U
#define COMMON_DEVICE_STATUS   0x14U
#define COMMON_CONFIG_GEN      0x15U
#define COMMON_QUEUE_SELECT    0x16U
#define COMMON_QUEUE_SIZE      0x18U
#define COMMON_QUEUE_ENABLE    0x1cU
#define COMMON_QUEUE_NOTIFY_OF 0x1eU
#define COMMON_QUEUE_DESC_LO   0x20U
#define COMMON_QUEUE_DESC_HI   0x24U
#define COMMON_QUEUE_DRIVER_LO 0x28U
#define COMMON_QUEUE_DRIVER_HI 0x2cU
#define COMMON_QUEUE_DEVICE_LO 0x30U
#define COMMON_QUEUE_DEVICE_HI 0x34U
#define COMMON_MIN_LEN         0x38U

#define PCI_CAP_VNDR_ID  0x09U
#define RESET_WAIT_LOOPS 100000U

typedef struct {
    uint64_t phys;
    uint64_t va;
    uint64_t bytes;
} mmio_region_t;

typedef struct {
    uint64_t phys;
    uint32_t len;
    bool found;
} cap_loc_t;

static mmio_region_t g_maps[VIRTIO_PCI_MAX_MAPS];
static unsigned g_map_count;
static uint64_t g_va_pages_used;

static inline void virtio_wmb(void)
{
    __asm__ volatile("sfence" : : : "memory");
}

static inline void virtio_rmb(void)
{
    __asm__ volatile("lfence" : : : "memory");
}

static inline uint8_t mmio_r8(volatile uint8_t *base, uint32_t off)
{
    return *(volatile uint8_t *)(base + off);
}

static inline uint16_t mmio_r16(volatile uint8_t *base, uint32_t off)
{
    return *(volatile uint16_t *)(volatile void *)(base + off);
}

static inline uint32_t mmio_r32(volatile uint8_t *base, uint32_t off)
{
    return *(volatile uint32_t *)(volatile void *)(base + off);
}

static inline void mmio_w8(volatile uint8_t *base, uint32_t off, uint8_t v)
{
    *(volatile uint8_t *)(base + off) = v;
}

static inline void mmio_w16(volatile uint8_t *base, uint32_t off, uint16_t v)
{
    *(volatile uint16_t *)(volatile void *)(base + off) = v;
}

static inline void mmio_w32(volatile uint8_t *base, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(volatile void *)(base + off) = v;
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1U) & ~(a - 1U);
}

static int mmio_map_cap(uint64_t phys_addr, uint32_t length,
                        volatile uint8_t **va_out)
{
    if (!va_out || length == 0U || phys_addr > UINT64_MAX - (uint64_t)length)
        return -1;
    const uint64_t end = phys_addr + (uint64_t)length;
    for (unsigned i = 0U; i < g_map_count; ++i) {
        if (phys_addr >= g_maps[i].phys &&
            end <= g_maps[i].phys + g_maps[i].bytes) {
            *va_out = (volatile uint8_t *)(usize)(g_maps[i].va +
                                                  (phys_addr - g_maps[i].phys));
            return 0;
        }
    }
    const uint64_t page_mask = (uint64_t)(HADEED_PAGE_SIZE - 1UL);
    const uint64_t page_base = phys_addr & ~page_mask;
    const uint64_t page_off = phys_addr - page_base;
    const uint64_t total = page_off + (uint64_t)length;
    const uint64_t pages =
        (total + page_mask) / (uint64_t)HADEED_PAGE_SIZE;
    if (pages == 0U || g_map_count >= VIRTIO_PCI_MAX_MAPS ||
        pages > (VIRTIO_PCI_MAX_PAGES - g_va_pages_used))
        return -2;
    const uint64_t va_base =
        VIRTIO_PCI_VA_BASE + (g_va_pages_used * (uint64_t)HADEED_PAGE_SIZE);
    if (map_mmio_pages_4k(page_base, va_base, (usize)pages) != 0)
        return -3;
    g_maps[g_map_count].phys = page_base;
    g_maps[g_map_count].va = va_base;
    g_maps[g_map_count].bytes = pages * (uint64_t)HADEED_PAGE_SIZE;
    ++g_map_count;
    g_va_pages_used += pages;
    *va_out = (volatile uint8_t *)(usize)(va_base + page_off);
    return 0;
}

uint16_t virtio_pci_device_type(const struct pci_device *d)
{
    if (!d || d->vendor != VIRTIO_PCI_VENDOR_ID)
        return 0U;
    if (d->device >= 0x1040U && d->device <= 0x107fU)
        return (uint16_t)(d->device - 0x1040U);
    if (d->device >= 0x1000U && d->device <= 0x103fU) {
        const uint32_t sub = pci_cfg_read32(0, d->bus, d->dev, d->fn, 0x2cU);
        return (uint16_t)(sub >> 16);
    }
    return 0U;
}

static void zero_dev(virtio_pci_dev_t *dev)
{
    volatile uint8_t *p = (volatile uint8_t *)dev;
    for (usize i = 0U; i < sizeof(*dev); ++i)
        p[i] = 0U;
}

static void zero_queue(virtio_queue_t *q)
{
    volatile uint8_t *p = (volatile uint8_t *)q;
    for (usize i = 0U; i < sizeof(*q); ++i)
        p[i] = 0U;
}

static int find_virtio_caps(const struct pci_device *d, cap_loc_t *common,
                            cap_loc_t *notify, uint32_t *notify_mult,
                            cap_loc_t *isr, cap_loc_t *device)
{
    const uint32_t cmd_sts = pci_cfg_read32(0, d->bus, d->dev, d->fn, 0x04U);
    if (!((cmd_sts >> 16) & 0x0010U))
        return -1;
    uint8_t cap = (uint8_t)(pci_cfg_read32(0, d->bus, d->dev, d->fn, 0x34U) & 0xfcU);
    for (unsigned hops = 0U; cap >= 0x40U && hops < 48U; ++hops) {
        if ((cap & 3U) != 0U)
            break;
        const uint32_t hdr = pci_cfg_read32(0, d->bus, d->dev, d->fn, cap);
        const uint8_t vndr = (uint8_t)(hdr & 0xffU);
        const uint8_t next = (uint8_t)((hdr >> 8) & 0xfcU);
        const uint8_t cap_len = (uint8_t)((hdr >> 16) & 0xffU);
        const uint8_t cfg_type = (uint8_t)((hdr >> 24) & 0xffU);
        if (vndr == PCI_CAP_VNDR_ID && cap_len >= 16U && cap <= 0xf0U) {
            const uint8_t bar = (uint8_t)(
                pci_cfg_read32(0, d->bus, d->dev, d->fn, (uint8_t)(cap + 4U)) & 0xffU);
            const uint32_t off =
                pci_cfg_read32(0, d->bus, d->dev, d->fn, (uint8_t)(cap + 8U));
            const uint32_t len =
                pci_cfg_read32(0, d->bus, d->dev, d->fn, (uint8_t)(cap + 12U));
            uint64_t bar_base = 0ULL;
            if (len != 0U && bar < 6U && pci_bar_mmio(d, bar, &bar_base) == 0 &&
                bar_base <= UINT64_MAX - (uint64_t)off) {
                const uint64_t phys = bar_base + (uint64_t)off;
                if (cfg_type == VIRTIO_PCI_CAP_COMMON_CFG && !common->found &&
                    len >= COMMON_MIN_LEN) {
                    common->phys = phys;
                    common->len = len;
                    common->found = true;
                } else if (cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG &&
                           !notify->found && cap_len >= 20U && cap <= 0xecU &&
                           len >= 2U) {
                    *notify_mult = pci_cfg_read32(0, d->bus, d->dev, d->fn,
                                                  (uint8_t)(cap + 16U));
                    notify->phys = phys;
                    notify->len = len;
                    notify->found = true;
                } else if (cfg_type == VIRTIO_PCI_CAP_ISR_CFG && !isr->found) {
                    isr->phys = phys;
                    isr->len = len;
                    isr->found = true;
                } else if (cfg_type == VIRTIO_PCI_CAP_DEVICE_CFG &&
                           !device->found) {
                    device->phys = phys;
                    device->len = len;
                    device->found = true;
                }
            }
        }
        cap = next;
    }
    return (common->found && notify->found && isr->found) ? 0 : -1;
}

int virtio_pci_init(virtio_pci_dev_t *dev, const struct pci_device *d,
                    uint64_t wanted_features, uint64_t required_features)
{
    if (!dev || !d)
        return -1;
    const uint16_t dtype = virtio_pci_device_type(d);
    if (dtype == 0U)
        return -1;

    cap_loc_t common = {0ULL, 0U, false};
    cap_loc_t notify = {0ULL, 0U, false};
    cap_loc_t isr = {0ULL, 0U, false};
    cap_loc_t device = {0ULL, 0U, false};
    uint32_t notify_mult = 0U;
    if (find_virtio_caps(d, &common, &notify, &notify_mult, &isr, &device) != 0)
        return -1;

    zero_dev(dev);
    dev->pci = *d;
    dev->device_type = dtype;
    dev->notify_mult = notify_mult;

    if (pci_enable_device(pci_cfg_read32, pci_cfg_write32, 0, &dev->pci) != 0)
        return -3;
    dev->pci.command = (uint16_t)(
        pci_cfg_read32(0, d->bus, d->dev, d->fn, 0x04U) & 0xffffU);

    if (mmio_map_cap(common.phys, common.len, &dev->common) != 0 ||
        mmio_map_cap(notify.phys, notify.len, &dev->notify) != 0 ||
        mmio_map_cap(isr.phys, isr.len, &dev->isr) != 0)
        return -2;
    dev->common_len = common.len;
    dev->notify_len = notify.len;
    dev->isr_len = isr.len;

    if (device.found) {
        if (mmio_map_cap(device.phys, device.len, &dev->device) != 0)
            return -2;
        dev->device_len = device.len;
    }

    mmio_w8(dev->common, COMMON_DEVICE_STATUS, 0U);
    virtio_wmb();
    unsigned wait = 0U;
    while (wait < RESET_WAIT_LOOPS &&
           mmio_r8(dev->common, COMMON_DEVICE_STATUS) != 0U) {
        hw_io_delay();
        ++wait;
    }
    if (mmio_r8(dev->common, COMMON_DEVICE_STATUS) != 0U)
        return -4;

    uint8_t status = VIRTIO_STATUS_ACKNOWLEDGE;
    mmio_w8(dev->common, COMMON_DEVICE_STATUS, status);
    status = (uint8_t)(status | VIRTIO_STATUS_DRIVER);
    mmio_w8(dev->common, COMMON_DEVICE_STATUS, status);

    mmio_w32(dev->common, COMMON_DEV_FEAT_SEL, 0U);
    const uint32_t offered_lo = mmio_r32(dev->common, COMMON_DEV_FEAT);
    mmio_w32(dev->common, COMMON_DEV_FEAT_SEL, 1U);
    const uint32_t offered_hi = mmio_r32(dev->common, COMMON_DEV_FEAT);
    const uint64_t offered = ((uint64_t)offered_hi << 32) | (uint64_t)offered_lo;

    const uint64_t need = required_features | VIRTIO_F_VERSION_1;
    const uint64_t accepted = offered & (wanted_features | need);
    if ((accepted & need) != need) {
        virtio_pci_fail(dev);
        return -5;
    }

    mmio_w32(dev->common, COMMON_DRV_FEAT_SEL, 0U);
    mmio_w32(dev->common, COMMON_DRV_FEAT, (uint32_t)accepted);
    mmio_w32(dev->common, COMMON_DRV_FEAT_SEL, 1U);
    mmio_w32(dev->common, COMMON_DRV_FEAT, (uint32_t)(accepted >> 32));
    virtio_wmb();

    status = (uint8_t)(status | VIRTIO_STATUS_FEATURES_OK);
    mmio_w8(dev->common, COMMON_DEVICE_STATUS, status);
    if (!(mmio_r8(dev->common, COMMON_DEVICE_STATUS) & VIRTIO_STATUS_FEATURES_OK)) {
        virtio_pci_fail(dev);
        return -6;
    }

    dev->features = accepted;
    dev->num_queues = mmio_r16(dev->common, COMMON_NUM_QUEUES);
    return 0;
}

void virtio_pci_driver_ok(virtio_pci_dev_t *dev)
{
    if (!dev || !dev->common)
        return;
    virtio_wmb();
    const uint8_t s = (uint8_t)(VIRTIO_STATUS_ACKNOWLEDGE |
                                VIRTIO_STATUS_DRIVER |
                                VIRTIO_STATUS_FEATURES_OK |
                                VIRTIO_STATUS_DRIVER_OK);
    mmio_w8(dev->common, COMMON_DEVICE_STATUS, s);
    virtio_wmb();
}

void virtio_pci_fail(virtio_pci_dev_t *dev)
{
    if (!dev || !dev->common)
        return;
    mmio_w8(dev->common, COMMON_DEVICE_STATUS, VIRTIO_STATUS_FAILED);
}

uint8_t virtio_pci_status(const virtio_pci_dev_t *dev)
{
    if (!dev || !dev->common)
        return 0U;
    return mmio_r8(dev->common, COMMON_DEVICE_STATUS);
}

uint8_t virtio_pci_read_isr(const virtio_pci_dev_t *dev)
{
    if (!dev || !dev->isr)
        return 0U;
    return mmio_r8(dev->isr, 0U);
}

uint8_t virtio_pci_config_gen(const virtio_pci_dev_t *dev)
{
    if (!dev || !dev->common)
        return 0U;
    return mmio_r8(dev->common, COMMON_CONFIG_GEN);
}

int virtio_pci_dev_r8(const virtio_pci_dev_t *dev, uint32_t off, uint8_t *out)
{
    if (!dev || !dev->device || !out ||
        off >= dev->device_len)
        return -1;
    *out = mmio_r8(dev->device, off);
    return 0;
}

int virtio_pci_dev_r16(const virtio_pci_dev_t *dev, uint32_t off, uint16_t *out)
{
    if (!dev || !dev->device || !out || (off & 1U) != 0U ||
        off > dev->device_len || (dev->device_len - off) < 2U)
        return -1;
    *out = mmio_r16(dev->device, off);
    return 0;
}

int virtio_pci_dev_r32(const virtio_pci_dev_t *dev, uint32_t off, uint32_t *out)
{
    if (!dev || !dev->device || !out || (off & 3U) != 0U ||
        off > dev->device_len || (dev->device_len - off) < 4U)
        return -1;
    *out = mmio_r32(dev->device, off);
    return 0;
}

int virtio_pci_dev_r64(const virtio_pci_dev_t *dev, uint32_t off, uint64_t *out)
{
    if (!dev || !dev->device || !out || (off & 3U) != 0U ||
        off > dev->device_len || (dev->device_len - off) < 8U)
        return -1;
    for (unsigned tries = 0U; tries < 16U; ++tries) {
        const uint8_t g0 = virtio_pci_config_gen(dev);
        virtio_rmb();
        const uint32_t lo = mmio_r32(dev->device, off);
        const uint32_t hi = mmio_r32(dev->device, off + 4U);
        virtio_rmb();
        const uint8_t g1 = virtio_pci_config_gen(dev);
        if (g0 == g1) {
            *out = (uint64_t)lo | ((uint64_t)hi << 32);
            return 0;
        }
    }
    return -2;
}

int virtio_pci_queue_setup(virtio_pci_dev_t *dev, virtio_queue_t *q,
                           uint16_t index, uint16_t req_size)
{
    if (!dev || !dev->common || !dev->notify || !q || index >= dev->num_queues)
        return -1;
    mmio_w16(dev->common, COMMON_QUEUE_SELECT, index);
    const uint16_t max_size = mmio_r16(dev->common, COMMON_QUEUE_SIZE);
    if (max_size == 0U || (max_size & (uint16_t)(max_size - 1U)) != 0U)
        return -1;

    uint16_t use_size = req_size;
    if (use_size == 0U) {
        use_size = (max_size > VIRTIO_PCI_MAX_QUEUE_SIZE)
                       ? (uint16_t)VIRTIO_PCI_MAX_QUEUE_SIZE
                       : max_size;
    }
    if (use_size > max_size || use_size > VIRTIO_PCI_MAX_QUEUE_SIZE ||
        (use_size & (uint16_t)(use_size - 1U)) != 0U)
        return -1;

    const uint16_t notify_idx = mmio_r16(dev->common, COMMON_QUEUE_NOTIFY_OF);
    const uint64_t notify_off =
        (uint64_t)notify_idx * (uint64_t)dev->notify_mult;
    if ((notify_off & 1U) != 0U || notify_off > (uint64_t)dev->notify_len ||
        ((uint64_t)dev->notify_len - notify_off) < 2U)
        return -1;

    const uint32_t avail_off = 16U * (uint32_t)use_size;
    const uint32_t used_off =
        align_up(avail_off + 6U + 2U * (uint32_t)use_size, 64U);
    const uint32_t total = used_off + 6U + 8U * (uint32_t)use_size;
    uint32_t order = 0U;
    while (order <= HADEED_MAX_ORDER &&
           ((uint64_t)HADEED_PAGE_SIZE << order) < (uint64_t)total) {
        ++order;
    }
    if (order > HADEED_MAX_ORDER)
        return -2;

    const uint64_t ring_phys = dma_alloc_pages(order);
    if (!ring_phys)
        return -2;

    zero_queue(q);
    q->ring_phys = ring_phys;
    q->ring_order = order;
    q->desc = (volatile virtio_desc_t *)(usize)ring_phys;
    q->avail = (volatile virtio_avail_t *)(usize)(ring_phys + (uint64_t)avail_off);
    q->used = (volatile virtio_used_t *)(usize)(ring_phys + (uint64_t)used_off);
    q->notify_addr =
        (volatile uint16_t *)(volatile void *)(dev->notify + notify_off);
    q->index = index;
    q->size = use_size;
    q->last_used = 0U;

    for (uint16_t i = 0U; i < use_size; ++i)
        q->desc[i].next = (uint16_t)(i + 1U);
    q->desc[use_size - 1U].next = 0U;
    q->free_head = 0U;
    q->num_free = use_size;

    const uint64_t avail_phys = ring_phys + (uint64_t)avail_off;
    const uint64_t used_phys = ring_phys + (uint64_t)used_off;
    mmio_w16(dev->common, COMMON_QUEUE_SIZE, use_size);
    mmio_w32(dev->common, COMMON_QUEUE_DESC_LO, (uint32_t)ring_phys);
    mmio_w32(dev->common, COMMON_QUEUE_DESC_HI, (uint32_t)(ring_phys >> 32));
    mmio_w32(dev->common, COMMON_QUEUE_DRIVER_LO, (uint32_t)avail_phys);
    mmio_w32(dev->common, COMMON_QUEUE_DRIVER_HI, (uint32_t)(avail_phys >> 32));
    mmio_w32(dev->common, COMMON_QUEUE_DEVICE_LO, (uint32_t)used_phys);
    mmio_w32(dev->common, COMMON_QUEUE_DEVICE_HI, (uint32_t)(used_phys >> 32));
    virtio_wmb();
    mmio_w16(dev->common, COMMON_QUEUE_ENABLE, 1U);
    return 0;
}

int virtio_vq_alloc_desc(virtio_queue_t *q, uint16_t *out_idx)
{
    if (!q || !q->desc || !out_idx || q->num_free == 0U ||
        q->free_head >= q->size)
        return -1;
    const uint16_t idx = q->free_head;
    q->free_head = q->desc[idx].next;
    --q->num_free;
    q->desc[idx].addr = 0ULL;
    q->desc[idx].len = 0U;
    q->desc[idx].flags = 0U;
    q->desc[idx].next = 0U;
    *out_idx = idx;
    return 0;
}

void virtio_vq_free_chain(virtio_queue_t *q, uint16_t head)
{
    if (!q || !q->desc || head >= q->size)
        return;
    uint16_t cur = head;
    uint16_t steps = 0U;
    for (;;) {
        if (cur >= q->size || steps >= q->size || q->num_free >= q->size)
            return;
        const uint16_t flags = q->desc[cur].flags;
        const uint16_t next = q->desc[cur].next;
        q->desc[cur].addr = 0ULL;
        q->desc[cur].len = 0U;
        q->desc[cur].flags = 0U;
        q->desc[cur].next = q->free_head;
        q->free_head = cur;
        ++q->num_free;
        ++steps;
        if (!(flags & VIRTIO_VRING_DESC_F_NEXT))
            break;
        cur = next;
    }
}

void virtio_vq_push(virtio_queue_t *q, uint16_t head)
{
    if (!q || !q->avail || head >= q->size)
        return;
    const uint16_t slot =
        (uint16_t)(q->avail->idx & (uint16_t)(q->size - 1U));
    q->avail->ring[slot] = head;
    virtio_wmb();
    q->avail->idx = (uint16_t)(q->avail->idx + 1U);
    virtio_wmb();
}

void virtio_vq_kick(virtio_queue_t *q)
{
    if (!q || !q->notify_addr)
        return;
    virtio_wmb();
    *q->notify_addr = q->index;
}

void virtio_vq_submit(virtio_queue_t *q, uint16_t head)
{
    virtio_vq_push(q, head);
    virtio_vq_kick(q);
}

int virtio_vq_pop_used(virtio_queue_t *q, uint32_t *out_id, uint32_t *out_len)
{
    if (!q || !q->used || q->last_used == q->used->idx)
        return 0;
    virtio_rmb();
    const uint16_t slot = (uint16_t)(q->last_used & (uint16_t)(q->size - 1U));
    const uint32_t id = q->used->ring[slot].id;
    const uint32_t len = q->used->ring[slot].len;
    q->last_used = (uint16_t)(q->last_used + 1U);
    if (id >= (uint32_t)q->size)
        return -1;
    if (out_id)
        *out_id = id;
    if (out_len)
        *out_len = len;
    return 1;
}
