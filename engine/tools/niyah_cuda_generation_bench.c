/* SPDX-License-Identifier: MIT */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "niyah/generate.h"
#include "niyah_cuda_matvec.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

enum {
    VOCAB_SIZE = 4096, PROMPT_COUNT = 8, GENERATED_COUNT = 32,
    DECODE_COUNT = 64, REPETITIONS = 5
};

static const uint32_t prompt[PROMPT_COUNT] = {1, 2, 3, 4, 5, 6, 7, 8};
static const uint64_t model_seed = UINT64_C(987654321);
static const uint64_t sampler_seed = UINT64_C(1);
static const NiyahModelConfig shape = {
    .vocab_size = VOCAB_SIZE, .context_length = 128, .embedding_dim = 256,
    .n_layers = 6, .n_heads = 8, .n_kv_heads = 4, .ffn_hidden_dim = 768,
    .rms_norm_eps = 1.0e-5f, .tie_word_embeddings = 0
};

typedef struct {
    NiyahCudaModelState model;
    NiyahCudaDecodeState decode;
    float logits[VOCAB_SIZE];
} Benchmark;

typedef struct {
    uint32_t ids[GENERATED_COUNT];
    size_t generated, decoded, distinct;
    NiyahStopReason reason;
    double seconds;
} Generation;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "CHECK failed line %d: %s\n", __LINE__, #expr); \
        goto cleanup; \
    } \
} while (0)

