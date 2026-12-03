/* SPDX-License-Identifier: MIT */
#include "niyah/audio.h"
#include "niyah_publish_internal.h"

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(CHAR_BIT == 8, "RIFF requires octets");
_Static_assert(sizeof(float) == 4 && FLT_RADIX == 2 && FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128,
               "encoder inputs require binary32 samples");
_Static_assert(NIYAH_AUDIO_NFFT == NIYAH_AUDIO_WINDOW_SAMPLES, "training window and DFT must match");

static NiyahStatus read_bytes(FILE *stream, void *out, size_t bytes)
{
    if (!stream || !out) return NIYAH_ERR_INVALID_ARGUMENT;
    if (fread(out, 1, bytes, stream) == bytes) return NIYAH_OK;
    return ferror(stream) ? NIYAH_ERR_IO : NIYAH_ERR_CORRUPT_DATA;
}

static NiyahStatus read_uint(FILE *stream, unsigned width, uint32_t *out)
{
    unsigned char b[4];
    uint32_t value = 0;
    if (!stream || !out || width == 0 || width > sizeof(b)) return NIYAH_ERR_INVALID_ARGUMENT;
    NiyahStatus status = read_bytes(stream, b, width);
    if (status != NIYAH_OK) return status;
    for (unsigned i = 0; i < width; ++i) value |= (uint32_t)b[i] << (8U * i);
    *out = value;
    return NIYAH_OK;
}

static NiyahStatus skip_bytes(FILE *stream, uint64_t bytes)
{
    if (!stream) return NIYAH_ERR_INVALID_ARGUMENT;
    if (!bytes) return NIYAH_OK;
    /* A successful seek can pass EOF. Reading the final byte detects truncation. */
    --bytes;
    while (bytes > (uint64_t)LONG_MAX) {
        if (fseek(stream, LONG_MAX, SEEK_CUR)) return NIYAH_ERR_IO;
        bytes -= (uint64_t)LONG_MAX;
    }
    if (bytes && fseek(stream, (long)bytes, SEEK_CUR)) return NIYAH_ERR_IO;
    if (fgetc(stream) == EOF) return ferror(stream) ? NIYAH_ERR_IO : NIYAH_ERR_CORRUPT_DATA;
    return NIYAH_OK;
}

static NiyahStatus read_format(niyah_wave_t *wave, uint32_t length)
{
    const unsigned widths[] = {2, 2, 4, 4, 2, 2};
    uint32_t fields[6], extra;
    NiyahStatus status;
    if (!wave || !wave->stream) return NIYAH_ERR_INVALID_ARGUMENT;
    if (length < 16 || length == 17) return NIYAH_ERR_CORRUPT_DATA;
    for (size_t i = 0; i < 6; ++i) {
        status = read_uint(wave->stream, widths[i], &fields[i]);
        if (status != NIYAH_OK) return status;
    }
    if (fields[0] != 1 || fields[1] != NIYAH_AUDIO_CHANNELS || fields[5] != 16)
        return NIYAH_ERR_INVALID_CONFIG;
    if (!fields[2] || fields[2] > UINT32_MAX / 2 || fields[3] != 2U * fields[2] || fields[4] != 2)
        return NIYAH_ERR_CORRUPT_DATA;
    wave->sample_rate = fields[2];
    wave->channels = (uint16_t)fields[1];
    wave->bits_per_sample = (uint16_t)fields[5];
    if (length == 16) return NIYAH_OK;
    status = read_uint(wave->stream, 2, &extra);
    if (status != NIYAH_OK) return status;
    if (extra > length - 18U) return NIYAH_ERR_CORRUPT_DATA;
    return skip_bytes(wave->stream, length - 18U);
}

static NiyahStatus read_chunks(niyah_wave_t *wave, uint32_t remaining)
{
    unsigned char id[4];
    fpos_t data_pos;
    int have_fmt = 0, have_data = 0;
    if (!wave || !wave->stream) return NIYAH_ERR_INVALID_ARGUMENT;
    while (remaining != 0) {
        uint32_t length;
        if (remaining < 8) return NIYAH_ERR_CORRUPT_DATA;
        NiyahStatus status = read_bytes(wave->stream, id, sizeof(id));
        if (status == NIYAH_OK) status = read_uint(wave->stream, 4, &length);
        if (status != NIYAH_OK) return status;
        uint64_t padded = (uint64_t)length + (length & 1U);
        if (padded > remaining - 8U) return NIYAH_ERR_CORRUPT_DATA;
        if (!memcmp(id, "fmt ", 4)) {
            if (have_fmt) return NIYAH_ERR_CORRUPT_DATA;
            have_fmt = 1;
            status = read_format(wave, length);
            if (status == NIYAH_OK) status = skip_bytes(wave->stream, length & 1U);
        } else {
            if (!memcmp(id, "data", 4)) {
                if (have_data || (length & 1U)) return NIYAH_ERR_CORRUPT_DATA;
                if (fgetpos(wave->stream, &data_pos)) return NIYAH_ERR_IO;
                have_data = 1;
                wave->sample_count = length / 2U;
            }
            status = skip_bytes(wave->stream, padded);
        }
        if (status != NIYAH_OK) return status;
        remaining -= 8U + (uint32_t)padded;
    }
    if (!have_fmt || !have_data) return NIYAH_ERR_CORRUPT_DATA;
    if (fsetpos(wave->stream, &data_pos)) return NIYAH_ERR_IO;
    wave->remaining = wave->sample_count;
    wave->duration_seconds = (double)wave->sample_count / wave->sample_rate;
    return NIYAH_OK;
}

