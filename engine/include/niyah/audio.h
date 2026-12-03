/* SPDX-License-Identifier: MIT */
#ifndef NIYAH_AUDIO_H
#define NIYAH_AUDIO_H

#include "niyah/audio_config.h"
#include "niyah/status.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fields are read-only to callers. Each handle owns its stream. */
typedef struct niyah_wave {
    uint32_t sample_rate;
    uint16_t channels, bits_per_sample;
    uint32_t sample_count;
    double duration_seconds;
    FILE *stream;
    uint32_t remaining;
    int read_failed;
    float *hann_window; /* Borrowed by callers, owned by this handle. */
} niyah_wave_t;

/* PCM16 little-endian mono. The extended form distinguishes corrupt input,
 * unsupported formats, allocation failure and I/O errors. */
niyah_wave_t *niyah_wave_open(const char *path);
NiyahStatus niyah_wave_open_ex(const char *path, niyah_wave_t **out);

enum { NIYAH_AUDIO_READ_ERROR = -1 };

/* Returns 0 at EOF, or NIYAH_AUDIO_READ_ERROR on error. Discard buf after an
 * error. At most INT_MAX samples may be requested by one call. */
int niyah_wave_read(niyah_wave_t *wave, float *buf, size_t count);

/* Accepts NULL. Owning handles must be released exactly once. */
void niyah_wave_close(niyah_wave_t *wave);

/* Output length uses nearest-even rounding as in the training notebook.
 * Half-pixel centers and replicated endpoints match training. Interpolation
 * applies no gain correction and can attenuate high frequencies.
 * Returns a caller-owned float array or NULL on invalid input or allocation failure. */
NiyahStatus niyah_resample_count(size_t n_samples, uint32_t src_rate,
                                 uint32_t dst_rate, size_t *out_count);
float *niyah_resample_linear(const float *src, uint32_t src_rate,
                             uint32_t dst_rate, size_t n_samples);

/* Periodic Hann for an N-point DFT. Caller frees the returned array.
 * A WAVE handle already owns the 400-sample window for the training grid. */
float *niyah_hann_window(size_t size);

typedef struct niyah_complex_float { float real, imag; } complex_float;

/* Unnormalized forward DFT in frequency order. Returns nfft complex bins
 * for nfft finite real samples. Caller frees the result. */
complex_float *niyah_fft_bluestein(const float *input, size_t nfft);

/* Input has nfft complex bins, output has floor(nfft/2)+1 floats. On failure
 * the checked form leaves the output intact. The void form reports errno. */
NiyahStatus niyah_power_spectrum_checked(const complex_float *fft_out, size_t nfft,
                                         float *mag_sq, size_t capacity);
void niyah_power_spectrum(const complex_float *fft_out, size_t nfft, float *mag_sq);

/* Returns n_mels caller-owned band powers for floor(nfft/2)+1 power bins.
 * The checkpoint uses Slaney's piecewise frequency scale and unit-area filters.
 * fmin and fmax are in Hz and must lie inside [0, sample_rate/2]. */
float *niyah_mel_filterbank(const float *mag_sq, size_t nfft, uint32_t sample_rate,
                           double fmin, double fmax, size_t n_mels);

/* Applies the training floor, base-10 log, utterance-wide eight-decade clip
 * and affine scaling to n_frames*n_bins elements, preserving their layout.
 * The caller owns the result. Power must be nonnegative and finite. */
float *niyah_log_normalize(const float *mel_spec, size_t n_frames, size_t n_bins);

typedef enum {
    NIYAH_FRAME_DROP,
    NIYAH_FRAME_ZERO,
    NIYAH_FRAME_REFLECT
} niyah_frame_padding_t;

typedef struct {
    size_t window_samples, hop_samples;
    niyah_frame_padding_t padding;
} niyah_frame_config_t;

/* Left-aligned analysis frames begin at index * hop_samples. DROP keeps
 * complete frames. ZERO and REFLECT include every start before EOF. REFLECT
 * excludes the edge sample when folding and repeats a singleton. A typical
 * 16 kHz configuration uses a 400-sample window and a 160-sample hop. */
NiyahStatus niyah_audio_frame_count(size_t samples, const niyah_frame_config_t *config,
                                   size_t *frames);
/* NULL weights select a rectangular window. Otherwise supply window_samples
 * coefficients. The output must be separate from the input and weights.
 * Discard its contents on error. Capacity is measured in floats. */
NiyahStatus niyah_audio_frame_extract(const float *mono, size_t samples,
                                     const niyah_frame_config_t *config, size_t index,
                                     const float *weights, float *frame, size_t capacity);

/* Per-band mean and population-variance normalization of a mel-major array.
 * Only the first valid_frames of each row enter the statistics. Any remaining
 * frames become zero. For a short or low-variance band, use the supplied pair
 * of global mean/variance arrays (one value per band), or center locally at
 * unit scale when both are NULL. Input may be NULL if valid_frames is zero.
 * A typical positive variance_floor is 1e-8. Caller frees *out on success. */
NiyahStatus niyah_audio_cmvn(const float *features, size_t bands, size_t frames,
                            size_t valid_frames, const float *global_mean,
                            const float *global_variance, double variance_floor, float **out);

/* Writes one windowed 400-sample analysis frame. mono contains count samples
 * at 16 kHz (NULL is allowed for an empty clip). The 30-second waveform is
 * right-padded or truncated before reflection. Index ranges from 0 to 2999.
 * Supply 400 window coefficients, e.g. wave->hann_window. */
NiyahStatus niyah_frame(const float *mono, size_t count, size_t index,
                        const float *window, float *frame, size_t capacity);

/* Extract one 16 kHz mono utterance. window supplies the 400 periodic Hann
 * values already cached in its WAVE handle or returned by niyah_hann_window.
 * On success *out owns 128 contiguous float rows of 3000 frames (mel-major).
 * Empty input yields silence. This prepares the FP32 input to the encoder. */
NiyahStatus niyah_audio_features(const float *mono, size_t count, const float *window,
                                 float **out);

/* Consume a freshly opened WAVE handle and return the same mel-major features
 * plus the usable duration in 16 kHz samples. Resampling uses the original
 * full-file clock but stores at most one 30-second output clip. On read
 * failure reopen the handle before retrying. Caller frees the feature array. */
NiyahStatus niyah_wave_features(niyah_wave_t *wave, float **features, size_t *valid_samples);

typedef struct {
    float *data;
    size_t frames, valid_samples;
    uint8_t *active_frames;
} niyah_asr_mel_t;

/* Read the entire PCM16 WAVE on the 16 kHz clock. Compute 80 or 128 mel
 * bands on one continuous grid, with 30 seconds of right context for the
 * last decoder seek. Free data and active_frames after use. Each activity
 * flag covers 10 ms of unpadded PCM. An exactly silent input succeeds
 * with data == NULL and preserves its true sample count. */
NiyahStatus niyah_wave_transcription_features(niyah_wave_t *wave, size_t bands,
                                             niyah_asr_mel_t *out);

/* Intersect an ASR segment (10 ms ticks) with nonzero PCM. Return 0 for an
 * empty span, 1 for a retained span. This only detects exact digital silence. */
int niyah_asr_active_span(const niyah_asr_mel_t *mel, int64_t *start, int64_t *end);

#ifdef __cplusplus
}
#endif
#endif
