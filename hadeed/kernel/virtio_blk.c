/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/* VirtIO block device (spec 5.2) over modern PCI transport, polling mode. */
#include "virtio_blk.h"

#include <stddef.h>
#include <stdint.h>

#include "disk.h"
#include "dma.h"
#include "hw_io.h"
#include "pci.h"
#include "virtio_pci.h"

#define VBLK_Q_REQUEST  0U
#define VBLK_PCI_LIST   32

#define VBLK_T_IN       0U
#define VBLK_T_OUT      1U
#define VBLK_T_FLUSH    4U

#define VBLK_S_OK       0U
#define VBLK_S_PENDING  0xffU

#define VBLK_F_RO       (1ULL << 5)
#define VBLK_F_FLUSH    (1ULL << 9)

#define VBLK_MAX_DEVS        4U
#define VBLK_DATA_ORDER_FAST 6U /* 256 KiB = 512 sectors per request */
#define VBLK_DATA_ORDER_MIN  2U /* 16 KiB = 32 sectors fallback */
#define VBLK_SPIN_LIMIT      60000000U

typedef struct {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
} vblk_req_hdr_t;

_Static_assert(sizeof(vblk_req_hdr_t) == 16U, "virtio-blk request header size");

struct vblk_unit {
    virtio_pci_dev_t dev;
    virtio_queue_t q;
    uint64_t hdr_phys;
    uint64_t data_phys;
    uint32_t max_sectors;
    struct blkdev blkdev;
    int ready;
    int dead;
};

static struct vblk_unit g_units[VBLK_MAX_DEVS];
static uint32_t g_unit_count;

static void copy_bytes(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 7U) == 0U) {
        uint64_t *d64 = (uint64_t *)d;
        const uint64_t *s64 = (const uint64_t *)s;
        uint32_t q = n >> 3;
        for (uint32_t i = 0U; i < q; ++i)
            d64[i] = s64[i];
        d += q << 3;
        s += q << 3;
        n &= 7U;
    }
    for (uint32_t i = 0U; i < n; ++i)
        d[i] = s[i];
}

static int vblk_submit(struct vblk_unit *u, uint32_t type, uint64_t sector,
                       uint32_t data_bytes, int is_write)
{
    if (!u || !u->ready || u->dead)
        return -1;
    volatile vblk_req_hdr_t *hdr = (volatile vblk_req_hdr_t *)(uintptr_t)u->hdr_phys;
    volatile uint8_t *status = (volatile uint8_t *)(uintptr_t)(u->hdr_phys + sizeof(*hdr));
    hdr->type = type;
    hdr->reserved = 0U;
    hdr->sector = sector;
    *status = VBLK_S_PENDING;

    uint16_t d0 = 0U, d1 = 0U, d2 = 0U;
    if (virtio_vq_alloc_desc(&u->q, &d0) != 0)
        return -2;
    if (data_bytes > 0U && virtio_vq_alloc_desc(&u->q, &d1) != 0) {
        virtio_vq_free_chain(&u->q, d0);
        return -2;
    }
    if (virtio_vq_alloc_desc(&u->q, &d2) != 0) {
        if (data_bytes > 0U)
            virtio_vq_free_chain(&u->q, d1);
        virtio_vq_free_chain(&u->q, d0);
        return -2;
    }

    u->q.desc[d0].addr = u->hdr_phys;
    u->q.desc[d0].len = (uint32_t)sizeof(*hdr);
    u->q.desc[d0].flags = VIRTIO_VRING_DESC_F_NEXT;
    u->q.desc[d0].next = data_bytes > 0U ? d1 : d2;

    if (data_bytes > 0U) {
        u->q.desc[d1].addr = u->data_phys;
        u->q.desc[d1].len = data_bytes;
        u->q.desc[d1].flags =
            (uint16_t)(VIRTIO_VRING_DESC_F_NEXT | (is_write ? 0U : VIRTIO_VRING_DESC_F_WRITE));
        u->q.desc[d1].next = d2;
    }

    u->q.desc[d2].addr = u->hdr_phys + sizeof(*hdr);
    u->q.desc[d2].len = 1U;
    u->q.desc[d2].flags = VIRTIO_VRING_DESC_F_WRITE;
    u->q.desc[d2].next = 0U;

    virtio_vq_submit(&u->q, d0);

    uint32_t used_id = 0U, used_len = 0U;
    int rc = 0;
    for (uint32_t spin = 0U; spin < VBLK_SPIN_LIMIT; ++spin) {
        rc = virtio_vq_pop_used(&u->q, &used_id, &used_len);
        if (rc != 0)
            break;
        __asm__ volatile("pause");
    }
    if (rc != 1 || used_id != d0) {
        u->dead = 1;
        return -3;
    }
    virtio_vq_free_chain(&u->q, d0);
    return (*status == VBLK_S_OK) ? 0 : -4;
}

static int vblk_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    struct vblk_unit *u = (struct vblk_unit *)ctx;
    uint8_t *out = (uint8_t *)buf;
    if (!u || !buf || !count || lba >= u->blkdev.sectors || count > u->blkdev.sectors - lba)
        return -1;
    while (count > 0U) {
        const uint32_t n = count > u->max_sectors ? u->max_sectors : count;
        const uint32_t bytes = n * 512U;
        if (vblk_submit(u, VBLK_T_IN, lba, bytes, 0) != 0)
            return -1;
        copy_bytes(out, (const void *)(uintptr_t)u->data_phys, bytes);
        out += bytes;
        lba += n;
        count -= n;
    }
    return 0;
}

