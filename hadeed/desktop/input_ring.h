/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Single producer, single consumer queue between the PS/2 interrupt handler
 * and the event loop. */
#ifndef HADEED_INPUT_RING_H
#define HADEED_INPUT_RING_H

#define INPUT_RING_SIZE 512U
_Static_assert((INPUT_RING_SIZE & (INPUT_RING_SIZE - 1U)) == 0U, "ring size is a power of two");

struct input_ring {
    unsigned short slot[INPUT_RING_SIZE];
    unsigned head;    /* written by the producer only */
    unsigned tail;    /* written by the consumer only */
    unsigned overrun; /* set by the producer when a byte was lost */
};

static inline void input_ring_push(struct input_ring *ring, unsigned short value)
{
    const unsigned head = __atomic_load_n(&ring->head, __ATOMIC_RELAXED);
    if (head - __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE) == INPUT_RING_SIZE) {
        __atomic_store_n(&ring->overrun, 1U, __ATOMIC_RELEASE);
        return;
    }
    ring->slot[head & (INPUT_RING_SIZE - 1U)] = value;
    __atomic_store_n(&ring->head, head + 1U, __ATOMIC_RELEASE);
}

/* Returns 1 and the oldest value, or 0 when the queue is empty. */
static inline int input_ring_pop(struct input_ring *ring, unsigned short *value)
{
    const unsigned tail = __atomic_load_n(&ring->tail, __ATOMIC_RELAXED);
    if (tail == __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE)) return 0;
    *value = ring->slot[tail & (INPUT_RING_SIZE - 1U)];
    __atomic_store_n(&ring->tail, tail + 1U, __ATOMIC_RELEASE);
    return 1;
}

#endif
