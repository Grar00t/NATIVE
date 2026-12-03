/* SPDX-License-Identifier: MIT */
#include "niyah_audio_run.h"
#include "niyah/audio.h"
#include "niyah/checkpoint.h"
#include "niyah/encoder.h"
#include "niyah_publish_internal.h"
#ifdef NIYAH_CLI_ENABLE_CUDA
#include "niyah_cuda_matvec.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    NiyahModel model;
    NiyahKVCache cache;
    float *workspace, *logits;
    size_t workspace_count;
    int use_cuda;
#ifdef NIYAH_CLI_ENABLE_CUDA
    NiyahCudaModelState device_model;
    NiyahCudaDecodeState device_decode;
#endif
} AudioDecoder;

static NiyahStatus check_adapter_path(const char *path)
{
    if (!path || !*path) return NIYAH_ERR_INVALID_ARGUMENT;
    FILE *file = niyah_file_open(path, "rb");
    if (!file) return NIYAH_ERR_IO;
    int first = fgetc(file);
    NiyahStatus status = first != EOF ? NIYAH_OK : (ferror(file) ? NIYAH_ERR_IO : NIYAH_ERR_CORRUPT_DATA);
    return fclose(file) ? NIYAH_ERR_IO : status;
}

static NiyahStatus load_audio_tokenizer(const NiyahAudioRunOptions *o, NiyahTokenizer **out)
{
    if (!o || !o->checkpoint_path || !out) return NIYAH_ERR_INVALID_ARGUMENT;
    if (o->tokenizer_path) return niyah_tokenizer_load(o->tokenizer_path, out);
    const char *p = o->checkpoint_path;
    size_t dir = 0;
    for (size_t i = 0; p[i]; ++i) {
        if (p[i] == '/') dir = i+1;
#ifdef _WIN32
        if (p[i] == '\\') dir = i+1;
#endif
    }
    const char adjacent[] = "tok.bin", parent[] = "../tok.bin";
    if (dir > SIZE_MAX-sizeof(parent)) return NIYAH_ERR_OVERFLOW;
    char *local = malloc(dir+sizeof(parent));
    if (!local) return NIYAH_ERR_OUT_OF_MEMORY;
    memcpy(local,p,dir);
    memcpy(local+dir,adjacent,sizeof(adjacent));
    NiyahStatus status = niyah_tokenizer_load(local,out);
    /* Recovered runs keep the tokenizer one level above the checkpoint receipts. */
    if (status == NIYAH_ERR_IO) {
        memcpy(local+dir,parent,sizeof(parent));
        status = niyah_tokenizer_load(local,out);
    }
    free(local);
    return status;
}

static NiyahStatus encode_wave(const NiyahAudioRunOptions *o, float **rows, size_t *written)
{
    niyah_wave_t *wave = NULL;
    niyah_encoder_t *encoder = NULL;
    float *mel = NULL, *prefix = NULL;
    size_t samples, steps;
    if (!o || !rows || !written) return NIYAH_ERR_INVALID_ARGUMENT;
    *rows = NULL;
    *written = 0;
    niyah_encoder_config_t config = {NIYAH_ENCODER_ABI_VERSION,
        o->use_cuda ? NIYAH_ENCODER_CUDA : NIYAH_ENCODER_CPU, NULL, o->adapter_path};
    NiyahStatus status = niyah_wave_open_ex(o->wave_path,&wave);
    if (status != NIYAH_OK) goto done;
    status = niyah_wave_features(wave,&mel,&samples);
    if (status != NIYAH_OK) goto done;
    status = niyah_encoder_init(&config,&encoder);
    if (status != NIYAH_OK) goto done;
    status = niyah_encoder_steps(samples,&steps);
    if (status != NIYAH_OK) goto done;
    if (steps > SIZE_MAX/sizeof(float)/NIYAH_ENCODER_OUTPUT_WIDTH) { status = NIYAH_ERR_OVERFLOW; goto done; }
    const size_t count = steps * NIYAH_ENCODER_OUTPUT_WIDTH;
    prefix = malloc(count*sizeof(*prefix));
    if (!prefix) { status = NIYAH_ERR_OUT_OF_MEMORY; goto done; }
    niyah_encoder_input_t input = {mel, NIYAH_AUDIO_NUM_MEL_BINS, NIYAH_AUDIO_MAX_FRAMES,
                                  NIYAH_AUDIO_NUM_MEL_BINS * NIYAH_AUDIO_MAX_FRAMES, samples};
    status = niyah_encoder_process(encoder,&input,prefix,count,written);
    if (status == NIYAH_OK && *written != steps) status = NIYAH_ERR_INVALID_CONFIG;
    if (status == NIYAH_OK) { *rows = prefix; prefix = NULL; }
done:
    free(prefix);
    free(mel);
    niyah_encoder_free(encoder);
    niyah_wave_close(wave);
    return status;
}

