#include "niyah_pair_internal.h"
#include "niyah_publish_internal.h"
#include "niyah/checkpoint.h"
#include "niyah/dataset.h"
#include "niyah/optimizer.h"
#include "niyah/tokenizer.h"
#include "niyah/training_loop.h"

#ifdef NIYAH_TRAIN_ENABLE_CUDA
#include "niyah_cuda_matvec.h"
#endif

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NIYAH_TRAIN_MODE_NONE 0
#define NIYAH_TRAIN_MODE_NEW 1
#define NIYAH_TRAIN_MODE_RESUME 2
#define NIYAH_TRAIN_MODE_FINETUNE 3

typedef struct NiyahTrainOptions {
    int mode;
    const char *tokenizer_path;
    const char **shard_paths;
    size_t shard_count;
    size_t shard_capacity;
    const char *checkpoint_in;
    const char *cursor_in;
    const char *checkpoint_out;
    const char *cursor_out;
    size_t updates;
    size_t batch_size;
    size_t accumulation_steps;
    uint64_t model_seed;
    uint64_t data_seed;
    int have_model_seed;
    int have_data_seed;
    NiyahModelConfig model_config;
    NiyahAdamWConfig optimizer_config;
    int have_context_length;
    int have_embedding_dim;
    int have_layers;
    int have_heads;
    int have_kv_heads;
    int have_ffn_hidden_dim;
    int have_rms_norm_eps;
    int have_tie_word_embeddings;
    int have_learning_rate;
    int have_beta1;
    int have_beta2;
    int have_epsilon;
    int have_weight_decay;
    int have_max_grad_norm;
    uint64_t warmup_steps;
    int have_warmup_steps;
    int progress_details;
    int use_cuda;
} NiyahTrainOptions;

static void train_options_destroy(NiyahTrainOptions *options)
{
    if (options == NULL) return;
    free(options->shard_paths);
    memset(options, 0, sizeof(*options));
}

static void usage(FILE *stream)
{
    fprintf(stream,
        "Usage:\n"
        "  niyah-train new --tokenizer TOK --shard SHARD [--shard SHARD ...] --checkpoint-out CKPT --cursor-out CURSOR\n"
        "      --updates N --batch-size N --accumulation-steps N\n"
        "      --model-seed N --data-seed N --context-length N --embedding-dim N\n"
        "      --layers N --heads N --kv-heads N --ffn-hidden-dim N\n"
        "      --rms-norm-eps F --tie-word-embeddings 0|1\n"
        "      --learning-rate F --beta1 F --beta2 F --epsilon F\n"
        "      --weight-decay F --max-grad-norm F [--warmup-steps N] [--progress-details]\n"
        "      [--backend cpu|cuda]\n"
        "\n"
        "  niyah-train finetune --tokenizer TOK --shard SHARD [--shard SHARD ...]\n"
        "      --checkpoint-in CKPT --checkpoint-out CKPT --cursor-out CURSOR\n"
        "      --updates N --batch-size N --accumulation-steps N --data-seed N\n"
        "      --learning-rate F --beta1 F --beta2 F --epsilon F\n"
        "      --weight-decay F --max-grad-norm F [--warmup-steps N] [--progress-details]\n"
        "      [--backend cpu|cuda]\n"
        "\n"
        "  niyah-train resume --tokenizer TOK --shard SHARD [--shard SHARD ...]\n"
        "      --checkpoint-in CKPT --cursor-in CURSOR\n"
        "      --checkpoint-out CKPT --cursor-out CURSOR\n"
        "      --updates N --batch-size N --accumulation-steps N [--progress-details]\n"
        "      [--backend cpu|cuda]\n"
        "\n"
        "Outputs are required to be new paths. Input checkpoints/cursors are never overwritten.\n");
}

static const char *status_name(NiyahStatus status)
{
    switch (status) {
        case NIYAH_OK: return "NIYAH_OK";
        case NIYAH_ERR_INVALID_ARGUMENT: return "NIYAH_ERR_INVALID_ARGUMENT";
        case NIYAH_ERR_INVALID_CONFIG: return "NIYAH_ERR_INVALID_CONFIG";
        case NIYAH_ERR_OVERFLOW: return "NIYAH_ERR_OVERFLOW";
        case NIYAH_ERR_OUT_OF_MEMORY: return "NIYAH_ERR_OUT_OF_MEMORY";
        case NIYAH_ERR_BUFFER_TOO_SMALL: return "NIYAH_ERR_BUFFER_TOO_SMALL";
        case NIYAH_ERR_IO: return "NIYAH_ERR_IO";
        case NIYAH_ERR_CORRUPT_DATA: return "NIYAH_ERR_CORRUPT_DATA";
        case NIYAH_ERR_UNSUPPORTED_VERSION: return "NIYAH_ERR_UNSUPPORTED_VERSION";
        default: return "NIYAH_ERR_UNKNOWN";
    }
}

static int fail_status(const char *stage, NiyahStatus status)
{
    fprintf(stderr, "error_stage=%s status=%s(%d)\n",
            stage, status_name(status), (int)status);
    return 1;
}

