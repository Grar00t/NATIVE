#undef _FORTIFY_SOURCE
#define _FORTIFY_SOURCE 0
#ifndef NDEBUG
#define NDEBUG
#endif
#include <stddef.h>
#include <stdint.h>

extern void *heap_alloc(size_t size);
extern void  heap_free(void *ptr);
extern void *heap_realloc(void *ptr, size_t size);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memmove(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#if defined(__x86_64__) && defined(__mgeneral_regs_only__)
#pragma GCC target("sse,sse2")
#endif
#endif

#define CLAY_DISABLE_SIMD
#define CLAY_IMPLEMENTATION
#include "third_party/clay/clay.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#define DR_FLAC_NO_STDIO
#define DR_FLAC_IMPLEMENTATION
#define DRFLAC_MALLOC(sz)         heap_alloc((sz))
#define DRFLAC_REALLOC(p, sz)     heap_realloc((p), (sz))
#define DRFLAC_FREE(p)            heap_free((p))
#include "third_party/dr_libs/dr_flac.h"

#define DR_MP3_NO_STDIO
#define DR_MP3_IMPLEMENTATION
#define DRMP3_MALLOC(sz)          heap_alloc((sz))
#define DRMP3_REALLOC(p, sz)      heap_realloc((p), (sz))
#define DRMP3_FREE(p)             heap_free((p))
#include "third_party/dr_libs/dr_mp3.h"

#define DR_WAV_NO_STDIO
#define DR_WAV_IMPLEMENTATION
#define DRWAV_MALLOC(sz)          heap_alloc((sz))
#define DRWAV_REALLOC(p, sz)      heap_realloc((p), (sz))
#define DRWAV_FREE(p)             heap_free((p))
#include "third_party/dr_libs/dr_wav.h"

struct _IO_FILE;
#define _STDIO_H 1
#define _BITS_TYPES_FILE_H 1
#define __FILE_defined 1
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
typedef struct _IO_FILE FILE;
static inline FILE *fopen(const char *p, const char *m) { (void)p; (void)m; return NULL; }
static inline size_t fread(void *b, size_t s, size_t n, FILE *f) { (void)b; (void)s; (void)n; (void)f; return 0; }
static inline int fseek(FILE *f, long o, int w) { (void)f; (void)o; (void)w; return -1; }
static inline long ftell(FILE *f) { (void)f; return -1; }
static inline int fclose(FILE *f) { (void)f; return 0; }

#define PL_MPEG_IMPLEMENTATION
#define PLM_MALLOC(sz)            heap_alloc((sz))
#define PLM_REALLOC(p, sz)        heap_realloc((p), (sz))
#define PLM_FREE(p)               heap_free((p))
#include "third_party/pl_mpeg/pl_mpeg.h"

Clay_Arena hadeed_clay_arena_init(void *memory, size_t capacity) {
    return Clay_CreateArenaWithCapacityAndMemory(capacity, memory);
}

void hadeed_clay_error_handler(Clay_ErrorData error_data) {
    (void)error_data;
}

void hadeed_clay_init(void *memory, size_t capacity) {
    Clay_Dimensions dims = { .width = 1280.0f, .height = 720.0f };
    Clay_ErrorHandler handler = { .errorHandlerFunction = hadeed_clay_error_handler };
    Clay_Initialize(hadeed_clay_arena_init(memory, capacity), dims, handler);
}

drflac *hadeed_flac_open_memory(const void *data, size_t size) {
    return drflac_open_memory(data, size, NULL);
}

drmp3 *hadeed_mp3_open_memory(const void *data, size_t size) {
    drmp3 *mp3 = (drmp3 *)heap_alloc(sizeof(drmp3));
    if (!mp3) return NULL;
    if (!drmp3_init_memory(mp3, data, size, NULL)) {
        heap_free(mp3);
        return NULL;
    }
    return mp3;
}

drwav *hadeed_wav_open_memory(const void *data, size_t size) {
    drwav *wav = (drwav *)heap_alloc(sizeof(drwav));
    if (!wav) return NULL;
    if (!drwav_init_memory(wav, data, size, NULL)) {
        heap_free(wav);
        return NULL;
    }
    return wav;
}

plm_t *hadeed_mpeg_open_memory(uint8_t *data, size_t size) {
    return plm_create_with_memory(data, size, 0);
}

int abs(int x) { return x < 0 ? -x : x; }