static int vblk_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    struct vblk_unit *u = (struct vblk_unit *)ctx;
    const uint8_t *in = (const uint8_t *)buf;
    if (!u || !buf || !count || lba >= u->blkdev.sectors || count > u->blkdev.sectors - lba)
        return -1;
    while (count > 0U) {
        const uint32_t n = count > u->max_sectors ? u->max_sectors : count;
        const uint32_t bytes = n * 512U;
        copy_bytes((void *)(uintptr_t)u->data_phys, in, bytes);
        if (vblk_submit(u, VBLK_T_OUT, lba, bytes, 1) != 0)
            return -1;
        in += bytes;
        lba += n;
        count -= n;
    }
    return 0;
}

static int vblk_flush(void *ctx)
{
    struct vblk_unit *u = (struct vblk_unit *)ctx;
    return vblk_submit(u, VBLK_T_FLUSH, 0ULL, 0U, 0) == 0 ? 0 : -1;
}

static int vblk_init_one(const struct pci_device *pci, uint32_t slot)
{
    struct vblk_unit *u = &g_units[slot];
    const uint64_t wanted = VIRTIO_F_VERSION_1 | VBLK_F_RO | VBLK_F_FLUSH;
    if (virtio_pci_init(&u->dev, pci, wanted, VIRTIO_F_VERSION_1) != 0) {
        hw_debug_str("VIRTIO_BLK_INIT_FAIL\n");
        return -2;
    }

    uint64_t capacity = 0ULL;
    if (virtio_pci_dev_r64(&u->dev, 0U, &capacity) != 0 || capacity == 0ULL) {
        virtio_pci_fail(&u->dev);
        hw_debug_str("VIRTIO_BLK_CAP_FAIL\n");
        return -3;
    }

    u->hdr_phys = dma_alloc_pages(0U);
    uint32_t order = VBLK_DATA_ORDER_FAST;
    u->data_phys = dma_alloc_pages(order);
    if (!u->data_phys) {
        order = VBLK_DATA_ORDER_MIN;
        u->data_phys = dma_alloc_pages(order);
    }
    if (!u->hdr_phys || !u->data_phys ||
        virtio_pci_queue_setup(&u->dev, &u->q, VBLK_Q_REQUEST, 16U) != 0) {
        virtio_pci_fail(&u->dev);
        hw_debug_str("VIRTIO_BLK_QUEUE_FAIL\n");
        return -4;
    }

    virtio_pci_driver_ok(&u->dev);
    const bool read_only = (u->dev.features & VBLK_F_RO) != 0ULL;
    const bool has_flush = (u->dev.features & VBLK_F_FLUSH) != 0ULL;

    u->max_sectors = (4096U << order) / 512U;
    u->blkdev.name[0] = 'v';
    u->blkdev.name[1] = 'd';
    u->blkdev.name[2] = (char)('a' + slot);
    u->blkdev.name[3] = '\0';
    u->blkdev.sectors = capacity;
    u->blkdev.sector_size = 512U;
    u->blkdev.read = vblk_read;
    u->blkdev.write = read_only ? NULL : vblk_write;
    u->blkdev.flush = has_flush ? vblk_flush : NULL;
    u->blkdev.ctx = u;
    u->ready = 1;
    u->dead = 0;

    if (disk_register(&u->blkdev) != 0) {
        u->ready = 0;
        hw_debug_str("VIRTIO_BLK_REG_FAIL\n");
        return -5;
    }

    hw_debug_str("VIRTIO_BLK ok dev=");
    hw_debug_str(u->blkdev.name);
    hw_debug_str(" sectors=");
    hw_debug_dec(capacity);
    hw_debug_str(" ro=");
    hw_debug_dec(read_only ? 1U : 0U);
    hw_debug_str(" flush=");
    hw_debug_dec(has_flush ? 1U : 0U);
    hw_debug_str("\n");
    return 0;
}

int virtio_blk_probe_debug(void)
{
    struct pci_device devs[VBLK_PCI_LIST];
    const int n = pci_scan(pci_cfg_read32, NULL, devs, VBLK_PCI_LIST);
    const int stored = n < 0 ? 0 : (n < VBLK_PCI_LIST ? n : VBLK_PCI_LIST);
    int found_any = 0;
    int first_err = 0;
    for (int i = 0; i < stored && g_unit_count < VBLK_MAX_DEVS; ++i) {
        if (virtio_pci_device_type(&devs[i]) != VIRTIO_DEV_BLK)
            continue;
        found_any = 1;
        int rc = vblk_init_one(&devs[i], g_unit_count);
        if (rc == 0) {
            ++g_unit_count;
        } else if (first_err == 0) {
            first_err = rc;
        }
    }
    if (!found_any) {
        hw_debug_str("VIRTIO_BLK_NONE\n");
        return -1;
    }
    return g_unit_count > 0U ? 0 : first_err;
}