/* niyah_pair_save() re-checks its four output names before publishing and
 * reports NIYAH_ERR_INVALID_ARGUMENT when any of them appeared after the
 * preflight check. That is always a second writer (a duplicate orchestrator,
 * a stale retry, a replaced output directory), never bad CLI input. Name the
 * colliding path so the operator can act on it. */
static void report_output_collision(const char *checkpoint, const char *cursor_path)
{
    static const char *const suffixes[] = {"", ".pending", ".complete"};
    char path[4096];
    size_t index;
    int state;

    for (index = 0U; index < sizeof(suffixes) / sizeof(suffixes[0]); ++index) {
        int n = snprintf(path, sizeof(path), "%s%s", checkpoint, suffixes[index]);
        if (n < 0 || (size_t)n >= sizeof(path))
            continue;
        state = niyah_publish_path_state(path);
        if (state != 0)
            fprintf(stderr, "output_collision=%s state=%d\n", path, state);
    }
    state = niyah_publish_path_state(cursor_path);
    if (state != 0)
        fprintf(stderr, "output_collision=%s state=%d\n", cursor_path, state);
    fprintf(stderr, "hint=reserved outputs exist or were created by another writer; "
            "remove stale sidecars or ensure a single orchestrator owns this directory\n");
}

typedef struct NiyahTrainProgressContext {
    const NiyahAdamWState *optimizer_state;
    const NiyahAdamWConfig *optimizer_config;
    const NiyahDatasetCursor *cursor;
    int details;
} NiyahTrainProgressContext;

static void print_training_progress(size_t update_index, size_t updates,
                                     float loss, void *user_data)
{
    const NiyahTrainProgressContext *context =
        (const NiyahTrainProgressContext *)user_data;
    float effective_learning_rate = 0.0f;
    NiyahStatus lr_status = NIYAH_OK;

    if (context != NULL && context->details != 0) {
        lr_status = niyah_adamw_linear_warmup_learning_rate(
            context->optimizer_config->learning_rate,
            context->optimizer_state->step,
            context->optimizer_state->warmup_steps,
            &effective_learning_rate);
    }

    fprintf(stderr, "update=%zu/%zu loss=%.9g",
            update_index + 1U, updates, (double)loss);

    if (context != NULL && context->details != 0) {
        if (lr_status == NIYAH_OK) {
            fprintf(
                stderr,
                " optimizer_step=%" PRIu64
                " learning_rate=%.9g"
                " cursor_epoch=%" PRIu64
                " cursor_position=%zu",
                context->optimizer_state->step,
                (double)effective_learning_rate,
                context->cursor->epoch,
                context->cursor->position);
        } else {
            fprintf(
                stderr,
                " optimizer_step=%" PRIu64
                " learning_rate_status=%d"
                " cursor_epoch=%" PRIu64
                " cursor_position=%zu",
                context->optimizer_state->step,
                (int)lr_status,
                context->cursor->epoch,
                context->cursor->position);
        }
    }

    fputc('\n', stderr);
    fflush(stderr);
}

#ifdef NIYAH_TRAIN_ENABLE_CUDA
typedef struct NiyahCudaTrainingContext {
    NiyahCudaModelState model_state;
    NiyahCudaTrainState train_state;
    NiyahAdamWState *optimizer_state;
    uint64_t synced_optimizer_step;
    int model_ready;
    int train_ready;
} NiyahCudaTrainingContext;

static NiyahStatus cuda_training_failure(const char *stage)
{
    fprintf(
        stderr,
        "cuda_training_stage=%s status=CUDA_ERROR\n",
        stage);
    return NIYAH_ERR_INVALID_CONFIG;
}


static NiyahStatus cuda_gradient_accumulator_begin(
    void *user_data)
{
    NiyahCudaTrainingContext *context =
        (NiyahCudaTrainingContext *)user_data;

    if (context == NULL ||
        context->train_ready == 0)
        return NIYAH_ERR_INVALID_ARGUMENT;

    if (niyah_cuda_train_state_zero_accumulated_gradients(
            &context->train_state) != 0) {
        return cuda_training_failure(
            "gradient_accumulator_zero");
    }

    return NIYAH_OK;
}


static NiyahStatus cuda_gradient_accumulator_accumulate(
    float scale,
    void *user_data)
{
    NiyahCudaTrainingContext *context =
        (NiyahCudaTrainingContext *)user_data;

    if (context == NULL ||
        context->train_ready == 0)
        return NIYAH_ERR_INVALID_ARGUMENT;

    if (niyah_cuda_train_state_accumulate_gradients(
            &context->train_state,
            scale) != 0) {
        return cuda_training_failure(
            "gradient_accumulator_add");
    }

    return NIYAH_OK;
}


static NiyahStatus cuda_gradient_accumulator_scale(
    float scale,
    void *user_data)
{
    NiyahCudaTrainingContext *context =
        (NiyahCudaTrainingContext *)user_data;

    if (context == NULL ||
        context->train_ready == 0)
        return NIYAH_ERR_INVALID_ARGUMENT;

    if (niyah_cuda_train_state_scale_accumulated_gradients(
            &context->train_state,
            scale) != 0) {
        return cuda_training_failure(
            "gradient_accumulator_scale");
    }

    return NIYAH_OK;
}


