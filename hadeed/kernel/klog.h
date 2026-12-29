/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_KERNEL_KLOG_H
#define HADEED_KERNEL_KLOG_H

#include <stddef.h>
#include <stdint.h>

#define HADEED_KLOG_CAP 32768U

void klog_put_char(uint8_t ch);
const char *klog_data(size_t *out_len);
void klog_reset(void);

#endif /* HADEED_KERNEL_KLOG_H */