NiyahStatus niyah_wave_open_ex(const char *path, niyah_wave_t **out)
{
    char id[4];
    uint32_t length;
    niyah_wave_t *wave = NULL;
    NiyahStatus status = NIYAH_ERR_INVALID_ARGUMENT;
    if (!out) return status;
    *out = NULL;
    if (!path || !*path) return status;
    wave = calloc(1, sizeof(*wave));
    if (!wave) return NIYAH_ERR_OUT_OF_MEMORY;
    wave->stream = niyah_file_open(path, "rb");
    if (!wave->stream) { status = NIYAH_ERR_IO; goto fail; }
    status = read_bytes(wave->stream, id, sizeof(id));
    if (status != NIYAH_OK) goto fail;
    if (memcmp(id, "RIFF", 4)) { status = NIYAH_ERR_CORRUPT_DATA; goto fail; }
    status = read_uint(wave->stream, 4, &length);
    if (status == NIYAH_OK) status = read_bytes(wave->stream, id, sizeof(id));
    if (status != NIYAH_OK) goto fail;
    if (length < 4 || memcmp(id, "WAVE", 4)) { status = NIYAH_ERR_CORRUPT_DATA; goto fail; }
    status = read_chunks(wave, length - 4U);
    if (status != NIYAH_OK) goto fail;
    wave->hann_window = niyah_hann_window(NIYAH_AUDIO_WINDOW_SAMPLES);
    if (!wave->hann_window) { status = NIYAH_ERR_OUT_OF_MEMORY; goto fail; }
    *out = wave;
    return NIYAH_OK;
fail:
    niyah_wave_close(wave);
    return status;
}

niyah_wave_t *niyah_wave_open(const char *path)
{
    niyah_wave_t *wave = NULL;
    if (path) (void)niyah_wave_open_ex(path, &wave);
    return wave;
}

int niyah_wave_read(niyah_wave_t *wave, float *buf, size_t count)
{
    unsigned char bytes[1024];
    size_t done = 0;
    if (!wave || !wave->stream || wave->read_failed || (!buf && count) ||
        count > INT_MAX || count > SIZE_MAX / sizeof(*buf))
        return NIYAH_AUDIO_READ_ERROR;
    if (count > wave->remaining) count = wave->remaining;
    while (done < count) {
        size_t chunk = count - done;
        if (chunk > sizeof(bytes) / 2) chunk = sizeof(bytes) / 2;
        if (fread(bytes, 2, chunk, wave->stream) != chunk) {
            wave->read_failed = 1;
            return NIYAH_AUDIO_READ_ERROR;
        }
        for (size_t i = 0; i < chunk; ++i) {
            int32_t value = bytes[2*i] | ((int32_t)bytes[2*i+1] << 8);
            if (value >= 32768) value -= 65536;
            buf[done+i] = (float)value / 32768.0f;
        }
        done += chunk;
    }
    wave->remaining -= (uint32_t)done;
    return (int)done;
}

void niyah_wave_close(niyah_wave_t *wave)
{
    if (!wave) return;
    if (wave->stream) fclose(wave->stream);
    free(wave->hann_window);
    free(wave);
}