static NiyahStatus cuda_gradient_accumulator_finalize(
    NiyahModelGradients *out_gradients,
    void *user_data)
{
    NiyahCudaTrainingContext *context =
        (NiyahCudaTrainingContext *)user_data;

    if (context == NULL ||
        context->train_ready == 0 ||
        out_gradients == NULL ||
        out_gradients->values == NULL) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    if (niyah_cuda_train_state_copy_accumulated_gradients_to_host(
            &context->train_state,
            out_gradients->values,
            out_gradients->count) != 0) {
        return cuda_training_failure(
            "gradient_accumulator_d2h");
    }

    return NIYAH_OK;
}


static const NiyahTrainingGradientAccumulatorOps
cuda_gradient_accumulator_ops = {
    cuda_gradient_accumulator_begin,
    cuda_gradient_accumulator_accumulate,
    cuda_gradient_accumulator_scale,
    cuda_gradient_accumulator_finalize
};


static NiyahStatus cuda_training_backward(
    const NiyahModel *model,
    const NiyahTrainingSample *sample,
    NiyahModelGradients *gradients,
    float *workspace,
    size_t workspace_count,
    float *out_loss,
    void *user_data)
{
    NiyahCudaTrainingContext *context =
        (NiyahCudaTrainingContext *)user_data;

    (void)workspace;
    (void)workspace_count;

    if (model == NULL ||
        sample == NULL ||
        gradients == NULL ||
        gradients->values == NULL ||
        out_loss == NULL ||
        context == NULL ||
        context->optimizer_state == NULL ||
        context->model_ready == 0 ||
        context->train_ready == 0) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    if (context->synced_optimizer_step !=
        context->optimizer_state->step) {
        if (niyah_cuda_model_state_sync(
                &context->model_state,
                model) != 0) {
            return cuda_training_failure("model_sync");
        }

        context->synced_optimizer_step =
            context->optimizer_state->step;
    }

    if (niyah_cuda_train_backward_full(
            &context->model_state,
            &context->train_state,
            sample->tokens,
            sample->targets,
            sample->token_count,
            sample->loss_start,
            NULL,
            out_loss) != 0) {
        return cuda_training_failure("backward");
    }

    return NIYAH_OK;
}
#endif

static int parse_u64(const char *text, uint64_t *out)
{
    char *end = NULL;
    unsigned long long value;
    if (text == NULL || text[0] == '\0' || text[0] == '-') return 0;
    errno = 0;
    value = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') return 0;
    *out = (uint64_t)value;
    return 1;
}

static int parse_size(const char *text, size_t *out)
{
    uint64_t value;
    if (!parse_u64(text, &value) || value > (uint64_t)SIZE_MAX) return 0;
    *out = (size_t)value;
    return 1;
}

static int parse_u32(const char *text, uint32_t *out)
{
    uint64_t value;
    if (!parse_u64(text, &value) || value > (uint64_t)UINT32_MAX) return 0;
    *out = (uint32_t)value;
    return 1;
}

static int parse_float_value(const char *text, float *out)
{
    char *end = NULL;
    float value;
    if (text == NULL || text[0] == '\0') return 0;
    errno = 0;
    value = strtof(text, &end);
    if (errno != 0 || end == text || *end != '\0' || !isfinite(value)) return 0;
    *out = value;
    return 1;
}

static const char *next_value(int argc, char **argv, int *index)
{
    if (*index + 1 >= argc) return NULL;
    *index += 1;
    return argv[*index];
}

