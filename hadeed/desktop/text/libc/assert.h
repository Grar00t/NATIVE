/* The kernel build defines NDEBUG; SheenBidi's assertions compile to nothing. */
#ifndef NDEBUG
#error "the freestanding text build has no assert"
#endif
#define assert(x) ((void)0)
