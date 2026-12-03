/* SPDX-License-Identifier: MIT */
#ifndef NIYAH_AUDIO_RUN_H
#define NIYAH_AUDIO_RUN_H
#include "niyah/generate.h"
#include "niyah/tokenizer.h"

typedef struct {
    const char *wave_path, *checkpoint_path, *adapter_path, *tokenizer_path;
    int use_cuda;
    NiyahGenerationConfig generation;
} NiyahAudioRunOptions;

typedef struct {
    NiyahTokenizer *tokenizer;
    uint32_t *tokens;
    size_t acoustic_steps;
    NiyahGenerationResult generation;
    NiyahGenerationStopReport stop;
} NiyahAudioRunResult;

NiyahStatus niyah_cli_audio_run(const NiyahAudioRunOptions *options, NiyahAudioRunResult *out,
                                const char **error_stage);
void niyah_cli_audio_result_free(NiyahAudioRunResult *result);
#endif
