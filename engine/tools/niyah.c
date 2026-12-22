#include "niyah_prompt_contract.h"
#include "niyah_utf8_output.h"
#include "niyah_publish_internal.h"
#include "niyah/baseline.h"
#include "niyah/checkpoint.h"
#include "niyah/dataset.h"
#include "niyah/decode.h"
#include "niyah/eval.h"
#include "niyah/generate.h"
#include "niyah/arithmetic_gate.h"
#include "niyah/optimizer.h"
#include "niyah/tokenizer.h"
#include "niyah_sha256.h"

#ifdef NIYAH_CLI_ENABLE_CUDA
#include "niyah_cuda_matvec.h"
#include "niyah_cuda_generate_repetition.h"
#endif

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

#define NIYAH_PREPARE_RECORD_STREAM 0
#define NIYAH_PREPARE_RECORD_BLANK_LINE 1
#define NIYAH_EVAL_FORMAT_TEXT 0
#define NIYAH_EVAL_FORMAT_SHARD 1

typedef struct NiyahPrepareOptions {
    const char *corpus_path;
    const char *tokenizer_out;
    const char *shard_out;
    uint32_t target_vocab_size;
    uint32_t min_pair_frequency;
    size_t sequence_length;
    int record_mode;
    const char **response_delimiters;
    size_t response_delimiter_count;
    int have_target_vocab_size;
    int have_min_pair_frequency;
    int have_sequence_length;
    uint32_t min_actual_vocab_size;
    int have_min_actual_vocab_size;
    uint32_t tokenizer_version;
    uint32_t space_prefix;
} NiyahPrepareOptions;

typedef struct NiyahShardOptions {
    const char *tokenizer_path;
    const char *corpus_path;
    const char *shard_out;
    size_t sequence_length;
    int record_mode;
    const char **response_delimiters;
    size_t response_delimiter_count;
    int have_sequence_length;
} NiyahShardOptions;

typedef struct NiyahEvalOptions {
    const char *tokenizer_path;
    const char *checkpoint_path;
    const char *heldout_path;
    size_t sequence_length;
    int format;
    int have_sequence_length;
} NiyahEvalOptions;

typedef struct NiyahRunOptions {
    const char *tokenizer_path;
    const char *checkpoint_path;
    const char *prompt;
    const char *prompt_prefix;
    const char *prompt_suffix;
    size_t max_new_tokens;
    float temperature;
    uint64_t seed;
    uint32_t top_k;
    int strict_utf8_output;
    NiyahRepetitionConfig repetition;
    int have_max_new_tokens;
    int use_cuda;
} NiyahRunOptions;

static void usage(FILE *stream)
{
    fputs("  niyah calc EXPRESSION\n", stream);
    fprintf(stream,
        "Usage:\n"
        "  niyah prepare --corpus FILE --tokenizer-out TOK --shard-out SHARD\n"
        "      --target-vocab N --min-pair-frequency N --sequence-length N\n"
        "      [--min-actual-vocab N] [--record-mode stream|blank-line]\n"
        "      [--response-delimiter TEXT ...]\n"
        "      [--tokenizer-version 1|2] [--space-prefix 0|1]\n"
        "\n"
        "  niyah tokenizer-train --corpus FILE [--corpus FILE ...] --tokenizer-out TOK\n"
        "      --target-vocab N --min-pair-frequency N [--space-prefix 0|1]\n"
        "      (version 2, streams files of any size)\n"
        "\n"
        "  niyah shard --tokenizer TOK --corpus FILE --shard-out SHARD\n"
        "      --sequence-length N\n"
        "      [--record-mode stream|blank-line]\n"
        "      [--response-delimiter TEXT ...]\n"
        "\n"
        "  niyah eval --tokenizer TOK --checkpoint CKPT --heldout FILE\n"
        "      [--format text|shard]\n"
        "      [--sequence-length N]\n"
        "\n"
        "  niyah run --tokenizer TOK --checkpoint CKPT --prompt TEXT\n"
        "      --max-new-tokens N [--temperature F] [--seed N]\n"
        "      [--prompt-prefix TEXT] [--prompt-suffix TEXT]\n"
        "      [auto: CKPT.prompt-prefix / CKPT.prompt-suffix]\n"
        "      [--backend cpu|cuda] [--top-k N (0..256, default 0 = off)]\n"
        "      [--utf8-output raw|strict (default raw)]\n"
        "      [--repetition-penalty F (>=1, default 1)]\n"
        "      [--repetition-window N (>0, default 64)]\n");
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
    fprintf(stderr,
            "error_stage=%s status=%s(%d)\n",
            stage,
            status_name(status),
            (int)status);
    return 1;
}

static int parse_u64(const char *text, uint64_t *out)
{
    char *end = NULL;
    unsigned long long value;

    if (text == NULL || text[0] == '\0' || text[0] == '-') {
        return 0;
    }

    errno = 0;
    value = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') {
        return 0;
    }

    *out = (uint64_t)value;
    return 1;
}

static int parse_size(const char *text, size_t *out)
{
    uint64_t value;

    if (!parse_u64(text, &value) ||
        value > (uint64_t)SIZE_MAX) {
        return 0;
    }

    *out = (size_t)value;
    return 1;
}

static int parse_u32(const char *text, uint32_t *out)
{
    uint64_t value;

    if (!parse_u64(text, &value) ||
        value > (uint64_t)UINT32_MAX) {
        return 0;
    }

    *out = (uint32_t)value;
    return 1;
}

static int parse_float_value(const char *text, float *out)
{
    char *end = NULL;
    float value;

    if (text == NULL || text[0] == '\0') {
        return 0;
    }

    errno = 0;
    value = strtof(text, &end);
    if (errno != 0 ||
        end == text ||
        *end != '\0' ||
        !isfinite(value)) {
        return 0;
    }

    *out = value;
    return 1;
}

static const char *next_value(int argc, char **argv, int *index)
{
    if (*index + 1 >= argc) {
        return NULL;
    }

    *index += 1;
    return argv[*index];
}

static int parse_prepare_options(
    int argc,
    char **argv,
    NiyahPrepareOptions *options)
{
    int i;

    memset(options, 0, sizeof(*options));
    options->tokenizer_version = 1U;
    options->space_prefix = 1U;

    options->response_delimiters =
        (const char **)calloc(
            (size_t)argc,
            sizeof(*options->response_delimiters));
    if (options->response_delimiters == NULL) {
        return 0;
    }

    for (i = 2; i < argc; ++i) {
        const char *key = argv[i];
        const char *value;

        if (strcmp(key, "--corpus") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->corpus_path = value;
        } else if (strcmp(key, "--tokenizer-out") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->tokenizer_out = value;
        } else if (strcmp(key, "--shard-out") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->shard_out = value;
        } else if (strcmp(key, "--target-vocab") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_u32(value, &options->target_vocab_size)) {
                return 0;
            }
            options->have_target_vocab_size = 1;
        } else if (strcmp(key, "--min-pair-frequency") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_u32(value, &options->min_pair_frequency)) {
                return 0;
            }
            options->have_min_pair_frequency = 1;
        } else if (strcmp(key, "--min-actual-vocab") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_u32(value, &options->min_actual_vocab_size)) {
                return 0;
            }
            options->have_min_actual_vocab_size = 1;
        } else if (strcmp(key, "--tokenizer-version") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_u32(value, &options->tokenizer_version) ||
                (options->tokenizer_version != 1U && options->tokenizer_version != 2U)) {
                return 0;
            }
        } else if (strcmp(key, "--space-prefix") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_u32(value, &options->space_prefix) ||
                options->space_prefix > 1U) {
                return 0;
            }
        } else if (strcmp(key, "--sequence-length") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_size(value, &options->sequence_length)) {
                return 0;
            }
            options->have_sequence_length = 1;
        } else if (strcmp(key, "--record-mode") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;

            if (strcmp(value, "stream") == 0) {
                options->record_mode =
                    NIYAH_PREPARE_RECORD_STREAM;
            } else if (strcmp(value, "blank-line") == 0) {
                options->record_mode =
                    NIYAH_PREPARE_RECORD_BLANK_LINE;
            } else {
                return 0;
            }
        } else if (strcmp(key, "--response-delimiter") == 0) {
            size_t j;

            value = next_value(argc, argv, &i);
            if (value == NULL || value[0] == '\0') {
                return 0;
            }

            for (j = 0U;
                 j < options->response_delimiter_count;
                 ++j) {
                if (strcmp(
                        options->response_delimiters[j],
                        value) == 0) {
                    return 0;
                }
            }

            if (options->response_delimiter_count >=
                (size_t)argc) {
                return 0;
            }

            options->response_delimiters[
                options->response_delimiter_count++] =
                    value;
        } else {
            return 0;
        }
    }

    return options->corpus_path != NULL &&
           options->tokenizer_out != NULL &&
           options->shard_out != NULL &&
           strcmp(options->tokenizer_out, options->shard_out) != 0 &&
           options->have_target_vocab_size &&
           options->target_vocab_size >= NIYAH_TOKENIZER_BASE_VOCAB_SIZE &&
           options->have_min_pair_frequency &&
           options->min_pair_frequency > 0U &&
           (!options->have_min_actual_vocab_size ||
            (options->min_actual_vocab_size >= NIYAH_TOKENIZER_BASE_VOCAB_SIZE &&
             options->min_actual_vocab_size <= options->target_vocab_size)) &&
           options->have_sequence_length &&
           options->sequence_length > 0U &&
           (options->response_delimiter_count == 0U ||
            options->record_mode ==
                NIYAH_PREPARE_RECORD_BLANK_LINE);
}