NiyahStatus niyah_resample_count(size_t n_samples, uint32_t src_rate,
                                 uint32_t dst_rate, size_t *out_count)
{
    if (!out_count) return NIYAH_ERR_INVALID_ARGUMENT;
    *out_count = 0;
    if (!n_samples || !src_rate || !dst_rate) return NIYAH_ERR_INVALID_ARGUMENT;
    if (n_samples > SIZE_MAX / sizeof(float) || n_samples / src_rate > SIZE_MAX / dst_rate)
        return NIYAH_ERR_OVERFLOW;
    size_t whole = (n_samples / src_rate) * dst_rate;
    uint64_t tail = (uint64_t)(n_samples % src_rate) * dst_rate;
    uint64_t extra = tail / src_rate;
    uint64_t twice = 2 * (tail % src_rate);
    if (twice > src_rate || (twice == src_rate && ((whole ^ extra) & 1U))) ++extra;
    if (extra > SIZE_MAX - whole || whole + (size_t)extra > SIZE_MAX / sizeof(float))
        return NIYAH_ERR_OVERFLOW;
    *out_count = whole + (size_t)extra;
    return *out_count ? NIYAH_OK : NIYAH_ERR_INVALID_CONFIG;
}

typedef struct { size_t left, right; double fraction; } LinearPair;

static LinearPair resample_pair(size_t i, size_t length, double scale)
{
    double position = ((double)i + 0.5) * scale - 0.5;
    if (position <= 0) return (LinearPair){0,0,0};
    if (position >= (double)(length-1)) return (LinearPair){length-1,length-1,0};
    size_t left = (size_t)position;
    return (LinearPair){left,left+1,position-(double)left};
}

static float interpolate_pair(float left, float right, double fraction)
{
    return (float)((1.0-fraction)*left + fraction*right);
}

float *niyah_resample_linear(const float *src, uint32_t src_rate,
                             uint32_t dst_rate, size_t n_samples)
{
    float *dst = NULL;
    size_t count;
    if (!src || niyah_resample_count(n_samples, src_rate, dst_rate, &count) != NIYAH_OK)
        return NULL;
    for (size_t i = 0; i < n_samples; ++i) if (!isfinite(src[i])) return NULL;
    dst = malloc(count * sizeof(*dst));
    if (!dst) return NULL;
    if (count == n_samples) {
        memcpy(dst, src, count * sizeof(*dst));
        return dst;
    }
    const double scale = (double)n_samples / (double)count;
    for (size_t i = 0; i < count; ++i) {
        LinearPair pair = resample_pair(i, n_samples, scale);
        dst[i] = interpolate_pair(src[pair.left], src[pair.right], pair.fraction);
    }
    return dst;
}

float *niyah_hann_window(size_t size)
{
    if (!size || size > SIZE_MAX / sizeof(float)) return NULL;
    float *window = malloc(size * sizeof(*window));
    if (!window) return NULL;
    const double step = 2.0 * acos(-1.0) / (double)size;
    for (size_t i = 0; i < size; ++i) window[i] = (float)(0.5 * (1.0 - cos(step * (double)i)));
    return window;
}

typedef struct { double re, im; } Complex64;

typedef struct {
    size_t length, convolution;
    Complex64 *chirp, *kernel, *work;
} BluesteinPlan;

static Complex64 product(Complex64 a, Complex64 b)
{
    Complex64 z = {a.re*b.re - a.im*b.im, a.re*b.im + a.im*b.re};
    return z;
}

static NiyahStatus radix2(Complex64 *a, size_t n, int inverse)
{
    if (!a || !n || (n & (n-1)) || n > SIZE_MAX / sizeof(*a)) return NIYAH_ERR_INVALID_ARGUMENT;
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        while (j & bit) { j ^= bit; bit >>= 1; }
        j ^= bit;
        if (i < j) { Complex64 swap = a[i]; a[i] = a[j]; a[j] = swap; }
    }
    for (size_t span = 2; span <= n; span *= 2) {
        double angle = (inverse ? 2.0 : -2.0) * acos(-1.0) / (double)span;
        Complex64 root = {cos(angle), sin(angle)};
        for (size_t base = 0; base < n; base += span) {
            Complex64 w = {1, 0};
            for (size_t j = 0; j < span/2; ++j) {
                size_t lo = base+j, hi = lo+span/2;
                Complex64 u = a[lo], v = product(a[hi], w);
                a[lo].re = u.re+v.re; a[lo].im = u.im+v.im;
                a[hi].re = u.re-v.re; a[hi].im = u.im-v.im;
                w = product(w, root);
            }
        }
        if (span == n) break;
    }
    if (inverse) {
        for (size_t i = 0; i < n; ++i) { a[i].re /= (double)n; a[i].im /= (double)n; }
    }
    return NIYAH_OK;
}

static void fft_release(BluesteinPlan *plan)
{
    if (!plan) return;
    free(plan->work);
    free(plan->kernel);
    free(plan->chirp);
    *plan = (BluesteinPlan){0};
}

