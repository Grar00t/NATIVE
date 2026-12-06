#include "niyah/sampler.h"
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* Compare members: memcmp would also read the padding after temperature. */
static int same_sampler(const NiyahSampler *a, const NiyahSampler *b)
{
    return memcmp(&a->config.temperature, &b->config.temperature, sizeof(float)) == 0 &&
           a->config.seed == b->config.seed && a->state == b->state;
}

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "sampler CHECK line=%d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void)
{
    NiyahSamplerConfig config = {0.0f, UINT64_C(1234), 0U};
    NiyahSampler sampler, before;
    float logits[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    uint32_t token = 99U;
    size_t i;
    unsigned int counts[3] = {0U, 0U, 0U};
    const float invalid[] = {NAN, INFINITY, -INFINITY};
    CHECK(niyah_sampler_init(&sampler, &config) == NIYAH_OK);
    before = sampler;
    CHECK(niyah_sampler_sample(&sampler, logits, 3U, &token) == NIYAH_OK);
    CHECK(token == 0U && sampler.state == before.state);
    for (i = 0U; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        logits[2] = invalid[i]; token = 99U;
        CHECK(niyah_sampler_sample(&sampler, logits, 3U, &token) == NIYAH_ERR_INVALID_CONFIG);
        CHECK(token == 99U && same_sampler(&sampler, &before));
        config.temperature = invalid[i];
        CHECK(niyah_sampler_init(&sampler, &config) == NIYAH_ERR_INVALID_CONFIG);
        CHECK(same_sampler(&sampler, &before));
    }
    config.temperature = FLT_MIN;
    CHECK(niyah_sampler_init(&sampler, &config) == NIYAH_OK);
    logits[0] = -FLT_MAX; logits[1] = FLT_MAX; logits[2] = 0.0f;
    CHECK(niyah_sampler_sample(&sampler, logits, 3U, &token) == NIYAH_OK && token == 1U);
    config.temperature = 1.0f;
    CHECK(niyah_sampler_init(&sampler, &config) == NIYAH_OK);
    /* Independent categorical reference: equal logits imply probability 1/3.
     * This wide fixed-seed bound detects range/bias failures, not performance. */
    logits[0] = logits[1] = logits[2] = 0.0f;
    for (i = 0U; i < 12000U; ++i) {
        CHECK(niyah_sampler_sample(&sampler, logits, 3U, &token) == NIYAH_OK && token < 3U);
        counts[token] += 1U;
    }
    for (i = 0U; i < 3U; ++i) CHECK(counts[i] > 3600U && counts[i] < 4400U);

    /* top-k: bounds, exclusion, ties, no-op when k >= vocab, k=1 == argmax. */
    {
        float wide[300];
        uint32_t hits[300];
        NiyahSampler plain, topk;
        config.temperature = 1.0f;
        config.seed = UINT64_C(42);
        config.top_k = NIYAH_SAMPLER_TOP_K_MAX + 1U;
        CHECK(niyah_sampler_init(&topk, &config) == NIYAH_ERR_INVALID_CONFIG);

        for (i = 0U; i < 300U; ++i) { wide[i] = (float)(i % 17U) * 0.25f; hits[i] = 0U; }
        wide[123] = 10.0f; wide[7] = 9.5f; wide[250] = 9.0f;
        config.top_k = 3U;
        CHECK(niyah_sampler_init(&topk, &config) == NIYAH_OK);
        for (i = 0U; i < 6000U; ++i) {
            CHECK(niyah_sampler_sample(&topk, wide, 300U, &token) == NIYAH_OK);
            hits[token] += 1U;
        }
        CHECK(hits[123] + hits[7] + hits[250] == 6000U);
        CHECK(hits[123] > hits[7] && hits[7] > hits[250] && hits[250] > 0U);

        config.top_k = 1U;
        CHECK(niyah_sampler_init(&topk, &config) == NIYAH_OK);
        for (i = 0U; i < 200U; ++i) {
            CHECK(niyah_sampler_sample(&topk, wide, 300U, &token) == NIYAH_OK && token == 123U);
        }

        /* Ties at the boundary are all kept: k=2 over {5,5,5,0} spans three. */
        logits[0] = 5.0f; logits[1] = 5.0f; logits[2] = 5.0f;
        config.top_k = 2U;
        CHECK(niyah_sampler_init(&topk, &config) == NIYAH_OK);
        counts[0] = counts[1] = counts[2] = 0U;
        for (i = 0U; i < 3000U; ++i) {
            CHECK(niyah_sampler_sample(&topk, logits, 3U, &token) == NIYAH_OK);
            counts[token] += 1U;
        }
        CHECK(counts[0] > 0U && counts[1] > 0U && counts[2] > 0U);

        /* k >= vocab and k == 0 draw the identical sequence as no top-k. */
        config.top_k = 0U;
        CHECK(niyah_sampler_init(&plain, &config) == NIYAH_OK);
        config.top_k = NIYAH_SAMPLER_TOP_K_MAX; /* >= vocab of 200 */
        CHECK(niyah_sampler_init(&topk, &config) == NIYAH_OK);
        for (i = 0U; i < 500U; ++i) {
            uint32_t a = 0U, b = 1U;
            CHECK(niyah_sampler_sample(&plain, wide, 200U, &a) == NIYAH_OK);
            CHECK(niyah_sampler_sample(&topk, wide, 200U, &b) == NIYAH_OK);
            CHECK(a == b);
        }
    }
    puts("SAMPLER_CONTRACT=PASS");
    return 0;
}
