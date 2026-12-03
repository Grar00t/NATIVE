#include "niyah/decode.h"
#include "niyah_math_internal.h"
#include "niyah_model_internal.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int niyah_size_add_ok(size_t a, size_t b, size_t *out)
{
    if (out == NULL || a > SIZE_MAX - b) {
        return 0;
    }
    *out = a + b;
    return 1;
}

static int niyah_size_mul_ok(size_t a, size_t b, size_t *out)
{
    if (out == NULL || (a != 0U && b > SIZE_MAX / a)) {
        return 0;
    }
    *out = a * b;
    return 1;
}

static float niyah_silu(float x)
{
    return x / (1.0f + expf(-x));
}

static void niyah_apply_rope(float *vector,
                             size_t n_heads,
                             size_t head_dim,
                             size_t position)
{
    size_t head;
    const float pos = (float)position;

    for (head = 0U; head < n_heads; ++head) {
        float *head_vector = vector + head * head_dim;
        size_t i;
        for (i = 0U; i + 1U < head_dim; i += 2U) {
            const float exponent = -((float)i / (float)head_dim);
            const float inv_freq = powf(10000.0f, exponent);
            const float angle = pos * inv_freq;
            const float c = cosf(angle);
            const float s = sinf(angle);
            const float x0 = head_vector[i];
            const float x1 = head_vector[i + 1U];
            head_vector[i] = x0 * c - x1 * s;
            head_vector[i + 1U] = x0 * s + x1 * c;
        }
    }
}

static NiyahStatus niyah_cache_shape(const NiyahModelConfig *config,
                                     size_t *head_dim,
                                     size_t *kv_dim,
                                     size_t *values_per_tensor)
{
    size_t hd;
    size_t kd;
    size_t per_layer;
    size_t total;
    NiyahStatus status;

    if (head_dim == NULL || kv_dim == NULL || values_per_tensor == NULL) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    status = niyah_model_config_validate(config);
    if (status != NIYAH_OK) {
        return status;
    }

    hd = (size_t)config->embedding_dim / (size_t)config->n_heads;
    if (hd < 2U || (hd % 2U) != 0U) {
        return NIYAH_ERR_INVALID_CONFIG;
    }
    if (!niyah_size_mul_ok(hd, (size_t)config->n_kv_heads, &kd) ||
        !niyah_size_mul_ok((size_t)config->context_length, kd, &per_layer) ||
        !niyah_size_mul_ok((size_t)config->n_layers, per_layer, &total)) {
        return NIYAH_ERR_OVERFLOW;
    }

    *head_dim = hd;
    *kv_dim = kd;
    *values_per_tensor = total;
    return NIYAH_OK;
}

NiyahStatus niyah_kv_cache_create(NiyahKVCache *cache,
                                  const NiyahModelConfig *config)
{
    size_t head_dim = 0U;
    size_t kv_dim = 0U;
    size_t values_per_tensor = 0U;
    size_t bytes = 0U;
    NiyahStatus status;

    if (cache == NULL || config == NULL) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    memset(cache, 0, sizeof(*cache));

    status = niyah_cache_shape(config, &head_dim, &kv_dim, &values_per_tensor);
    if (status != NIYAH_OK) {
        return status;
    }
    if (!niyah_size_mul_ok(values_per_tensor, sizeof(float), &bytes)) {
        return NIYAH_ERR_OVERFLOW;
    }

    cache->keys = (float *)calloc(1U, bytes);
    if (cache->keys == NULL) {
        return NIYAH_ERR_OUT_OF_MEMORY;
    }
    cache->values = (float *)calloc(1U, bytes);
    if (cache->values == NULL) {
        free(cache->keys);
        memset(cache, 0, sizeof(*cache));
        return NIYAH_ERR_OUT_OF_MEMORY;
    }

    cache->n_layers = config->n_layers;
    cache->n_heads = config->n_heads;
    cache->n_kv_heads = config->n_kv_heads;
    cache->context_length = (size_t)config->context_length;
    cache->head_dim = head_dim;
    cache->kv_dim = kv_dim;
    cache->values_per_tensor = values_per_tensor;
    cache->next_position = 0U;
    return NIYAH_OK;
}

