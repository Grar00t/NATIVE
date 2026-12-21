/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * fx_base.dll: exports by name and ordinal, a TLS variable with a template value, a TLS
 * callback and a DllMain, laid out the way the MSVC CRT's tlssup does it. */
typedef void (*tls_callback_t)(void *module, unsigned long reason, void *reserved);

typedef struct {
    const void     *start;
    const void     *end;
    unsigned       *index;
    tls_callback_t *callbacks;
    unsigned        zero_fill;
    unsigned        characteristics;
} tls_directory_t;

int base_value = 1234;
int base_attach_count = 0;
int base_tls_cb_count = 0;
unsigned base_cb_reason = 0xFFFFFFFFU;

/* The linker sorts .tls before .tls$ (this module's variables) before .tls$ZZZ. */
__attribute__((section(".tls"))) char _tls_start = 0;
__attribute__((section(".tls$ZZZ"))) char _tls_end = 0;
unsigned _tls_index = 0;
static _Thread_local int t_counter = 5;

static void tls_callback(void *module, unsigned long reason, void *reserved) {
    (void)module;
    (void)reserved;
    ++base_tls_cb_count;
    base_cb_reason = (unsigned)reason;
}

__attribute__((section(".CRT$XLA"), used)) tls_callback_t __xl_a = 0;
__attribute__((section(".CRT$XLB"), used)) tls_callback_t __xl_b = tls_callback;
__attribute__((section(".CRT$XLZ"), used)) tls_callback_t __xl_z = 0;

__attribute__((used)) const tls_directory_t _tls_used = {
    &_tls_start, &_tls_end, &_tls_index, &__xl_a + 1, 0U, 0U,
};

int base_add(int a, int b) { return a + b; }
int base_tls_get(void) { return t_counter; }
void base_tls_bump(void) { ++t_counter; }

int DllMain(void *module, unsigned reason, void *reserved) {
    (void)module;
    (void)reserved;
    if (reason == 1U) {
        ++base_attach_count;
    }
    return 1;
}
