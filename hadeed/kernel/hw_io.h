/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_HW_IO_H
#define HADEED_KERNEL_HW_IO_H

/* Port I/O, MMIO accessors and debug console output shared by drivers. */

#include <stdint.h>
#ifndef HADEED_HOST_TEST
#include "klog.h"
#endif

static inline void hw_outb(uint16_t port, uint8_t v)
{
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port) : "memory");
}

static inline void hw_outw(uint16_t port, uint16_t v)
{
    __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port) : "memory");
}

static inline void hw_outl(uint16_t port, uint32_t v)
{
    __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(port) : "memory");
}

static inline uint8_t hw_inb(uint16_t port)
{
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port) : "memory");
    return v;
}

static inline uint16_t hw_inw(uint16_t port)
{
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port) : "memory");
    return v;
}

static inline uint32_t hw_inl(uint16_t port)
{
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port) : "memory");
    return v;
}

/* About one microsecond: a write to the POST diagnostic port. */
static inline void hw_io_delay(void)
{
    hw_outb(0x80U, 0U);
}

static inline void hw_barrier(void)
{
    __asm__ volatile("" : : : "memory");
}

static inline void hw_debug_char(uint8_t ch)
{
    hw_outb(0xe9U, ch);
#ifndef HADEED_HOST_TEST
    klog_put_char(ch);
#endif
}

static inline void hw_debug_str(const char *s)
{
    while (*s)
        hw_debug_char((uint8_t)*s++);
}

static inline void hw_debug_hex(uint64_t v, unsigned digits)
{
    static const char hex[] = "0123456789abcdef";
    hw_debug_str("0x");
    while (digits--)
        hw_debug_char((uint8_t)hex[(v >> (digits * 4U)) & 0xfU]);
}

static inline void hw_debug_dec(uint64_t v)
{
    char digits[20];
    unsigned n = 0;
    do {
        digits[n++] = (char)('0' + v % 10U);
        v /= 10U;
    } while (v);
    while (n)
        hw_debug_char((uint8_t)digits[--n]);
}

#endif /* HADEED_KERNEL_HW_IO_H */
