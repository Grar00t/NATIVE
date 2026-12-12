/*
 * Bounded Harmonic GEMM Core Header (C11)
 * Mathematical Invariant: H(a,b) = 0 if a <= 0 or b <= 0.
 * Eliminates unbounded compounding.
 */

#ifndef HARMONIC_GEMM_H
#define HARMONIC_GEMM_H

#ifdef __cplusplus
extern "C" {
#endif

#define HARMONIC_EPSILON 1e-6

static inline double harmonic_mul(double a, double b, double alpha) {
    if (a <= 0.0 || b <= 0.0) {
        return 0.0;
    }
    return (2.0 * alpha * a * b) / (a + b + HARMONIC_EPSILON);
}

void harmonic_gemm(const double *A, const double *B, double *C,
                   int N, int K, int M,
                   double alpha, double decay_rate);

#ifdef __cplusplus
}
#endif

#endif /* HARMONIC_GEMM_H */