static NiyahStatus fft_prepare(BluesteinPlan *plan, size_t n)
{
    size_t m = 1, phase = 0;
    NiyahStatus status = NIYAH_ERR_OUT_OF_MEMORY;
    if (!plan || !n) return NIYAH_ERR_INVALID_ARGUMENT;
    if (n > SIZE_MAX / sizeof(Complex64) || n > SIZE_MAX / 2U) return NIYAH_ERR_OVERFLOW;
    const size_t period = 2*n;
    while (m < period-1) {
        if (m > SIZE_MAX/2) return NIYAH_ERR_OVERFLOW;
        m *= 2;
    }
    if (m > SIZE_MAX / sizeof(Complex64)) return NIYAH_ERR_OVERFLOW;
    plan->length = n;
    plan->convolution = m;
    plan->chirp = malloc(n * sizeof(*plan->chirp));
    plan->kernel = calloc(m, sizeof(*plan->kernel));
    plan->work = malloc(m * sizeof(*plan->work));
    if (!plan->chirp || !plan->kernel || !plan->work) goto fail;
    for (size_t i = 0; i < n; ++i) {
        /* Reduce i² modulo 2N by adding successive odd integers without overflow. */
        double angle = acos(-1.0) * ((double)phase / (double)n);
        Complex64 c = {cos(angle), -sin(angle)}, conjugate = {c.re, -c.im};
        plan->chirp[i] = c;
        plan->kernel[i] = conjugate;
        if (i) plan->kernel[m-i] = conjugate;
        size_t step = 2*i+1;
        phase = phase >= period-step ? phase-(period-step) : phase+step;
    }
    status = radix2(plan->kernel, m, 0);
    if (status == NIYAH_OK) return status;
fail:
    fft_release(plan);
    return status;
}

static NiyahStatus fft_apply(BluesteinPlan *plan, const float *input, complex_float *out)
{
    if (!plan || !input || !out || !plan->work || !plan->kernel || !plan->chirp)
        return NIYAH_ERR_INVALID_ARGUMENT;
    size_t n = plan->length, m = plan->convolution;
    memset(plan->work, 0, m * sizeof(*plan->work));
    for (size_t i = 0; i < n; ++i) {
        if (!isfinite(input[i])) return NIYAH_ERR_INVALID_ARGUMENT;
        plan->work[i].re = input[i] * plan->chirp[i].re;
        plan->work[i].im = input[i] * plan->chirp[i].im;
    }
    NiyahStatus status = radix2(plan->work, m, 0);
    if (status != NIYAH_OK) return status;
    for (size_t i = 0; i < m; ++i) plan->work[i] = product(plan->work[i], plan->kernel[i]);
    status = radix2(plan->work, m, 1);
    if (status != NIYAH_OK) return status;
    for (size_t i = 0; i < n; ++i) {
        Complex64 bin = product(plan->work[i], plan->chirp[i]);
        if (!isfinite(bin.re) || !isfinite(bin.im) || fabs(bin.re) > FLT_MAX || fabs(bin.im) > FLT_MAX)
            return NIYAH_ERR_OVERFLOW;
        out[i].real = (float)bin.re;
        out[i].imag = (float)bin.im;
    }
    return NIYAH_OK;
}

complex_float *niyah_fft_bluestein(const float *input, size_t nfft)
{
    BluesteinPlan plan = {0};
    complex_float *out = NULL;
    if (!input || !nfft || nfft > SIZE_MAX / sizeof(*out)) return NULL;
    if (fft_prepare(&plan, nfft) != NIYAH_OK) return NULL;
    out = malloc(nfft * sizeof(*out));
    if (!out || fft_apply(&plan, input, out) != NIYAH_OK) goto fail;
    fft_release(&plan);
    return out;
fail:
    free(out);
    fft_release(&plan);
    return NULL;
}

NiyahStatus niyah_power_spectrum_checked(const complex_float *fft_out, size_t nfft,
                                         float *mag_sq, size_t capacity)
{
    if (!fft_out || !mag_sq || !nfft) return NIYAH_ERR_INVALID_ARGUMENT;
    if (nfft > SIZE_MAX / sizeof(*fft_out)) return NIYAH_ERR_OVERFLOW;
    const size_t count = nfft/2 + 1;
    if (capacity < count) return NIYAH_ERR_BUFFER_TOO_SMALL;
    for (size_t i = 0; i < count; ++i) {
        double re = fft_out[i].real, im = fft_out[i].imag;
        if (!isfinite(re) || !isfinite(im)) return NIYAH_ERR_INVALID_ARGUMENT;
        if (re*re + im*im > FLT_MAX) return NIYAH_ERR_OVERFLOW;
    }
    for (size_t i = 0; i < count; ++i) {
        double re = fft_out[i].real, im = fft_out[i].imag;
        mag_sq[i] = (float)(re*re + im*im);
    }
    return NIYAH_OK;
}

