/*
 * phalanx_gate.cu -- Niyah.Engine: immutable QKV policy and static VRAM arenas.
 *
 * Target: RTX 3060 / SM 8.6. Requires a CUDA toolkit and driver with VMM.
 * This .cu translation unit is CUDA C++; its public ABI and layout planner are C11.
 * No cuBLAS, framework, network, managed memory, device malloc, or telemetry.
 *
 * Build on Windows, in an x64 Visual Studio developer terminal:
 *   nvcc -O3 -std=c++17 -arch=sm_86 -lineinfo -Xptxas=-v \
 *        -DPHALANX_SELF_TEST phalanx_gate.cu cuda.lib -o phalanx_test.exe
 * Build on Linux/WSL with a working CUDA driver:
 *   nvcc -O3 -std=c++17 -arch=sm_86 -lineinfo -Xptxas=-v \
 *        -DPHALANX_SELF_TEST phalanx_gate.cu -lcuda -o phalanx_test
 * Library object: omit PHALANX_SELF_TEST and add -c.
 * Host-only checks, requiring no CUDA:
 *   cc -std=c11 -Wall -Wextra -Werror -pedantic -O2 -x c \
 *      -DPHALANX_HOST_TEST phalanx_gate.cu -o phalanx_host_test
 * C11 client declarations: define PHALANX_HEADER_ONLY before including this file.
 *
 * Windows DLL: define PHALANX_BUILD_DLL, add -shared, and link cuda.lib.
 * DLL clients: define PHALANX_HEADER_ONLY and PHALANX_USE_DLL.
 * scripts/Build-Phalanx.ps1 initializes MSVC, builds the DLL and tests,
 * and records commands, exit codes, source hashes, and logs under build/.
 * Presence of a test in this file does not establish that it has been run.
 * PHALANX_HOST_TEST exercises the actual C11 layout and overflow logic only.
 * PHALANX_SELF_TEST contains GPU parity, permission, and boundary tests to run
 * on the target. No test silently substitutes CPU execution for GPU execution.
 *
 * Trust boundary:
 *   - The host, CUDA driver, and kernels are trusted. Float input values are not.
 *   - ControlPlane contains validated dimensions, layout, and fixed weights.
 *     It is uploaded once, then cuMemSetAccess makes its GPU mapping READ ONLY.
 *   - DataPlane contains input vectors and QKV results. Their values never
 *     become pointers, dimensions, opcodes, or dispatch selectors.
 *   - VMM protection is page permission enforcement, not merely a const promise.
 *     Unmapped guard ranges separate the two mappings. Alignment does NOT
 *     isolate caches, timing, bandwidth, or the device from other workloads.
 *   - Trusted host code could change permissions or map aliases. Arbitrary
 *     hostile kernels/host code require an additional process/security boundary.
 *   - This is QKV projection, not Q*K^T, softmax, or a semantic prompt-injection
 *     defense. Instruction priority inside a model is not established by GEMM.
 *
 * Layout, all pitches measured in floats:
 *   input[token][input_pitch]
 *   weights[input_channel][output_pitch]
 *   output[token][output_pitch] = [Q | Q padding | K | K padding | V | V padding]
 * Each pitch/section is rounded to 64 floats = 256 bytes. Actual Q/K/V widths
 * may differ, permitting grouped-query configurations. Head reshaping remains
 * the caller's responsibility. Weights are FP32, never implicitly transposed.
 *
 * CPU producer: fill the pinned staging pointer in this exact layout and upload
 * once per batch. GPU producer: write directly to device_input on the returned
 * stream, then call phalanx_project_device: zero H2D bytes for that path. Mapped host RAM
 * is deliberately not used as GPU working memory on a discrete PCIe device.
 *
 * Lifetime: one host owner per gate; serialize its API calls. Device views belong
 * to the gate. Use its stream for producers/consumers, or establish AND complete
 * external dependencies before reuse/destruction. After upload, do not modify
 * pinned input until phalanx_wait/acquire succeeds. No allocations occur in
 * upload or projection. The API never calls cudaDeviceReset.
 */

#ifndef NIYAH_PHALANX_DECLARATIONS
#define NIYAH_PHALANX_DECLARATIONS
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
static_assert(sizeof(size_t) == 8 && sizeof(float) == 4,
              "Phalanx requires a 64-bit host and FP32");
#else
_Static_assert(sizeof(size_t) == 8 && sizeof(float) == 4,
               "Phalanx requires a 64-bit host and FP32");
#endif

#if defined(PHALANX_BUILD_DLL) && defined(PHALANX_USE_DLL)
#error "Choose PHALANX_BUILD_DLL or PHALANX_USE_DLL, not both."
#endif
#if defined(_WIN32) && defined(PHALANX_BUILD_DLL)
#define PHALANX_API __declspec(dllexport)
#elif defined(_WIN32) && defined(PHALANX_USE_DLL)
#define PHALANX_API __declspec(dllimport)
#else
#define PHALANX_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PhalanxGate PhalanxGate;
enum PhalanxCode {
    PH_OK = 0, PH_INVALID = 1, PH_OVERFLOW = 2, PH_UNSUPPORTED = 3,
    PH_HOST_MEMORY = 4, PH_DRIVER_ERROR = 5, PH_RUNTIME_ERROR = 6,
    PH_WRONG_CONTEXT = 7, PH_POISONED = 8
};
typedef struct PhalanxResult {
    int code;
    int native_code;                 /* CUresult or cudaError_t when applicable. */
    const char *operation;           /* Static string; never an owned allocation. */
} PhalanxResult;

typedef struct PhalanxLayout {
    uint32_t max_tokens, input_dim, q_dim, k_dim, v_dim;
    uint32_t input_pitch, output_pitch, q_pitch, k_pitch, v_pitch;
    size_t input_bytes, output_bytes, weight_bytes;
    size_t output_offset;            /* Byte offset within DataPlane. */
    size_t control_bytes, data_bytes;/* Unrounded sizes; VMM adds page rounding. */
} PhalanxLayout;

typedef struct PhalanxView {
    float *host_input;               /* Pinned CPU staging, not device mapped. */
    float *device_input;
    const float *device_qkv;
    void *stream;                    /* Cast to cudaStream_t in a CUDA client. */
    PhalanxLayout layout;
} PhalanxView;

