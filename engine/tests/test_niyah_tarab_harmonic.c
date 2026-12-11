#include "niyah/tarab_core.h"
#include "niyah/harmonic_gemm.h"
#include <stdio.h>
#include <math.h>
static int fail = 0;
static void check(int c, const char *n) { if (!c) { printf("FAIL %s\n", n); fail = 1; } }
int main(void) {
    tarab_t s; tarab_init(&s);
    static float x[160000];
    for (int i = 0; i < 160000; i++) x[i] = 0;
    for (int b = 5000; b < 160000; b += 8000)
        for (int i = b; i < b + 200 && i < 160000; i++) x[i] = 0.8f;
    tarab_event_t ev[1024];
    size_t n = tarab_process(&s, x, 160000, ev, 1024);
    check(n == 40, "events==40 synthetic");
    double total = 0, direct = 0;
    for (size_t i = 0; i < n; i++) {
        double A[1] = {(double)ev[i].strength};
        double B[1] = {1.0};
        double C[1] = {0};
        harmonic_gemm(A, B, C, 1, 1, 1, 1.0, 0.0);
        total += C[0];
        direct += harmonic_mul((double)ev[i].strength, 1.0, 1.0);
    }
    check(fabs(total - direct) < 1e-9, "gemm==direct");
    check(fabs(harmonic_mul(2.0, 2.0, 1.0) - 2.0) < 1e-5, "harmonic_mul(2,2,1)~2");
    check(harmonic_mul(0.0, 5.0, 1.0) == 0.0, "harmonic_mul(0,5,1)==0");
    double A2[1] = {2.0}, B2[1] = {1.0}, C0[1] = {0}, C5[1] = {0};
    harmonic_gemm(A2, B2, C0, 1, 1, 1, 1.0, 0.0);
    harmonic_gemm(A2, B2, C5, 1, 1, 1, 1.0, 0.5);
    check(fabs(C5[0] - C0[0] * 0.5) < 1e-9, "decay 0.5 halves C");
    printf(fail ? "FAIL\n" : "PASS tarab_harmonic events=40 total_signal=%f\n", total);
    return fail;
}
