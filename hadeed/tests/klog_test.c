/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "klog.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    size_t len = 99U;
    klog_reset();
    (void)klog_data(&len);
    assert(len == 0U);

    const char *msg = "HADEED_DESKTOP_READY 1024x768\n";
    for (size_t i = 0U; msg[i] != '\0'; ++i)
        klog_put_char((uint8_t)msg[i]);

    const char *got = klog_data(&len);
    assert(len == strlen(msg));
    assert(memcmp(got, msg, len) == 0);

    /* Fill past capacity: must truncate cleanly without overflowing. */
    for (size_t i = 0U; i < HADEED_KLOG_CAP + 256U; ++i)
        klog_put_char('A');
    got = klog_data(&len);
    assert(len == HADEED_KLOG_CAP);
    assert(memcmp(got, msg, strlen(msg)) == 0);
    assert(got[HADEED_KLOG_CAP - 1U] == 'A');

    klog_reset();
    (void)klog_data(&len);
    assert(len == 0U);

    puts("KLOG_TEST=PASS");
    return 0;
}
