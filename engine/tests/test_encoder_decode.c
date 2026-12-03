/* SPDX-License-Identifier: MIT */
#include "niyah/generate.h"
#ifdef NIYAH_TEST_ENCODER_CUDA
#include "niyah_cuda_matvec.h"
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VOCAB = 32, DIM = 8, CONTEXT = 10, WORK = 256 };
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"%d: %s\n",__LINE__,#x); goto fail; } } while (0)
typedef struct {
    NiyahModel model;
    NiyahKVCache ref, live;
    float work[WORK], a[VOCAB], b[VOCAB];
} Fixture;

static int init(Fixture *f)
{
    const NiyahModelConfig c = {VOCAB,CONTEXT,DIM,2,4,2,16,1e-5f,1,0};
    size_t required;
    if (!f) return 0;
    return niyah_generation_workspace_floats(&c,&required)==NIYAH_OK && required<=WORK &&
           niyah_model_create(&f->model,&c)==NIYAH_OK &&
           niyah_model_reset_parameters(&f->model,42)==NIYAH_OK &&
           niyah_kv_cache_create(&f->ref,&c)==NIYAH_OK && niyah_kv_cache_create(&f->live,&c)==NIYAH_OK;
}

static void destroy(Fixture *f)
{
    if (!f) return;
    niyah_kv_cache_destroy(&f->live);
    niyah_kv_cache_destroy(&f->ref);
    niyah_model_destroy(&f->model);
}

static NiyahStatus step(void *ctx, uint32_t id, float *logits, size_t vocab)
{
    Fixture *f = ctx;
    if (!f) return NIYAH_ERR_INVALID_ARGUMENT;
    return niyah_transformer_decode_token(&f->model,&f->live,id,logits,vocab,f->work,WORK);
}

static int vectors(void)
{
    Fixture f = {0};
    float changed[DIM] = {0};
    int rc = EXIT_FAILURE;
    CHECK(init(&f));
    const float *table = f.model.weights + f.model.layout.token_embedding;
    for (unsigned token = 2; token < 5; ++token) {
        CHECK(niyah_transformer_decode_token(&f.model,&f.ref,token,f.a,VOCAB,f.work,WORK)==NIYAH_OK);
        CHECK(niyah_transformer_decode_embedding(&f.model,&f.live,table+token*DIM,DIM,
                                                 f.b,VOCAB,f.work,WORK)==NIYAH_OK);
        CHECK(f.live.next_position==f.ref.next_position && !memcmp(f.a,f.b,sizeof(f.a)));
        CHECK(!memcmp(f.ref.keys,f.live.keys,f.ref.values_per_tensor*sizeof(float)));
        CHECK(!memcmp(f.ref.values,f.live.values,f.ref.values_per_tensor*sizeof(float)));
    }
    changed[DIM-1] = NAN;
    CHECK(niyah_transformer_decode_embedding(&f.model,&f.live,changed,DIM,f.b,VOCAB,f.work,WORK)==NIYAH_ERR_INVALID_ARGUMENT);
    CHECK(niyah_transformer_decode_embedding(&f.model,&f.live,changed,DIM-1,f.b,VOCAB,f.work,WORK)==NIYAH_ERR_INVALID_ARGUMENT);
    CHECK(niyah_transformer_decode_embedding(&f.model,&f.live,table,DIM,f.b,VOCAB-1,f.work,WORK)==NIYAH_ERR_BUFFER_TOO_SMALL);
    CHECK(f.live.next_position==3);
    changed[DIM-1] = 7.0f;
    CHECK(niyah_transformer_decode_embedding(&f.model,&f.live,changed,DIM,f.b,VOCAB,f.work,WORK)==NIYAH_OK);
    CHECK(niyah_transformer_decode_token(&f.model,&f.ref,7,f.a,VOCAB,f.work,WORK)==NIYAH_OK);
    CHECK(step(&f,9,f.b,VOCAB)==NIYAH_OK);
    CHECK(niyah_transformer_decode_token(&f.model,&f.ref,9,f.a,VOCAB,f.work,WORK)==NIYAH_OK);
    CHECK(memcmp(f.a,f.b,sizeof(f.a)));
    rc = EXIT_SUCCESS;
fail:
    destroy(&f);
    return rc;
}

