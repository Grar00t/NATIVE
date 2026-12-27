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

#define VBLK_DATA_ORDER 2U /* 16 KiB = 32 sectors per request */
#define VBLK_MAX_SECTORS ((4096U << VBLK_DATA_ORDER) / 512U)
#define VBLK_SPIN_LIMIT 60000000U

typedef struct {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
} vblk_req_hdr_t;

_Static_assert(sizeof(vblk_req_hdr_t) == 16U, "virtio-blk request header size");

static virtio_pci_dev_t g_dev;
static virtio_queue_t g_q;
static uint64_t g_hdr_phys;
static uint64_t g_data_phys;
static struct blkdev g_blkdev;
static int g_ready;
static int g_dead;

static void copy_bytes(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0U; i < n; ++i)
        d[i] = s[i];
}

static int vblk_submit(uint32_t type, uint64_t sector, uint32_t data_bytes, int is_write)
{
    if (!g_ready || g_dead)
        return -1;
    volatile vblk_req_hdr_t *hdr = (volatile vblk_req_hdr_t *)(uintptr_t)g_hdr_phys;
    volatile uint8_t *status = (volatile uint8_t *)(uintptr_t)(g_hdr_phys + sizeof(*hdr));
    hdr->type = type;
    hdr->reserved = 0U;
    hdr->sector = sector;
    *status = VBLK_S_PENDING;

    uint16_t d0 = 0U, d1 = 0U, d2 = 0U;
    if (virtio_vq_alloc_desc(&g_q, &d0) != 0)
        return -2;
    if (data_bytes > 0U && virtio_vq_alloc_desc(&g_q, &d1) != 0) {
        virtio_vq_free_chain(&g_q, d0);
        return -2;
    }
    if (virtio_vq_alloc_desc(&g_q, &d2) != 0) {
        if (data_bytes > 0U)
            virtio_vq_free_chain(&g_q, d1);
        virtio_vq_free_chain(&g_q, d0);
        return -2;
    }

    g_q.desc[d0].addr = g_hdr_phys;
    g_q.desc[d0].len = (uint32_t)sizeof(*hdr);
    g_q.desc[d0].flags = VIRTIO_VRING_DESC_F_NEXT;
    g_q.desc[d0].next = data_bytes > 0U ? d1 : d2;

    if (data_bytes > 0U) {
        g_q.desc[d1].addr = g_data_phys;
        g_q.desc[d1].len = data_bytes;
        g_q.desc[d1].flags =
            (uint16_t)(VIRTIO_VRING_DESC_F_NEXT | (is_write ? 0U : VIRTIO_VRING_DESC_F_WRITE));
        g_q.desc[d1].next = d2;
    }

    g_q.desc[d2].addr = g_hdr_phys + sizeof(*hdr);
    g_q.desc[d2].len = 1U;
    g_q.desc[d2].flags = VIRTIO_VRING_DESC_F_WRITE;
    g_q.desc[d2].next = 0U;

    virtio_vq_submit(&g_q, d0);

    uint32_t used_id = 0U, used_len = 0U;
    int rc = 0;
    for (uint32_t spin = 0U; spin < VBLK_SPIN_LIMIT; ++spin) {
        rc = virtio_vq_pop_used(&g_q, &used_id, &used_len);
        if (rc != 0)
            break;
        __asm__ volatile("pause");
    }
    if (rc != 1 || used_id != d0) {
        g_dead = 1;
        return -3;
    }
    virtio_vq_free_chain(&g_q, d0);
    return (*status == VBLK_S_OK) ? 0 : -4;
}

static int vblk_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    (void)ctx;
    uint8_t *out = (uint8_t *)buf;
    if (!buf || !count || lba >= g_blkdev.sectors || count > g_blkdev.sectors - lba)
        return -1;
    while (count > 0U) {
        const uint32_t n = count > VBLK_MAX_SECTORS ? VBLK_MAX_SECTORS : count;
        const uint32_t bytes = n * 512U;
        if (vblk_submit(VBLK_T_IN, lba, bytes, 0) != 0)
            return -1;
        copy_bytes(out, (const void *)(uintptr_t)g_data_phys, bytes);
        out += bytes;
        lba += n;
        count -= n;
    }
    return 0;
}

