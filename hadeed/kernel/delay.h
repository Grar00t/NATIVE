/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Time for code that runs before interrupts are on: the time stamp counter,
 * measured once against channel 2 of the PIT. */
#ifndef HADEED_KERNEL_DELAY_H
#define HADEED_KERNEL_DELAY_H

#include <stdint.h>

/* Measures the counter. The first use of the functions below does it too. */
void delay_init(void);
void delay_ms(uint32_t ms);
/* A moment ms from now, for delay_passed. */
uint64_t delay_deadline(uint32_t ms);
int delay_passed(uint64_t deadline);
/* Monotonic elapsed milliseconds from calibrated TSC (works with interrupts off). */
uint64_t delay_now_ms(void);

#endif