typedef struct PhalanxMetrics {
    int registers_per_thread;
    size_t shared_bytes_per_block;
    size_t local_bytes_per_thread;
    int active_blocks_per_sm;
    double theoretical_occupancy;   /* Resource ceiling, not achieved occupancy. */
} PhalanxMetrics;

PHALANX_API PhalanxResult phalanx_plan(uint32_t max_tokens, uint32_t input_dim,
    uint32_t q_dim, uint32_t k_dim, uint32_t v_dim, PhalanxLayout *out);
PHALANX_API PhalanxResult phalanx_create(int device, uint32_t max_tokens, uint32_t input_dim,
    uint32_t q_dim, uint32_t k_dim, uint32_t v_dim,
    const float *packed_weights, size_t weight_count, PhalanxGate **out);
PHALANX_API PhalanxResult phalanx_acquire(PhalanxGate *gate, PhalanxView *out);
PHALANX_API PhalanxResult phalanx_upload(PhalanxGate *gate, uint32_t tokens);
PHALANX_API PhalanxResult phalanx_project(PhalanxGate *gate, uint32_t tokens);
PHALANX_API PhalanxResult phalanx_project_device(PhalanxGate *gate, uint32_t tokens);
PHALANX_API PhalanxResult phalanx_wait(PhalanxGate *gate);
PHALANX_API PhalanxResult phalanx_readback(PhalanxGate *gate, float *out, size_t float_capacity);
PHALANX_API PhalanxResult phalanx_metrics(PhalanxGate *gate, PhalanxMetrics *out);
PHALANX_API PhalanxResult phalanx_destroy(PhalanxGate **gate);

#ifdef __cplusplus
}
#endif
#endif /* NIYAH_PHALANX_DECLARATIONS */

#ifndef PHALANX_HEADER_ONLY
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define PH_ALIGNMENT ((size_t)256)
#define PH_HEADER_BYTES ((size_t)256)
#define PH_BM 16
#define PH_BN 32
#define PH_BK 32
#define PH_THREADS 128

static PhalanxResult ph_result(int code, int native, const char *where)
{
    PhalanxResult r;
    r.code = code; r.native_code = native; r.operation = where;
    return r;
}
static PhalanxResult ph_ok(void) { return ph_result(PH_OK, 0, "OK"); }
static int ph_add(size_t a, size_t b, size_t *out)
{
    if (a > SIZE_MAX - b) return 0;
    *out = a + b; return 1;
}
static int ph_mul(size_t a, size_t b, size_t *out)
{
    if (b && a > SIZE_MAX / b) return 0;
    *out = a * b; return 1;
}
static int ph_round(size_t n, size_t alignment, size_t *out)
{
    size_t remainder;
    if (!alignment) return 0;
    remainder = n % alignment;
    return ph_add(n, remainder ? alignment - remainder : 0, out);
}

PhalanxResult phalanx_plan(uint32_t rows, uint32_t d, uint32_t q,
                         uint32_t k, uint32_t v, PhalanxLayout *out)
{
    PhalanxLayout p;
    size_t xp, qp, kp, vp, yp, elements;
    if (!out) return ph_result(PH_INVALID, 0, "layout output is NULL");
    memset(out, 0, sizeof(*out));
    if (!rows || !d || !q || !k || !v)
        return ph_result(PH_INVALID, 0, "all dimensions must be positive");
    memset(&p, 0, sizeof(p));
    if (!ph_round(d, 64, &xp) || !ph_round(q, 64, &qp) ||
        !ph_round(k, 64, &kp) || !ph_round(v, 64, &vp) ||
        !ph_add(qp, kp, &yp) || !ph_add(yp, vp, &yp) ||
        xp > UINT32_MAX || yp > UINT32_MAX)
        return ph_result(PH_OVERFLOW, 0, "32-bit pitch overflow");
    if (!ph_mul(rows, xp, &elements) ||
        !ph_mul(elements, sizeof(float), &p.input_bytes) ||
        !ph_mul(rows, yp, &elements) ||
        !ph_mul(elements, sizeof(float), &p.output_bytes) ||
        !ph_mul(d, yp, &elements) ||
        !ph_mul(elements, sizeof(float), &p.weight_bytes) ||
        !ph_round(p.input_bytes, PH_ALIGNMENT, &p.output_offset) ||
        !ph_add(p.output_offset, p.output_bytes, &p.data_bytes) ||
        !ph_add(PH_HEADER_BYTES, p.weight_bytes, &p.control_bytes))
        return ph_result(PH_OVERFLOW, 0, "arena size overflow");
    p.max_tokens = rows; p.input_dim = d;
    p.q_dim = q; p.k_dim = k; p.v_dim = v;
    p.input_pitch = (uint32_t)xp; p.output_pitch = (uint32_t)yp;
    p.q_pitch = (uint32_t)qp; p.k_pitch = (uint32_t)kp;
    p.v_pitch = (uint32_t)vp;
    *out = p;
    return ph_ok();
}