void niyah_power_spectrum(const complex_float *fft_out, size_t nfft, float *mag_sq)
{
    NiyahStatus status = niyah_power_spectrum_checked(fft_out, nfft, mag_sq, nfft/2 + 1);
    if (status != NIYAH_OK) errno = status == NIYAH_ERR_OVERFLOW ? ERANGE : EDOM;
}

typedef struct { size_t begin, end; } MelSpan;
typedef struct { size_t bins, bands; float *weights; MelSpan *span; } MelBank;

static double hz_to_slaney(double hz)
{
    return hz < 1000.0 ? 3.0*hz/200.0 : 15.0 + 27.0*log(hz/1000.0)/log(6.4);
}

static double slaney_to_hz(double mel)
{
    return mel < 15.0 ? 200.0*mel/3.0 : 1000.0*exp((mel-15.0)*log(6.4)/27.0);
}

static void mel_release(MelBank *bank)
{
    if (!bank) return;
    free(bank->span);
    free(bank->weights);
    *bank = (MelBank){0};
}

static NiyahStatus mel_row(MelBank *bank, size_t band, const double *edge,
                           size_t nfft, uint32_t rate)
{
    if (!bank || !bank->span || !bank->weights || !edge || !nfft || !rate || band >= bank->bands)
        return NIYAH_ERR_INVALID_ARGUMENT;
    double lo = edge[0], mid = edge[1], hi = edge[2];
    if (!(lo < mid && mid < hi)) return NIYAH_ERR_INVALID_CONFIG;
    MelSpan span = {bank->bins, bank->bins};
    float *row = bank->weights + band*bank->bins;
    for (size_t k = 0; k < bank->bins; ++k) {
        double hz = (double)k * (double)rate / (double)nfft;
        if (hz <= lo || hz >= hi) continue;
        double triangle = fmin((hz-lo)/(mid-lo), (hi-hz)/(hi-mid));
        double value = 2.0*triangle/(hi-lo);
        if (!isfinite(value) || value > FLT_MAX) return NIYAH_ERR_OVERFLOW;
        row[k] = (float)value;
        if (span.begin == bank->bins) span.begin = k;
        span.end = k+1;
    }
    bank->span[band] = span;
    return NIYAH_OK;
}

static NiyahStatus mel_prepare(MelBank *bank, size_t nfft, uint32_t rate,
                               double low, double high, size_t bands)
{
    double *edge = NULL;
    NiyahStatus status = NIYAH_ERR_OUT_OF_MEMORY;
    if (!bank || nfft < 2 || !rate || !bands || !isfinite(low) || !isfinite(high) ||
        low < 0.0 || !(low < high) || high > 0.5*rate) return NIYAH_ERR_INVALID_ARGUMENT;
    const size_t bins = nfft/2+1;
    if (bands > (SIZE_MAX / sizeof(*edge)) - 2 || bands > SIZE_MAX / sizeof(*bank->span) ||
        bins > SIZE_MAX / sizeof(*bank->weights) / bands) return NIYAH_ERR_OVERFLOW;
    edge = malloc((bands+2) * sizeof(*edge));
    bank->span = malloc(bands * sizeof(*bank->span));
    bank->weights = calloc(bands*bins, sizeof(*bank->weights));
    if (!edge || !bank->span || !bank->weights) goto fail;
    bank->bands = bands;
    bank->bins = bins;
    double start = hz_to_slaney(low), step = (hz_to_slaney(high)-start)/(double)(bands+1);
    edge[0] = low;
    edge[bands+1] = high;
    for (size_t i = 1; i <= bands; ++i) edge[i] = slaney_to_hz(start+(double)i*step);
    for (size_t b = 0; b < bands; ++b) {
        status = mel_row(bank, b, edge+b, nfft, rate);
        if (status != NIYAH_OK) goto fail;
    }
    free(edge);
    return NIYAH_OK;
fail:
    free(edge);
    mel_release(bank);
    return status;
}

static NiyahStatus mel_apply(const MelBank *bank, const float *power, float *out, size_t stride)
{
    if (!bank || !power || !out || !stride || !bank->span || !bank->weights || !bank->bands)
        return NIYAH_ERR_INVALID_ARGUMENT;
    if (bank->bands-1 > (SIZE_MAX/sizeof(*out)-1)/stride) return NIYAH_ERR_OVERFLOW;
    for (size_t k = 0; k < bank->bins; ++k)
        if (!isfinite(power[k]) || power[k] < 0.0f) return NIYAH_ERR_INVALID_ARGUMENT;
    for (size_t b = 0; b < bank->bands; ++b) {
        const float *row = bank->weights + b*bank->bins;
        MelSpan span = bank->span[b];
        double sum = 0.0;
        for (size_t k = span.begin; k < span.end; ++k) sum += (double)power[k]*row[k];
        if (sum > FLT_MAX) return NIYAH_ERR_OVERFLOW;
        out[b*stride] = (float)sum;
    }
    return NIYAH_OK;
}