static int parse_options(int argc, char **argv, NiyahTrainOptions *options)
{
    int i;
    memset(options, 0, sizeof(*options));

    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        usage(stdout);
        return 2;
    }
    if (argc < 2) return 0;
    if (strcmp(argv[1], "new") == 0) options->mode = NIYAH_TRAIN_MODE_NEW;
    else if (strcmp(argv[1], "finetune") == 0) options->mode = NIYAH_TRAIN_MODE_FINETUNE;
    else if (strcmp(argv[1], "resume") == 0) options->mode = NIYAH_TRAIN_MODE_RESUME;
    else return 0;

    options->shard_capacity = (size_t)argc;
    options->shard_paths = (const char **)calloc(
        options->shard_capacity, sizeof(*options->shard_paths));
    if (options->shard_paths == NULL) return 0;

    for (i = 2; i < argc; ++i) {
        const char *key = argv[i];
        const char *value;
        if (strcmp(key, "--tokenizer") == 0) {
            value = next_value(argc, argv, &i); if (value == NULL) return 0;
            options->tokenizer_path = value;
        } else if (strcmp(key, "--shard") == 0) {
            value = next_value(argc, argv, &i); if (value == NULL) return 0;
            if (options->shard_count >= options->shard_capacity) return 0;
            options->shard_paths[options->shard_count++] = value;
        } else if (strcmp(key, "--checkpoint-in") == 0) {
            value = next_value(argc, argv, &i); if (value == NULL) return 0;
            options->checkpoint_in = value;
        } else if (strcmp(key, "--cursor-in") == 0) {
            value = next_value(argc, argv, &i); if (value == NULL) return 0;
            options->cursor_in = value;
        } else if (strcmp(key, "--checkpoint-out") == 0) {
            value = next_value(argc, argv, &i); if (value == NULL) return 0;
            options->checkpoint_out = value;
        } else if (strcmp(key, "--cursor-out") == 0) {
            value = next_value(argc, argv, &i); if (value == NULL) return 0;
            options->cursor_out = value;
        } else if (strcmp(key, "--updates") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_size(value, &options->updates)) return 0;
        } else if (strcmp(key, "--batch-size") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_size(value, &options->batch_size)) return 0;
        } else if (strcmp(key, "--accumulation-steps") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_size(value, &options->accumulation_steps)) return 0;
        } else if (strcmp(key, "--model-seed") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u64(value, &options->model_seed)) return 0;
            options->have_model_seed = 1;
        } else if (strcmp(key, "--data-seed") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u64(value, &options->data_seed)) return 0;
            options->have_data_seed = 1;
        } else if (strcmp(key, "--context-length") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u32(value, &options->model_config.context_length)) return 0;
            options->have_context_length = 1;
        } else if (strcmp(key, "--embedding-dim") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u32(value, &options->model_config.embedding_dim)) return 0;
            options->have_embedding_dim = 1;
        } else if (strcmp(key, "--layers") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u32(value, &options->model_config.n_layers)) return 0;
            options->have_layers = 1;
        } else if (strcmp(key, "--heads") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u32(value, &options->model_config.n_heads)) return 0;
            options->have_heads = 1;
        } else if (strcmp(key, "--kv-heads") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u32(value, &options->model_config.n_kv_heads)) return 0;
            options->have_kv_heads = 1;
        } else if (strcmp(key, "--ffn-hidden-dim") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u32(value, &options->model_config.ffn_hidden_dim)) return 0;
            options->have_ffn_hidden_dim = 1;
        } else if (strcmp(key, "--rms-norm-eps") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_float_value(value, &options->model_config.rms_norm_eps)) return 0;
            options->have_rms_norm_eps = 1;
        } else if (strcmp(key, "--tie-word-embeddings") == 0) {
            uint32_t tie;
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u32(value, &tie) || tie > 1U) return 0;
            options->model_config.tie_word_embeddings = (int)tie;
            options->have_tie_word_embeddings = 1;
        } else if (strcmp(key, "--learning-rate") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_float_value(value, &options->optimizer_config.learning_rate)) return 0;
            options->have_learning_rate = 1;
        } else if (strcmp(key, "--beta1") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_float_value(value, &options->optimizer_config.beta1)) return 0;
            options->have_beta1 = 1;
        } else if (strcmp(key, "--beta2") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_float_value(value, &options->optimizer_config.beta2)) return 0;
            options->have_beta2 = 1;
        } else if (strcmp(key, "--epsilon") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_float_value(value, &options->optimizer_config.epsilon)) return 0;
            options->have_epsilon = 1;
        } else if (strcmp(key, "--weight-decay") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_float_value(value, &options->optimizer_config.weight_decay)) return 0;
            options->have_weight_decay = 1;
        } else if (strcmp(key, "--max-grad-norm") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_float_value(value, &options->optimizer_config.max_grad_norm)) return 0;
            options->have_max_grad_norm = 1;
        } else if (strcmp(key, "--warmup-steps") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || !parse_u64(value, &options->warmup_steps)) return 0;
            options->have_warmup_steps = 1;
        } else if (strcmp(key, "--progress-details") == 0) {
            options->progress_details = 1;
        } else if (strcmp(key, "--backend") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;

            if (strcmp(value, "cpu") == 0) {
                options->use_cuda = 0;
            } else if (strcmp(value, "cuda") == 0) {
                options->use_cuda = 1;
            } else {
                return 0;
            }
        } else {
            return 0;
        }
    }
    return 1;
}

static int model_fields_present(const NiyahTrainOptions *o)
{
    return o->have_model_seed ||
           o->have_context_length || o->have_embedding_dim ||
           o->have_layers || o->have_heads || o->have_kv_heads ||
           o->have_ffn_hidden_dim || o->have_rms_norm_eps ||
           o->have_tie_word_embeddings;
}

static int optimizer_fields_present(const NiyahTrainOptions *o)
{
    return o->have_learning_rate || o->have_beta1 || o->have_beta2 ||
           o->have_epsilon || o->have_weight_decay ||
           o->have_max_grad_norm || o->have_warmup_steps;
}

static int optimizer_fields_complete(const NiyahTrainOptions *o)
{
    return o->have_learning_rate && o->have_beta1 && o->have_beta2 &&
           o->have_epsilon && o->have_weight_decay &&
           o->have_max_grad_norm;
}