#ifdef PHALANX_HOST_TEST
#include <stdio.h>
int main(void)
{
    PhalanxLayout p;
    size_t z;
    unsigned collected = 0, failed = 0;
#define PH_CHECK(expr) do { ++collected; if (!(expr)) { \
    ++failed; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
} } while (0)
    PH_CHECK(phalanx_plan(17, 33, 13, 19, 7, &p).code == PH_OK);
    PH_CHECK(p.input_pitch == 64 && p.output_pitch == 192);
    PH_CHECK(p.input_bytes == 17u * 256u && p.output_offset == p.input_bytes);
    PH_CHECK(p.output_bytes == 17u * 192u * 4u);
    PH_CHECK(p.weight_bytes == 33u * 192u * 4u);
    PH_CHECK(p.control_bytes == PH_HEADER_BYTES + p.weight_bytes);
    PH_CHECK(p.data_bytes == p.input_bytes + p.output_bytes);
    PH_CHECK(phalanx_plan(1, 1, 1, 1, 1, &p).code == PH_OK);
    PH_CHECK(p.input_pitch == 64 && p.q_pitch == 64 && p.k_pitch == 64);
    PH_CHECK(phalanx_plan(0, 1, 1, 1, 1, &p).code == PH_INVALID);
    PH_CHECK(p.data_bytes == 0);
    PH_CHECK(phalanx_plan(1, 0, 1, 1, 1, &p).code == PH_INVALID);
    PH_CHECK(phalanx_plan(1, 1, 0, 1, 1, &p).code == PH_INVALID);
    PH_CHECK(phalanx_plan(1, 1, 1, 0, 1, &p).code == PH_INVALID);
    PH_CHECK(phalanx_plan(1, 1, 1, 1, 0, &p).code == PH_INVALID);
    PH_CHECK(phalanx_plan(1, 1, 1, 1, 1, NULL).code == PH_INVALID);
    PH_CHECK(phalanx_plan(1, UINT32_MAX, 1, 1, 1, &p).code == PH_OVERFLOW);
    PH_CHECK(phalanx_plan(1, 1, UINT32_MAX, 1, 1, &p).code == PH_OVERFLOW);
    PH_CHECK(phalanx_plan(1, 1, UINT32_MAX / 2, UINT32_MAX / 2, 1,
                         &p).code == PH_OVERFLOW);
    PH_CHECK(phalanx_plan(UINT32_MAX, UINT32_MAX - 63, 1, 1, 1,
                         &p).code == PH_OVERFLOW);
    PH_CHECK(!ph_add(SIZE_MAX, 1, &z));
    PH_CHECK(ph_add(SIZE_MAX - 1, 1, &z) && z == SIZE_MAX);
    PH_CHECK(!ph_mul(SIZE_MAX, 2, &z));
    PH_CHECK(ph_mul(SIZE_MAX, 1, &z) && z == SIZE_MAX);
    PH_CHECK(ph_mul(SIZE_MAX, 0, &z) && z == 0);
    PH_CHECK(!ph_round(SIZE_MAX, 256, &z));
    PH_CHECK(!ph_round(1, 0, &z));
    PH_CHECK(ph_round(256, 256, &z) && z == 256);
    PH_CHECK(ph_round(257, 256, &z) && z == 512);
    printf("HOST_LAYOUT_ONLY collected=%u failed=%u\n", collected, failed);
    return failed ? 1 : 0;
#undef PH_CHECK
}
#else /* CUDA implementation */

#ifndef __CUDACC__
#error "Compile this implementation with nvcc; C clients use PHALANX_HEADER_ONLY."
#endif
#include <cuda.h>
#include <cuda_runtime.h>
#include <math.h>

static_assert(sizeof(size_t) == 8, "64-bit indexing is required");
static_assert(PH_BN == 32 && PH_THREADS == 32 * 4, "warp geometry");

/* The allocation base is page aligned; weights begin at byte 256. There is no
 * packed struct or over-aligned host allocation whose ABI depends on a compiler.
 * No device pointer is supplied by the untrusted vectors or stored among them.
 */
struct PhControl {
    uint64_t magic;
    uint32_t abi, max_tokens, input_dim;
    uint32_t input_pitch, output_pitch;
    uint32_t q_dim, k_dim, v_dim, q_pitch, k_pitch;
};
static const uint64_t PH_MAGIC = UINT64_C(0x5048414C414E5831);
static_assert(sizeof(PhControl) <= PH_HEADER_BYTES, "control header capacity");

struct PhalanxGate {
    PhalanxLayout layout;
    CUcontext context;
    CUdevice device;
    CUdeviceptr reservation, control, data;
    size_t reservation_bytes, control_mapped_bytes, data_mapped_bytes;
    CUmemGenericAllocationHandle control_handle, data_handle;
    int control_mapped, data_mapped, poisoned;
    cudaStream_t stream;
    float *staging;
    uint32_t input_rows, output_rows;
    int max_threads_per_sm;
};

static __device__ __forceinline__ bool ph_live_column(const PhControl *c,
                                                    uint32_t column)
{
    const uint32_t v_start = c->q_pitch + c->k_pitch;
    return column < c->q_dim ||
        (column >= c->q_pitch && column - c->q_pitch < c->k_dim) ||
        (column >= v_start && column - v_start < c->v_dim);
}

/* One block: 128 threads = 4 warps, computing 16 x 32 output elements.
 * Each thread accumulates exactly four rows, keeping only four running sums.
 * Shared memory = (16*32 + 32*32)*4 = 6144 bytes per block, no dynamic shared.
 *
 * Thread x is the lane: a warp loads 32 adjacent FP32 values (128 bytes).
 * Aligned global row pitches keep those accesses coalesced; individual 32-byte
 * memory sectors can still be serviced independently by the memory subsystem.
 * In the inner loop, A is a same-address shared-memory broadcast across a warp;
 * B uses consecutive banks. A 33-column padding would provide no benefit here.
 *
 * A 16-row tile reuses each B value 16 times and each A value 32 times. Four
 * accumulators avoid the larger register footprint of an 8x8 thread microtile.
 * launch_bounds limits block size only. There is no arbitrary maxrregcount or
 * minimum-block promise that might force spills. Read actual compiler/resource
 * results through ptxas and phalanx_metrics; occupancy is not a speed guarantee.
 *
 * FP32 FMA preserves FP32 input precision; this path does not silently use TF32
 * or FP16 Tensor Cores. A Tensor Core backend is a separate precision decision.
 */