static int parse_shard_options(
    int argc,
    char **argv,
    NiyahShardOptions *options)
{
    int i;

    memset(options, 0, sizeof(*options));

    options->response_delimiters =
        (const char **)calloc(
            (size_t)argc,
            sizeof(*options->response_delimiters));
    if (options->response_delimiters == NULL) {
        return 0;
    }

    for (i = 2; i < argc; ++i) {
        const char *key = argv[i];
        const char *value;

        if (strcmp(key, "--tokenizer") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->tokenizer_path = value;
        } else if (strcmp(key, "--corpus") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->corpus_path = value;
        } else if (strcmp(key, "--shard-out") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->shard_out = value;
        } else if (strcmp(key, "--sequence-length") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_size(value, &options->sequence_length)) {
                return 0;
            }
            options->have_sequence_length = 1;
        } else if (strcmp(key, "--record-mode") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;

            if (strcmp(value, "stream") == 0) {
                options->record_mode =
                    NIYAH_PREPARE_RECORD_STREAM;
            } else if (strcmp(value, "blank-line") == 0) {
                options->record_mode =
                    NIYAH_PREPARE_RECORD_BLANK_LINE;
            } else {
                return 0;
            }
        } else if (strcmp(key, "--response-delimiter") == 0) {
            size_t j;

            value = next_value(argc, argv, &i);
            if (value == NULL || value[0] == '\0') {
                return 0;
            }

            for (j = 0U;
                 j < options->response_delimiter_count;
                 ++j) {
                if (strcmp(
                        options->response_delimiters[j],
                        value) == 0) {
                    return 0;
                }
            }

            if (options->response_delimiter_count >=
                (size_t)argc) {
                return 0;
            }

            options->response_delimiters[
                options->response_delimiter_count++] =
                    value;
        } else {
            return 0;
        }
    }

    return options->tokenizer_path != NULL &&
           options->corpus_path != NULL &&
           options->shard_out != NULL &&
           options->have_sequence_length &&
           options->sequence_length > 0U &&
           (options->response_delimiter_count == 0U ||
            options->record_mode ==
                NIYAH_PREPARE_RECORD_BLANK_LINE);
}

static FILE *niyah_cli_fopen(const char *path, const char *mode)
{
    return niyah_file_open(path, mode);
}

static int path_exists(const char *path)
{
    FILE *file;

    if (path == NULL) {
        return 0;
    }

    file = niyah_cli_fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }

    (void)fclose(file);
    return 1;
}

static int read_file_bytes(
    const char *path,
    uint8_t **out_bytes,
    size_t *out_size)
{
    FILE *file = NULL;
    uint8_t *bytes = NULL;
    long end;
    size_t size;

    if (path == NULL || out_bytes == NULL || out_size == NULL) {
        return 0;
    }

    *out_bytes = NULL;
    *out_size = 0U;

    file = niyah_cli_fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }

    if (fseek(file, 0L, SEEK_END) != 0) {
        (void)fclose(file);
        return 0;
    }

    end = ftell(file);
    if (end <= 0L) {
        (void)fclose(file);
        return 0;
    }

    if ((uint64_t)end > (uint64_t)SIZE_MAX) {
        (void)fclose(file);
        return 0;
    }

    size = (size_t)end;

    if (fseek(file, 0L, SEEK_SET) != 0) {
        (void)fclose(file);
        return 0;
    }

    bytes = (uint8_t *)malloc(size);
    if (bytes == NULL) {
        (void)fclose(file);
        return 0;
    }

    if (fread(bytes, 1U, size, file) != size) {
        free(bytes);
        (void)fclose(file);
        return 0;
    }

    if (fclose(file) != 0) {
        free(bytes);
        return 0;
    }

    *out_bytes = bytes;
    *out_size = size;
    return 1;
}

static int read_prompt_sidecar(
    const char *checkpoint_path,
    const char *suffix,
    char **out_text,
    int *out_present)
{
    FILE *file = NULL;
    char *path = NULL;
    char *text = NULL;
    size_t checkpoint_size;
    size_t suffix_size;
    size_t path_size;
    size_t text_size;
    long end;
    size_t i;

    if (checkpoint_path == NULL || suffix == NULL ||
        out_text == NULL || out_present == NULL)
        return 0;

    *out_text = NULL;
    *out_present = 0;
    checkpoint_size = strlen(checkpoint_path);
    suffix_size = strlen(suffix);

    if (checkpoint_size > SIZE_MAX - suffix_size - 1U)
        return 0;

    path_size = checkpoint_size + suffix_size;
    path = (char *)malloc(path_size + 1U);
    if (path == NULL)
        return 0;

    memcpy(path, checkpoint_path, checkpoint_size);
    memcpy(path + checkpoint_size, suffix, suffix_size);
    path[path_size] = '\0';

    errno = 0;
    file = niyah_cli_fopen(path, "rb");
    if (file == NULL) {
        const int open_error = errno;
        free(path);
        return open_error == ENOENT;
    }

    if (fseek(file, 0L, SEEK_END) != 0) {
        (void)fclose(file);
        free(path);
        return 0;
    }
    end = ftell(file);
    if (end < 0L || (uint64_t)end > (uint64_t)SIZE_MAX - 1U) {
        (void)fclose(file);
        free(path);
        return 0;
    }
    text_size = (size_t)end;

    if (fseek(file, 0L, SEEK_SET) != 0) {
        (void)fclose(file);
        free(path);
        return 0;
    }

    {
        const int probe = fgetc(file);
        if (probe == EOF && ferror(file)) {
            (void)fclose(file);
            free(path);
            return 0;
        }
        if (probe != EOF && fseek(file, 0L, SEEK_SET) != 0) {
            (void)fclose(file);
            free(path);
            return 0;
        }
        if (probe == EOF)
            text_size = 0U;
    }

    text = (char *)malloc(text_size + 1U);
    if (text == NULL) {
        (void)fclose(file);
        free(path);
        return 0;
    }

    if (text_size != 0U &&
        fread(text, 1U, text_size, file) != text_size) {
        free(text);
        (void)fclose(file);
        free(path);
        return 0;
    }

    if (fclose(file) != 0) {
        free(text);
        free(path);
        return 0;
    }

    for (i = 0U; i < text_size; ++i) {
        if ((unsigned char)text[i] == 0U) {
            free(text);
            free(path);
            return 0;
        }
    }

    text[text_size] = '\0';
    free(path);
    *out_text = text;
    *out_present = 1;
    return 1;
}

static int blank_line_records(
    const uint8_t *text,
    size_t text_size,
    size_t *offsets,
    size_t *lengths,
    size_t capacity,
    size_t *out_count)
{
    size_t record_start = 0U;
    size_t position = 0U;
    size_t count = 0U;

    if (text == NULL ||
        text_size == 0U ||
        out_count == NULL)
        return 0;

    while (position < text_size) {
        const size_t line_start = position;
        size_t line_end;
        int blank;

        while (position < text_size &&
               text[position] != (uint8_t)'\n')
            position += 1U;

        line_end = position;

        if (line_end > line_start &&
            text[line_end - 1U] == (uint8_t)'\r')
            line_end -= 1U;

        blank = line_end == line_start;

        if (position < text_size)
            position += 1U;

        if (blank) {
            size_t record_end = line_start;

            while (record_end > record_start &&
                   (text[record_end - 1U] == (uint8_t)'\n' ||
                    text[record_end - 1U] == (uint8_t)'\r'))
                record_end -= 1U;

            if (record_end > record_start) {
                if (offsets != NULL) {
                    if (count >= capacity)
                        return 0;
                    offsets[count] = record_start;
                    lengths[count] =
                        record_end - record_start;
                }
                count += 1U;
            }

            record_start = position;
        }
    }

    {
        size_t record_end = text_size;

        while (record_end > record_start &&
               (text[record_end - 1U] == (uint8_t)'\n' ||
                text[record_end - 1U] == (uint8_t)'\r'))
            record_end -= 1U;

        if (record_end > record_start) {
            if (offsets != NULL) {
                if (count >= capacity)
                    return 0;
                offsets[count] = record_start;
                lengths[count] =
                    record_end - record_start;
            }
            count += 1U;
        }
    }

    *out_count = count;
    return count != 0U;
}