float *niyah_mel_filterbank(const float *mag_sq, size_t nfft, uint32_t sample_rate,
                           double fmin, double fmax, size_t n_mels)
{
    MelBank bank = {0};
    float *out = NULL;
    if (!mag_sq || !n_mels || n_mels > SIZE_MAX/sizeof(*out)) return NULL;
    if (mel_prepare(&bank, nfft, sample_rate, fmin, fmax, n_mels) != NIYAH_OK) return NULL;
    out = malloc(n_mels*sizeof(*out));
    if (!out || mel_apply(&bank, mag_sq, out, 1) != NIYAH_OK) goto fail;
    mel_release(&bank);
    return out;
fail:
    free(out);
    mel_release(&bank);
    return NULL;
}

static NiyahStatus normalize_powers(const float *power, float *out, size_t count)
{
    double peak = -INFINITY;
    if (!power || !out || !count) return NIYAH_ERR_INVALID_ARGUMENT;
    if (count > SIZE_MAX/sizeof(*out)) return NIYAH_ERR_OVERFLOW;
    for (size_t i = 0; i < count; ++i) {
        if (!isfinite(power[i]) || power[i] < 0.0f) return NIYAH_ERR_INVALID_ARGUMENT;
        if ((double)power[i] > peak) peak = power[i];
    }
    /* The largest power gives the same log peak without rounding each bin twice. */
    double cut = log10(fmax(peak, NIYAH_AUDIO_LOG_FLOOR)) - 8.0;
    for (size_t i = 0; i < count; ++i) {
        double value = log10(fmax((double)power[i], NIYAH_AUDIO_LOG_FLOOR));
        out[i] = (float)((fmax(value, cut)+4.0)/4.0);
    }
    return NIYAH_OK;
}

float *niyah_log_normalize(const float *mel_spec, size_t n_frames, size_t n_bins)
{
    float *out;
    if (!mel_spec || !n_frames || !n_bins || n_frames > SIZE_MAX/sizeof(*out)/n_bins) return NULL;
    const size_t count = n_frames*n_bins;
    out = malloc(count*sizeof(*out));
    if (!out) return NULL;
    if (normalize_powers(mel_spec, out, count) == NIYAH_OK) return out;
    free(out);
    return NULL;
}

static NiyahStatus frame_at(const float *mono, size_t count, size_t index, size_t padded,
                            const float *window, float *frame, size_t capacity)
{
    if ((!mono && count) || !window || !frame || index >= padded / NIYAH_AUDIO_HOP_SAMPLES)
        return NIYAH_ERR_INVALID_ARGUMENT;
    if (count > SIZE_MAX/sizeof(*mono)) return NIYAH_ERR_OVERFLOW;
    if (capacity < NIYAH_AUDIO_WINDOW_SAMPLES) return NIYAH_ERR_BUFFER_TOO_SMALL;
    const int64_t center = (int64_t)index * NIYAH_AUDIO_HOP_SAMPLES;
    for (int i = 0; i < NIYAH_AUDIO_WINDOW_SAMPLES; ++i) {
        int64_t pos = center + i - NIYAH_AUDIO_WINDOW_SAMPLES/2;
        /* Reflect at the limits of the padded training clip, excluding the edge. */
        if (pos < 0) pos = -pos;
        if ((size_t)pos >= padded) pos = (int64_t)padded-1-(pos-((int64_t)padded-1));
        float sample = (size_t)pos < count ? mono[pos] : 0.0f;
        if (!isfinite(window[i]) || !isfinite(sample)) return NIYAH_ERR_INVALID_ARGUMENT;
        double value = (double)sample*window[i];
        if (fabs(value) > FLT_MAX) return NIYAH_ERR_OVERFLOW;
        frame[i] = (float)value;
    }
    return NIYAH_OK;
}

NiyahStatus niyah_frame(const float *mono, size_t count, size_t index,
                        const float *window, float *frame, size_t capacity)
{
    return frame_at(mono,count,index,NIYAH_AUDIO_MAX_SAMPLES,window,frame,capacity);
}

