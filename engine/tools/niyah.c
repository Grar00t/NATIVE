#include "niyah_prompt_contract.h"
#ifdef NIYAH_CLI_WHISPER
#include "niyah_transcribe.h"
#endif
#ifdef NIYAH_CLI_AUDIO
#include "niyah_audio_run.h"
#endif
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
    const char *prompt_file;
    const char *prompt_prefix;
    const char *prompt_suffix;
    size_t max_new_tokens;
    float temperature;
    uint64_t seed;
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
        "      [--record-mode stream|blank-line]\n"
        "      [--response-delimiter TEXT ...]\n"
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
#ifdef NIYAH_CLI_AUDIO
        "  niyah transcribe --audio FILE.wav --model GGML\n"
        "      [--language auto|CODE] [--device auto|cpu] [--format text|srt]\n"
        "      Requires a build with NIYAH_ENABLE_WHISPER=ON.\n\n"
        "  niyah audio-smoke --audio FILE.wav --checkpoint CKPT --adapter FILE.pt\n"
        "      [--tokenizer TOK] [--max-new-tokens N (default 4)] [--backend cpu|cuda]\n"
        "      [--temperature F] [--seed N]  (zero encoder, pipeline test)\n"
        "\n"
#endif
        "  niyah run --tokenizer TOK --checkpoint CKPT (--prompt TEXT | --prompt-file FILE)\n"
        "      --max-new-tokens N [--temperature F] [--seed N]\n"
        "      [--prompt-prefix TEXT] [--prompt-suffix TEXT]\n"
        "      [auto: CKPT.prompt-prefix / CKPT.prompt-suffix]\n"
        "      [--backend cpu|cuda]\n"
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

    status = niyah_tokenizer_train(
        corpus,
        corpus_size,
        &tokenizer_config,
        &tokenizer);
    if (status != NIYAH_OK) {
        exit_code = fail_status("tokenizer_train", status);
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
            if (value == NULL || options->prompt_file != NULL) return 0;
            options->prompt = value;
        } else if (strcmp(key, "--prompt-file") == 0) {
            value = next_value(argc, argv, &i);
            if (value == NULL || options->prompt != NULL || options->prompt_file != NULL) return 0;
            options->prompt_file = value;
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
           ((options->prompt && options->prompt[0]) || (options->prompt_file && options->prompt_file[0])) &&
           options->have_max_new_tokens &&
           options->max_new_tokens > 0U;
}

static int write_run_tokens(const NiyahTokenizer *tokenizer, const uint32_t *tokens,
                            const NiyahGenerationResult *result, const NiyahGenerationStopReport *stop)
{
    uint8_t *decoded = NULL;
    size_t bytes = 0;
    const char *stage = "decode_query";
    if (!tokenizer || !tokens || !result || !stop) return fail_status(stage,NIYAH_ERR_INVALID_ARGUMENT);
    NiyahStatus status = niyah_tokenizer_decode(tokenizer,tokens,result->generated_tokens,NULL,0,&bytes);
    if (status != NIYAH_OK) goto fail;
    stage = "decode_allocation";
    decoded = malloc(bytes ? bytes : 1);
    if (!decoded) { status = NIYAH_ERR_OUT_OF_MEMORY; goto fail; }
    stage = "decode";
    status = niyah_tokenizer_decode(tokenizer,tokens,result->generated_tokens,decoded,bytes,&bytes);
    if (status != NIYAH_OK) goto fail;
#if defined(_WIN32)
    /* The tokenizer emits bytes. Preserve LF when stdout is redirected on Windows. */
    stage = "stdout_mode";
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) { status = NIYAH_ERR_IO; goto fail; }
#endif
    stage = "stdout_write";
    if ((bytes && fwrite(decoded,1,bytes,stdout) != bytes) || fputc('\n',stdout) == EOF || fflush(stdout)) {
        status = NIYAH_ERR_IO;
        goto fail;
    }
    free(decoded);
    return (stop->reason == NIYAH_STOP_SINGLE_TOKEN_LOOP || stop->reason == NIYAH_STOP_MULTI_TOKEN_LOOP ||
            stop->reason == NIYAH_STOP_ENTROPY_FLOOR) ? 20 : 0;
