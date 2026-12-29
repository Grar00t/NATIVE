/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/* VirtIO 1.0 GPU 2D driver (PCI 1af4:1050): controlq/cursorq, scanout 0. */
#include "virtio_gpu.h"

#include <stddef.h>

#include "dma.h"
#include "hw_io.h"
#include "memory.h"
#include "pci.h"
#include "virtio_pci.h"

#define GPU_CONTROLQ 0U
#define GPU_CURSORQ  1U
#define GPU_QUEUE_SZ 16U

#define GPU_SCANOUT_ID   0U
#define GPU_RESOURCE_ID  1U
#define GPU_MIN_W        1024U
#define GPU_MIN_H        768U
#define GPU_MAX_W        1920U
#define GPU_MAX_H        1080U
#define GPU_BACKING_ORD  11U /* 8 MiB: covers 1920x1080x4 (8,294,400 B) */
#define GPU_BACKING_MAX  (1920U * 1080U * 4U)
#define GPU_TIMEOUT      10000000U

#define GPU_CMD_GET_DISPLAY_INFO        0x0100U
#define GPU_CMD_RESOURCE_CREATE_2D      0x0101U
#define GPU_CMD_RESOURCE_UNREF          0x0102U
#define GPU_CMD_SET_SCANOUT             0x0103U
#define GPU_CMD_RESOURCE_FLUSH          0x0104U
#define GPU_CMD_TRANSFER_TO_HOST_2D     0x0105U
#define GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106U
#define GPU_CMD_RESOURCE_DETACH_BACKING 0x0107U
#define GPU_CMD_MOVE_CURSOR             0x0301U

#define GPU_RESP_OK_NODATA       0x1100U
#define GPU_RESP_OK_DISPLAY_INFO 0x1101U

#define GPU_FORMAT_B8G8R8X8_UNORM 2U
#define GPU_MAX_SCANOUTS          16U

typedef struct {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint32_t padding;
} gpu_ctrl_hdr_t;

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} gpu_rect_t;

typedef struct {
    gpu_rect_t r;
    uint32_t enabled;
    uint32_t flags;
} gpu_display_one_t;

typedef struct {
    gpu_ctrl_hdr_t hdr;
    gpu_display_one_t pmodes[GPU_MAX_SCANOUTS];
} gpu_resp_display_info_t;

typedef struct {
    gpu_ctrl_hdr_t hdr;
    uint32_t resource_id;
    uint32_t format;
    uint32_t width;
    uint32_t height;
} gpu_resource_create_2d_t;

typedef struct {
    gpu_ctrl_hdr_t hdr;
    uint32_t resource_id;
    uint32_t padding;
} gpu_resource_unref_t;

typedef struct {
    gpu_ctrl_hdr_t hdr;
    uint32_t resource_id;
    uint32_t nr_entries;
    uint64_t addr;
    uint32_t length;
    uint32_t padding;
} gpu_resource_attach_backing_t;

typedef struct {
    gpu_ctrl_hdr_t hdr;
    gpu_rect_t r;
    uint32_t scanout_id;
    uint32_t resource_id;
} gpu_set_scanout_t;

typedef struct {
    gpu_ctrl_hdr_t hdr;
    gpu_rect_t r;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t padding;
} gpu_transfer_to_host_2d_t;

typedef struct {
    gpu_ctrl_hdr_t hdr;
    gpu_rect_t r;
    uint32_t resource_id;
    uint32_t padding;
} gpu_resource_flush_t;

typedef struct {
    gpu_ctrl_hdr_t hdr;
    uint32_t scanout_id;
    uint32_t x;
    uint32_t y;
    uint32_t padding;
    uint32_t resource_id;
    uint32_t hot_x;
    uint32_t hot_y;
    uint32_t padding2;
} gpu_update_cursor_t;

_Static_assert(sizeof(gpu_ctrl_hdr_t) == 24U, "gpu_ctrl_hdr size");
_Static_assert(sizeof(gpu_rect_t) == 16U, "gpu_rect size");
_Static_assert(sizeof(gpu_display_one_t) == 24U, "gpu_display_one size");
_Static_assert(sizeof(gpu_resp_display_info_t) == 24U + 16U * 24U, "display info size");

