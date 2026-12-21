/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * fx_fail.dll: refuses process attach. */
int fail_never(void) { return 0; }

int DllMain(void *module, unsigned reason, void *reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
    return 0;
}