static int vblk_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    (void)ctx;
    const uint8_t *in = (const uint8_t *)buf;
    if (!buf || !count || lba >= g_blkdev.sectors || count > g_blkdev.sectors - lba)
        return -1;
    while (count > 0U) {
        const uint32_t n = count > VBLK_MAX_SECTORS ? VBLK_MAX_SECTORS : count;
        const uint32_t bytes = n * 512U;
        copy_bytes((void *)(uintptr_t)g_data_phys, in, bytes);
        if (vblk_submit(VBLK_T_OUT, lba, bytes, 1) != 0)
            return -1;
        in += bytes;
        lba += n;
        count -= n;
    }
    return 0;
}

static int vblk_flush(void *ctx)
{
    (void)ctx;
    return vblk_submit(VBLK_T_FLUSH, 0ULL, 0U, 0) == 0 ? 0 : -1;
}

int virtio_blk_probe_debug(void)
{
    struct pci_device devs[VBLK_PCI_LIST];
    const struct pci_device *found = NULL;
    const int n = pci_scan(pci_cfg_read32, NULL, devs, VBLK_PCI_LIST);
    const int stored = n < 0 ? 0 : (n < VBLK_PCI_LIST ? n : VBLK_PCI_LIST);
    for (int i = 0; i < stored; ++i) {
        if (virtio_pci_device_type(&devs[i]) == VIRTIO_DEV_BLK) {
            found = &devs[i];
            break;
        }
    }
    if (!found) {
        hw_debug_str("VIRTIO_BLK_NONE\n");
        return -1;
    }

    const uint64_t wanted = VIRTIO_F_VERSION_1 | VBLK_F_RO | VBLK_F_FLUSH;
    if (virtio_pci_init(&g_dev, found, wanted, VIRTIO_F_VERSION_1) != 0) {
        hw_debug_str("VIRTIO_BLK_INIT_FAIL\n");
        return -2;
    }

    uint64_t capacity = 0ULL;
    if (virtio_pci_dev_r64(&g_dev, 0U, &capacity) != 0 || capacity == 0ULL) {
        virtio_pci_fail(&g_dev);
        hw_debug_str("VIRTIO_BLK_CAP_FAIL\n");
        return -3;
    }

    g_hdr_phys = dma_alloc_pages(0U);
    g_data_phys = dma_alloc_pages(VBLK_DATA_ORDER);
    if (!g_hdr_phys || !g_data_phys ||
        virtio_pci_queue_setup(&g_dev, &g_q, VBLK_Q_REQUEST, 16U) != 0) {
        virtio_pci_fail(&g_dev);
        hw_debug_str("VIRTIO_BLK_QUEUE_FAIL\n");
        return -4;
    }

    virtio_pci_driver_ok(&g_dev);
    const bool read_only = (g_dev.features & VBLK_F_RO) != 0ULL;
    const bool has_flush = (g_dev.features & VBLK_F_FLUSH) != 0ULL;

    g_blkdev.name[0] = 'v';
    g_blkdev.name[1] = 'd';
    g_blkdev.name[2] = 'a';
    g_blkdev.name[3] = '\0';
    g_blkdev.sectors = capacity;
    g_blkdev.sector_size = 512U;
    g_blkdev.read = vblk_read;
    g_blkdev.write = read_only ? NULL : vblk_write;
    g_blkdev.flush = has_flush ? vblk_flush : NULL;
    g_blkdev.ctx = NULL;
    g_ready = 1;
    g_dead = 0;

    if (disk_register(&g_blkdev) != 0) {
        g_ready = 0;
        hw_debug_str("VIRTIO_BLK_REG_FAIL\n");
        return -5;
    }

    hw_debug_str("VIRTIO_BLK ok sectors=");
    hw_debug_dec(capacity);
    hw_debug_str(" ro=");
    hw_debug_dec(read_only ? 1U : 0U);
    hw_debug_str(" flush=");
    hw_debug_dec(has_flush ? 1U : 0U);
    hw_debug_str("\n");
    return 0;
}