void niyah_kv_cache_destroy(NiyahKVCache *cache)
{
    if (cache == NULL) {
        return;
    }
    free(cache->keys);
    free(cache->values);
    memset(cache, 0, sizeof(*cache));
}

void niyah_kv_cache_reset(NiyahKVCache *cache)
{
    if (cache == NULL || cache->keys == NULL || cache->values == NULL) {
        return;
    }
    memset(cache->keys, 0, cache->values_per_tensor * sizeof(float));
    memset(cache->values, 0, cache->values_per_tensor * sizeof(float));
    cache->next_position = 0U;
}

size_t niyah_kv_cache_position(const NiyahKVCache *cache)
{
    return cache != NULL ? cache->next_position : 0U;
}

NiyahStatus niyah_decode_workspace_floats(const NiyahModelConfig *config,
                                          size_t *out_floats)
{
    size_t head_dim = 0U;
    size_t kv_dim = 0U;
    size_t ignored_cache_values = 0U;
    size_t total = 0U;
    size_t term = 0U;
    size_t dim;
    size_t ffn;
    NiyahStatus status;

    if (out_floats == NULL) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    status = niyah_cache_shape(config, &head_dim, &kv_dim, &ignored_cache_values);
    if (status != NIYAH_OK) {
        return status;
    }
    (void)head_dim;
    (void)ignored_cache_values;

    dim = (size_t)config->embedding_dim;
    ffn = (size_t)config->ffn_hidden_dim;

    if (!niyah_size_mul_ok(5U, dim, &total) ||
        !niyah_size_mul_ok(2U, kv_dim, &term) ||
        !niyah_size_add_ok(total, term, &total) ||
        !niyah_size_mul_ok(2U, ffn, &term) ||
        !niyah_size_add_ok(total, term, &total) ||
        !niyah_size_add_ok(total, (size_t)config->context_length, &total)) {
        return NIYAH_ERR_OVERFLOW;
    }

    *out_floats = total;
    return NIYAH_OK;
}

static int niyah_cache_matches(const NiyahKVCache *cache,
                               const NiyahModelConfig *config,
                               size_t head_dim,
                               size_t kv_dim,
                               size_t expected_values)
{
    return cache != NULL && cache->keys != NULL && cache->values != NULL &&
           cache->n_layers == config->n_layers &&
           cache->n_heads == config->n_heads &&
           cache->n_kv_heads == config->n_kv_heads &&
           cache->context_length == (size_t)config->context_length &&
           cache->head_dim == head_dim &&
           cache->kv_dim == kv_dim &&
           cache->values_per_tensor == expected_values;
}

static NiyahStatus niyah_attention_one(float *out,
                                       const float *q,
                                       const NiyahKVCache *cache,
                                       uint32_t layer_index,
                                       size_t position,
                                       float *scores,
                                       size_t dim,
                                       size_t n_heads,
                                       size_t n_kv_heads,
                                       size_t head_dim,
                                       size_t kv_dim)
{
    size_t group_size;
    size_t layer_base;
    float scale;
    size_t head;

    if (out == NULL || q == NULL || cache == NULL || scores == NULL ||
        n_heads == 0U || n_kv_heads == 0U || head_dim == 0U) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    group_size = n_heads / n_kv_heads;
    if (group_size == 0U || position >= cache->context_length) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    layer_base = (size_t)layer_index * cache->context_length * kv_dim;
    scale = 1.0f / sqrtf((float)head_dim);

    memset(out, 0, dim * sizeof(float));

    for (head = 0U; head < n_heads; ++head) {
        const size_t kv_head = head / group_size;
        const float *q_head = q + head * head_dim;
        float max_score = -FLT_MAX;
        float normalizer = 0.0f;
        size_t source;

        for (source = 0U; source <= position; ++source) {
            const float *k_head = cache->keys + layer_base + source * kv_dim + kv_head * head_dim;
            const float dot = niyah_dot_f32(q_head, k_head, head_dim);
            scores[source] = dot * scale;
            if (scores[source] > max_score) {
                max_score = scores[source];
            }
        }

        for (source = 0U; source <= position; ++source) {
            scores[source] = expf(scores[source] - max_score);
            normalizer += scores[source];
        }
        if (!(normalizer > 0.0f) || !isfinite(normalizer)) {
            return NIYAH_ERR_INVALID_CONFIG;
        }

        memset(out + head * head_dim, 0, head_dim * sizeof(float));
        for (source = 0U; source <= position; ++source) {
            const float *v_head =
                cache->values + layer_base + source * kv_dim + kv_head * head_dim;
            niyah_axpy_f32(out + head * head_dim,
                           v_head,
                           scores[source] / normalizer,
                           head_dim);
        }
    }

    return NIYAH_OK;
}

