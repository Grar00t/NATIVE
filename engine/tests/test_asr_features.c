/* SPDX-License-Identifier: MIT */
#include "niyah/audio.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int check_grid(uint32_t rate, uint32_t count, uint32_t first_signal, size_t bands)
{
    niyah_wave_t wave = {0};
    niyah_asr_mel_t mel = {0};
    int ok = 0;
    wave.stream = tmpfile();
    wave.hann_window = niyah_hann_window(NIYAH_AUDIO_WINDOW_SAMPLES);
    wave.sample_count = wave.remaining = count;
    wave.sample_rate = rate;
    if (!wave.stream || !wave.hann_window) goto done;
    for (uint32_t i = 0; i < count; ++i) {
        int value = i < first_signal ? 0 : ((i & 15U) < 8 ? 20000 : -20000);
        uint16_t bits = (uint16_t)value;
        if (fputc(bits & 255,wave.stream) == EOF || fputc(bits >> 8,wave.stream) == EOF) goto done;
    }
    if (fseek(wave.stream,0,SEEK_SET)) goto done;
    if (niyah_wave_transcription_features(&wave,bands,&mel) != NIYAH_OK) goto done;
    size_t samples = 0;
    if (count && niyah_resample_count(count,rate,16000,&samples) != NIYAH_OK) goto done;
    if (mel.valid_samples != samples || mel.frames != (samples+159)/160+3000) goto done;
    if (count == first_signal) { ok = !mel.data && !mel.active_frames; goto done; }
    if (!mel.data || !mel.active_frames) goto done;
    size_t onset = (size_t)first_signal*100/rate;
    int64_t silent_start = -100, silent_end = (int64_t)onset-1;
    if (niyah_asr_active_span(&mel,&silent_start,&silent_end)) goto done;
    int64_t start = 0, end = INT64_MAX;
    if (!niyah_asr_active_span(&mel,&start,&end) || start < (int64_t)onset-1 ||
        start > (int64_t)onset || end != (int64_t)((samples+159)/160)) goto done;
    float peak = -INFINITY;
    for (size_t b = 0; b < bands; ++b) {
        const float *row = mel.data+b*mel.frames;
        if (!isfinite(row[mel.frames-1]) || row[0] != row[mel.frames-1]) goto done;
        if (row[onset+2] > peak) peak = row[onset+2];
    }
    ok = peak > mel.data[mel.frames-1]+0.5f;
done:
    if (wave.stream) fclose(wave.stream);
    free(wave.hann_window);
    free(mel.data);
    free(mel.active_frames);
    return ok;
}

int main(void)
{
    return check_grid(16000,0,0,80) && check_grid(16000,16000,16000,128) &&
           check_grid(8000,240800,240000,128) && check_grid(16000,16000,8000,80)
           ? EXIT_SUCCESS : EXIT_FAILURE;
}