static NiyahStatus audio_features(const float *mono, size_t count, const float *window,
                                  size_t frames, size_t bands, float **out)
{
    BluesteinPlan fft = {0};
    MelBank bank = {0};
    float frame[NIYAH_AUDIO_WINDOW_SAMPLES], power[NIYAH_AUDIO_FFT_BINS];
    complex_float spectrum[NIYAH_AUDIO_NFFT];
    float *features = NULL;
    NiyahStatus status = NIYAH_ERR_INVALID_ARGUMENT;
    if (!out) return status;
    *out = NULL;
    if ((!mono && count) || !window) return status;
    if (count > SIZE_MAX/sizeof(*mono) || frames > SIZE_MAX/sizeof(*features)/bands)
        return NIYAH_ERR_OVERFLOW;
    status = fft_prepare(&fft, NIYAH_AUDIO_NFFT);
    if (status != NIYAH_OK) goto cleanup;
    status = mel_prepare(&bank, NIYAH_AUDIO_NFFT, NIYAH_AUDIO_SAMPLE_RATE,
                         NIYAH_AUDIO_FMIN, NIYAH_AUDIO_FMAX, bands);
    if (status != NIYAH_OK) goto cleanup;
    features = calloc(frames*bands,sizeof(*features));
    if (!features) { status = NIYAH_ERR_OUT_OF_MEMORY; goto cleanup; }
    for (size_t i = 0; i < frames; ++i) {
        /* The remaining frames contain only zero padding. Keep their powers
         * at zero and apply the same utterance-wide log floor to them below. */
        if (i * NIYAH_AUDIO_HOP_SAMPLES >= count &&
            i * NIYAH_AUDIO_HOP_SAMPLES - count >= NIYAH_AUDIO_WINDOW_SAMPLES) break;
        status = frame_at(mono,count,i,frames*NIYAH_AUDIO_HOP_SAMPLES,window,frame,sizeof(frame)/sizeof(*frame));
        if (status != NIYAH_OK) goto cleanup;
        status = fft_apply(&fft, frame, spectrum);
        if (status != NIYAH_OK) goto cleanup;
        status = niyah_power_spectrum_checked(spectrum, NIYAH_AUDIO_NFFT, power, NIYAH_AUDIO_FFT_BINS);
        if (status != NIYAH_OK) goto cleanup;
        status = mel_apply(&bank, power, features+i, frames);
        if (status != NIYAH_OK) goto cleanup;
    }
    status = normalize_powers(features, features, frames*bands);
    if (status == NIYAH_OK) {
        *out = features;
        features = NULL;
    }
cleanup:
    free(features);
    mel_release(&bank);
    fft_release(&fft);
    return status;
}

typedef struct {
    niyah_wave_t *wave;
    float samples[2048], previous;
    size_t start, length;
} WaveCursor;

NiyahStatus niyah_audio_features(const float *mono, size_t count, const float *window,
                                 float **out)
{
    return audio_features(mono,count,window,NIYAH_AUDIO_MAX_FRAMES,NIYAH_AUDIO_NUM_MEL_BINS,out);
}

static NiyahStatus wave_sample(WaveCursor *cursor, size_t index, float *sample)
{
    if (!cursor || !cursor->wave || !sample || index >= cursor->wave->sample_count)
        return NIYAH_ERR_INVALID_ARGUMENT;
    while (index >= cursor->start + cursor->length) {
        if (cursor->length) cursor->previous = cursor->samples[cursor->length-1];
        cursor->start += cursor->length;
        int got = niyah_wave_read(cursor->wave, cursor->samples, sizeof(cursor->samples)/sizeof(float));
        if (got <= 0) return NIYAH_ERR_IO;
        cursor->length = (size_t)got;
    }
    /* Upsampling can reuse the pair straddling two successive file blocks. */
    if (index < cursor->start && cursor->start-index != 1) return NIYAH_ERR_INVALID_ARGUMENT;
    *sample = index < cursor->start ? cursor->previous : cursor->samples[index-cursor->start];
    return NIYAH_OK;
}

static NiyahStatus read_clip(niyah_wave_t *wave, size_t full, float *clip, size_t count)
{
    if (!wave || !clip || !full || !count || count > full || count > INT_MAX)
        return NIYAH_ERR_INVALID_ARGUMENT;
    if (full == wave->sample_count)
        return niyah_wave_read(wave,clip,count) == (int)count ? NIYAH_OK : NIYAH_ERR_IO;
    WaveCursor cursor = {0};
    cursor.wave = wave;
    double scale = (double)wave->sample_count/(double)full;
    for (size_t i = 0; i < count; ++i) {
        LinearPair pair = resample_pair(i, wave->sample_count, scale);
        float left, right;
        NiyahStatus status = wave_sample(&cursor, pair.left, &left);
        if (status == NIYAH_OK) status = wave_sample(&cursor, pair.right, &right);
        if (status != NIYAH_OK) return status;
        clip[i] = interpolate_pair(left, right, pair.fraction);
    }
    return NIYAH_OK;
}