typedef struct {
    float *hidden, *norm, *q, *k, *v, *attn, *proj, *gate, *up, *scores;
} DecodeBuffers;

static NiyahStatus decode_buffers(const NiyahModel *model, const NiyahKVCache *cache,
                                  float *workspace, size_t count, size_t logits_count,
                                  DecodeBuffers *b)
{
    size_t hd, kd, values, required;
    if (!model || !model->weights || !cache || !workspace || !b) return NIYAH_ERR_INVALID_ARGUMENT;
    const NiyahModelConfig *c = &model->config;
    NiyahStatus status = niyah_cache_shape(c, &hd, &kd, &values);
    if (status != NIYAH_OK) return status;
    if (!niyah_cache_matches(cache, c, hd, kd, values)) return NIYAH_ERR_INVALID_CONFIG;
    if (cache->next_position >= cache->context_length) return NIYAH_ERR_INVALID_ARGUMENT;
    status = niyah_decode_workspace_floats(c, &required);
    if (status != NIYAH_OK) return status;
    if (count < required || logits_count < c->vocab_size) return NIYAH_ERR_BUFFER_TOO_SMALL;
    size_t dim = c->embedding_dim;
    b->hidden = workspace;
    b->norm = b->hidden + dim;
    b->q = b->norm + dim;
    b->k = b->q + dim;
    b->v = b->k + kd;
    b->attn = b->v + kd;
    b->proj = b->attn + dim;
    b->gate = b->proj + dim;
    b->up = b->gate + c->ffn_hidden_dim;
    b->scores = b->up + c->ffn_hidden_dim;
    return NIYAH_OK;
}

static NiyahStatus decode_layer(const NiyahModel *model, NiyahKVCache *cache,
                                uint32_t index, DecodeBuffers *b)
{
    NiyahLayerWeightsView w;
    if (!model || !cache || !b) return NIYAH_ERR_INVALID_ARGUMENT;
    const NiyahModelConfig *c = &model->config;
    size_t dim = c->embedding_dim, kd = cache->kv_dim, ffn = c->ffn_hidden_dim;
    size_t pos = cache->next_position, offset = ((size_t)index * cache->context_length + pos) * kd;
    NiyahStatus status = niyah_model_layer_weights_view(model, index, &w);
    if (status != NIYAH_OK) return status;
    status = niyah_rmsnorm(b->norm, b->hidden, w.attn_norm, dim, c->rms_norm_eps);
    if (status != NIYAH_OK) return status;
    niyah_matvec(b->q, w.wq, b->norm, dim, dim);
    niyah_matvec(b->k, w.wk, b->norm, kd, dim);
    niyah_matvec(b->v, w.wv, b->norm, kd, dim);
    niyah_apply_rope(b->q, c->n_heads, cache->head_dim, pos);
    niyah_apply_rope(b->k, c->n_kv_heads, cache->head_dim, pos);
    memcpy(cache->keys + offset, b->k, kd * sizeof(float));
    memcpy(cache->values + offset, b->v, kd * sizeof(float));
    status = niyah_attention_one(b->attn, b->q, cache, index, pos, b->scores, dim,
                                 c->n_heads, c->n_kv_heads, cache->head_dim, kd);
    if (status != NIYAH_OK) return status;
    niyah_matvec(b->proj, w.wo, b->attn, dim, dim);
    for (size_t i = 0; i < dim; ++i) b->hidden[i] += b->proj[i];
    status = niyah_rmsnorm(b->norm, b->hidden, w.ffn_norm, dim, c->rms_norm_eps);
    if (status != NIYAH_OK) return status;
    niyah_matvec(b->gate, w.w_gate, b->norm, ffn, dim);
    niyah_matvec(b->up, w.w_up, b->norm, ffn, dim);
    for (size_t i = 0; i < ffn; ++i) b->gate[i] = niyah_silu(b->gate[i]) * b->up[i];
    niyah_matvec(b->proj, w.w_down, b->gate, dim, ffn);
    for (size_t i = 0; i < dim; ++i) b->hidden[i] += b->proj[i];
    return NIYAH_OK;
}