static __global__ __launch_bounds__(PH_THREADS)
void ph_qkv_kernel(const PhControl *__restrict__ control,
                   const float *__restrict__ weights,
                   const float *__restrict__ input,
                   float *__restrict__ output,
                   uint32_t tokens)
{
    /* Uniform guard: all threads take the same exit before any barrier. */
    if (control->magic != PH_MAGIC || control->abi != 1 ||
        tokens == 0 || tokens > control->max_tokens) return;

    __shared__ __align__(16) float a[PH_BM][PH_BK];
    __shared__ __align__(16) float b[PH_BK][PH_BN];
    const unsigned lane = threadIdx.x, warp = threadIdx.y;
    const unsigned tid = warp * 32u + lane;
    const size_t row0 = (size_t)blockIdx.y * PH_BM;
    const size_t column0 = (size_t)blockIdx.x * PH_BN;
    const size_t d = control->input_dim;
    const size_t xp = control->input_pitch, yp = control->output_pitch;
    float r0 = 0.0f, r1 = 0.0f, r2 = 0.0f, r3 = 0.0f;

    for (size_t base = 0; base < d; base += PH_BK) {
#pragma unroll
        for (unsigned i = tid; i < PH_BM * PH_BK; i += PH_THREADS) {
            const size_t row = row0 + i / PH_BK, k = base + i % PH_BK;
            a[i / PH_BK][i % PH_BK] =
                row < tokens && k < d ? input[row * xp + k] : 0.0f;
        }
#pragma unroll
        for (unsigned i = tid; i < PH_BK * PH_BN; i += PH_THREADS) {
            const size_t k = base + i / PH_BN, col = column0 + i % PH_BN;
            b[i / PH_BN][i % PH_BN] =
                k < d && col < yp ? weights[k * yp + col] : 0.0f;
        }
        __syncthreads();
#pragma unroll 4
        for (unsigned k = 0; k < PH_BK; ++k) {
            const float w = b[k][lane];
            r0 = fmaf(a[warp     ][k], w, r0);
            r1 = fmaf(a[warp +  4][k], w, r1);
            r2 = fmaf(a[warp +  8][k], w, r2);
            r3 = fmaf(a[warp + 12][k], w, r3);
        }
        /* Prevent the next tile's writes from overtaking any warp's reads. */
        __syncthreads();
    }

    const size_t col = column0 + lane, row = row0 + warp;
    if (col < yp) {
        const bool live = ph_live_column(control, (uint32_t)col);
        /* Explicit zero padding even when untrusted input contains NaN/Inf.
         * Mathematical output lanes propagate non-finite values normally.
         * No lane may return early before the shared-memory barriers above.
         */
        if (row      < tokens) output[(row     ) * yp + col] = live ? r0 : 0.0f;
        if (row +  4 < tokens) output[(row +  4) * yp + col] = live ? r1 : 0.0f;
        if (row +  8 < tokens) output[(row +  8) * yp + col] = live ? r2 : 0.0f;
        if (row + 12 < tokens) output[(row + 12) * yp + col] = live ? r3 : 0.0f;
    }
}

static void *ph_ptr(CUdeviceptr address) { return (void *)(uintptr_t)address; }
static PhalanxResult ph_cu(CUresult e, const char *op)
{ return e == CUDA_SUCCESS ? ph_ok() : ph_result(PH_DRIVER_ERROR, (int)e, op); }
static PhalanxResult ph_rt(cudaError_t e, const char *op)
{ return e == cudaSuccess ? ph_ok() : ph_result(PH_RUNTIME_ERROR, (int)e, op); }
static PhalanxResult ph_context(PhalanxGate *g)
{
    CUcontext current = NULL;
    CUresult e;
    if (!g) return ph_result(PH_INVALID, 0, "NULL gate");
    e = cuCtxGetCurrent(&current);
    if (e != CUDA_SUCCESS) return ph_cu(e, "cuCtxGetCurrent");
    if (current != g->context)
        return ph_result(PH_WRONG_CONTEXT, 0, "select the gate's CUDA context");
    return ph_ok();
}
static PhalanxResult ph_ready(PhalanxGate *g)
{
    PhalanxResult r = ph_context(g);
    if (r.code != PH_OK) return r;
    return g->poisoned ? ph_result(PH_POISONED, 0, "gate has a previous CUDA error")
                       : ph_ok();
}
static PhalanxResult ph_record(PhalanxGate *g, PhalanxResult r)
{
    if (r.code != PH_OK) { g->poisoned = 1; g->output_rows = 0; }
    return r;
}
#define PH_RETURN_IF_ERROR(expr) do { PhalanxResult ph_r_ = (expr); \
    if (ph_r_.code != PH_OK) return ph_r_; } while (0)

/* Cleanup attempts every owned release and preserves its first error. A fatal
 * GPU error may make some releases fail; report that fact, never reset a device
 * that may be serving another engine. Only the private stream is synchronized.
 */
static PhalanxResult ph_release(PhalanxGate *g)
{
    PhalanxResult first = ph_ok(), r;
#define PH_RELEASE(expr) do { r = (expr); \
    if (first.code == PH_OK && r.code != PH_OK) first = r; } while (0)
    if (g->stream) {
        PH_RELEASE(ph_rt(cudaStreamSynchronize(g->stream), "destroy: stream wait"));
        PH_RELEASE(ph_rt(cudaStreamDestroy(g->stream), "cudaStreamDestroy"));
    }
    if (g->staging)
        PH_RELEASE(ph_rt(cudaFreeHost(g->staging), "cudaFreeHost"));
    if (g->data_mapped)
        PH_RELEASE(ph_cu(cuMemUnmap(g->data, g->data_mapped_bytes), "unmap DataPlane"));
    if (g->control_mapped)
        PH_RELEASE(ph_cu(cuMemUnmap(g->control, g->control_mapped_bytes), "unmap ControlPlane"));
    if (g->data_handle)
        PH_RELEASE(ph_cu(cuMemRelease(g->data_handle), "release DataPlane"));
    if (g->control_handle)
        PH_RELEASE(ph_cu(cuMemRelease(g->control_handle), "release ControlPlane"));
    if (g->reservation)
        PH_RELEASE(ph_cu(cuMemAddressFree(g->reservation, g->reservation_bytes),
                         "cuMemAddressFree"));
    free(g);
#undef PH_RELEASE
    return first;
}

PhalanxResult phalanx_create(int device, uint32_t rows, uint32_t d,
    uint32_t q, uint32_t k, uint32_t v, const float *weights,
    size_t weight_count, PhalanxGate **out)
{
    PhalanxGate *g = NULL;
    PhalanxResult result;
    PhalanxLayout layout;
    CUmemAllocationProp allocation = {};
    CUmemAccessDesc access = {};
    cudaDeviceProp properties = {};
    PhControl control = {};
    unsigned char header[PH_HEADER_BYTES] = {};
    size_t granularity = 0, guards = 0, mapped = 0;
    unsigned long long permissions = 0;
    int supported = 0;
    if (!out) return ph_result(PH_INVALID, 0, "NULL gate output");
    *out = NULL;
    if (device < 0 || !weights) return ph_result(PH_INVALID, 0, "device or weights");
    result = phalanx_plan(rows, d, q, k, v, &layout);
    if (result.code != PH_OK) return result;
    if (weight_count != layout.weight_bytes / sizeof(float))
        return ph_result(PH_INVALID, 0, "weights must match the packed layout exactly");
    g = (PhalanxGate *)calloc(1, sizeof(*g));
    if (!g) return ph_result(PH_HOST_MEMORY, 0, "calloc gate");
    g->layout = layout;
#define PH_CREATE_RT(expr) do { result = ph_rt((expr), #expr); \
    if (result.code != PH_OK) goto failed; } while (0)