fail:
    free(decoded);
    return fail_status(stage,status);
}

#ifdef NIYAH_CLI_AUDIO
static int parse_audio_run(int argc, char **argv, NiyahAudioRunOptions *o)
{
    if (!argv || !o || argc < 2 || (argc-2)%2) return 0;
    *o = (NiyahAudioRunOptions){0};
    o->generation = (NiyahGenerationConfig){4,NIYAH_TOKEN_EOS,1,{0.0f,1}};
    for (int i = 2; i < argc; i += 2) {
        const char *key = argv[i], *v = argv[i+1];
        if (!key || !v || !*v) return 0;
        if (!strcmp(key,"--audio") && !o->wave_path) o->wave_path = v;
        else if (!strcmp(key,"--checkpoint") && !o->checkpoint_path) o->checkpoint_path = v;
        else if (!strcmp(key,"--adapter") && !o->adapter_path) o->adapter_path = v;
        else if (!strcmp(key,"--tokenizer") && !o->tokenizer_path) o->tokenizer_path = v;
        else if (!strcmp(key,"--max-new-tokens")) {
            if (!parse_positive_size_decimal(v,&o->generation.max_new_tokens)) return 0;
        } else if (!strcmp(key,"--temperature")) {
            if (!parse_float_value(v,&o->generation.sampler.temperature) || o->generation.sampler.temperature < 0) return 0;
        } else if (!strcmp(key,"--seed")) {
            if (!parse_u64(v,&o->generation.sampler.seed)) return 0;
        } else if (!strcmp(key,"--backend")) {
            if (strcmp(v,"cpu") && strcmp(v,"cuda")) return 0;
            o->use_cuda = !strcmp(v,"cuda");
        } else return 0;
    }
    return o->wave_path && o->checkpoint_path && o->adapter_path;
}

static int audio_run_command(int argc, char **argv)
{
    NiyahAudioRunOptions o;
    NiyahAudioRunResult out = {0};
    const char *stage = "audio_options";
    if (!parse_audio_run(argc,argv,&o)) { usage(stderr); return 2; }
#ifndef NIYAH_CLI_ENABLE_CUDA
    if (o.use_cuda) { fputs("backend_unavailable=cuda\n",stderr); return 2; }
#endif
    NiyahStatus status = niyah_cli_audio_run(&o,&out,&stage);
    if (status != NIYAH_OK) return fail_status(stage,status);
    fprintf(stderr,"encoder=zero_stub whisper_weights_loaded=0 adapter_weights_loaded=0 "
            "projection_weights_loaded=0 transcription=unavailable backend=%s acoustic_steps=%zu "
            "prefix_positions=%zu generated_tokens=%zu stop_reason=%s\n",
            o.use_cuda ? "cuda" : "cpu", out.acoustic_steps, out.generation.prompt_tokens,
            out.generation.generated_tokens, niyah_stop_name(out.stop.reason));
    int rc = write_run_tokens(out.tokenizer,out.tokens,&out.generation,&out.stop);
    niyah_cli_audio_result_free(&out);
    return rc;
}
#endif

typedef struct {
    NiyahRunOptions options;
    NiyahTokenizer *tokenizer;
    NiyahModel model;
    NiyahGenerationConfig config;
    NiyahGenerationResult result;
    NiyahGenerationStopReport stop;
    uint32_t *prompt_tokens, *generated;
    size_t prompt_count;
    char *prompt, *prefix, *suffix, *contract_sha;
    uint8_t *file_prompt;
} NiyahTextRun;

static void text_run_free(NiyahTextRun *r)
{
    if (!r) return;
    free(r->contract_sha);
    free(r->prefix);
    free(r->suffix);
    free(r->prompt);
    free(r->file_prompt);
    free(r->prompt_tokens);
    free(r->generated);
    niyah_model_destroy(&r->model);
    niyah_tokenizer_destroy(r->tokenizer);
}

