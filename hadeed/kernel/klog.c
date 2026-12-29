/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "klog.h"

static char klog_buf[HADEED_KLOG_CAP];
static size_t klog_len;

void klog_put_char(uint8_t ch)
{
    if (klog_len < HADEED_KLOG_CAP)
        klog_buf[klog_len++] = (char)ch;
}

const char *klog_data(size_t *out_len)
{
    if (out_len)
        *out_len = klog_len;
    return klog_buf;
}

void klog_reset(void)
{
    klog_len = 0U;
}