#define PH_CREATE_CU(expr) do { result = ph_cu((expr), #expr); \
    if (result.code != PH_OK) goto failed; } while (0)
    PH_CREATE_CU(cuInit(0));
    PH_CREATE_RT(cudaSetDevice(device));
    PH_CREATE_RT(cudaFree(NULL)); /* Ensure CUDA runtime initialization. */
    PH_CREATE_CU(cuCtxGetCurrent(&g->context));
    PH_CREATE_CU(cuCtxGetDevice(&g->device));
    PH_CREATE_RT(cudaGetDeviceProperties(&properties, device));
    PH_CREATE_CU(cuDeviceGetAttribute(&supported,
        CU_DEVICE_ATTRIBUTE_VIRTUAL_ADDRESS_MANAGEMENT_SUPPORTED, g->device));
    if (!supported || properties.warpSize != 32 || properties.major < 8) {
        result = ph_result(PH_UNSUPPORTED, 0, "requires Ampere+ and driver VMM");
        goto failed;
    }
    if (((uint64_t)rows + PH_BM - 1) / PH_BM > (uint64_t)properties.maxGridSize[1] ||
        ((uint64_t)layout.output_pitch + PH_BN - 1) / PH_BN >
            (uint64_t)properties.maxGridSize[0]) {
        result = ph_result(PH_INVALID, 0, "projection exceeds device grid limits");
        goto failed;
    }
    g->max_threads_per_sm = properties.maxThreadsPerMultiProcessor;
    allocation.type = CU_MEM_ALLOCATION_TYPE_PINNED;
    allocation.location.type = CU_MEM_LOCATION_TYPE_DEVICE;
    allocation.location.id = g->device;
    /* PINNED here is the driver VMM allocation kind with DEVICE location;
     * these allocations are VRAM, not cudaHostAlloc's CPU pinned pages. */
    PH_CREATE_CU(cuMemGetAllocationGranularity(&granularity, &allocation,
                                             CU_MEM_ALLOC_GRANULARITY_MINIMUM));
    if (granularity < PH_ALIGNMENT || granularity % PH_ALIGNMENT ||
        (granularity & (granularity - 1)) != 0) {
        result = ph_result(PH_UNSUPPORTED, 0, "unsupported VMM granularity");
        goto failed;
    }
    if (!ph_round(layout.control_bytes, granularity, &g->control_mapped_bytes) ||
        !ph_round(layout.data_bytes, granularity, &g->data_mapped_bytes) ||
        !ph_mul(granularity, 3, &guards) ||
        !ph_add(g->control_mapped_bytes, g->data_mapped_bytes, &mapped) ||
        !ph_add(mapped, guards, &g->reservation_bytes)) {
        result = ph_result(PH_OVERFLOW, 0, "VMM reservation overflow");
        goto failed;
    }
    /* VA: unmapped | ControlPlane (RO after seal) | unmapped | DataPlane (RW)
     *     | unmapped. Guard gaps consume address space, not physical VRAM.
     * They detect boundary crossings, not every bad write inside DataPlane.
     */
    PH_CREATE_CU(cuMemAddressReserve(&g->reservation, g->reservation_bytes,
                                    granularity, 0, 0));
    g->control = g->reservation + granularity;
    g->data = g->control + g->control_mapped_bytes + granularity;
    PH_CREATE_CU(cuMemCreate(&g->control_handle, g->control_mapped_bytes,
                            &allocation, 0));
    PH_CREATE_CU(cuMemCreate(&g->data_handle, g->data_mapped_bytes, &allocation, 0));
    PH_CREATE_CU(cuMemMap(g->control, g->control_mapped_bytes, 0, g->control_handle, 0));
    g->control_mapped = 1;
    PH_CREATE_CU(cuMemMap(g->data, g->data_mapped_bytes, 0, g->data_handle, 0));
    g->data_mapped = 1;
    access.location = allocation.location;
    access.flags = CU_MEM_ACCESS_FLAGS_PROT_READWRITE;
    PH_CREATE_CU(cuMemSetAccess(g->control, g->control_mapped_bytes, &access, 1));
    PH_CREATE_CU(cuMemSetAccess(g->data, g->data_mapped_bytes, &access, 1));
    PH_CREATE_RT(cudaStreamCreateWithFlags(&g->stream, cudaStreamNonBlocking));
    PH_CREATE_RT(cudaHostAlloc((void **)&g->staging, layout.input_bytes,
                               cudaHostAllocDefault));
    memset(g->staging, 0, layout.input_bytes);
    control.magic = PH_MAGIC; control.abi = 1; control.max_tokens = rows;
    control.input_dim = d; control.input_pitch = layout.input_pitch;
    control.output_pitch = layout.output_pitch;
    control.q_dim = q; control.k_dim = k; control.v_dim = v;
    control.q_pitch = layout.q_pitch; control.k_pitch = layout.k_pitch;
    memcpy(header, &control, sizeof(control));
    /* Initialize page padding as well: no old allocation content is exposed. */
    PH_CREATE_RT(cudaMemsetAsync(ph_ptr(g->control), 0, g->control_mapped_bytes, g->stream));
    PH_CREATE_RT(cudaMemsetAsync(ph_ptr(g->data), 0, g->data_mapped_bytes, g->stream));
    PH_CREATE_RT(cudaMemcpyAsync(ph_ptr(g->control), header, PH_HEADER_BYTES,
                                 cudaMemcpyHostToDevice, g->stream));
    PH_CREATE_RT(cudaMemcpyAsync(ph_ptr(g->control + PH_HEADER_BYTES), weights,
                                 layout.weight_bytes, cudaMemcpyHostToDevice, g->stream));
    /* Stack header and caller's weights must finish transferring before seal
     * or return. No gate/device view is published during this write phase. */
    PH_CREATE_RT(cudaStreamSynchronize(g->stream));
    access.flags = CU_MEM_ACCESS_FLAGS_PROT_READ;
    PH_CREATE_CU(cuMemSetAccess(g->control, g->control_mapped_bytes, &access, 1));
    PH_CREATE_CU(cuMemGetAccess(&permissions, &access.location, g->control));
    if (permissions != (unsigned long long)CU_MEM_ACCESS_FLAGS_PROT_READ) {
        result = ph_result(PH_UNSUPPORTED, 0, "ControlPlane sealing not established");
        goto failed;
    }
    *out = g;