static int text_load_model(NiyahTextRun *r)
{
    if (!r) return fail_status("run_options",NIYAH_ERR_INVALID_ARGUMENT);
    NiyahStatus status = niyah_tokenizer_load(r->options.tokenizer_path,&r->tokenizer);
    if (status != NIYAH_OK) return fail_status("tokenizer_load",status);
    status = niyah_checkpoint_load_model_with_tokenizer(r->options.checkpoint_path,r->tokenizer,&r->model);
    if (status != NIYAH_OK) return fail_status("checkpoint_load",status);
    if (r->model.config.n_segments)
        return fail_status("segment_conditioning_unsupported",NIYAH_ERR_INVALID_CONFIG);
    return 0;
}

static int text_prompt_contract(NiyahTextRun *r)
{
    int have_prefix = 0, have_suffix = 0, have_sha = 0, legacy = 0;
    uint8_t identity[NIYAH_CHECKPOINT_IDENTITY_SHA256_SIZE];
    if (!r) return fail_status("prompt_contract",NIYAH_ERR_INVALID_ARGUMENT);
    const NiyahRunOptions *o = &r->options;
    if ((!o->prompt_prefix && !read_prompt_sidecar(o->checkpoint_path,".prompt-prefix",&r->prefix,&have_prefix)) ||
        (!o->prompt_suffix && !read_prompt_sidecar(o->checkpoint_path,".prompt-suffix",&r->suffix,&have_suffix)))
        return fail_status("prompt_contract",NIYAH_ERR_IO);
    if (!have_prefix && !have_suffix) return 0;
    if (!read_prompt_sidecar(o->checkpoint_path,".prompt-sha256",&r->contract_sha,&have_sha) || !have_sha)
        return fail_status("prompt_contract",NIYAH_ERR_IO);
    NiyahStatus status = niyah_checkpoint_identity_sha256(o->checkpoint_path,identity);
    if (status != NIYAH_OK) return fail_status("prompt_contract",status);
    const char *prefix = o->prompt_prefix ? NULL : (r->prefix ? r->prefix : "");
    const char *suffix = o->prompt_suffix ? NULL : (r->suffix ? r->suffix : "");
    if (!niyah_prompt_contract_validate(r->contract_sha,identity,prefix,suffix,&legacy))
        return fail_status("prompt_contract",NIYAH_ERR_INVALID_CONFIG);
    if (legacy) fputs("prompt_contract=legacy_checkpoint_only template_content_integrity=unverified\n",stderr);
    return 0;
}

static int text_format_prompt(NiyahTextRun *r)
{
    if (!r) return fail_status("prompt_format",NIYAH_ERR_INVALID_ARGUMENT);
    size_t vocab = niyah_tokenizer_vocab_size(r->tokenizer);
    if (!vocab || vocab != r->model.config.vocab_size) return fail_status("runtime_compatibility",NIYAH_ERR_INVALID_CONFIG);
    const char *prefix = r->options.prompt_prefix ? r->options.prompt_prefix : (r->prefix ? r->prefix : "");
    const char *suffix = r->options.prompt_suffix ? r->options.prompt_suffix : (r->suffix ? r->suffix : "");
    const char *prompt = r->options.prompt;
    size_t a = strlen(prefix), b = 0, c = strlen(suffix);
    if (r->options.prompt_file) {
        if (!read_file_bytes(r->options.prompt_file,&r->file_prompt,&b))
            return fail_status("prompt_file",NIYAH_ERR_IO);
        if (memchr(r->file_prompt,'\0',b)) return fail_status("prompt_file",NIYAH_ERR_CORRUPT_DATA);
        prompt = (const char *)r->file_prompt;
    } else if (prompt) b = strlen(prompt);
    else return fail_status("prompt_format",NIYAH_ERR_INVALID_ARGUMENT);
    if (a > SIZE_MAX-b || a+b > SIZE_MAX-c || a+b+c == SIZE_MAX)
        return fail_status("prompt_format",NIYAH_ERR_OVERFLOW);
    size_t length = a+b+c;
    if (!length) return fail_status("prompt_format",NIYAH_ERR_INVALID_ARGUMENT);
    r->prompt = malloc(length+1);
    if (!r->prompt) return fail_status("prompt_format",NIYAH_ERR_OUT_OF_MEMORY);
    memcpy(r->prompt,prefix,a);
    memcpy(r->prompt+a,prompt,b);
    memcpy(r->prompt+a+b,suffix,c+1);
    return 0;
}