static int validate_options(const NiyahTrainOptions *o)
{
    if (o->tokenizer_path == NULL || o->shard_paths == NULL ||
        o->shard_count == 0U ||
        o->checkpoint_out == NULL || o->cursor_out == NULL ||
        o->updates == 0U || o->batch_size == 0U ||
        o->accumulation_steps == 0U)
        return 0;
    if (o->batch_size > SIZE_MAX / o->accumulation_steps)
        return 0;
    if (strcmp(o->checkpoint_out, o->cursor_out) == 0)
        return 0;

    if (o->mode == NIYAH_TRAIN_MODE_NEW) {
        return o->checkpoint_in == NULL && o->cursor_in == NULL &&
               o->have_model_seed && o->have_data_seed &&
               o->have_context_length && o->have_embedding_dim &&
               o->have_layers && o->have_heads && o->have_kv_heads &&
               o->have_ffn_hidden_dim && o->have_rms_norm_eps &&
               o->have_tie_word_embeddings && o->have_learning_rate &&
               o->have_beta1 && o->have_beta2 && o->have_epsilon &&
               o->have_weight_decay && o->have_max_grad_norm;
    }

    if (o->mode == NIYAH_TRAIN_MODE_FINETUNE) {
        if (o->checkpoint_in == NULL || o->cursor_in != NULL ||
            !o->have_data_seed || model_fields_present(o) ||
            !optimizer_fields_complete(o))
            return 0;
        if (strcmp(o->checkpoint_in, o->checkpoint_out) == 0)
            return 0;
        return 1;
    }

    if (o->mode == NIYAH_TRAIN_MODE_RESUME) {
        if (o->checkpoint_in == NULL || o->cursor_in == NULL ||
            o->have_data_seed || model_fields_present(o) ||
            optimizer_fields_present(o))
            return 0;
        if (strcmp(o->checkpoint_in, o->checkpoint_out) == 0 ||
            strcmp(o->cursor_in, o->cursor_out) == 0)
            return 0;
        return 1;
    }
    return 0;
}

typedef struct NiyahTrainShardProvider {
    NiyahDatasetShardReader **readers;
    const size_t *sample_offsets;
    size_t shard_count;
} NiyahTrainShardProvider;

static NiyahStatus train_sample_provider(
    size_t sample_index,
    NiyahTrainingSample *out_sample,
    void *user_data)
{
    NiyahTrainShardProvider *context =
        (NiyahTrainShardProvider *)user_data;
    const uint32_t *tokens = NULL;
    const uint32_t *targets = NULL;
    size_t token_count = 0U;
    size_t loss_start = 0U;
    size_t lo = 0U;
    size_t hi;
    size_t shard_index;
    size_t local_index;
    NiyahStatus status;

    if (context == NULL ||
        out_sample == NULL ||
        context->readers == NULL ||
        context->sample_offsets == NULL ||
        context->shard_count == 0U)
        return NIYAH_ERR_INVALID_ARGUMENT;

    if (sample_index >=
        context->sample_offsets[context->shard_count])
        return NIYAH_ERR_INVALID_CONFIG;

    hi = context->shard_count;

    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2U;

        if (sample_index <
            context->sample_offsets[mid + 1U])
            hi = mid;
        else
            lo = mid + 1U;
    }

    shard_index = lo;

    if (shard_index >= context->shard_count ||
        context->readers[shard_index] == NULL ||
        sample_index <
            context->sample_offsets[shard_index])
        return NIYAH_ERR_INVALID_CONFIG;

    local_index =
        sample_index -
        context->sample_offsets[shard_index];

    status = niyah_dataset_shard_reader_sample_with_loss(
        context->readers[shard_index],
        local_index,
        &tokens,
        &targets,
        &token_count,
        &loss_start);

    if (status != NIYAH_OK)
        return status;

    out_sample->tokens = tokens;
    out_sample->targets = targets;
    out_sample->token_count = token_count;
    out_sample->loss_start = loss_start;

    return NIYAH_OK;
}