static int supervised_records_from_delimiters(
    const uint8_t *text,
    size_t text_size,
    const size_t *record_offsets,
    const size_t *record_lengths,
    size_t record_count,
    const char *const *delimiters,
    size_t delimiter_count,
    NiyahDatasetSupervisedRecord *records)
{
    size_t record_index;

    if (text == NULL ||
        text_size == 0U ||
        record_offsets == NULL ||
        record_lengths == NULL ||
        record_count == 0U ||
        delimiters == NULL ||
        delimiter_count == 0U ||
        records == NULL) {
        return 0;
    }

    for (record_index = 0U;
         record_index < record_count;
         ++record_index) {
        const size_t record_start =
            record_offsets[record_index];
        const size_t record_length =
            record_lengths[record_index];
        size_t record_end;
        size_t matched_end = 0U;
        size_t match_count = 0U;
        size_t delimiter_index;

        if (record_start > text_size ||
            record_length >
                text_size - record_start) {
            return 0;
        }

        record_end =
            record_start + record_length;

        for (delimiter_index = 0U;
             delimiter_index < delimiter_count;
             ++delimiter_index) {
            const char *delimiter =
                delimiters[delimiter_index];
            const size_t delimiter_length =
                strlen(delimiter);
            size_t position;

            if (delimiter_length == 0U ||
                delimiter_length > record_length) {
                continue;
            }

            for (position = record_start;
                 position <=
                     record_end - delimiter_length;
                 ++position) {
                if (memcmp(
                        text + position,
                        delimiter,
                        delimiter_length) == 0) {
                    match_count += 1U;
                    matched_end =
                        position + delimiter_length;

                    if (match_count > 1U) {
                        return 0;
                    }
                }
            }
        }

        if (match_count != 1U ||
            matched_end <= record_start ||
            matched_end >= record_end) {
            return 0;
        }

        records[record_index].prompt_offset =
            record_start;
        records[record_index].prompt_length =
            matched_end - record_start;
        records[record_index].response_offset =
            matched_end;
        records[record_index].response_length =
            record_end - matched_end;
    }

    return 1;
}