static void destroy_decoder(AudioDecoder *d)
{
    if (!d) return;
#ifdef NIYAH_CLI_ENABLE_CUDA
    niyah_cuda_decode_state_destroy(&d->device_decode);
    niyah_cuda_model_state_destroy(&d->device_model);
#endif
    niyah_kv_cache_destroy(&d->cache);
    niyah_model_destroy(&d->model);
    free(d->workspace);
    free(d->logits);
}

static NiyahStatus prepare_decoder(AudioDecoder *d)
{
    if (!d || !d->model.weights) return NIYAH_ERR_INVALID_ARGUMENT;
    const NiyahModelConfig *c = &d->model.config;
    size_t vocab = c->vocab_size;
    if (!vocab || vocab > SIZE_MAX/sizeof(float)) return NIYAH_ERR_INVALID_CONFIG;
    d->logits = malloc(vocab*sizeof(float));
    if (!d->logits) return NIYAH_ERR_OUT_OF_MEMORY;
    if (d->use_cuda) {
#ifdef NIYAH_CLI_ENABLE_CUDA
        if (niyah_cuda_model_state_create(&d->device_model,&d->model) ||
            niyah_cuda_decode_state_create(&d->device_decode,&d->device_model)) return NIYAH_ERR_IO;
        return NIYAH_OK;
#else
        return NIYAH_ERR_INVALID_CONFIG;
#endif
    }
    NiyahStatus status = niyah_kv_cache_create(&d->cache,c);
    if (status != NIYAH_OK) return status;
    status = niyah_decode_workspace_floats(c,&d->workspace_count);
    if (status != NIYAH_OK) return status;
    if (d->workspace_count > SIZE_MAX/sizeof(float)) return NIYAH_ERR_OVERFLOW;
    d->workspace = malloc(d->workspace_count*sizeof(float));
    return d->workspace ? NIYAH_OK : NIYAH_ERR_OUT_OF_MEMORY;
}

static NiyahStatus audio_decode_token(void *state, uint32_t token, float *logits, size_t count)
{
    AudioDecoder *d = state;
    if (!d || !logits) return NIYAH_ERR_INVALID_ARGUMENT;
#ifdef NIYAH_CLI_ENABLE_CUDA
    if (d->use_cuda) return niyah_cuda_decode_token(&d->device_model,&d->device_decode,token,logits,count)
                            ? NIYAH_ERR_IO : NIYAH_OK;
#endif
    return niyah_transformer_decode_token(&d->model,&d->cache,token,logits,count,d->workspace,d->workspace_count);
}