static virtio_pci_dev_t g_dev;
static virtio_queue_t g_ctrlq;
static virtio_queue_t g_cursorq;
static uint64_t g_cmd_phys;
static uint64_t g_resp_phys;
static uint8_t *g_cmd_buf;
static uint8_t *g_resp_buf;
static uint64_t g_fb_phys;
static uint32_t *g_fb_ptr;
static uint32_t g_fb_cap;
static uint32_t g_width;
static uint32_t g_height;
static bool g_active;
static bool g_dead;

static void zero_bytes(void *dst, uint32_t n)
{
    uint8_t *p = (uint8_t *)dst;
    for (uint32_t i = 0U; i < n; ++i) p[i] = 0U;
}

static int gpu_cmd_sync(virtio_queue_t *q, uint32_t cmd_len, uint32_t resp_len,
                        uint32_t *out_resp_type)
{
    if (g_dead || !g_cmd_buf || !g_resp_buf) return -1;
    zero_bytes(g_resp_buf, resp_len);

    uint16_t d0 = 0U, d1 = 0U;
    if (virtio_vq_alloc_desc(q, &d0) != 0) return -2;
    if (virtio_vq_alloc_desc(q, &d1) != 0) {
        virtio_vq_free_chain(q, d0);
        return -2;
    }

    q->desc[d0].addr = g_cmd_phys;
    q->desc[d0].len = cmd_len;
    q->desc[d0].flags = VIRTIO_VRING_DESC_F_NEXT;
    q->desc[d0].next = d1;

    q->desc[d1].addr = g_resp_phys;
    q->desc[d1].len = resp_len;
    q->desc[d1].flags = VIRTIO_VRING_DESC_F_WRITE;
    q->desc[d1].next = 0U;

    virtio_vq_submit(q, d0);

    uint32_t id = 0U, len = 0U;
    for (uint32_t i = 0U; i < GPU_TIMEOUT; ++i) {
        const int rc = virtio_vq_pop_used(q, &id, &len);
        if (rc == 1) {
            if (id != d0) {
                g_dead = true;
                return -4;
            }
            virtio_vq_free_chain(q, d0);
            const gpu_ctrl_hdr_t *rh = (const gpu_ctrl_hdr_t *)g_resp_buf;
            if (out_resp_type) *out_resp_type = rh->type;
            return 0;
        }
        if (rc < 0) {
            g_dead = true;
            return -4;
        }
        __asm__ volatile ("pause");
    }
    g_dead = true;
    return -3;
}

static int gpu_create_scanout(uint32_t w, uint32_t h)
{
    uint32_t resp = 0U;
    gpu_resource_create_2d_t *c2d = (gpu_resource_create_2d_t *)g_cmd_buf;
    zero_bytes(c2d, (uint32_t)sizeof(*c2d));
    c2d->hdr.type = GPU_CMD_RESOURCE_CREATE_2D;
    c2d->resource_id = GPU_RESOURCE_ID;
    c2d->format = GPU_FORMAT_B8G8R8X8_UNORM;
    c2d->width = w;
    c2d->height = h;
    if (gpu_cmd_sync(&g_ctrlq, (uint32_t)sizeof(*c2d),
                     (uint32_t)sizeof(gpu_ctrl_hdr_t), &resp) != 0 ||
        resp != GPU_RESP_OK_NODATA)
        return -1;

    gpu_resource_attach_backing_t *ab = (gpu_resource_attach_backing_t *)g_cmd_buf;
    zero_bytes(ab, (uint32_t)sizeof(*ab));
    ab->hdr.type = GPU_CMD_RESOURCE_ATTACH_BACKING;
    ab->resource_id = GPU_RESOURCE_ID;
    ab->nr_entries = 1U;
    ab->addr = g_fb_phys;
    ab->length = w * h * 4U;
    if (gpu_cmd_sync(&g_ctrlq, (uint32_t)sizeof(*ab),
                     (uint32_t)sizeof(gpu_ctrl_hdr_t), &resp) != 0 ||
        resp != GPU_RESP_OK_NODATA)
        return -2;

    gpu_set_scanout_t *ss = (gpu_set_scanout_t *)g_cmd_buf;
    zero_bytes(ss, (uint32_t)sizeof(*ss));
    ss->hdr.type = GPU_CMD_SET_SCANOUT;
    ss->r.width = w;
    ss->r.height = h;
    ss->scanout_id = GPU_SCANOUT_ID;
    ss->resource_id = GPU_RESOURCE_ID;
    if (gpu_cmd_sync(&g_ctrlq, (uint32_t)sizeof(*ss),
                     (uint32_t)sizeof(gpu_ctrl_hdr_t), &resp) != 0 ||
        resp != GPU_RESP_OK_NODATA)
        return -3;

    g_width = w;
    g_height = h;
    return 0;
}