static int prepare_command(int argc, char **argv)
{
    NiyahPrepareOptions options;
    NiyahTokenizerTrainConfig tokenizer_config;
    NiyahTokenizer *tokenizer = NULL;
    NiyahDatasetShard shard;
    uint8_t *corpus = NULL;
    size_t corpus_size = 0U;
    size_t *record_offsets = NULL;
    size_t *record_lengths = NULL;
    NiyahDatasetSupervisedRecord *supervised_records = NULL;
    size_t record_count = 0U;
    NiyahStatus status;
    NiyahPublication tok_stage = {0};
    NiyahPublication shard_stage = {0};
    int exit_code = 1;

    memset(&tokenizer_config, 0, sizeof(tokenizer_config));
    memset(&shard, 0, sizeof(shard));

    if (!parse_prepare_options(argc, argv, &options)) {
        usage(stderr);
        free(options.response_delimiters);
        return 2;
    }

    if (niyah_publish_path_state(options.tokenizer_out) != 0 ||
        niyah_publish_path_state(options.shard_out) != 0) {
        fprintf(stderr, "error_stage=output_exists status=NIYAH_ERR_INVALID_ARGUMENT\n");
        free(options.response_delimiters);
        return 2;
    }

    if (!read_file_bytes(
            options.corpus_path,
            &corpus,
            &corpus_size)) {
        exit_code = fail_status("corpus_read", NIYAH_ERR_IO);
        goto cleanup;
    }

    tokenizer_config.target_vocab_size =
        options.target_vocab_size;
    tokenizer_config.min_pair_frequency =
        options.min_pair_frequency;

    if (options.tokenizer_version == 2U) {
        NiyahTokenizerV2Config v2_config;
        v2_config.target_vocab_size = options.target_vocab_size;
        v2_config.min_pair_frequency = options.min_pair_frequency;
        v2_config.flags = options.space_prefix ? NIYAH_TOKENIZER_V2_SPACE_PREFIX : 0U;
        status = niyah_tokenizer_train_v2_bytes(corpus, corpus_size, &v2_config, &tokenizer);
    } else {
        status = niyah_tokenizer_train(
            corpus,
            corpus_size,
            &tokenizer_config,
            &tokenizer);
    }
    if (status != NIYAH_OK) {
        exit_code = fail_status("tokenizer_train", status);
        goto cleanup;
    }

    /* The requested vocab is an upper bound, not proof of learned merges. */
    if (options.have_min_actual_vocab_size &&
        niyah_tokenizer_vocab_size(tokenizer) <
            (size_t)options.min_actual_vocab_size) {
        exit_code = fail_status("tokenizer_vocab_floor", NIYAH_ERR_INVALID_CONFIG);
        goto cleanup;
    }

    if (options.record_mode ==
        NIYAH_PREPARE_RECORD_BLANK_LINE) {
        size_t geometry_bytes;

        if (!blank_line_records(
                corpus,
                corpus_size,
                NULL,
                NULL,
                0U,
                &record_count)) {
            exit_code = fail_status(
                "record_split",
                NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }

        if (record_count > SIZE_MAX / sizeof(size_t)) {
            exit_code = fail_status(
                "record_allocation",
                NIYAH_ERR_OVERFLOW);
            goto cleanup;
        }

        geometry_bytes =
            record_count * sizeof(size_t);

        record_offsets =
            (size_t *)malloc(geometry_bytes);
        record_lengths =
            (size_t *)malloc(geometry_bytes);

        if (record_offsets == NULL ||
            record_lengths == NULL) {
            exit_code = fail_status(
                "record_allocation",
                NIYAH_ERR_OUT_OF_MEMORY);
            goto cleanup;
        }

        if (!blank_line_records(
                corpus,
                corpus_size,
                record_offsets,
                record_lengths,
                record_count,
                &record_count)) {
            exit_code = fail_status(
                "record_split",
                NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }

        if (options.response_delimiter_count != 0U) {
            size_t supervised_bytes;

            if (record_count >
                SIZE_MAX /
                    sizeof(*supervised_records)) {
                exit_code = fail_status(
                    "response_allocation",
                    NIYAH_ERR_OVERFLOW);
                goto cleanup;
            }

            supervised_bytes =
                record_count *
                sizeof(*supervised_records);

            supervised_records =
                (NiyahDatasetSupervisedRecord *)
                    malloc(supervised_bytes);

            if (supervised_records == NULL) {
                exit_code = fail_status(
                    "response_allocation",
                    NIYAH_ERR_OUT_OF_MEMORY);
                goto cleanup;
            }

            if (!supervised_records_from_delimiters(
                    corpus,
                    corpus_size,
                    record_offsets,
                    record_lengths,
                    record_count,
                    options.response_delimiters,
                    options.response_delimiter_count,
                    supervised_records)) {
                exit_code = fail_status(
                    "response_split",
                    NIYAH_ERR_INVALID_CONFIG);
                goto cleanup;
            }

            status =
                niyah_dataset_shard_build_supervised_records(
                    tokenizer,
                    corpus,
                    corpus_size,
                    supervised_records,
                    record_count,
                    options.sequence_length,
                    &shard);
        } else {
            status = niyah_dataset_shard_build_records(
                tokenizer,
                corpus,
                corpus_size,
                record_offsets,
                record_lengths,
                record_count,
                options.sequence_length,
                &shard);
        }
    } else {
        status = niyah_dataset_shard_build_text(
            tokenizer,
            corpus,
            corpus_size,
            options.sequence_length,
            &shard);
    }

    if (status != NIYAH_OK) {
        exit_code = fail_status("shard_build", status);
        goto cleanup;
    }

    status = niyah_publish_begin(options.tokenizer_out, &tok_stage);
    if (status == NIYAH_OK) status = niyah_publish_begin(options.shard_out, &shard_stage);
    if (status == NIYAH_OK) status = niyah_tokenizer_save(tokenizer, tok_stage.path);
    if (status == NIYAH_OK) status = niyah_dataset_shard_save(&shard, tokenizer, shard_stage.path);
    if (status == NIYAH_OK) status = niyah_publish_commit(&tok_stage, options.tokenizer_out, 0);
    if (status == NIYAH_OK) status = niyah_publish_commit(&shard_stage, options.shard_out, 0);
    if (status != NIYAH_OK) {
        exit_code = fail_status("prepare_publication", status);
        goto cleanup;
    }
    fprintf(
        stdout,
        "P8C_PREPARE=PASS vocab=%zu merges=%zu tokens=%zu samples=%zu\n",
        niyah_tokenizer_vocab_size(tokenizer),
        niyah_tokenizer_merge_count(tokenizer),
        shard.token_count,
        shard.sample_count);

    if (options.response_delimiter_count != 0U) {
        fprintf(
            stdout,
            "P8F_SUPERVISED_PREPARE=PASS delimiters=%zu\n",
            options.response_delimiter_count);
    }

    exit_code = 0;

cleanup:
    if (niyah_publish_cleanup(&tok_stage) != NIYAH_OK) exit_code = 1;
    if (niyah_publish_cleanup(&shard_stage) != NIYAH_OK) exit_code = 1;

    niyah_dataset_shard_destroy(&shard);
    niyah_tokenizer_destroy(tokenizer);
    free(supervised_records);
    free(record_lengths);
    free(record_offsets);
    free(options.response_delimiters);
    free(corpus);
    return exit_code;
}

static int shard_command(int argc, char **argv)
{
    NiyahShardOptions options;
    NiyahTokenizer *tokenizer = NULL;
    NiyahDatasetShard shard;
    uint8_t *corpus = NULL;
    size_t corpus_size = 0U;
    size_t *record_offsets = NULL;
    size_t *record_lengths = NULL;
    NiyahDatasetSupervisedRecord *supervised_records = NULL;
    size_t record_count = 0U;
    NiyahStatus status;
    NiyahPublication shard_stage = {0};
    int exit_code = 1;

    memset(&shard, 0, sizeof(shard));

    if (!parse_shard_options(argc, argv, &options)) {
        usage(stderr);
        free(options.response_delimiters);
        return 2;
    }

    if (!path_exists(options.tokenizer_path)) {
        exit_code = fail_status(
            "tokenizer_path",
            NIYAH_ERR_IO);
        goto cleanup;
    }

    if (niyah_publish_path_state(options.shard_out) != 0) {
        fprintf(
            stderr,
            "error_stage=output_exists "
            "status=NIYAH_ERR_INVALID_ARGUMENT\n");
        free(options.response_delimiters);
        return 2;
    }

    status = niyah_tokenizer_load(
        options.tokenizer_path,
        &tokenizer);
    if (status != NIYAH_OK) {
        exit_code = fail_status(
            "tokenizer_load",
            status);
        goto cleanup;
    }

    if (!read_file_bytes(
            options.corpus_path,
            &corpus,
            &corpus_size)) {
        exit_code = fail_status(
            "corpus_read",
            NIYAH_ERR_IO);
        goto cleanup;
    }

    if (options.record_mode ==
        NIYAH_PREPARE_RECORD_BLANK_LINE) {
        size_t geometry_bytes;

        if (!blank_line_records(
                corpus,
                corpus_size,
                NULL,
                NULL,
                0U,
                &record_count)) {
            exit_code = fail_status(
                "record_split",
                NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }

        if (record_count > SIZE_MAX / sizeof(size_t)) {
            exit_code = fail_status(
                "record_allocation",
                NIYAH_ERR_OVERFLOW);
            goto cleanup;
        }

        geometry_bytes =
            record_count * sizeof(size_t);

        record_offsets =
            (size_t *)malloc(geometry_bytes);
        record_lengths =
            (size_t *)malloc(geometry_bytes);

        if (record_offsets == NULL ||
            record_lengths == NULL) {
            exit_code = fail_status(
                "record_allocation",
                NIYAH_ERR_OUT_OF_MEMORY);
            goto cleanup;
        }

        if (!blank_line_records(
                corpus,
                corpus_size,
                record_offsets,
                record_lengths,
                record_count,
                &record_count)) {
            exit_code = fail_status(
                "record_split",
                NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }

        if (options.response_delimiter_count != 0U) {
            size_t supervised_bytes;

            if (record_count >
                SIZE_MAX /
                    sizeof(*supervised_records)) {
                exit_code = fail_status(
                    "response_allocation",
                    NIYAH_ERR_OVERFLOW);
                goto cleanup;
            }

            supervised_bytes =
                record_count *
                sizeof(*supervised_records);

            supervised_records =
                (NiyahDatasetSupervisedRecord *)
                    malloc(supervised_bytes);

            if (supervised_records == NULL) {
                exit_code = fail_status(
                    "response_allocation",
                    NIYAH_ERR_OUT_OF_MEMORY);
                goto cleanup;
            }

            if (!supervised_records_from_delimiters(
                    corpus,
                    corpus_size,
                    record_offsets,
                    record_lengths,
                    record_count,
                    options.response_delimiters,
                    options.response_delimiter_count,
                    supervised_records)) {
                exit_code = fail_status(
                    "response_split",
                    NIYAH_ERR_INVALID_CONFIG);
                goto cleanup;
            }

            status =
                niyah_dataset_shard_build_supervised_records(
                    tokenizer,
                    corpus,
                    corpus_size,
                    supervised_records,
                    record_count,
                    options.sequence_length,
                    &shard);
        } else {
            status = niyah_dataset_shard_build_records(
                tokenizer,
                corpus,
                corpus_size,
                record_offsets,
                record_lengths,
                record_count,
                options.sequence_length,
                &shard);
        }
    } else {
        status = niyah_dataset_shard_build_text(
            tokenizer,
            corpus,
            corpus_size,
            options.sequence_length,
            &shard);
    }

    if (status != NIYAH_OK) {
        exit_code = fail_status(
            "shard_build",
            status);
        goto cleanup;
    }

    status = niyah_publish_begin(options.shard_out, &shard_stage);
    if (status == NIYAH_OK) status = niyah_dataset_shard_save(&shard, tokenizer, shard_stage.path);
    if (status == NIYAH_OK) status = niyah_publish_commit(&shard_stage, options.shard_out, 0);
    if (status != NIYAH_OK) {
        exit_code = fail_status("shard_publication", status);
        goto cleanup;
    }

    fprintf(
        stdout,
        "NIYAH_SHARD=PASS "
        "vocab=%zu tokens=%zu samples=%zu\n",
        niyah_tokenizer_vocab_size(tokenizer),
        shard.token_count,
        shard.sample_count);

    if (options.response_delimiter_count != 0U) {
        fprintf(
            stdout,
            "NIYAH_SHARD_SUPERVISED=PASS "
            "delimiters=%zu\n",
            options.response_delimiter_count);
    }

    exit_code = 0;

cleanup:
    if (niyah_publish_cleanup(&shard_stage) != NIYAH_OK) exit_code = 1;

    niyah_dataset_shard_destroy(&shard);
    niyah_tokenizer_destroy(tokenizer);
    free(supervised_records);
    free(record_lengths);
    free(record_offsets);
    free(options.response_delimiters);
    free(corpus);
    return exit_code;
}

static int parse_eval_options(
    int argc,
    char **argv,
    NiyahEvalOptions *options)
{
    int i;

    memset(options, 0, sizeof(*options));
    options->format = NIYAH_EVAL_FORMAT_TEXT;

    for (i = 2; i < argc; ++i) {
        const char *key = argv[i];
        const char *value;

        if (strcmp(key, "--tokenizer") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->tokenizer_path = value;
        } else if (strcmp(key, "--checkpoint") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->checkpoint_path = value;
        } else if (strcmp(key, "--heldout") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->heldout_path = value;
        } else if (strcmp(key, "--format") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            if (strcmp(value, "text") == 0) {
                options->format = NIYAH_EVAL_FORMAT_TEXT;
            } else if (strcmp(value, "shard") == 0) {
                options->format = NIYAH_EVAL_FORMAT_SHARD;
            } else {
                return 0;
            }
        } else if (strcmp(key, "--sequence-length") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_size(value, &options->sequence_length)) {
                return 0;
            }
            options->have_sequence_length = 1;
        } else {
            return 0;
        }
    }

    return options->tokenizer_path != NULL &&
           options->checkpoint_path != NULL &&
           options->heldout_path != NULL;
}

static void sha256_to_hex(
    const uint8_t digest[32],
    char hex[65])
{
    static const char digits[] = "0123456789abcdef";
    size_t i;

    for (i = 0U; i < 32U; ++i) {
        hex[i * 2U] = digits[(digest[i] >> 4U) & 0x0fU];
        hex[i * 2U + 1U] = digits[digest[i] & 0x0fU];
    }
    hex[64] = '\0';
}

static NiyahStatus sha256_bytes(
    const uint8_t *bytes,
    size_t size,
    uint8_t out_identity[32])
{
    NiyahSha256 sha256;

    if (bytes == NULL || size == 0U || out_identity == NULL)
        return NIYAH_ERR_INVALID_ARGUMENT;

    niyah_sha256_init(&sha256);
    if (!niyah_sha256_update(&sha256, bytes, size))
        return NIYAH_ERR_OVERFLOW;
    niyah_sha256_final(&sha256, out_identity);
    return NIYAH_OK;
}

static int eval_command(int argc, char **argv)
{
    NiyahEvalOptions options;
    NiyahTokenizer *tokenizer = NULL;
    NiyahModel model;
    NiyahDatasetShard shard;
    NiyahEvaluationSample *samples = NULL;
    NiyahEvaluationMetrics metrics;
    uint8_t *heldout_bytes = NULL;
    size_t heldout_byte_size = 0U;
    size_t vocab_size = 0U;
    size_t sequence_length = 0U;
    size_t sample_index;
    uint8_t tokenizer_identity[NIYAH_TOKENIZER_IDENTITY_SHA256_SIZE];
    uint8_t checkpoint_identity[NIYAH_CHECKPOINT_IDENTITY_SHA256_SIZE];
    uint8_t heldout_identity[NIYAH_DATASET_SHARD_IDENTITY_SHA256_SIZE];
    char tokenizer_hex[65];
    char checkpoint_hex[65];
    char heldout_hex[65];
    double baseline_mean_loss = 0.0;
    double bits_per_token;
    double baseline_bits_per_token;
    double bits_per_byte = 0.0;
    double baseline_bits_per_byte = 0.0;
    const double ln2 = log(2.0);
    const char *objective_mode = "all_tokens";
    NiyahStatus status;
    int exit_code = 1;

    memset(&model, 0, sizeof(model));
    memset(&shard, 0, sizeof(shard));
    memset(&metrics, 0, sizeof(metrics));

    if (!parse_eval_options(argc, argv, &options)) {
        usage(stderr);
        return 2;
    }

    if (!path_exists(options.tokenizer_path))
        return fail_status("tokenizer_path", NIYAH_ERR_IO);
    if (!path_exists(options.checkpoint_path))
        return fail_status("checkpoint_path", NIYAH_ERR_IO);
    if (!path_exists(options.heldout_path))
        return fail_status("heldout_path", NIYAH_ERR_IO);

    if (options.format == NIYAH_EVAL_FORMAT_SHARD &&
        options.have_sequence_length) {
        return fail_status("sequence_length", NIYAH_ERR_INVALID_CONFIG);
    }

    status = niyah_tokenizer_load(
        options.tokenizer_path,
        &tokenizer);
    if (status != NIYAH_OK)
        return fail_status("tokenizer_load", status);

    status = niyah_checkpoint_load_model_with_tokenizer(
        options.checkpoint_path,
        tokenizer,
        &model);
    if (status != NIYAH_OK) {
        exit_code = fail_status("checkpoint_load", status);
        goto cleanup;
    }

    if (model.config.n_segments != 0U) {
        exit_code = fail_status("segment_conditioning_unsupported", NIYAH_ERR_INVALID_CONFIG);
        goto cleanup;
    }

    vocab_size = niyah_tokenizer_vocab_size(tokenizer);
    if (vocab_size == 0U ||
        vocab_size != (size_t)model.config.vocab_size) {
        exit_code = fail_status(
            "eval_compatibility",
            NIYAH_ERR_INVALID_CONFIG);
        goto cleanup;
    }

    status = niyah_tokenizer_identity_sha256(
        tokenizer,
        tokenizer_identity);
    if (status != NIYAH_OK) {
        exit_code = fail_status("tokenizer_identity", status);
        goto cleanup;
    }

    status = niyah_checkpoint_identity_sha256(
        options.checkpoint_path,
        checkpoint_identity);
    if (status != NIYAH_OK) {
        exit_code = fail_status("checkpoint_identity", status);
        goto cleanup;
    }

    if (options.format == NIYAH_EVAL_FORMAT_TEXT) {
        sequence_length = options.have_sequence_length
            ? options.sequence_length
            : (size_t)model.config.context_length;

        if (sequence_length == 0U ||
            sequence_length > (size_t)model.config.context_length) {
            exit_code = fail_status(
                "sequence_length",
                NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }

        if (!read_file_bytes(
                options.heldout_path,
                &heldout_bytes,
                &heldout_byte_size)) {
            exit_code = fail_status("heldout_read", NIYAH_ERR_IO);
            goto cleanup;
        }

        status = sha256_bytes(
            heldout_bytes,
            heldout_byte_size,
            heldout_identity);
        if (status != NIYAH_OK) {
            exit_code = fail_status("heldout_identity", status);
            goto cleanup;
        }

        status = niyah_dataset_shard_build_text(
            tokenizer,
            heldout_bytes,
            heldout_byte_size,
            sequence_length,
            &shard);
        if (status != NIYAH_OK) {
            exit_code = fail_status("shard_build", status);
            goto cleanup;
        }
    } else {
        status = niyah_dataset_shard_load(
            options.heldout_path,
            tokenizer,
            &shard);
        if (status != NIYAH_OK) {
            exit_code = fail_status("shard_load", status);
            goto cleanup;
        }

        if (shard.sequence_length == 0U ||
            shard.sequence_length >
                (size_t)model.config.context_length) {
            exit_code = fail_status(
                "sequence_length",
                NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }
        sequence_length = shard.sequence_length;
        if (shard.has_loss_starts != 0)
            objective_mode = "loss_masked";

        status = niyah_dataset_shard_identity_sha256(
            &shard,
            heldout_identity);
        if (status != NIYAH_OK) {
            exit_code = fail_status("heldout_identity", status);
            goto cleanup;
        }
    }

    if (shard.sample_count == 0U) {
        exit_code = fail_status(
            "evaluation_samples",
            NIYAH_ERR_INVALID_CONFIG);
        goto cleanup;
    }
    if (shard.sample_count > SIZE_MAX / sizeof(*samples)) {
        exit_code = fail_status(
            "evaluation_samples",
            NIYAH_ERR_OVERFLOW);
        goto cleanup;
    }

    samples = (NiyahEvaluationSample *)calloc(
        shard.sample_count,
        sizeof(*samples));
    if (samples == NULL) {
        exit_code = fail_status(
            "evaluation_samples",
            NIYAH_ERR_OUT_OF_MEMORY);
        goto cleanup;
    }

    for (sample_index = 0U;
         sample_index < shard.sample_count;
         ++sample_index) {
        status = niyah_dataset_shard_sample_with_loss(
            &shard,
            sample_index,
            &samples[sample_index].tokens,
            &samples[sample_index].targets,
            &samples[sample_index].token_count,
            &samples[sample_index].loss_start);
        if (status != NIYAH_OK) {
            exit_code = fail_status("shard_sample", status);
            goto cleanup;
        }
    }

    status = niyah_add1_bigram_samples_mean_nll(
        samples,
        shard.sample_count,
        vocab_size,
        &baseline_mean_loss);
    if (status != NIYAH_OK) {
        exit_code = fail_status("baseline", status);
        goto cleanup;
    }

    status = niyah_evaluate(
        &model,
        samples,
        shard.sample_count,
        &metrics);
    if (status != NIYAH_OK) {
        exit_code = fail_status("evaluation", status);
        goto cleanup;
    }

    if (!isfinite(ln2) || ln2 <= 0.0 ||
        !isfinite(metrics.mean_loss) ||
        !isfinite(metrics.perplexity) ||
        !isfinite(baseline_mean_loss)) {
        exit_code = fail_status(
            "metric_conversion",
            NIYAH_ERR_OVERFLOW);
        goto cleanup;
    }

    bits_per_token = metrics.mean_loss / ln2;
    baseline_bits_per_token = baseline_mean_loss / ln2;
    if (!isfinite(bits_per_token) ||
        !isfinite(baseline_bits_per_token)) {
        exit_code = fail_status(
            "metric_conversion",
            NIYAH_ERR_OVERFLOW);
        goto cleanup;
    }

    if (options.format == NIYAH_EVAL_FORMAT_TEXT) {
        bits_per_byte =
            (metrics.mean_loss * (double)metrics.token_count) /
            ln2 /
            (double)heldout_byte_size;
        baseline_bits_per_byte =
            (baseline_mean_loss * (double)metrics.token_count) /
            ln2 /
            (double)heldout_byte_size;
        if (!isfinite(bits_per_byte) ||
            !isfinite(baseline_bits_per_byte)) {
            exit_code = fail_status(
                "metric_conversion",
                NIYAH_ERR_OVERFLOW);
            goto cleanup;
        }
    }

    sha256_to_hex(tokenizer_identity, tokenizer_hex);
    sha256_to_hex(checkpoint_identity, checkpoint_hex);
    sha256_to_hex(heldout_identity, heldout_hex);

    if (fprintf(
            stdout,
            "mode=eval\n"
            "format=%s\n"
            "objective=%s\n"
            "tokenizer_sha256=%s\n"
            "checkpoint_sha256=%s\n"
            "heldout_sha256=%s\n"
            "sequence_length=%zu\n"
            "sample_count=%zu\n"
            "token_count=%zu\n"
            "mean_loss=%.8f\n"
            "bits_per_token=%.8f\n"
            "perplexity=%.8f\n"
            "baseline_mean_loss=%.8f\n"
            "baseline_bits_per_token=%.8f\n",
            options.format == NIYAH_EVAL_FORMAT_TEXT ? "text" : "shard",
            objective_mode,
            tokenizer_hex,
            checkpoint_hex,
            heldout_hex,
            sequence_length,
            metrics.sample_count,
            metrics.token_count,
            metrics.mean_loss,
            bits_per_token,
            metrics.perplexity,
            baseline_mean_loss,
            baseline_bits_per_token) < 0) {
        exit_code = fail_status("stdout_write", NIYAH_ERR_IO);
        goto cleanup;
    }

    if (options.format == NIYAH_EVAL_FORMAT_TEXT &&
        fprintf(
            stdout,
            "bits_per_byte=%.8f\n"
            "baseline_bits_per_byte=%.8f\n",
            bits_per_byte,
            baseline_bits_per_byte) < 0) {
        exit_code = fail_status("stdout_write", NIYAH_ERR_IO);
        goto cleanup;
    }

    if (fprintf(stdout,
            "tokenizer_identity_kind=structured_tokenizer_sha256\n"
            "checkpoint_identity_kind=raw_file_sha256\n"
            "heldout_identity_kind=%s\n"
            "baseline_fit=evaluated_supervised_transitions\n"
            "baseline_score=same_supervised_transitions\n"
            "context_reset=per_sample\n",
            options.format == NIYAH_EVAL_FORMAT_TEXT ? "raw_file_sha256" : "structured_shard_sha256") < 0) {
        exit_code = fail_status("stdout_write", NIYAH_ERR_IO);
        goto cleanup;
    }
    if (options.format == NIYAH_EVAL_FORMAT_TEXT && fprintf(stdout,
            "byte_denominator=%zu\nexcluded_tail_tokens=0\n"
            "bpb_likelihood=all_text_tokens_plus_eos\nbos=context_only\n",
            heldout_byte_size) < 0) {
        exit_code = fail_status("stdout_write", NIYAH_ERR_IO);
        goto cleanup;
    }

    if (fprintf(stdout, "EVAL_EXIT=0\n") < 0 ||
        fflush(stdout) == EOF) {
        exit_code = fail_status("stdout_write", NIYAH_ERR_IO);
        goto cleanup;
    }
    exit_code = 0;

cleanup:
    free(samples);
    niyah_dataset_shard_destroy(&shard);
    free(heldout_bytes);
    niyah_model_destroy(&model);
    niyah_tokenizer_destroy(tokenizer);
    return exit_code;
}

static int parse_positive_size_decimal(const char *text, size_t *out)
{
    const unsigned char *p = (const unsigned char *)text;
    if (text == NULL || text[0] == '\0' || out == NULL) return 0;
    for (; *p != 0U; ++p) {
        if (*p < (unsigned char)'0' || *p > (unsigned char)'9') return 0;
    }
    return parse_size(text, out) && *out != 0U;
}

static int parse_run_options(
    int argc,
    char **argv,
    NiyahRunOptions *options)
{
    int i;

    memset(options, 0, sizeof(*options));
    options->temperature = 0.0f;
    options->seed = UINT64_C(1);
    options->top_k = 0U;
    options->strict_utf8_output = 0;
    options->repetition.penalty = 1.0f;
    options->repetition.window = 64U;

    for (i = 2; i < argc; ++i) {
        const char *key = argv[i];
        const char *value;

        if (strcmp(key, "--tokenizer") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->tokenizer_path = value;
        } else if (strcmp(key, "--checkpoint") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->checkpoint_path = value;
        } else if (strcmp(key, "--prompt") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->prompt = value;
        } else if (strcmp(key, "--prompt-prefix") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->prompt_prefix = value;
        } else if (strcmp(key, "--prompt-suffix") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            options->prompt_suffix = value;
        } else if (strcmp(key, "--max-new-tokens") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_size(value, &options->max_new_tokens)) {
                return 0;
            }
            options->have_max_new_tokens = 1;
        } else if (strcmp(key, "--temperature") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_float_value(value, &options->temperature)) {
                return 0;
            }
        } else if (strcmp(key, "--seed") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_u64(value, &options->seed)) {
                return 0;
            }
        } else if (strcmp(key, "--repetition-penalty") == 0) {
            value = next_value(argc, argv, &i);
            if (!parse_float_value(value, &options->repetition.penalty) ||
                options->repetition.penalty < 1.0f) return 0;
        } else if (strcmp(key, "--top-k") == 0) {
            uint64_t parsed_top_k = 0U;
            value = next_value(argc, argv, &i);
            if (value == NULL ||
                !parse_u64(value, &parsed_top_k) ||
                parsed_top_k > (uint64_t)NIYAH_SAMPLER_TOP_K_MAX) {
                return 0;
            }
            options->top_k = (uint32_t)parsed_top_k;
        } else if (strcmp(key, "--utf8-output") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) return 0;
            if (strcmp(value, "raw") == 0) {
                options->strict_utf8_output = 0;
            } else if (strcmp(value, "strict") == 0) {
                options->strict_utf8_output = 1;
            } else {
                return 0;
            }
        } else if (strcmp(key, "--repetition-window") == 0) {
            value = next_value(argc, argv, &i);
            if (!parse_positive_size_decimal(value, &options->repetition.window))
                return 0;
        } else if (strcmp(key, "--backend") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL) {
                return 0;
            }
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

    return options->tokenizer_path != NULL &&
           options->checkpoint_path != NULL &&
           options->prompt != NULL &&
           options->prompt[0] != '\0' &&
           options->have_max_new_tokens &&
           options->max_new_tokens > 0U;
}

static int run_command(int argc, char **argv)
{
    NiyahRunOptions options;
    NiyahTokenizer *tokenizer = NULL;
    NiyahModel model;
    NiyahKVCache cache;
    NiyahGenerationConfig generation_config;
    NiyahGenerationResult generation_result;
    NiyahGenerationStopReport generation_stop;
#ifdef NIYAH_CLI_ENABLE_CUDA
    NiyahCudaModelState cuda_model;
    NiyahCudaDecodeState cuda_decode;
#endif
    uint32_t *prompt_tokens = NULL;
    uint32_t *generated_tokens = NULL;
    float *workspace = NULL;
#ifdef NIYAH_CLI_ENABLE_CUDA
    float *cuda_workspace = NULL;
#endif
    uint8_t *decoded = NULL;
    char *runtime_prompt = NULL;
    char *sidecar_prompt_prefix = NULL;
    char *sidecar_prompt_suffix = NULL;
    char *sidecar_prompt_sha = NULL;
    int sidecar_prefix_present = 0;
    int sidecar_suffix_present = 0;
    int sidecar_sha_present = 0;
    size_t prompt_count = 0U;
    size_t encoded_prompt_count = 0U;
    size_t workspace_count = 0U;
    size_t decoded_size = 0U;
    size_t vocab_size;
    size_t generated_bytes;
    NiyahStatus status;
    int exit_code = 1;

    memset(&model, 0, sizeof(model));
    memset(&cache, 0, sizeof(cache));
    memset(&generation_config, 0, sizeof(generation_config));
    memset(&generation_result, 0, sizeof(generation_result));
    memset(&generation_stop, 0, sizeof(generation_stop));
#ifdef NIYAH_CLI_ENABLE_CUDA
    memset(&cuda_model, 0, sizeof(cuda_model));
    memset(&cuda_decode, 0, sizeof(cuda_decode));
#endif

    if (!parse_run_options(argc, argv, &options)) {
        usage(stderr);
        return 2;
    }

#ifndef NIYAH_CLI_ENABLE_CUDA
    if (options.use_cuda) {
        fprintf(stderr, "backend_unavailable=cuda\n");
        return 2;
    }
#endif

    status = niyah_tokenizer_load(
        options.tokenizer_path,
        &tokenizer);
    if (status != NIYAH_OK) {
        return fail_status("tokenizer_load", status);
    }

    status = niyah_checkpoint_load_model_with_tokenizer(
        options.checkpoint_path,
        tokenizer,
        &model);
    if (status != NIYAH_OK) {
        exit_code = fail_status("checkpoint_load", status);
        goto cleanup;
    }

    if (model.config.n_segments != 0U) {
        exit_code = fail_status("segment_conditioning_unsupported", NIYAH_ERR_INVALID_CONFIG);
        goto cleanup;
    }

    if (options.prompt_prefix == NULL &&
        !read_prompt_sidecar(
            options.checkpoint_path,
            ".prompt-prefix",
            &sidecar_prompt_prefix,
            &sidecar_prefix_present)) {
        exit_code = fail_status("prompt_contract", NIYAH_ERR_IO);
        goto cleanup;
    }

    if (options.prompt_suffix == NULL &&
        !read_prompt_sidecar(
            options.checkpoint_path,
            ".prompt-suffix",
            &sidecar_prompt_suffix,
            &sidecar_suffix_present)) {
        exit_code = fail_status("prompt_contract", NIYAH_ERR_IO);
        goto cleanup;
    }

    if (sidecar_prefix_present || sidecar_suffix_present) {
        uint8_t checkpoint_identity[NIYAH_CHECKPOINT_IDENTITY_SHA256_SIZE];
        int legacy = 0;

        if (!read_prompt_sidecar(
                options.checkpoint_path,
                ".prompt-sha256",
                &sidecar_prompt_sha,
                &sidecar_sha_present) ||
            !sidecar_sha_present) {
            exit_code = fail_status("prompt_contract", NIYAH_ERR_IO);
            goto cleanup;
        }

        status = niyah_checkpoint_identity_sha256(
            options.checkpoint_path,
            checkpoint_identity);
        if (status != NIYAH_OK) {
            exit_code = fail_status("prompt_contract", status);
            goto cleanup;
        }
        if (!niyah_prompt_contract_validate(sidecar_prompt_sha, checkpoint_identity,
                options.prompt_prefix != NULL ? NULL : (sidecar_prompt_prefix != NULL ? sidecar_prompt_prefix : ""),
                options.prompt_suffix != NULL ? NULL : (sidecar_prompt_suffix != NULL ? sidecar_prompt_suffix : ""), &legacy)) {
            exit_code = fail_status("prompt_contract", NIYAH_ERR_INVALID_CONFIG);
            goto cleanup;
        }
        if (legacy) fprintf(stderr, "prompt_contract=legacy_checkpoint_only template_content_integrity=unverified\n");
    }

    vocab_size = niyah_tokenizer_vocab_size(tokenizer);
    if (vocab_size == 0U ||
        vocab_size != (size_t)model.config.vocab_size) {
        exit_code = fail_status(
            "runtime_compatibility",
            NIYAH_ERR_INVALID_CONFIG);
        goto cleanup;
    }

    {
        const char *prefix =
            options.prompt_prefix != NULL
                ? options.prompt_prefix
                : (sidecar_prompt_prefix != NULL
                    ? sidecar_prompt_prefix
                    : "");
        const char *suffix =
            options.prompt_suffix != NULL
                ? options.prompt_suffix
                : (sidecar_prompt_suffix != NULL
                    ? sidecar_prompt_suffix
                    : "");
        const size_t prefix_size = strlen(prefix);
        const size_t prompt_size = strlen(options.prompt);
        const size_t suffix_size = strlen(suffix);
        size_t runtime_prompt_size;

        if (prefix_size > SIZE_MAX - prompt_size ||
            prefix_size + prompt_size > SIZE_MAX - suffix_size ||
            prefix_size + prompt_size + suffix_size == SIZE_MAX) {
            exit_code = fail_status(
                "prompt_format",
                NIYAH_ERR_OVERFLOW);
            goto cleanup;
        }

        runtime_prompt_size =
            prefix_size + prompt_size + suffix_size;
        if (runtime_prompt_size == 0U) {
            exit_code = fail_status(
                "prompt_format",
                NIYAH_ERR_INVALID_ARGUMENT);
            goto cleanup;
        }

        runtime_prompt = (char *)malloc(runtime_prompt_size + 1U);
        if (runtime_prompt == NULL) {
            exit_code = fail_status(
                "prompt_format",
                NIYAH_ERR_OUT_OF_MEMORY);
            goto cleanup;
        }

        memcpy(runtime_prompt, prefix, prefix_size);
        memcpy(runtime_prompt + prefix_size,
               options.prompt, prompt_size);
        memcpy(runtime_prompt + prefix_size + prompt_size,
               suffix, suffix_size);
        runtime_prompt[runtime_prompt_size] = '\0';
    }

    status = niyah_tokenizer_encode(
        tokenizer,
        (const uint8_t *)runtime_prompt,
        strlen(runtime_prompt),
        NULL,
        0U,
        &encoded_prompt_count);
    if (status != NIYAH_OK) {
        exit_code = fail_status("prompt_encode_query", status);
        goto cleanup;
    }

    if (encoded_prompt_count == 0U ||
        encoded_prompt_count == SIZE_MAX) {
        exit_code = fail_status(
            "context_capacity",
            NIYAH_ERR_INVALID_ARGUMENT);
        goto cleanup;
    }

    prompt_count = encoded_prompt_count + 1U;

    if (prompt_count > (size_t)model.config.context_length ||
        options.max_new_tokens >
            (size_t)model.config.context_length - prompt_count ||
        prompt_count > SIZE_MAX / sizeof(*prompt_tokens)) {
        exit_code = fail_status(
            "context_capacity",
            NIYAH_ERR_INVALID_ARGUMENT);
        goto cleanup;
    }

    prompt_tokens = (uint32_t *)malloc(
        prompt_count * sizeof(*prompt_tokens));
    if (prompt_tokens == NULL) {
        exit_code = fail_status(
            "prompt_allocation",
            NIYAH_ERR_OUT_OF_MEMORY);
        goto cleanup;
    }

    prompt_tokens[0] = NIYAH_TOKEN_BOS;

    status = niyah_tokenizer_encode(
        tokenizer,
        (const uint8_t *)runtime_prompt,
        strlen(runtime_prompt),
        prompt_tokens + 1U,
        encoded_prompt_count,
        &encoded_prompt_count);
    if (status != NIYAH_OK) {
        exit_code = fail_status("prompt_encode", status);
        goto cleanup;
    }

    if (encoded_prompt_count + 1U != prompt_count) {
        exit_code = fail_status(
            "prompt_encode_contract",
            NIYAH_ERR_INVALID_CONFIG);
        goto cleanup;
    }

    if (options.max_new_tokens >
        SIZE_MAX / sizeof(*generated_tokens)) {
        exit_code = fail_status(
            "output_allocation",
            NIYAH_ERR_OVERFLOW);
        goto cleanup;
    }

    generated_bytes =
        options.max_new_tokens * sizeof(*generated_tokens);
    generated_tokens = (uint32_t *)calloc(
        1U,
        generated_bytes);
    if (generated_tokens == NULL) {
        exit_code = fail_status(
            "output_allocation",
            NIYAH_ERR_OUT_OF_MEMORY);
        goto cleanup;
    }

    generation_config.max_new_tokens =
        options.max_new_tokens;
    generation_config.eos_token = NIYAH_TOKEN_EOS;
    generation_config.stop_on_eos = 1;
    generation_config.sampler.temperature =
        options.temperature;
    generation_config.sampler.seed =
        options.seed;
    generation_config.sampler.top_k =
        options.top_k;

    if (options.use_cuda) {
#ifdef NIYAH_CLI_ENABLE_CUDA
        if (niyah_cuda_model_state_create(
                &cuda_model,
                &model) != 0) {
            fprintf(stderr, "error_stage=cuda_model_create status=CUDA_ERROR\n");
            goto cleanup;
        }

        if (niyah_cuda_decode_state_create(
                &cuda_decode,
                &cuda_model) != 0) {
            fprintf(stderr, "error_stage=cuda_decode_create status=CUDA_ERROR\n");
            goto cleanup;
        }

        status = niyah_cuda_generation_workspace_floats_with_repetition(
            &model.config, &options.repetition, &workspace_count);
        if (status != NIYAH_OK) {
            exit_code = fail_status("cuda_workspace_query", status);
            goto cleanup;
        }
        if (workspace_count > SIZE_MAX / sizeof(*cuda_workspace)) {
            exit_code = fail_status(
                "cuda_workspace_allocation",
                NIYAH_ERR_OVERFLOW);
            goto cleanup;
        }

        cuda_workspace = (float *)calloc(
            workspace_count,
            sizeof(*cuda_workspace));
        if (cuda_workspace == NULL) {
            exit_code = fail_status(
                "cuda_workspace_allocation",
                NIYAH_ERR_OUT_OF_MEMORY);
            goto cleanup;
        }

        status = niyah_cuda_generate_with_repetition_ex(
            &cuda_model,
            &cuda_decode,
            prompt_tokens,
            prompt_count,
            &generation_config,
            &options.repetition,
            generated_tokens,
            options.max_new_tokens,
            &generation_result,
            cuda_workspace,
            workspace_count, &generation_stop);
        if (status != NIYAH_OK) {
            exit_code = fail_status("cuda_generation", status);
            goto cleanup;
        }
#else
        fprintf(stderr, "backend_unavailable=cuda\n");
        exit_code = 2;
        goto cleanup;
#endif
    } else {
        status = niyah_kv_cache_create(
            &cache,
            &model.config);
        if (status != NIYAH_OK) {
            exit_code = fail_status("kv_cache_create", status);
            goto cleanup;
        }

        status = niyah_generation_workspace_floats_with_repetition(
            &model.config,
            &options.repetition,
            &workspace_count);
        if (status != NIYAH_OK) {
            exit_code = fail_status("workspace_query", status);
            goto cleanup;
        }

        if (workspace_count >
            SIZE_MAX / sizeof(*workspace)) {
            exit_code = fail_status(
                "workspace_allocation",
                NIYAH_ERR_OVERFLOW);
            goto cleanup;
        }

        workspace = (float *)calloc(
            workspace_count,
            sizeof(*workspace));
        if (workspace == NULL) {
            exit_code = fail_status(
                "workspace_allocation",
                NIYAH_ERR_OUT_OF_MEMORY);
            goto cleanup;
        }

        status = niyah_generate_with_repetition_ex(
            &model,
            &cache,
            prompt_tokens,
            prompt_count,
            &generation_config,
            &options.repetition,
            generated_tokens,
            options.max_new_tokens,
            &generation_result,
            workspace,
            workspace_count, &generation_stop);
        if (status != NIYAH_OK) {
            exit_code = fail_status("generation", status);
            goto cleanup;
        }
    }

    fprintf(stderr,
        "execution_status=NIYAH_OK stop_reason=%s cycle_period=%u "
        "context_commit_allowed=0 quality_status=not_validated\n",
        niyah_stop_name(generation_stop.reason), generation_stop.detected_period);

    status = niyah_tokenizer_decode(
        tokenizer,
        generated_tokens,
        generation_result.generated_tokens,
        NULL,
        0U,
        &decoded_size);
    if (status != NIYAH_OK) {
        exit_code = fail_status("decode_query", status);
        goto cleanup;
    }

    decoded = (uint8_t *)malloc(
        decoded_size == 0U ? 1U : decoded_size);
    if (decoded == NULL) {
        exit_code = fail_status(
            "decode_allocation",
            NIYAH_ERR_OUT_OF_MEMORY);
        goto cleanup;
    }

    status = niyah_tokenizer_decode(
        tokenizer,
        generated_tokens,
        generation_result.generated_tokens,
        decoded,
        decoded_size,
        &decoded_size);
    if (status != NIYAH_OK) {
        exit_code = fail_status("decode", status);
        goto cleanup;
    }

    if (options.strict_utf8_output) {
        size_t invalid_offset = 0U;
        niyah_utf8_apply_strict_slicing(decoded, &decoded_size);
        if (!niyah_utf8_output_valid(decoded, decoded_size, &invalid_offset)) {
            fprintf(stderr,
                "invalid_utf8_offset=%zu decoded_bytes=%zu\n",
                invalid_offset, decoded_size);
            exit_code = fail_status("decoded_utf8", NIYAH_ERR_CORRUPT_DATA);
            goto cleanup;
        }
    }

    /* Preserve decoded bytes on Windows instead of translating LF to CRLF. */
#if defined(_WIN32)
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) {
        exit_code = fail_status("stdout_mode", NIYAH_ERR_IO);
        goto cleanup;
    }
#endif
    if (decoded_size > 0U &&
        fwrite(decoded, 1U, decoded_size, stdout) != decoded_size) {
        exit_code = fail_status("stdout_write", NIYAH_ERR_IO);
        goto cleanup;
    }

    if (fputc('\n', stdout) == EOF || fflush(stdout) == EOF) {
        exit_code = fail_status("stdout_write", NIYAH_ERR_IO);
        goto cleanup;
    }

    exit_code = (generation_stop.reason == NIYAH_STOP_SINGLE_TOKEN_LOOP ||
        generation_stop.reason == NIYAH_STOP_MULTI_TOKEN_LOOP ||
        generation_stop.reason == NIYAH_STOP_ENTROPY_FLOOR) ? 20 : 0;

cleanup:
    free(decoded);
#ifdef NIYAH_CLI_ENABLE_CUDA
    free(cuda_workspace);
    niyah_cuda_decode_state_destroy(&cuda_decode);
    niyah_cuda_model_state_destroy(&cuda_model);
#endif
    free(workspace);
    free(generated_tokens);
    free(prompt_tokens);
    free(runtime_prompt);
    free(sidecar_prompt_sha);
    free(sidecar_prompt_suffix);
    free(sidecar_prompt_prefix);
    niyah_kv_cache_destroy(&cache);
    niyah_model_destroy(&model);
    niyah_tokenizer_destroy(tokenizer);
    return exit_code;
}

/* Streams every --corpus file through a v2 chunk counter (16 MiB at a time),
 * so the corpus never has to fit in memory; only its unique chunks do. */
static int tokenizer_train_command(int argc, char **argv)
{
    const char **corpus_paths = (const char **)calloc((size_t)argc, sizeof(char *));
    size_t corpus_count = 0U;
    const char *tokenizer_out = NULL;
    uint32_t target = 0U;
    uint32_t min_frequency = 0U;
    uint32_t space_prefix = 1U;
    int have_target = 0;
    int have_min = 0;
    NiyahChunkCounter *counter = NULL;
    NiyahTokenizer *tokenizer = NULL;
    NiyahTokenizerV2Config config;
    NiyahPublication stage = {0};
    uint8_t *block = NULL;
    unsigned long long total = 0ULL;
    NiyahStatus status;
    int exit_code = 1;
    int i;
    size_t f;

    if (corpus_paths == NULL) return 1;
    for (i = 2; i < argc; ++i) {
        const char *key = argv[i];
        const char *value = next_value(argc, argv, &i);
        if (value == NULL) goto bad_usage;
        if (strcmp(key, "--corpus") == 0) {
            corpus_paths[corpus_count++] = value;
        } else if (strcmp(key, "--tokenizer-out") == 0) {
            tokenizer_out = value;
        } else if (strcmp(key, "--target-vocab") == 0) {
            if (!parse_u32(value, &target)) goto bad_usage;
            have_target = 1;
        } else if (strcmp(key, "--min-pair-frequency") == 0) {
            if (!parse_u32(value, &min_frequency) || min_frequency == 0U) goto bad_usage;
            have_min = 1;
        } else if (strcmp(key, "--space-prefix") == 0) {
            if (!parse_u32(value, &space_prefix) || space_prefix > 1U) goto bad_usage;
        } else {
            goto bad_usage;
        }
    }
    if (corpus_count == 0U || tokenizer_out == NULL || !have_target || !have_min ||
        target < NIYAH_TOKENIZER_V2_BASE_VOCAB_SIZE) {
        goto bad_usage;
    }
    if (niyah_publish_path_state(tokenizer_out) != 0) {
        fprintf(stderr, "error_stage=output_exists status=NIYAH_ERR_INVALID_ARGUMENT\n");
        free(corpus_paths);
        return 2;
    }

    config.target_vocab_size = target;
    config.min_pair_frequency = min_frequency;
    config.flags = space_prefix ? NIYAH_TOKENIZER_V2_SPACE_PREFIX : 0U;
    status = niyah_chunk_counter_create(config.flags, &counter);
    block = (uint8_t *)malloc((size_t)16U * 1024U * 1024U);
    if (status != NIYAH_OK || block == NULL) {
        exit_code = fail_status("counter_create", status != NIYAH_OK ? status : NIYAH_ERR_OUT_OF_MEMORY);
        goto cleanup;
    }
    for (f = 0U; f < corpus_count; ++f) {
        FILE *file = niyah_file_open(corpus_paths[f], "rb");
        size_t got;
        if (file == NULL) {
            exit_code = fail_status("corpus_read", NIYAH_ERR_IO);
            goto cleanup;
        }
        while ((got = fread(block, 1U, (size_t)16U * 1024U * 1024U, file)) != 0U) {
            status = niyah_chunk_counter_feed(counter, block, got);
            if (status != NIYAH_OK) break;
            total += (unsigned long long)got;
        }
        if (status == NIYAH_OK && ferror(file) != 0) status = NIYAH_ERR_IO;
        fclose(file);
        if (status == NIYAH_OK) status = niyah_chunk_counter_end_document(counter);
        if (status != NIYAH_OK) {
            exit_code = fail_status("corpus_count", status);
            goto cleanup;
        }
    }
    fprintf(stderr, "TOKENIZER_COUNT bytes=%llu unique_chunks=%zu chunk_bytes=%zu\n",
            total, niyah_chunk_counter_unique(counter), niyah_chunk_counter_bytes(counter));

    status = niyah_tokenizer_train_v2(counter, &config, &tokenizer);
    if (status != NIYAH_OK) {
        exit_code = fail_status("tokenizer_train", status);
        goto cleanup;
    }
    status = niyah_publish_begin(tokenizer_out, &stage);
    if (status == NIYAH_OK) status = niyah_tokenizer_save(tokenizer, stage.path);
    if (status == NIYAH_OK) status = niyah_publish_commit(&stage, tokenizer_out, 0);
    if (status != NIYAH_OK) {
        exit_code = fail_status("tokenizer_publication", status);
        goto cleanup;
    }
    fprintf(stdout, "TOKENIZER_TRAIN=PASS version=2 vocab=%zu merges=%zu bytes=%llu\n",
            niyah_tokenizer_vocab_size(tokenizer), niyah_tokenizer_merge_count(tokenizer), total);
    exit_code = 0;

cleanup:
    if (niyah_publish_cleanup(&stage) != NIYAH_OK) exit_code = 1;
    free(block);
    niyah_chunk_counter_destroy(counter);
    niyah_tokenizer_destroy(tokenizer);
    free(corpus_paths);
    return exit_code;

bad_usage:
    usage(stderr);
    free(corpus_paths);
    return 2;
}

static int niyah_cli_main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "calc") == 0) {
        char result[64];
        NiyahArithmeticStatus status = niyah_arithmetic_gate_eval(argv[2], result, sizeof result);
        if (status == NIYAH_ARITH_NOT_APPLICABLE) { fputs("Invalid arithmetic expression\n", stderr); return 2; }
        if (puts(result) == EOF || fflush(stdout) == EOF) return 1;
        return status == NIYAH_ARITH_OK ? 0 : 1;
    }
    if (argc == 2 &&
        strcmp(argv[1], "--help") == 0) {
        usage(stdout);
        return 0;
    }

    if (argc >= 2 &&
        strcmp(argv[1], "prepare") == 0) {
        return prepare_command(argc, argv);
    }

    if (argc >= 2 &&
        strcmp(argv[1], "shard") == 0) {
        return shard_command(argc, argv);
    }

    if (argc >= 2 &&
        strcmp(argv[1], "tokenizer-train") == 0) {
        return tokenizer_train_command(argc, argv);
    }

    if (argc >= 2 &&
        strcmp(argv[1], "eval") == 0) {
        return eval_command(argc, argv);
    }

    if (argc >= 2 &&
        strcmp(argv[1], "run") == 0) {
        return run_command(argc, argv);
    }

    usage(stderr);
    return 2;
}