static int continuation(void)
{
    Fixture f = {0};
    const uint32_t prompt[] = {2,7};
    uint32_t ref[4], actual[4];
    NiyahGenerationConfig cfg = {0};
    NiyahGenerationResult a,b;
    NiyahGenerationStopReport ra,rb;
    int rc = EXIT_FAILURE;
    CHECK(init(&f));
    cfg.max_new_tokens = 4;
    cfg.sampler.temperature = 0.7f;
    cfg.sampler.seed = 137;
    CHECK(niyah_generate_ex(&f.model,&f.ref,prompt,2,&cfg,ref,4,&a,f.work,WORK,&ra)==NIYAH_OK);
    CHECK(step(&f,prompt[0],f.b,VOCAB)==NIYAH_OK);
    const float *row = f.model.weights+f.model.layout.token_embedding+prompt[1]*DIM;
    CHECK(niyah_transformer_decode_embedding(&f.model,&f.live,row,DIM,f.b,VOCAB,f.work,WORK)==NIYAH_OK);
    NiyahGenerationContinuation c = {&f,step,f.b,VOCAB,CONTEXT,f.live.next_position};
    CHECK(niyah_generate_continue_ex(&c,&cfg,actual,4,&b,&rb)==NIYAH_OK);
    CHECK(a.generated_tokens==4 && b.generated_tokens==4 && a.prompt_tokens==b.prompt_tokens);
    CHECK(!memcmp(ref,actual,sizeof(ref)) && ra.reason==rb.reason && f.ref.next_position==f.live.next_position);
    c.prefix_positions = CONTEXT;
    CHECK(niyah_generate_continue_ex(&c,&cfg,actual,4,&b,&rb)==NIYAH_ERR_INVALID_ARGUMENT && !b.generated_tokens);
    c.prefix_positions = f.live.next_position;
    f.b[VOCAB-1] = NAN;
    CHECK(niyah_generate_continue_ex(&c,&cfg,actual,4,&b,&rb)!=NIYAH_OK && rb.reason==NIYAH_STOP_NUMERIC_ERROR);
    rc = EXIT_SUCCESS;
fail:
    destroy(&f);
    return rc;
}

#ifdef NIYAH_TEST_ENCODER_CUDA
static int cuda_vectors(void)
{
    Fixture f = {0};
    NiyahCudaModelState gpu = {0};
    NiyahCudaDecodeState tokens = {0}, vectors = {0};
    float a[VOCAB], b[VOCAB], modified[DIM] = {0};
    int rc = EXIT_FAILURE;
    CHECK(init(&f) && !niyah_cuda_model_state_create(&gpu,&f.model));
    CHECK(!niyah_cuda_decode_state_create(&tokens,&gpu) && !niyah_cuda_decode_state_create(&vectors,&gpu));
    const float *table = f.model.weights + f.model.layout.token_embedding;
    for (unsigned token = 2; token < 5; ++token) {
        CHECK(!niyah_cuda_decode_token(&gpu,&tokens,token,a,VOCAB));
        CHECK(!niyah_cuda_decode_embedding(&gpu,&vectors,table+token*DIM,DIM,b,VOCAB));
        CHECK(step(&f,token,f.b,VOCAB)==NIYAH_OK);
        CHECK(tokens.next_position==vectors.next_position && !memcmp(a,b,sizeof(a)));
        for (size_t k = 0; k < VOCAB; ++k) CHECK(fabsf(f.b[k]-b[k]) < 3e-5f);
    }
    modified[0] = NAN;
    CHECK(niyah_cuda_decode_embedding(&gpu,&vectors,modified,DIM,b,VOCAB));
    CHECK(niyah_cuda_decode_embedding(&gpu,&vectors,table,DIM-1,b,VOCAB));
    CHECK(vectors.next_position==3);
    modified[0] = 11;
    CHECK(!niyah_cuda_decode_embedding(&gpu,&vectors,modified,DIM,b,VOCAB));
    CHECK(!niyah_cuda_decode_token(&gpu,&tokens,7,a,VOCAB));
    CHECK(!niyah_cuda_decode_token(&gpu,&vectors,9,b,VOCAB));
    CHECK(!niyah_cuda_decode_token(&gpu,&tokens,9,a,VOCAB) && memcmp(a,b,sizeof(a)));
    rc = EXIT_SUCCESS;
fail:
    niyah_cuda_decode_state_destroy(&tokens);
    niyah_cuda_decode_state_destroy(&vectors);
    niyah_cuda_model_state_destroy(&gpu);
    destroy(&f);
    return rc;
}
#endif

int main(int argc, char **argv)
{
    if (argc != 2 || !argv || !argv[1]) return EXIT_FAILURE;
#ifdef NIYAH_TEST_ENCODER_CUDA
    if (!strcmp(argv[1],"cuda_vectors")) return cuda_vectors();
#endif
    if (!strcmp(argv[1],"vectors")) return vectors();
    if (!strcmp(argv[1],"continuation")) return continuation();
    return EXIT_FAILURE;
}