static NiyahStatus decode_hidden(const NiyahModel *model, NiyahKVCache *cache,
                                 DecodeBuffers *b, float *logits)
{
    if (!model || !cache || !b || !logits) return NIYAH_ERR_INVALID_ARGUMENT;
    const NiyahModelConfig *c = &model->config;
    for (uint32_t i = 0; i < c->n_layers; ++i) {
        NiyahStatus status = decode_layer(model, cache, i, b);
        if (status != NIYAH_OK) return status;
    }
    const float *norm_weight = niyah_model_final_norm_weights(model);
    const float *head = niyah_model_lm_head_weights(model);
    if (!norm_weight || !head) return NIYAH_ERR_INVALID_CONFIG;
    NiyahStatus status = niyah_rmsnorm(b->norm, b->hidden, norm_weight,
                                      c->embedding_dim, c->rms_norm_eps);
    if (status != NIYAH_OK) return status;
    niyah_matvec(logits, head, b->norm, c->vocab_size, c->embedding_dim);
    ++cache->next_position;
    return NIYAH_OK;
}

static NiyahStatus niyah_transformer_decode_token_impl(const NiyahModel *model, NiyahKVCache *cache,
                                                       uint32_t token, const uint32_t *segment_id,
                                                       float *logits, size_t logits_count,
                                                       float *workspace, size_t workspace_count)
{
    DecodeBuffers b;
    if (!model || !logits || token >= model->config.vocab_size ||
        (segment_id && *segment_id >= model->config.n_segments)) return NIYAH_ERR_INVALID_ARGUMENT;
    NiyahStatus status = decode_buffers(model, cache, workspace, workspace_count, logits_count, &b);
    if (status != NIYAH_OK) return status;
    const size_t dim = model->config.embedding_dim;
    const float *table = niyah_model_token_embedding_weights(model);
    if (!table) return NIYAH_ERR_INVALID_CONFIG;
    memcpy(b.hidden, table + (size_t)token * dim, dim * sizeof(float));
    if (segment_id) {
        const float *segments = niyah_model_segment_embedding_weights(model);
        if (!segments) return NIYAH_ERR_INVALID_CONFIG;
        const float *row = segments + (size_t)*segment_id * dim;
        for (size_t i = 0; i < dim; ++i) b.hidden[i] += row[i];
    }
    return decode_hidden(model, cache, &b, logits);
}

NiyahStatus niyah_transformer_decode_embedding(const NiyahModel *model, NiyahKVCache *cache,
                                             const float *row, size_t width,
                                             float *logits, size_t logits_count,
                                             float *workspace, size_t workspace_count)
{
    DecodeBuffers b;
    if (!model || !row || !logits || width != model->config.embedding_dim)
        return NIYAH_ERR_INVALID_ARGUMENT;
    NiyahStatus status = decode_buffers(model, cache, workspace, workspace_count, logits_count, &b);
    if (status != NIYAH_OK) return status;
    for (size_t i = 0; i < width; ++i) if (!isfinite(row[i])) return NIYAH_ERR_INVALID_ARGUMENT;
    memcpy(b.hidden, row, width * sizeof(*row));
    return decode_hidden(model, cache, &b, logits);
}

NiyahStatus niyah_transformer_decode_token(const NiyahModel *model,
                                           NiyahKVCache *cache,
                                           uint32_t token,
                                           float *logits,
                                           size_t logits_count,
                                           float *workspace,
                                           size_t workspace_count)
{
    return niyah_transformer_decode_token_impl(model, cache, token, NULL,
                                               logits, logits_count, workspace, workspace_count);
}

NiyahStatus niyah_transformer_decode_token_with_segment(const NiyahModel *model,
                                                        NiyahKVCache *cache,
                                                        uint32_t token,
                                                        uint32_t segment_id,
                                                        float *logits,
                                                        size_t logits_count,
                                                        float *workspace,
                                                        size_t workspace_count)
{
    return niyah_transformer_decode_token_impl(model, cache, token, &segment_id,
                                               logits, logits_count, workspace, workspace_count);
}
