/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "delay.h"
#include "hw_io.h"

#define PIT_CHANNEL2 0x42U
#define PIT_COMMAND 0x43U
#define PORT_B 0x61U
#define PORT_B_GATE2 0x01U
#define PORT_B_SPEAKER 0x02U
#define PORT_B_OUT2 0x20U
#define PIT_CHANNEL2_ONE_SHOT 0xb0U /* low byte then high byte, mode 0 */
#define MEASURE_MS 10U
#define MEASURE_COUNT 11932U        /* 10 ms at 1193182 Hz */
/* The measurement gives up after this many cycles: 80 ms at 5 GHz. */
#define MEASURE_LIMIT 400000000ULL
/* Used when channel 2 does not count. Too high only makes waits longer. */
#define CYCLES_PER_MS_DEFAULT 5000000ULL
#define CYCLES_PER_MS_MIN 10000ULL

static uint64_t cycles_per_ms;

static uint64_t cycles(void)
{
    uint32_t low, high;
    __asm__ volatile("lfence; rdtsc" : "=a"(low), "=d"(high) : : "memory");
    return ((uint64_t)high << 32) | low;
}

void delay_init(void)
{
    const uint8_t port_b = hw_inb(PORT_B);
    hw_outb(PORT_B, (uint8_t)((port_b & ~PORT_B_SPEAKER) | PORT_B_GATE2));
    hw_outb(PIT_COMMAND, PIT_CHANNEL2_ONE_SHOT);
    hw_outb(PIT_CHANNEL2, (uint8_t)(MEASURE_COUNT & 0xffU));
    hw_outb(PIT_CHANNEL2, (uint8_t)(MEASURE_COUNT >> 8));
    const uint64_t start = cycles();
    uint64_t spent = 0;
    int counted = 0;
    while (!counted && spent < MEASURE_LIMIT) {
        counted = (hw_inb(PORT_B) & PORT_B_OUT2) != 0U;
        spent = cycles() - start;
    }
    hw_outb(PORT_B, port_b);
    cycles_per_ms = counted ? spent / MEASURE_MS : CYCLES_PER_MS_DEFAULT;
    if (cycles_per_ms < CYCLES_PER_MS_MIN) cycles_per_ms = CYCLES_PER_MS_DEFAULT;
    hw_debug_str("DELAY_CYCLES_PER_MS ");
    hw_debug_dec(cycles_per_ms);
    hw_debug_str(counted ? "\n" : " default\n");
}

uint64_t delay_deadline(uint32_t ms)
{
    if (!cycles_per_ms) delay_init();
    return cycles() + (uint64_t)ms * cycles_per_ms;
}

int delay_passed(uint64_t deadline)
{
    return (int64_t)(cycles() - deadline) >= 0;
}

void delay_ms(uint32_t ms)
{
    const uint64_t end = delay_deadline(ms);
    while (!delay_passed(end)) __asm__ volatile("pause");
}

uint64_t delay_now_ms(void)
{
    if (!cycles_per_ms) delay_init();
    return cycles() / cycles_per_ms;
}