static NiyahStatus prefill_audio(AudioDecoder *d, const float *rows, size_t steps, size_t *positions)
{
    if (!d || !rows || !positions || !steps || steps > NIYAH_ENCODER_MAX_STEPS)
        return NIYAH_ERR_INVALID_ARGUMENT;
    size_t vocab = d->model.config.vocab_size, width = NIYAH_ENCODER_OUTPUT_WIDTH;
    NiyahStatus status = audio_decode_token(d,NIYAH_TOKEN_BOS,d->logits,vocab);
    for (size_t i = 0; status == NIYAH_OK && i < steps; ++i) {
        const float *row = rows+i*width;
#ifdef NIYAH_CLI_ENABLE_CUDA
        if (d->use_cuda) {
            status = niyah_cuda_decode_embedding(&d->device_model,&d->device_decode,row,width,d->logits,vocab)
                     ? NIYAH_ERR_IO : NIYAH_OK;
            continue;
        }
#endif
        status = niyah_transformer_decode_embedding(&d->model,&d->cache,row,width,d->logits,vocab,
                                                   d->workspace,d->workspace_count);
    }
    if (status != NIYAH_OK) return status;
    *positions = niyah_kv_cache_position(&d->cache);
#ifdef NIYAH_CLI_ENABLE_CUDA
    if (d->use_cuda) *positions = d->device_decode.next_position;
#endif
    return *positions == steps+1 ? NIYAH_OK : NIYAH_ERR_INVALID_CONFIG;
}

void niyah_cli_audio_result_free(NiyahAudioRunResult *result)
{
    if (!result) return;
    niyah_tokenizer_destroy(result->tokenizer);
    free(result->tokens);
    *result = (NiyahAudioRunResult){0};
}

NiyahStatus niyah_cli_audio_run(const NiyahAudioRunOptions *o, NiyahAudioRunResult *out,
                                const char **stage)
{
    AudioDecoder d = {0};
    float *rows = NULL;
    size_t positions = 0;
    if (!out || !stage) return NIYAH_ERR_INVALID_ARGUMENT;
    *out = (NiyahAudioRunResult){0};
    *stage = "audio_options";
    if (!o || !o->wave_path || !o->checkpoint_path || !o->adapter_path ||
        !o->generation.max_new_tokens) return NIYAH_ERR_INVALID_ARGUMENT;
    d.use_cuda = o->use_cuda;
    *stage = "adapter_path";
    NiyahStatus status = check_adapter_path(o->adapter_path);
    if (status != NIYAH_OK) goto done;
    *stage = "wave_encoder";
    status = encode_wave(o,&rows,&out->acoustic_steps);
    if (status != NIYAH_OK) goto done;
    *stage = "tokenizer_load";
    status = load_audio_tokenizer(o,&out->tokenizer);
    if (status != NIYAH_OK) goto done;
    *stage = "checkpoint_load";
    status = niyah_checkpoint_load_model_with_tokenizer(o->checkpoint_path,out->tokenizer,&d.model);
    if (status != NIYAH_OK) goto done;
    *stage = "decoder_width";
    status = NIYAH_ERR_INVALID_CONFIG;
    if (d.model.config.embedding_dim != NIYAH_ENCODER_OUTPUT_WIDTH || d.model.config.n_segments) goto done;
    *stage = "context_capacity";
    size_t context = d.model.config.context_length, budget = o->generation.max_new_tokens;
    if (out->acoustic_steps+1 > context || budget > context-(out->acoustic_steps+1)) goto done;
    *stage = "decoder_prepare";
    status = prepare_decoder(&d);
    if (status != NIYAH_OK) goto done;
    if (budget > SIZE_MAX/sizeof(*out->tokens)) { status = NIYAH_ERR_OVERFLOW; goto done; }
    out->tokens = malloc(budget*sizeof(*out->tokens));
    if (!out->tokens) { status = NIYAH_ERR_OUT_OF_MEMORY; goto done; }
    *stage = "acoustic_prefill";
    status = prefill_audio(&d,rows,out->acoustic_steps,&positions);
    if (status != NIYAH_OK) goto done;
    *stage = "generation";
    NiyahGenerationContinuation c = {&d,audio_decode_token,d.logits,d.model.config.vocab_size,context,positions};
    status = niyah_generate_continue_ex(&c,&o->generation,out->tokens,budget,&out->generation,&out->stop);
done:
    free(rows);
    destroy_decoder(&d);
    if (status != NIYAH_OK) niyah_cli_audio_result_free(out);
    return status;
}