#undef PH_CREATE_RT
#undef PH_CREATE_CU
    return ph_ok();
failed:
    /* result retains the initiating error; cleanup is best-effort on failure. */
    (void)ph_release(g);
    return result;
}

PhalanxResult phalanx_wait(PhalanxGate *g)
{
    PH_RETURN_IF_ERROR(ph_ready(g));
    return ph_record(g, ph_rt(cudaStreamSynchronize(g->stream), "wait for gate"));
}

PhalanxResult phalanx_acquire(PhalanxGate *g, PhalanxView *out)
{
    if (!out) return ph_result(PH_INVALID, 0, "NULL view");
    memset(out, 0, sizeof(*out));
    PH_RETURN_IF_ERROR(phalanx_wait(g));
    out->host_input = g->staging;
    out->device_input = (float *)ph_ptr(g->data);
    out->device_qkv = (const float *)ph_ptr(g->data + g->layout.output_offset);
    out->stream = (void *)g->stream;
    out->layout = g->layout;
    return ph_ok();
}

PhalanxResult phalanx_upload(PhalanxGate *g, uint32_t rows)
{
    PH_RETURN_IF_ERROR(ph_ready(g));
    if (!rows || rows > g->layout.max_tokens)
        return ph_result(PH_INVALID, 0, "upload token count outside capacity");
    g->output_rows = 0;
    /* Size multiplication is bounded by the already-checked maximum layout. */
    const size_t bytes = (size_t)rows * g->layout.input_pitch * sizeof(float);
    PhalanxResult result = ph_record(g, ph_rt(cudaMemcpyAsync(ph_ptr(g->data),
        g->staging, bytes, cudaMemcpyHostToDevice, g->stream), "upload input"));
    if (result.code == PH_OK) g->input_rows = rows;
    return result;
}

static PhalanxResult ph_launch(PhalanxGate *g, uint32_t rows)
{
    PH_RETURN_IF_ERROR(ph_ready(g));
    if (!rows || rows > g->layout.max_tokens)
        return ph_result(PH_INVALID, 0, "projection token count outside capacity");
    const PhControl *c = (const PhControl *)ph_ptr(g->control);
    const float *w = (const float *)ph_ptr(g->control + PH_HEADER_BYTES);
    const float *x = (const float *)ph_ptr(g->data);
    float *y = (float *)ph_ptr(g->data + g->layout.output_offset);
    void *args[] = { &c, &w, &x, &y, &rows };
    const dim3 block(32, 4, 1);
    const dim3 grid((unsigned)(((uint64_t)g->layout.output_pitch + PH_BN - 1) / PH_BN),
                    (unsigned)(((uint64_t)rows + PH_BM - 1) / PH_BM), 1);
    /* Host owns these pointers; disjoint VMM regions make restrict legitimate.
     * A GPU producer must initialize every active logical input on this stream.
     * Completion errors are surfaced by wait/readback; enqueue is not success
     * evidence for the computation itself.
     */
    PhalanxResult result = ph_record(g, ph_rt(cudaLaunchKernel(
        (const void *)ph_qkv_kernel, grid, block, args, 0, g->stream), "launch QKV"));
    if (result.code == PH_OK) g->output_rows = rows;
    return result;
}

PhalanxResult phalanx_project(PhalanxGate *g, uint32_t rows)
{
    PH_RETURN_IF_ERROR(ph_ready(g));
    if (!rows || rows > g->input_rows)
        return ph_result(PH_INVALID, 0, "projection exceeds initialized input rows");
    return ph_launch(g, rows);
}

PhalanxResult phalanx_project_device(PhalanxGate *g, uint32_t rows)
{
    /* Explicit trusted-caller assertion: every logical element of these rows
     * was produced on the gate's stream, or a producer event was waited on by
     * that stream. The API cannot inspect arbitrary producer-kernel behavior.
     * Separate entry points prevent upload(1); project(3) from using stale rows.
     */
    PhalanxResult result = ph_launch(g, rows);
    if (result.code == PH_OK) g->input_rows = rows;
    return result;
}

PhalanxResult phalanx_readback(PhalanxGate *g, float *out, size_t capacity)
{
    PH_RETURN_IF_ERROR(ph_ready(g));
    const size_t count = (size_t)g->output_rows * g->layout.output_pitch;
    if (!out || !count || capacity < count)
        return ph_result(PH_INVALID, 0, "readback needs a projection and sufficient space");
    PH_RETURN_IF_ERROR(ph_record(g, ph_rt(cudaMemcpyAsync(out,
        ph_ptr(g->data + g->layout.output_offset), count * sizeof(float),
        cudaMemcpyDeviceToHost, g->stream), "readback QKV")));
    /* Output may be pageable: this API promises completion, not overlap. */
    return phalanx_wait(g);
}

PhalanxResult phalanx_metrics(PhalanxGate *g, PhalanxMetrics *out)
{
    cudaFuncAttributes attr = {};
    int blocks = 0;
    if (!out) return ph_result(PH_INVALID, 0, "NULL metrics");
    memset(out, 0, sizeof(*out));
    PH_RETURN_IF_ERROR(ph_ready(g));
    PH_RETURN_IF_ERROR(ph_record(g, ph_rt(cudaFuncGetAttributes(&attr, ph_qkv_kernel),
        "kernel attributes")));
    PH_RETURN_IF_ERROR(ph_record(g, ph_rt(cudaOccupancyMaxActiveBlocksPerMultiprocessor(
        &blocks, ph_qkv_kernel, PH_THREADS, 0), "kernel occupancy")));
    out->registers_per_thread = attr.numRegs;
    out->shared_bytes_per_block = attr.sharedSizeBytes;
    out->local_bytes_per_thread = attr.localSizeBytes;
    out->active_blocks_per_sm = blocks;
    out->theoretical_occupancy = (double)(blocks * PH_THREADS) / g->max_threads_per_sm;
    return ph_ok();
}

PhalanxResult phalanx_destroy(PhalanxGate **gate)
{
    if (!gate) return ph_result(PH_INVALID, 0, "NULL gate address");
    if (!*gate) return ph_ok();
    PH_RETURN_IF_ERROR(ph_context(*gate)); /* Preserve handle on wrong-context call. */
    PhalanxGate *g = *gate;
    *gate = NULL;
    return ph_release(g);
}