static int niyah_train_main(int argc, char **argv)
{
    NiyahTrainOptions options;
    NiyahTokenizer *tokenizer = NULL;
    NiyahDatasetShardReader **readers = NULL;
    size_t *sample_offsets = NULL;
    NiyahTrainShardProvider provider_context;
    NiyahDatasetCursor cursor;
    NiyahModel model;
    NiyahAdamWState optimizer_state;
    NiyahAdamWConfig optimizer_config;
    NiyahTrainProgressContext progress_context;
#ifdef NIYAH_TRAIN_ENABLE_CUDA
    NiyahCudaTrainingContext cuda_context;
#endif
    size_t sample_count = 0U;
    size_t max_token_count = 0U;
    size_t shard_index;
    size_t vocab_size;
    uint8_t dataset_identity[NIYAH_DATASET_IDENTITY_SHA256_SIZE];
    uint8_t checkpoint_identity[NIYAH_CHECKPOINT_IDENTITY_SHA256_SIZE];
    float mean_loss = 0.0f;
    NiyahStatus status;
    int parsed;
    int exit_code = 1;

    memset(&provider_context, 0, sizeof(provider_context));
    memset(&cursor, 0, sizeof(cursor));
    memset(&model, 0, sizeof(model));
    memset(&optimizer_state, 0, sizeof(optimizer_state));
    memset(&optimizer_config, 0, sizeof(optimizer_config));
    memset(&progress_context, 0, sizeof(progress_context));
#ifdef NIYAH_TRAIN_ENABLE_CUDA
    memset(&cuda_context, 0, sizeof(cuda_context));
#endif

    parsed = parse_options(argc, argv, &options);
    if (parsed == 2) {
        train_options_destroy(&options);
        if (fflush(stdout) == EOF || ferror(stdout))
            return fail_status("stdout_write", NIYAH_ERR_IO);
        return 0;
    }
    if (parsed == 0 || !validate_options(&options)) {
        usage(stderr);
        train_options_destroy(&options);
        return 2;
    }

#ifndef NIYAH_TRAIN_ENABLE_CUDA
    if (options.use_cuda) {
        fprintf(stderr, "backend_unavailable=cuda\n");
        train_options_destroy(&options);
        return 2;
    }
#endif

    if (niyah_pair_check_output_paths(options.checkpoint_out, options.cursor_out) != NIYAH_OK) {
        fprintf(stderr, "output_path_exists=1\n");
        report_output_collision(options.checkpoint_out, options.cursor_out);
        train_options_destroy(&options);
        return 2;
    }

    status = niyah_tokenizer_load(options.tokenizer_path, &tokenizer);
    if (status != NIYAH_OK) {
        train_options_destroy(&options);
        return fail_status("tokenizer_load", status);
    }

    if (options.shard_count >
            SIZE_MAX / sizeof(*readers) ||
        options.shard_count >
            SIZE_MAX / sizeof(*sample_offsets) - 1U) {
        exit_code = fail_status(
            "reader_allocation",
            NIYAH_ERR_OVERFLOW);
        goto cleanup;
    }

    readers = (NiyahDatasetShardReader **)calloc(
        options.shard_count,
        sizeof(*readers));
    sample_offsets = (size_t *)calloc(
        options.shard_count + 1U,
        sizeof(*sample_offsets));

    if (readers == NULL || sample_offsets == NULL) {
        exit_code = fail_status(
            "reader_allocation",
            NIYAH_ERR_OUT_OF_MEMORY);
        goto cleanup;
    }

    sample_offsets[0U] = 0U;
    sample_count = 0U;
    max_token_count = 0U;

    for (shard_index = 0U;
         shard_index < options.shard_count;
         ++shard_index) {
        size_t shard_samples = 0U;
        size_t shard_sequence_length = 0U;
        uint8_t tokenizer_identity[
            NIYAH_DATASET_TOKENIZER_IDENTITY_SIZE];
        uint8_t shard_identity[
            NIYAH_DATASET_SHARD_IDENTITY_SHA256_SIZE];

        status = niyah_dataset_shard_reader_open(
            options.shard_paths[shard_index],
            tokenizer,
            &readers[shard_index]);

        if (status != NIYAH_OK) {
            fprintf(
                stderr,
                "reader_shard_index=%zu path=%s\n",
                shard_index,
                options.shard_paths[shard_index]);
            exit_code = fail_status(
                "shard_reader_open",
                status);
            goto cleanup;
        }

        status = niyah_dataset_shard_reader_info(
            readers[shard_index],
            &shard_samples,
            &shard_sequence_length,
            tokenizer_identity,
            shard_identity);

        if (status != NIYAH_OK) {
            exit_code = fail_status(
                "shard_reader_info",
                status);
            goto cleanup;
        }

        if (shard_samples == 0U ||
            shard_sequence_length == 0U) {
            exit_code = fail_status(
                "shard_reader_info",
                NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }

        if (sample_count >
            SIZE_MAX - shard_samples) {
            exit_code = fail_status(
                "sample_count",
                NIYAH_ERR_OVERFLOW);
            goto cleanup;
        }

        sample_count += shard_samples;
        sample_offsets[shard_index + 1U] =
            sample_count;

        if (shard_sequence_length >
            max_token_count)
            max_token_count =
                shard_sequence_length;

        if (options.shard_count == 1U) {
            memcpy(
                dataset_identity,
                shard_identity,
                sizeof(dataset_identity));
        }
    }

    if (options.shard_count > 1U) {
        status =
            niyah_dataset_shard_reader_collection_identity_sha256(
                readers,
                options.shard_count,
                dataset_identity);

        if (status != NIYAH_OK) {
            exit_code = fail_status(
                "dataset_identity",
                status);
            goto cleanup;
        }
    }

    provider_context.readers = readers;
    provider_context.sample_offsets = sample_offsets;
    provider_context.shard_count = options.shard_count;

    if (options.mode == NIYAH_TRAIN_MODE_NEW) {
        vocab_size = niyah_tokenizer_vocab_size(tokenizer);
        if (vocab_size == 0U || vocab_size > (size_t)UINT32_MAX) {
            exit_code = fail_status("vocab_size", NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }
        options.model_config.vocab_size = (uint32_t)vocab_size;
        status = niyah_model_create(&model, &options.model_config);
        if (status != NIYAH_OK) {
            exit_code = fail_status("model_create", status);
            goto cleanup;
        }
        if (max_token_count == 0U ||
            max_token_count >
                (size_t)model.config.context_length) {
            exit_code = fail_status(
                "sample_context",
                NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }
        status = niyah_model_reset_parameters(&model, options.model_seed);
        if (status != NIYAH_OK) {
            exit_code = fail_status("model_init", status);
            goto cleanup;
        }
        status = niyah_adamw_config_validate(&options.optimizer_config);
        if (status != NIYAH_OK) {
            exit_code = fail_status("optimizer_config", status);
            goto cleanup;
        }
        status = niyah_adamw_state_create(&optimizer_state, &model);
        if (status != NIYAH_OK) {
            exit_code = fail_status("optimizer_create", status);
            goto cleanup;
        }
        optimizer_config = options.optimizer_config;
        optimizer_state.warmup_steps = options.warmup_steps;
        status = niyah_dataset_cursor_init(
            &cursor, sample_count, options.data_seed);
        if (status != NIYAH_OK) {
            exit_code = fail_status("cursor_create", status);
            goto cleanup;
        }
        status = niyah_dataset_cursor_bind_identity(
            &cursor, dataset_identity);
        if (status != NIYAH_OK) {
            exit_code = fail_status("cursor_bind", status);
            goto cleanup;
        }
    } else if (options.mode == NIYAH_TRAIN_MODE_FINETUNE) {
        status = niyah_checkpoint_load_with_tokenizer(
            options.checkpoint_in, tokenizer,
            &model, &optimizer_state, &optimizer_config);
        if (status != NIYAH_OK) {
            exit_code = fail_status("checkpoint_load", status);
            goto cleanup;
        }
        if (max_token_count == 0U ||
            max_token_count >
                (size_t)model.config.context_length) {
            exit_code = fail_status(
                "sample_context",
                NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }
        niyah_adamw_state_destroy(&optimizer_state);
        memset(&optimizer_state, 0, sizeof(optimizer_state));
        status = niyah_adamw_config_validate(&options.optimizer_config);
        if (status != NIYAH_OK) {
            exit_code = fail_status("optimizer_config", status);
            goto cleanup;
        }
        status = niyah_adamw_state_create(&optimizer_state, &model);
        if (status != NIYAH_OK) {
            exit_code = fail_status("optimizer_create", status);
            goto cleanup;
        }
        optimizer_config = options.optimizer_config;
        optimizer_state.warmup_steps = options.warmup_steps;
        status = niyah_dataset_cursor_init(
            &cursor, sample_count, options.data_seed);
        if (status != NIYAH_OK) {
            exit_code = fail_status("cursor_create", status);
            goto cleanup;
        }
        status = niyah_dataset_cursor_bind_identity(
            &cursor, dataset_identity);
        if (status != NIYAH_OK) {
            exit_code = fail_status("cursor_bind", status);
            goto cleanup;
        }
    } else {
        int legacy_pair = 0;
        status = niyah_pair_validate(options.checkpoint_in, options.cursor_in, &legacy_pair);
        if (status != NIYAH_OK) {
            exit_code = fail_status("pair_completion", status);
            goto cleanup;
        }
        fprintf(stderr, "pair_protocol=%s\n", legacy_pair ? "legacy_binding_only" : "complete_v1");
        status = niyah_checkpoint_load_with_tokenizer(
            options.checkpoint_in, tokenizer,
            &model, &optimizer_state, &optimizer_config);
        if (status != NIYAH_OK) {
            exit_code = fail_status("checkpoint_load", status);
            goto cleanup;
        }
        status = niyah_dataset_cursor_load(options.cursor_in, &cursor);
        if (status != NIYAH_OK) {
            exit_code = fail_status("cursor_load", status);
            goto cleanup;
        }
        status = niyah_checkpoint_identity_sha256(
            options.checkpoint_in, checkpoint_identity);
        if (status != NIYAH_OK) {
            exit_code = fail_status("checkpoint_identity", status);
            goto cleanup;
        }
        if (cursor.sample_count != sample_count ||
            cursor.has_dataset_identity == 0 ||
            cursor.has_checkpoint_identity == 0 ||
            memcmp(cursor.dataset_identity, dataset_identity,
                   NIYAH_DATASET_IDENTITY_SHA256_SIZE) != 0 ||
            memcmp(cursor.checkpoint_identity, checkpoint_identity,
                   NIYAH_DATASET_CHECKPOINT_IDENTITY_SHA256_SIZE) != 0 ||
            max_token_count == 0U ||
            max_token_count >
                (size_t)model.config.context_length) {
            exit_code = fail_status("resume_compatibility",
                                    NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }
    }

    if (model.config.n_segments != 0U) {
        exit_code = fail_status("segment_conditioning_unsupported", NIYAH_ERR_INVALID_CONFIG);
        goto cleanup;
    }

#ifdef NIYAH_TRAIN_ENABLE_CUDA
    if (options.use_cuda) {
        const size_t max_tokens = max_token_count;
        size_t cuda_workspace_count = 0U;

        if (niyah_cuda_train_backward_workspace_floats(
                &model.config,
                max_tokens,
                &cuda_workspace_count) != 0) {
            fprintf(
                stderr,
                "cuda_training_stage=workspace_query status=CUDA_ERROR\n");
            exit_code = 1;
            goto cleanup;
        }

        if (niyah_cuda_model_state_create(
                &cuda_context.model_state,
                &model) != 0) {
            fprintf(
                stderr,
                "cuda_training_stage=model_create status=CUDA_ERROR\n");
            exit_code = 1;
            goto cleanup;
        }
        cuda_context.model_ready = 1;

        if (niyah_cuda_train_state_create(
                &cuda_context.train_state,
                &model,
                max_tokens,
                cuda_workspace_count) != 0) {
            fprintf(
                stderr,
                "cuda_training_stage=train_state_create status=CUDA_ERROR\n");
            exit_code = 1;
            goto cleanup;
        }

        cuda_context.train_ready = 1;
        cuda_context.optimizer_state =
            &optimizer_state;
        cuda_context.synced_optimizer_step =
            optimizer_state.step;
    }
#endif

    progress_context.optimizer_state = &optimizer_state;
    progress_context.optimizer_config = &optimizer_config;
    progress_context.cursor = &cursor;
    progress_context.details = options.progress_details;

#ifdef NIYAH_TRAIN_ENABLE_CUDA
    if (options.use_cuda) {
        status =
            niyah_training_run_updates_with_progress_with_provider_and_accumulator(
                &model,
                sample_count,
                max_token_count,
                train_sample_provider,
                &provider_context,
                &cursor,
                &optimizer_state,
                &optimizer_config,
                options.batch_size,
                options.accumulation_steps,
                options.updates,
                cuda_training_backward,
                &cuda_context,
                &cuda_gradient_accumulator_ops,
                print_training_progress,
                &progress_context,
                &mean_loss);
    } else
#endif
    {
        status =
            niyah_training_run_updates_with_progress_with_provider(
                &model,
                sample_count,
                max_token_count,
                train_sample_provider,
                &provider_context,
                &cursor,
                &optimizer_state,
                &optimizer_config,
                options.batch_size,
                options.accumulation_steps,
                options.updates,
                NULL,
                NULL,
                print_training_progress,
                &progress_context,
                &mean_loss);
    }

    if (status != NIYAH_OK) {
        exit_code = fail_status("training", status);
        goto cleanup;
    }

    status = niyah_pair_save(options.checkpoint_out, options.cursor_out,
        &model, &optimizer_state, &optimizer_config, tokenizer, &cursor);
    if (status != NIYAH_OK) {
        if (status == NIYAH_ERR_INVALID_ARGUMENT)
            report_output_collision(options.checkpoint_out, options.cursor_out);
        exit_code = fail_status("pair_publication", status);
        goto cleanup;
    }

    printf("mode=%s\n",
           options.mode == NIYAH_TRAIN_MODE_NEW ? "new" :
           options.mode == NIYAH_TRAIN_MODE_FINETUNE ? "finetune" :
           "resume");
    printf("backend=%s\n",
           options.use_cuda ? "cuda" : "cpu");
    printf("shards=%zu\n", options.shard_count);
    printf("samples=%zu\n", sample_count);
    printf("updates=%zu\n", options.updates);
    printf("batch_size=%zu\n", options.batch_size);
    printf("accumulation_steps=%zu\n", options.accumulation_steps);
    printf("optimizer_step=%" PRIu64 "\n", optimizer_state.step);
    printf("cursor_epoch=%" PRIu64 "\n", cursor.epoch);
    printf("cursor_position=%zu\n", cursor.position);
    printf("mean_loss=%.9g\n", (double)mean_loss);
    printf("checkpoint_out=%s\n", options.checkpoint_out);
    printf("cursor_out=%s\n", options.cursor_out);
    /* The pair is already published. Preserve it if only its report fails. */
    if (fflush(stdout) == EOF || ferror(stdout))
        exit_code = fail_status("stdout_write", NIYAH_ERR_IO);
    else
        exit_code = 0;

cleanup:
#ifdef NIYAH_TRAIN_ENABLE_CUDA
    if (cuda_context.train_ready)
        niyah_cuda_train_state_destroy(&cuda_context.train_state);
    if (cuda_context.model_ready)
        niyah_cuda_model_state_destroy(&cuda_context.model_state);
#endif
    niyah_dataset_cursor_destroy(&cursor);
    niyah_adamw_state_destroy(&optimizer_state);
    niyah_model_destroy(&model);

    if (readers != NULL) {
        for (shard_index = 0U;
             shard_index < options.shard_count;
             ++shard_index)
            niyah_dataset_shard_reader_close(
                readers[shard_index]);
    }

    free(sample_offsets);
    free(readers);
    niyah_tokenizer_destroy(tokenizer);
    train_options_destroy(&options);
    return exit_code;
}

#define NIYAH_CLI_ENTRY niyah_train_main
#include "niyah_utf8_main.h"
