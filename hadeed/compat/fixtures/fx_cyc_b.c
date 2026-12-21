/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE. */
int a_seven(void);

int b_peek(void) { return 41; }
int b_call_a(void) { return a_seven(); }

int DllMain(void *module, unsigned reason, void *reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
    return 1;
}