#ifdef PHALANX_SELF_TEST
#include <stdio.h>
#include <float.h>

static int ph_test_result(PhalanxResult r)
{
    if (r.code == PH_OK) return 1;
    const char *description = "";
    if (r.code == PH_RUNTIME_ERROR) description = cudaGetErrorString((cudaError_t)r.native_code);
    if (r.code == PH_DRIVER_ERROR) (void)cuGetErrorString((CUresult)r.native_code, &description);
    fprintf(stderr, "FAIL %s: code=%d native=%d %s\n", r.operation, r.code,
            r.native_code, description ? description : "");
    return 0;
}
static int ph_test_live(const PhalanxLayout *p, size_t col)
{
    size_t vstart = (size_t)p->q_pitch + p->k_pitch;
    return col < p->q_dim ||
        (col >= p->q_pitch && col - p->q_pitch < p->k_dim) ||
        (col >= vstart && col - vstart < p->v_dim);
}

static int ph_test_case(uint32_t rows, uint32_t d, uint32_t q,
                        uint32_t k, uint32_t v, unsigned *collected)
{
    PhalanxLayout p = {};
    PhalanxGate *g = NULL;
    PhalanxView view = {};
    float *w = NULL, *y = NULL;
    unsigned char *before = NULL, *after = NULL;
    int ok = 0;
    CUmemLocation location = {};
    unsigned long long protection = 0;
    const uint32_t capacity = rows + 3; /* Untouched rows test output bounds. */
    if (!ph_test_result(phalanx_plan(capacity, d, q, k, v, &p))) return 0;
    w = (float *)calloc(1, p.weight_bytes);
    y = (float *)malloc(p.output_bytes);
    before = (unsigned char *)malloc(p.control_bytes);
    after = (unsigned char *)malloc(p.control_bytes);
    if (!w || !y || !before || !after) goto finish;
    for (size_t i = 0; i < d; ++i)
        for (size_t j = 0; j < p.output_pitch; ++j)
            if (ph_test_live(&p, j))
                w[i * p.output_pitch + j] = (float)((int)((i * 17 + j * 7) % 37) - 18) / 37.0f;
    if (!ph_test_result(phalanx_create(0, capacity, d, q, k, v,
                            w, p.weight_bytes / sizeof(float), &g))) goto finish;
    if (!ph_test_result(phalanx_acquire(g, &view))) goto finish;
    location.type = CU_MEM_LOCATION_TYPE_DEVICE; location.id = g->device;
    if (!ph_test_result(ph_cu(cuMemGetAccess(&protection, &location, g->control),
                              "query sealed permissions"))) goto finish;
    ++*collected;
    if (protection != (unsigned long long)CU_MEM_ACCESS_FLAGS_PROT_READ) goto finish;
    if (!ph_test_result(ph_cu(cuMemcpyDtoH(before, g->control, p.control_bytes),
                              "snapshot immutable control"))) goto finish;
    for (size_t i = 0; i < capacity; ++i)
        for (size_t j = 0; j < p.input_pitch; ++j)
            view.host_input[i * p.input_pitch + j] = j < d ?
                (float)((int)((i * 11 + j * 3) % 29) - 14) / 29.0f : NAN;
    /* Poisoning input padding catches accidental use of the padded K width. */
    if (!ph_test_result(phalanx_upload(g, rows)) ||
        !ph_test_result(phalanx_project(g, rows)) ||
        !ph_test_result(phalanx_readback(g, y, p.output_bytes / sizeof(float)))) goto finish;
    ++*collected;
    for (size_t i = 0; i < rows; ++i) {
        for (size_t j = 0; j < p.output_pitch; ++j) {
            double reference = 0.0, magnitude = 0.0;
            if (ph_test_live(&p, j)) {
                for (size_t t = 0; t < d; ++t) {
                    const double product = (double)view.host_input[i * p.input_pitch + t] *
                                           w[t * p.output_pitch + j];
                    reference += product; magnitude += fabs(product);
                }
            }
            const double epsilon = (double)d * FLT_EPSILON;
            const double tolerance = 1e-6 + 4.0 * epsilon / (1.0 - epsilon) * magnitude;
            const double actual = y[i * p.output_pitch + j];
            if (!isfinite(actual) || fabs(actual - reference) > tolerance) {
                fprintf(stderr, "parity mismatch row=%zu col=%zu got=%.9g ref=%.9g\n",
                        i, j, actual, reference);
                goto finish;
            }
        }
    }
    if (!ph_test_result(ph_cu(cuMemcpyDtoH(y, g->data + p.output_offset,
                              p.output_bytes), "read full output allocation"))) goto finish;
    ++*collected;
    for (size_t i = (size_t)rows * p.output_pitch; i < p.output_bytes / sizeof(float); ++i)
        if (y[i] != 0.0f) goto finish;
    ++*collected;
    if (phalanx_project(g, 0).code != PH_INVALID ||
        phalanx_project(g, rows + 1).code != PH_INVALID ||
        phalanx_project(g, capacity + 1).code != PH_INVALID ||
        phalanx_upload(g, capacity + 1).code != PH_INVALID ||
        phalanx_readback(g, y, 1).code != PH_INVALID) goto finish;

    /* Direct VRAM producer path: a device fill replaces input with 0.25f.
     * There is no H2D input transfer between this producer and projection.
     * The independent double oracle is 0.25 * sum(weights[:, column]).
     */
    {
        const float value = 0.25f;
        unsigned int bits = 0;
        memcpy(&bits, &value, sizeof(bits));
        if (!ph_test_result(ph_cu(cuMemsetD32Async(g->data, bits,
                (size_t)rows * p.input_pitch, (CUstream)g->stream), "device input producer")) ||
            !ph_test_result(phalanx_project_device(g, rows)) ||
            !ph_test_result(phalanx_readback(g, y, p.output_bytes / sizeof(float)))) goto finish;
        ++*collected;
        for (size_t i = 0; i < rows; ++i) {
            for (size_t j = 0; j < p.output_pitch; ++j) {
                double reference = 0.0, magnitude = 0.0;
                if (ph_test_live(&p, j))
                    for (size_t t = 0; t < d; ++t) {
                        double product = 0.25 * w[t * p.output_pitch + j];
                        reference += product; magnitude += fabs(product);
                    }
                double epsilon = (double)d * FLT_EPSILON;
                double tolerance = 1e-6 + 4.0 * epsilon / (1.0 - epsilon) * magnitude;
                double actual = y[i * p.output_pitch + j];
                if (!isfinite(actual) || fabs(actual - reference) > tolerance) goto finish;
            }
        }
    }

    /* A NaN is numeric data, not a control word. Real lanes propagate it;
     * padded output lanes must remain zero, and sealed bytes must stay intact. */
    if (!ph_test_result(phalanx_acquire(g, &view))) goto finish;
    view.host_input[0] = NAN;
    if (!ph_test_result(phalanx_upload(g, rows)) ||
        !ph_test_result(phalanx_project(g, rows)) ||
        !ph_test_result(phalanx_readback(g, y, p.output_bytes / sizeof(float)))) goto finish;
    ++*collected;
    for (size_t j = 0; j < p.output_pitch; ++j)
        if (ph_test_live(&p, j) ? !isnan(y[j]) : y[j] != 0.0f) goto finish;
    if (!ph_test_result(ph_cu(cuMemcpyDtoH(after, g->control, p.control_bytes),
                              "read sealed control after workload"))) goto finish;
    ++*collected;
    if (memcmp(before, after, p.control_bytes) != 0) goto finish;
    ok = 1;
finish:
    if (g && !ph_test_result(phalanx_destroy(&g))) ok = 0;
    free(after); free(before); free(y); free(w);
    if (!ok) fprintf(stderr, "case failed: M=%u K=%u Q=%u Kout=%u V=%u\n", rows, d, q, k, v);
    return ok;
}

