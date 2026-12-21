/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * fx_mid.dll: imports fx_base.dll; its .def adds forwarders by name, by ordinal and a
 * loop that never ends. */
int base_add(int a, int b);

int mid_calc(int x) { return base_add(x, 100) * 2; }

int DllMain(void *module, unsigned reason, void *reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
    return 1;
}