static int text_encode_prompt(NiyahTextRun *r)
{
    size_t encoded = 0;
    if (!r || !r->prompt) return fail_status("prompt_encode_query",NIYAH_ERR_INVALID_ARGUMENT);
    size_t bytes = strlen(r->prompt), context = r->model.config.context_length;
    const uint8_t *prompt = (const uint8_t *)r->prompt;
    NiyahStatus status = niyah_tokenizer_encode(r->tokenizer,prompt,bytes,NULL,0,&encoded);
    if (status != NIYAH_OK) return fail_status("prompt_encode_query",status);
    if (!encoded || encoded == SIZE_MAX) return fail_status("context_capacity",NIYAH_ERR_INVALID_ARGUMENT);
    r->prompt_count = encoded+1;
    if (r->prompt_count > context || r->options.max_new_tokens > context-r->prompt_count ||
        r->prompt_count > SIZE_MAX/sizeof(*r->prompt_tokens))
        return fail_status("context_capacity",NIYAH_ERR_INVALID_ARGUMENT);
    r->prompt_tokens = malloc(r->prompt_count*sizeof(*r->prompt_tokens));
    if (!r->prompt_tokens) return fail_status("prompt_allocation",NIYAH_ERR_OUT_OF_MEMORY);
    r->prompt_tokens[0] = NIYAH_TOKEN_BOS;
    status = niyah_tokenizer_encode(r->tokenizer,prompt,bytes,r->prompt_tokens+1,encoded,&encoded);
    if (status != NIYAH_OK) return fail_status("prompt_encode",status);
    if (encoded+1 != r->prompt_count) return fail_status("prompt_encode_contract",NIYAH_ERR_INVALID_CONFIG);
    if (r->options.max_new_tokens > SIZE_MAX/sizeof(*r->generated))
        return fail_status("output_allocation",NIYAH_ERR_OVERFLOW);
    r->generated = calloc(r->options.max_new_tokens,sizeof(*r->generated));
    if (!r->generated) return fail_status("output_allocation",NIYAH_ERR_OUT_OF_MEMORY);
    r->config = (NiyahGenerationConfig){r->options.max_new_tokens,NIYAH_TOKEN_EOS,1,
                                        {r->options.temperature,r->options.seed}};
    return 0;
}

static NiyahStatus text_workspace(size_t count, float **workspace)
{
    if (!workspace) return NIYAH_ERR_INVALID_ARGUMENT;
    if (count > SIZE_MAX/sizeof(float)) return NIYAH_ERR_OVERFLOW;
    *workspace = calloc(count,sizeof(float));
    return *workspace ? NIYAH_OK : NIYAH_ERR_OUT_OF_MEMORY;
}

static int text_generate_cpu(NiyahTextRun *r)
{
    NiyahKVCache cache = {0};
    float *workspace = NULL;
    size_t count = 0;
    if (!r) return fail_status("generation",NIYAH_ERR_INVALID_ARGUMENT);
    const char *stage = "kv_cache_create";
    NiyahStatus status = niyah_kv_cache_create(&cache,&r->model.config);
    if (status != NIYAH_OK) goto done;
    stage = "workspace_query";
    status = niyah_generation_workspace_floats_with_repetition(&r->model.config,&r->options.repetition,&count);
    if (status != NIYAH_OK) goto done;
    stage = "workspace_allocation";
    status = text_workspace(count,&workspace);
    if (status != NIYAH_OK) goto done;
    stage = "generation";
    status = niyah_generate_with_repetition_ex(&r->model,&cache,r->prompt_tokens,r->prompt_count,
        &r->config,&r->options.repetition,r->generated,r->config.max_new_tokens,&r->result,workspace,count,&r->stop);
done:
    free(workspace);
    niyah_kv_cache_destroy(&cache);
    return status == NIYAH_OK ? 0 : fail_status(stage,status);
}