static int now_seconds(double *out)
{
    int status = 1;
#ifdef _WIN32
    LARGE_INTEGER frequency, counter;
    CHECK(out != NULL);
    CHECK(QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0);
    CHECK(QueryPerformanceCounter(&counter));
    *out = (double)counter.QuadPart / (double)frequency.QuadPart;
#else
    struct timespec ts;
    CHECK(out != NULL);
    CHECK(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    *out = (double)ts.tv_sec + (double)ts.tv_nsec / 1.0e9;
#endif
    status = 0;
cleanup:
    return status;
}

static int measure_decode(Benchmark *bench, double *seconds)
{
    double start, end, total = 0.0;
    size_t rep, i;
    int status = 1;

    CHECK(bench != NULL && seconds != NULL);
    for (rep = 0; rep < REPETITIONS; ++rep) {
        CHECK(niyah_cuda_decode_state_reset(&bench->decode) == 0);
        CHECK(now_seconds(&start) == 0);
        for (i = 0; i < DECODE_COUNT; ++i) {
            uint32_t token = (uint32_t)(i % 255U) + 1U;
            CHECK(niyah_cuda_decode_token(&bench->model, &bench->decode, token,
                                          bench->logits, VOCAB_SIZE) == 0);
        }
        CHECK(now_seconds(&end) == 0 && end > start);
        CHECK(bench->decode.next_position == DECODE_COUNT);
        total += end - start;
    }
    *seconds = total;
    status = 0;
cleanup:
    return status;
}

static int generate_once(Benchmark *bench, float temperature, Generation *run)
{
    NiyahGenerationConfig config = {0};
    NiyahGenerationResult result = {0};
    NiyahGenerationStopReport stop = {0};
    unsigned char seen[VOCAB_SIZE] = {0};
    double start, end;
    size_t i;
    int status = 1;

    CHECK(bench != NULL && run != NULL && isfinite(temperature) && temperature >= 0.0f);
    config.max_new_tokens = GENERATED_COUNT;
    config.sampler.temperature = temperature;
    config.sampler.seed = sampler_seed;
    CHECK(niyah_cuda_decode_state_reset(&bench->decode) == 0);
    CHECK(now_seconds(&start) == 0);
    CHECK(niyah_cuda_generate_ex(&bench->model, &bench->decode, prompt, PROMPT_COUNT,
                                 &config, run->ids, GENERATED_COUNT, &result,
                                 bench->logits, VOCAB_SIZE, &stop) == NIYAH_OK);
    CHECK(now_seconds(&end) == 0 && end > start);
    CHECK(result.prompt_tokens == PROMPT_COUNT && result.stopped_on_eos == 0);
    CHECK(result.generated_tokens > 0 && result.generated_tokens <= GENERATED_COUNT);
    CHECK(stop.reason == NIYAH_STOP_TOKEN_BUDGET || stop.reason == NIYAH_STOP_SINGLE_TOKEN_LOOP ||
          stop.reason == NIYAH_STOP_MULTI_TOKEN_LOOP || stop.reason == NIYAH_STOP_ENTROPY_FLOOR);
    run->seconds = end - start;
    run->reason = stop.reason;
    run->generated = result.generated_tokens;
    /* A guard can emit its final token before the decoder advances the cache. */
    run->decoded = bench->decode.next_position;
    CHECK(run->decoded >= PROMPT_COUNT && run->decoded <= PROMPT_COUNT + run->generated);
    run->distinct = 0;
    for (i = 0; i < run->generated; ++i) {
        uint32_t id = run->ids[i];
        CHECK(id < VOCAB_SIZE);
        if (!seen[id]) {
            seen[id] = 1;
            ++run->distinct;
        }
    }
    status = 0;
cleanup:
    return status;
}

static int measure_generation(Benchmark *bench, float temperature, Generation *reference)
{
    Generation run;
    size_t rep;
    int status = 1;

    CHECK(bench != NULL && reference != NULL);
    /* The warm-up provides an ID reference without contributing to elapsed time. */
    CHECK(generate_once(bench, temperature, reference) == 0);
    if (temperature > 0.0f &&
        (reference->reason != NIYAH_STOP_TOKEN_BUDGET || reference->generated != GENERATED_COUNT ||
         reference->distinct < GENERATED_COUNT / 2)) {
        fprintf(stderr, "Sampled workload emitted %zu tokens, %zu distinct, stop=%s\n",
                reference->generated, reference->distinct, niyah_stop_name(reference->reason));
        goto cleanup;
    }
    reference->seconds = 0.0;
    for (rep = 0; rep < REPETITIONS; ++rep) {
        CHECK(generate_once(bench, temperature, &run) == 0);
        CHECK(run.reason == reference->reason && run.generated == reference->generated);
        CHECK(run.decoded == reference->decoded);
        CHECK(memcmp(run.ids, reference->ids, run.generated * sizeof(run.ids[0])) == 0);
        reference->seconds += run.seconds;
    }
    status = 0;
cleanup:
    return status;
}

static int print_generation(const char *sampler, float temperature, const Generation *run)
{
    double emitted;
    size_t i;
    int status = 1;

    CHECK(sampler != NULL && run != NULL && run->seconds > 0.0);
    CHECK(run->generated > 0 && run->generated <= GENERATED_COUNT);
    emitted = (double)REPETITIONS * (double)run->generated;
    CHECK(printf("generation sampler=%s temperature=%.1f seed=%" PRIu64
                 " repetitions=%d prompt_tokens=%d generated_tokens=%zu distinct_ids=%zu"
                 " stop=%s decoded_steps_per_run=%zu total_seconds=%.6f"
                 " end_to_end_ms_per_generated_token=%.3f"
                 " end_to_end_generated_tokens_per_second=%.2f decoded_tokens_per_second=%.2f\n",
                 sampler, (double)temperature, sampler_seed, REPETITIONS, PROMPT_COUNT,
                 run->generated, run->distinct, niyah_stop_name(run->reason), run->decoded,
                 run->seconds, 1000.0 * run->seconds / emitted, emitted / run->seconds,
                 (double)REPETITIONS * (double)run->decoded / run->seconds) >= 0);
    CHECK(printf("token_ids sampler=%s ids=", sampler) >= 0);
    for (i = 0; i < run->generated; ++i)
        CHECK(printf("%s%" PRIu32, i ? "," : "", run->ids[i]) >= 0);
    CHECK(putchar('\n') != EOF);
    status = 0;
cleanup:
    return status;
}

int main(void)
{
    NiyahModel host = {0};
    Benchmark bench = {0};
    Generation greedy, sampled;
    double decode_seconds;
    const double decode_tokens = (double)REPETITIONS * DECODE_COUNT;
    int status = 1;

    CHECK(niyah_model_create(&host, &shape) == NIYAH_OK);
    CHECK(niyah_model_reset_parameters(&host, model_seed) == NIYAH_OK);
    CHECK(niyah_cuda_model_state_create(&bench.model, &host) == 0);
    CHECK(niyah_cuda_decode_state_create(&bench.decode, &bench.model) == 0);
    CHECK(measure_generation(&bench, 0.0f, &greedy) == 0);
    CHECK(measure_decode(&bench, &decode_seconds) == 0);
    CHECK(measure_generation(&bench, 1.0f, &sampled) == 0);
    CHECK(printf("config vocab=%u context=%u dim=%u layers=%u heads=%u kv_heads=%u ffn=%u"
                 " model_seed=%" PRIu64 "\n", shape.vocab_size, shape.context_length,
                 shape.embedding_dim, shape.n_layers, shape.n_heads, shape.n_kv_heads,
                 shape.ffn_hidden_dim, model_seed) >= 0);
    CHECK(printf("decode repetitions=%d tokens_per_run=%d total_seconds=%.6f"
                 " ms_per_token=%.3f tokens_per_second=%.2f\n",
                 REPETITIONS, DECODE_COUNT, decode_seconds,
                 1000.0 * decode_seconds / decode_tokens, decode_tokens / decode_seconds) >= 0);
    CHECK(print_generation("greedy", 0.0f, &greedy) == 0);
    CHECK(print_generation("categorical", 1.0f, &sampled) == 0);
    CHECK(puts("P7L_CUDA_GENERATION_BENCHMARK=PASS") >= 0);
    status = 0;
cleanup:
    niyah_cuda_decode_state_destroy(&bench.decode);
    niyah_cuda_model_state_destroy(&bench.model);
    niyah_model_destroy(&host);
    return status;
}
