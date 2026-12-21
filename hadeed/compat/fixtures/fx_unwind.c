/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * fx_unwind.dll: frames for the unwinder. unw_fp keeps an RBP frame (alloca); unw_big has
 * an 8 KiB frame and saves every nonvolatile register and XMM6/XMM7, then zeroes them
 * before calling back, so only correct unwinding can recover the caller's values. */
typedef void (*capture_fn)(void);

__attribute__((noinline)) int unw_big(capture_fn capture, int n) {
    volatile char buf[8192];
    for (int i = 0; i < n; ++i) {
        buf[(i * 64) % 8192] = (char)i;
    }
    __asm__ volatile (
        "xorl %%ebx, %%ebx\n\txorl %%esi, %%esi\n\txorl %%edi, %%edi\n\t"
        "xorl %%ebp, %%ebp\n\txorl %%r12d, %%r12d\n\txorl %%r13d, %%r13d\n\t"
        "xorl %%r14d, %%r14d\n\txorl %%r15d, %%r15d\n\t"
        "xorps %%xmm6, %%xmm6\n\txorps %%xmm7, %%xmm7"
        ::: "rbx", "rsi", "rdi", "rbp", "r12", "r13", "r14", "r15", "xmm6", "xmm7", "memory");
    capture();
    int sum = 0;
    for (int i = 0; i < n; ++i) {
        sum += buf[(i * 64) % 8192];
    }
    return sum;
}

int unw_fp(capture_fn capture, int n) {
    volatile char *p = __builtin_alloca((unsigned)n * 16U + 16U);
    p[0] = 1;
    const int r = unw_big(capture, n);
    return r + p[0];
}

int DllMain(void *module, unsigned reason, void *reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
    return 1;
}