NiyahStatus niyah_wave_transcription_features(niyah_wave_t *wave, size_t bands, niyah_asr_mel_t *out)
{
    size_t count = 0;
    float *pcm = NULL, *features = NULL;
    uint8_t *activity = NULL;
    NiyahStatus status = NIYAH_OK;
    if (!out) return NIYAH_ERR_INVALID_ARGUMENT;
    *out = (niyah_asr_mel_t){0};
    if (!wave || !wave->stream || !wave->hann_window || !wave->sample_rate || wave->read_failed ||
        wave->remaining != wave->sample_count || (bands != 80 && bands != 128))
        return NIYAH_ERR_INVALID_ARGUMENT;
    if (wave->sample_count) {
        status = niyah_resample_count(wave->sample_count,wave->sample_rate,NIYAH_AUDIO_SAMPLE_RATE,&count);
        if (status != NIYAH_OK) return status;
    }
    if (count > INT_MAX || count > SIZE_MAX/sizeof(float)) return NIYAH_ERR_OVERFLOW;
    size_t valid_frames = count / NIYAH_AUDIO_HOP_SAMPLES + (count % NIYAH_AUDIO_HOP_SAMPLES != 0);
    size_t frames = valid_frames + NIYAH_AUDIO_MAX_FRAMES;
    /* The local inference API uses signed ints for both mel element count
     * and duration in milliseconds. Keep room for its final encoder window. */
    if (frames > (size_t)INT_MAX/bands || frames > SIZE_MAX/NIYAH_AUDIO_HOP_SAMPLES ||
        valid_frames > INT_MAX/10) return NIYAH_ERR_OVERFLOW;
    if (count) {
        pcm = malloc(count*sizeof(*pcm));
        if (!pcm) return NIYAH_ERR_OUT_OF_MEMORY;
        status = read_clip(wave,count,pcm,count);
        if (status != NIYAH_OK) goto done;
    }
    size_t i = 0;
    while (i < count && pcm[i] == 0.0f) ++i;
    if (i != count) {
        activity = calloc(valid_frames,sizeof(*activity));
        if (!activity) { status = NIYAH_ERR_OUT_OF_MEMORY; goto done; }
        for (; i < count; ++i)
            if (pcm[i] != 0.0f) activity[i/NIYAH_AUDIO_HOP_SAMPLES] = 1;
        status = audio_features(pcm,count,wave->hann_window,frames,bands,&features);
    }
    if (status == NIYAH_OK) *out = (niyah_asr_mel_t){features,frames,count,activity};
    else free(activity);
done:
    free(pcm);
    return status;
}

int niyah_asr_active_span(const niyah_asr_mel_t *mel, int64_t *start, int64_t *end)
{
    if (!mel || !mel->active_frames || !start || !end) return 0;
    int64_t ticks = (int64_t)(mel->valid_samples/NIYAH_AUDIO_HOP_SAMPLES) +
                    (mel->valid_samples%NIYAH_AUDIO_HOP_SAMPLES != 0);
    int64_t left = *start < 0 ? 0 : *start, right = *end > ticks ? ticks : *end;
    while (left < right && !mel->active_frames[left]) ++left;
    while (left < right && !mel->active_frames[right-1]) --right;
    if (left >= right) return 0;
    *start = left;
    *end = right;
    return 1;
}

NiyahStatus niyah_wave_features(niyah_wave_t *wave, float **features, size_t *valid_samples)
{
    float *clip = NULL;
    size_t full = 0, count = 0;
    if (!features || !valid_samples) return NIYAH_ERR_INVALID_ARGUMENT;
    *features = NULL;
    *valid_samples = 0;
    if (!wave || !wave->stream || !wave->hann_window || !wave->sample_rate ||
        wave->read_failed || wave->remaining != wave->sample_count) return NIYAH_ERR_INVALID_ARGUMENT;
    NiyahStatus status = NIYAH_OK;
    if (wave->sample_count) {
        status = niyah_resample_count(wave->sample_count,wave->sample_rate,NIYAH_AUDIO_SAMPLE_RATE,&full);
        if (status != NIYAH_OK) goto done;
        count = full < NIYAH_AUDIO_MAX_SAMPLES ? full : NIYAH_AUDIO_MAX_SAMPLES;
        clip = malloc(count*sizeof(*clip));
        if (!clip) { status = NIYAH_ERR_OUT_OF_MEMORY; goto done; }
        status = read_clip(wave, full, clip, count);
        if (status != NIYAH_OK) goto done;
    }
    status = niyah_audio_features(clip, count, wave->hann_window, features);
    if (status == NIYAH_OK) *valid_samples = count;
done:
    free(clip);
    return status;
}
