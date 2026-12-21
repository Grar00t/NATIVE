/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * fx_app.exe: imports through every path the module set offers. */
int mid_calc(int x);
int mid_fwd(int a, int b);
int mid_fwd_ord(int a, int b);
int host_mul(int a, int b);
int a_val(void);
int base_tls_get(void);
void base_tls_bump(void);

int app_main(void *peb) {
    (void)peb;
    int r = mid_calc(1);          /* 202: through fx_mid into fx_base */
    r += mid_fwd(3, 4);           /* 7: forwarded by name */
    r += mid_fwd_ord(10, 20);     /* 30: forwarded by ordinal */
    r += host_mul(6, 7);          /* 42: the fallback resolver */
    r += a_val();                 /* 42: across the import cycle */
    r += base_tls_get();          /* 5: the TLS template */
    base_tls_bump();
    r += base_tls_get();          /* 6 */
    return r;                     /* 334 */
}