static void gpu_unref_resource(void)
{
    uint32_t resp = 0U;
    gpu_resource_unref_t *ur = (gpu_resource_unref_t *)g_cmd_buf;
    zero_bytes(ur, (uint32_t)sizeof(*ur));
    ur->hdr.type = GPU_CMD_RESOURCE_UNREF;
    ur->resource_id = GPU_RESOURCE_ID;
    (void)gpu_cmd_sync(&g_ctrlq, (uint32_t)sizeof(*ur),
                       (uint32_t)sizeof(gpu_ctrl_hdr_t), &resp);
}

int virtio_gpu_probe(void)
{
    if (g_active) return 0;
    static struct pci_device devs[64];
    const int n = pci_scan(pci_cfg_read32, 0, devs, 64);
    const int stored = n < 0 ? 0 : (n < 64 ? n : 64);
    const struct pci_device *found = NULL;
    for (int i = 0; i < stored; ++i) {
        if (virtio_pci_device_type(&devs[i]) == VIRTIO_DEV_GPU) {
            found = &devs[i];
            break;
        }
    }
    if (!found) return -1;

    if (virtio_pci_init(&g_dev, found, VIRTIO_F_VERSION_1, VIRTIO_F_VERSION_1) != 0)
        return -2;

    if (virtio_pci_queue_setup(&g_dev, &g_ctrlq, GPU_CONTROLQ, GPU_QUEUE_SZ) != 0 ||
        virtio_pci_queue_setup(&g_dev, &g_cursorq, GPU_CURSORQ, GPU_QUEUE_SZ) != 0) {
        virtio_pci_fail(&g_dev);
        return -3;
    }

    const uint64_t io_page = dma_alloc_pages(0U);
    if (!io_page) {
        virtio_pci_fail(&g_dev);
        return -4;
    }
    g_cmd_phys = io_page;
    g_resp_phys = io_page + 2048U;
    g_cmd_buf = (uint8_t *)(unsigned long)g_cmd_phys;
    g_resp_buf = (uint8_t *)(unsigned long)g_resp_phys;

    /* Allocate backing memory for up to 1920x1080x4 (8 MiB = order 11, or
     * step down to 1024x768x4 = 3 MiB = order 10 if memory is tight). */
    g_fb_phys = dma_alloc_pages(GPU_BACKING_ORD);
    g_fb_cap = g_fb_phys ? (4096U << GPU_BACKING_ORD) : 0U;
    if (!g_fb_phys) {
        g_fb_phys = dma_alloc_pages(10U); /* 4 MiB: covers 1024x768x4 */
        g_fb_cap = g_fb_phys ? (4096U << 10U) : 0U;
    }
    if (!g_fb_phys) {
        virtio_pci_fail(&g_dev);
        return -5;
    }
    if (g_fb_cap > GPU_BACKING_MAX) g_fb_cap = GPU_BACKING_MAX;
    g_fb_ptr = (uint32_t *)(unsigned long)g_fb_phys;
    zero_bytes(g_fb_ptr, g_fb_cap);

    g_dead = false;
    virtio_pci_driver_ok(&g_dev);

    uint32_t w = GPU_MIN_W, h = GPU_MIN_H, resp = 0U;
    gpu_ctrl_hdr_t *info_cmd = (gpu_ctrl_hdr_t *)g_cmd_buf;
    zero_bytes(info_cmd, (uint32_t)sizeof(*info_cmd));
    info_cmd->type = GPU_CMD_GET_DISPLAY_INFO;
    if (gpu_cmd_sync(&g_ctrlq, (uint32_t)sizeof(*info_cmd),
                     (uint32_t)sizeof(gpu_resp_display_info_t), &resp) == 0 &&
        resp == GPU_RESP_OK_DISPLAY_INFO) {
        const gpu_resp_display_info_t *di = (const gpu_resp_display_info_t *)g_resp_buf;
        if (di->pmodes[0].enabled &&
            di->pmodes[0].r.width >= GPU_MIN_W && di->pmodes[0].r.width <= GPU_MAX_W &&
            di->pmodes[0].r.height >= GPU_MIN_H && di->pmodes[0].r.height <= GPU_MAX_H &&
            (uint64_t)di->pmodes[0].r.width * di->pmodes[0].r.height * 4ULL <= g_fb_cap) {
            w = di->pmodes[0].r.width;
            h = di->pmodes[0].r.height;
        }
    }

    if (gpu_create_scanout(w, h) != 0) {
        virtio_pci_fail(&g_dev);
        return -6;
    }
    g_active = true;
    hw_debug_str("VIRTIO_GPU up ");
    hw_debug_dec(g_width);
    hw_debug_str("x");
    hw_debug_dec(g_height);
    hw_debug_str("\n");
    return 0;
}