/* NIYAH_UTF8_ARGV_WRAPPER_V1 */
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void niyah_utf8_free_args(int argc, char **argv)
{
    int i;
    if (argv == NULL) return;
    for (i = 0; i < argc; ++i) free(argv[i]);
    free(argv);
}

int wmain(int argc, wchar_t **wargv)
{
    char **argv;
    int i;
    int rc;

    if (argc < 0) return 1;
    argv = (char **)calloc((size_t)argc + 1U, sizeof(*argv));
    if (argv == NULL) return 1;

    for (i = 0; i < argc; ++i) {
        int required = WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS,
            wargv[i], -1, NULL, 0, NULL, NULL);

        if (required <= 0) {
            fprintf(stderr, "argv_utf8_size_failed index=%d\n", i);
            niyah_utf8_free_args(argc, argv);
            return 1;
        }

        argv[i] = (char *)malloc((size_t)required);
        if (argv[i] == NULL) {
            niyah_utf8_free_args(argc, argv);
            return 1;
        }

        if (WideCharToMultiByte(
                CP_UTF8, WC_ERR_INVALID_CHARS,
                wargv[i], -1, argv[i], required, NULL, NULL
            ) != required) {
            fprintf(stderr, "argv_utf8_conversion_failed index=%d\n", i);
            niyah_utf8_free_args(argc, argv);
            return 1;
        }

        if (required > 1 &&
            MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS,
                argv[i], required - 1, NULL, 0
            ) <= 0) {
            fprintf(stderr, "argv_utf8_validation_failed index=%d\n", i);
            niyah_utf8_free_args(argc, argv);
            return 1;
        }
    }

    if (GetEnvironmentVariableW(L"NIYAH_ARGV_UTF8_DIAG", NULL, 0) > 0U) {
        for (i = 1; i + 1 < argc; ++i) {
            if (strcmp(argv[i], "--prompt") == 0) {
                const unsigned char *p =
                    (const unsigned char *)argv[i + 1];
                fprintf(stderr, "prompt_utf8_hex=");
                while (*p != 0U) {
                    fprintf(stderr, "%02x", (unsigned int)*p++);
                }
                fprintf(stderr, "\n");
            }
        }
    }

    rc = niyah_cli_main(argc, argv);
    niyah_utf8_free_args(argc, argv);
    return rc;
}
#else
int main(int argc, char **argv)
{
    return niyah_cli_main(argc, argv);
}
#endif
