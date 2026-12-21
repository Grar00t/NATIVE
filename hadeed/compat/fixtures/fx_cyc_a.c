/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * fx_cyc_a.dll and fx_cyc_b.dll import each other. */
int b_peek(void);

int a_seven(void) { return 7; }
int a_val(void) { return 1 + b_peek(); }

int DllMain(void *module, unsigned reason, void *reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
    return 1;
}