bool virtio_gpu_active(void) { return g_active && !g_dead; }
uint32_t virtio_gpu_width(void) { return g_width; }
uint32_t virtio_gpu_height(void) { return g_height; }
uint32_t virtio_gpu_pitch(void) { return g_width * 4U; }
uint32_t *virtio_gpu_framebuffer(void) { return g_active ? g_fb_ptr : NULL; }

int virtio_gpu_set_mode(uint32_t width, uint32_t height)
{
    if (!g_active || g_dead) return -1;
    if (width < GPU_MIN_W || width > GPU_MAX_W ||
        height < GPU_MIN_H || height > GPU_MAX_H)
        return -2;
    if ((uint64_t)width * height * 4ULL > g_fb_cap) return -3;
    gpu_unref_resource();
    if (gpu_create_scanout(width, height) != 0) {
        g_dead = true;
        return -4;
    }
    return 0;
}

int virtio_gpu_flush_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (!g_active || g_dead || w == 0U || h == 0U) return -1;
    if (x >= g_width || y >= g_height) return 0;
    if (w > g_width - x) w = g_width - x;
    if (h > g_height - y) h = g_height - y;

    uint32_t resp = 0U;
    gpu_transfer_to_host_2d_t *tx = (gpu_transfer_to_host_2d_t *)g_cmd_buf;
    zero_bytes(tx, (uint32_t)sizeof(*tx));
    tx->hdr.type = GPU_CMD_TRANSFER_TO_HOST_2D;
    tx->r.x = x;
    tx->r.y = y;
    tx->r.width = w;
    tx->r.height = h;
    tx->offset = ((uint64_t)y * g_width + x) * 4ULL;
    tx->resource_id = GPU_RESOURCE_ID;
    if (gpu_cmd_sync(&g_ctrlq, (uint32_t)sizeof(*tx),
                     (uint32_t)sizeof(gpu_ctrl_hdr_t), &resp) != 0 ||
        resp != GPU_RESP_OK_NODATA)
        return -2;

    gpu_resource_flush_t *fl = (gpu_resource_flush_t *)g_cmd_buf;
    zero_bytes(fl, (uint32_t)sizeof(*fl));
    fl->hdr.type = GPU_CMD_RESOURCE_FLUSH;
    fl->r.x = x;
    fl->r.y = y;
    fl->r.width = w;
    fl->r.height = h;
    fl->resource_id = GPU_RESOURCE_ID;
    if (gpu_cmd_sync(&g_ctrlq, (uint32_t)sizeof(*fl),
                     (uint32_t)sizeof(gpu_ctrl_hdr_t), &resp) != 0 ||
        resp != GPU_RESP_OK_NODATA)
        return -3;
    return 0;
}

int virtio_gpu_flush_full(void)
{
    return virtio_gpu_flush_rect(0U, 0U, g_width, g_height);
}

int virtio_gpu_move_cursor(uint32_t x, uint32_t y)
{
    if (!g_active || g_dead) return -1;
    uint32_t resp = 0U;
    gpu_update_cursor_t *mc = (gpu_update_cursor_t *)g_cmd_buf;
    zero_bytes(mc, (uint32_t)sizeof(*mc));
    mc->hdr.type = GPU_CMD_MOVE_CURSOR;
    mc->scanout_id = GPU_SCANOUT_ID;
    mc->x = x;
    mc->y = y;
    return gpu_cmd_sync(&g_cursorq, (uint32_t)sizeof(*mc),
                        (uint32_t)sizeof(gpu_ctrl_hdr_t), &resp);
}