#ifdef NIYAH_CLI_ENABLE_CUDA
static int text_generate_cuda(NiyahTextRun *r)
{
    NiyahCudaModelState model = {0};
    NiyahCudaDecodeState decode = {0};
    float *workspace = NULL;
    size_t count = 0;
    int rc = 1;
    if (!r) return fail_status("cuda_generation",NIYAH_ERR_INVALID_ARGUMENT);
    if (niyah_cuda_model_state_create(&model,&r->model)) {
        fputs("error_stage=cuda_model_create status=CUDA_ERROR\n",stderr);
        goto done;
    }
    if (niyah_cuda_decode_state_create(&decode,&model)) {
        fputs("error_stage=cuda_decode_create status=CUDA_ERROR\n",stderr);
        goto done;
    }
    NiyahStatus status = niyah_cuda_generation_workspace_floats_with_repetition(
        &r->model.config,&r->options.repetition,&count);
    if (status != NIYAH_OK) { rc = fail_status("cuda_workspace_query",status); goto done; }
    status = text_workspace(count,&workspace);
    if (status != NIYAH_OK) { rc = fail_status("cuda_workspace_allocation",status); goto done; }
    status = niyah_cuda_generate_with_repetition_ex(&model,&decode,r->prompt_tokens,r->prompt_count,
        &r->config,&r->options.repetition,r->generated,r->config.max_new_tokens,&r->result,workspace,count,&r->stop);
    rc = status == NIYAH_OK ? 0 : fail_status("cuda_generation",status);
done:
    free(workspace);
    niyah_cuda_decode_state_destroy(&decode);
    niyah_cuda_model_state_destroy(&model);
    return rc;
}
#endif

static int run_command(int argc, char **argv)
{
    NiyahTextRun run = {0};
    int rc = 1;
    if (!argv || !parse_run_options(argc,argv,&run.options)) { usage(stderr); return 2; }
#ifndef NIYAH_CLI_ENABLE_CUDA
    if (run.options.use_cuda) { fputs("backend_unavailable=cuda\n",stderr); return 2; }
#endif
    if (text_load_model(&run) || text_prompt_contract(&run) || text_format_prompt(&run) ||
        text_encode_prompt(&run)) goto done;
#ifdef NIYAH_CLI_ENABLE_CUDA
    rc = run.options.use_cuda ? text_generate_cuda(&run) : text_generate_cpu(&run);
#else
    rc = text_generate_cpu(&run);
#endif
    if (rc) goto done;
    fprintf(stderr,"execution_status=NIYAH_OK stop_reason=%s cycle_period=%u "
            "context_commit_allowed=0 quality_status=not_validated\n",
            niyah_stop_name(run.stop.reason),run.stop.detected_period);
    rc = write_run_tokens(run.tokenizer,run.generated,&run.result,&run.stop);
done:
    text_run_free(&run);
    return rc;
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
        strcmp(argv[1], "eval") == 0) {
        return eval_command(argc, argv);
    }

#ifdef NIYAH_CLI_AUDIO
    if (argc >= 2 && !strcmp(argv[1],"audio-smoke"))
        return audio_run_command(argc,argv);
    if (argc >= 2 && !strcmp(argv[1],"transcribe")) {
#ifdef NIYAH_CLI_WHISPER
        return niyah_transcribe_command(argc,argv);
#else
        fputs("error_stage=speech_backend_unavailable build_with=NIYAH_ENABLE_WHISPER\n",stderr);
        return 2;
#endif
    }
#endif
    if (argc >= 2 && !strcmp(argv[1],"run")) {
#ifdef NIYAH_CLI_AUDIO
        for (size_t i = 2; i < (size_t)argc; i += 2)
            if (!strcmp(argv[i],"--audio")) {
                fputs("error_stage=native_speech_projection_unavailable\n"
                      "Use 'niyah transcribe' with local Whisper weights, or 'niyah audio-smoke' "
                      "to exercise the zero-prefix decoder fixture.\n",stderr);
                return 2;
            }
#endif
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
