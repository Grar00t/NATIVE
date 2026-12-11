/*
 * Bounded Harmonic GEMM Core Implementation (C11)
 */

#include "niyah/harmonic_gemm.h"

void harmonic_gemm(const double *A, const double *B, double *C,
                   int N, int K, int M,
                   double alpha, double decay_rate) {
    double scale = 1.0 - decay_rate;
    for (int i = 0; i < N; i++) {
        for (int j = 0; j < M; j++) {
            double sum = 0.0;
            for (int k = 0; k < K; k++) {
                double a_val = A[i * K + k];
                double b_val = B[k * M + j];
                sum += harmonic_mul(a_val, b_val, alpha);
            }
            C[i * M + j] = sum * scale;
        }
    }
}
