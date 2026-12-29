/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_VIRTIO_GPU_H
#define HADEED_KERNEL_VIRTIO_GPU_H

#include <stdbool.h>
#include <stdint.h>

#define PCI_DEVICE_VIRTIO_GPU 0x1050U

/*
 * Probes PCI for a VirtIO 1.0 GPU device (1af4:1050), sets up controlq (0)
 * and cursorq (1), queries display info, creates a B8G8R8X8 2D scanout
 * resource backed by DMA memory, and enables scanout 0.
 * Returns 0 on success, negative when absent or init fails (caller falls back
 * to VBE / UEFI GOP framebuffer).
 */
int virtio_gpu_probe(void);

bool virtio_gpu_active(void);
uint32_t virtio_gpu_width(void);
uint32_t virtio_gpu_height(void);
uint32_t virtio_gpu_pitch(void);
uint32_t *virtio_gpu_framebuffer(void);

/* Resizes the 2D scanout within the allocated backing buffer. 0 on success. */
int virtio_gpu_set_mode(uint32_t width, uint32_t height);

/* Transfers and flushes a dirty rectangle (clamped to scanout bounds). */
int virtio_gpu_flush_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
int virtio_gpu_flush_full(void);

/* Updates hardware cursor position on cursorq (queue 1). */
int virtio_gpu_move_cursor(uint32_t x, uint32_t y);

#endif /* HADEED_KERNEL_VIRTIO_GPU_H */
