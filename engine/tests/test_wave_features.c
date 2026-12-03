/* SPDX-License-Identifier: MIT */
#include "niyah/audio.h"
#include <stdlib.h>
#include <string.h>

static int check_stream(uint32_t rate, uint32_t source_count)
{
    niyah_wave_t wave = {0};
    float *source = NULL, *resampled = NULL, *expected = NULL, *actual = NULL;
    size_t full = 0, used = 0;
    int rc = EXIT_FAILURE;
    wave.stream = tmpfile();
    wave.hann_window = niyah_hann_window(NIYAH_AUDIO_WINDOW_SAMPLES);
    wave.sample_rate = rate;
    wave.sample_count = wave.remaining = source_count;
    source = malloc((size_t)source_count * sizeof(*source));
    if (!wave.stream || !wave.hann_window || !source) goto done;
    for (uint32_t i = 0; i < source_count; ++i) {
        uint32_t bits = (i*701U+1151U) & 65535U;
        source[i] = (float)(bits >= 32768U ? (int)bits-65536 : (int)bits)/32768.0f;
        if (fputc((int)(bits & 255U),wave.stream)==EOF || fputc((int)(bits>>8),wave.stream)==EOF) goto done;
    }
    if (fseek(wave.stream,0,SEEK_SET) || niyah_resample_count(source_count,rate,16000,&full)!=NIYAH_OK) goto done;
    resampled = niyah_resample_linear(source,rate,16000,source_count);
    if (!resampled || niyah_audio_features(resampled,full,wave.hann_window,&expected)!=NIYAH_OK) goto done;
    if (niyah_wave_features(&wave,&actual,&used)!=NIYAH_OK ||
        used != (full < NIYAH_AUDIO_MAX_SAMPLES ? full : NIYAH_AUDIO_MAX_SAMPLES) ||
        memcmp(expected,actual,(size_t)128*3000*sizeof(float))) goto done;
    rc = EXIT_SUCCESS;
done:
    if (wave.stream) fclose(wave.stream);
    free(wave.hann_window);
    free(source);
    free(resampled);
    free(expected);
    free(actual);
    return rc;
}

int main(void)
{
    return check_stream(44100,44149) || check_stream(8000,240019) || check_stream(16000,3203);
}