/* Optional measured benchmark. Timed region contains only repeated kernels;
 * includes any GPU idle gaps from host submission, excludes H2D and D2H copies.
 * It reports useful QKV FLOPs, not padded FLOPs. Do not call it a model benchmark.
 */
static int ph_benchmark(void)
{
    const uint32_t rows = 128, d = 768, q = 768, k = 192, v = 192;
    const int repeats = 50;
    PhalanxLayout p = {};
    PhalanxGate *g = NULL;
    PhalanxView view = {};
    PhalanxMetrics metrics = {};
    cudaEvent_t start = NULL, stop = NULL;
    float *weights = NULL, milliseconds = 0.0f;
    int ok = 0;
    if (!ph_test_result(phalanx_plan(rows, d, q, k, v, &p))) return 0;
    weights = (float *)malloc(p.weight_bytes);
    if (!weights) return 0;
    for (size_t i = 0; i < p.weight_bytes / sizeof(float); ++i)
        weights[i] = (float)((int)(i % 17) - 8) / 32.0f;
    if (!ph_test_result(phalanx_create(0, rows, d, q, k, v, weights,
                           p.weight_bytes / sizeof(float), &g)) ||
        !ph_test_result(phalanx_acquire(g, &view))) goto finish;
    for (size_t i = 0; i < p.input_bytes / sizeof(float); ++i)
        view.host_input[i] = (float)((int)(i % 13) - 6) / 16.0f;
    if (!ph_test_result(phalanx_upload(g, rows))) goto finish;
    for (int i = 0; i < 5; ++i)
        if (!ph_test_result(phalanx_project(g, rows))) goto finish;
    if (!ph_test_result(phalanx_wait(g)) ||
        !ph_test_result(phalanx_metrics(g, &metrics)) ||
        !ph_test_result(ph_rt(cudaEventCreate(&start), "create start event")) ||
        !ph_test_result(ph_rt(cudaEventCreate(&stop), "create stop event")) ||
        !ph_test_result(ph_rt(cudaEventRecord(start, g->stream), "record start"))) goto finish;
    for (int i = 0; i < repeats; ++i)
        if (!ph_test_result(phalanx_project(g, rows))) goto finish;
    if (!ph_test_result(ph_rt(cudaEventRecord(stop, g->stream), "record stop")) ||
        !ph_test_result(ph_rt(cudaEventSynchronize(stop), "wait for stop")) ||
        !ph_test_result(ph_rt(cudaEventElapsedTime(&milliseconds, start, stop),
                               "measure kernels")) || milliseconds <= 0.0f) goto finish;
    printf("QKV ms=%.6f useful_GFLOP_per_s=%.3f regs=%d shared=%zu local=%zu "
           "blocks_per_sm=%d theoretical_occupancy=%.3f\n",
        milliseconds / repeats,
        (2.0 * rows * d * (q + k + v) * repeats) / (milliseconds * 1e6),
        metrics.registers_per_thread, metrics.shared_bytes_per_block,
        metrics.local_bytes_per_thread, metrics.active_blocks_per_sm,
        metrics.theoretical_occupancy);
    ok = 1;
finish:
    if (stop && !ph_test_result(ph_rt(cudaEventDestroy(stop), "destroy stop event"))) ok = 0;
    if (start && !ph_test_result(ph_rt(cudaEventDestroy(start), "destroy start event"))) ok = 0;
    if (g && !ph_test_result(phalanx_destroy(&g))) ok = 0;
    free(weights);
    return ok;
}

int main(int argc, char **argv)
{
    unsigned collected = 0;
    int devices = 0;
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "--benchmark") != 0)) {
        fprintf(stderr, "usage: phalanx_test [--benchmark]\n"); return 2;
    }
    if (!ph_test_result(ph_rt(cudaGetDeviceCount(&devices), "enumerate CUDA devices")) ||
        devices < 1) {
        fprintf(stderr, "GPU_TESTS_NOT_RUN collected=0; CUDA device unavailable\n");
        return 2;
    }
    const uint32_t cases[][5] = {
        {1, 1, 1, 1, 1}, {17, 33, 13, 19, 7},
        {33, 65, 65, 17, 9}, {2, 257, 64, 16, 16}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint32_t *c = cases[i];
        if (!ph_test_case(c[0], c[1], c[2], c[3], c[4], &collected)) {
            fprintf(stderr, "GPU_TESTS_FAILED collected=%u\n", collected); return 1;
        }
    }
    if (argc == 2 && !ph_benchmark()) return 1;
    printf("GPU_TESTS_PASSED collected=%u\n", collected);
    return 0;
}
#endif /* PHALANX_SELF_TEST */
#undef PH_RETURN_IF_ERROR
#endif /* PHALANX_HOST_TEST */
#endif /* PHALANX_HEADER_ONLY */