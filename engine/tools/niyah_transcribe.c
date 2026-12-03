/* SPDX-License-Identifier: MIT */
#include "niyah_transcribe.h"
#include "niyah/audio.h"
#include "niyah/audio_config.h"
#include <whisper.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *audio, *model, *language, *device, *format;
} AsrOptions;

static int parse_asr(int argc, char **argv, AsrOptions *o)
{
    if ((argc - 2) % 2) return 0;
    for (int i = 2; i < argc; i += 2) {
        const char *k = argv[i], *v = argv[i+1];
        if (!v || !*v) return 0;
        if (!strcmp(k,"--audio") && !o->audio) o->audio = v;
        else if (!strcmp(k,"--model") && !o->model) o->model = v;
        else if (!strcmp(k,"--language") && !o->language) o->language = v;
        else if (!strcmp(k,"--device") && !o->device) o->device = v;
        else if (!strcmp(k,"--format") && !o->format) o->format = v;
        else return 0;
    }
    if (!o->language) o->language = "auto";
    if (!o->device) o->device = "auto";
    if (!o->format) o->format = "text";
    return o->audio && o->model && (!strcmp(o->device,"cpu") || !strcmp(o->device,"auto")) &&
           (!strcmp(o->format,"text") || !strcmp(o->format,"srt")) &&
           (!strcmp(o->language,"auto") || whisper_lang_id(o->language) >= 0);
}

static int print_time(int64_t ms)
{
    return printf("%02" PRId64 ":%02" PRId64 ":%02" PRId64 ",%03" PRId64,
                  ms/3600000,ms/60000%60,ms/1000%60,ms%1000) >= 0;
}

static int64_t segment_time(int64_t tick, int64_t limit_ms)
{
    if (tick <= 0) return 0;
    return tick > limit_ms/10 ? limit_ms : tick*10;
}

static int write_segments(struct whisper_context *ctx, int srt, const niyah_asr_mel_t *mel)
{
    int written = 0;
    int64_t limit = (int64_t)mel->valid_samples*1000/NIYAH_AUDIO_SAMPLE_RATE;
    int n = whisper_full_n_segments(ctx);
    for (int i = 0; i < n; ++i) {
        const char *text = whisper_full_get_segment_text(ctx,i);
        if (!text) return -1;
        text += strspn(text," \t\r\n");
        if (!*text) continue;
        int64_t start = whisper_full_get_segment_t0(ctx,i), end = whisper_full_get_segment_t1(ctx,i);
        if (!niyah_asr_active_span(mel,&start,&end)) continue;
        if (srt) {
            int64_t t0 = segment_time(start,limit);
            int64_t t1 = segment_time(end,limit);
            if (t1 <= t0) continue;
            if (printf("%d\n",written+1) < 0 || !print_time(t0) || fputs(" --> ",stdout) == EOF ||
                !print_time(t1) || putchar('\n') == EOF) return -1;
        }
        if (puts(text) == EOF || (srt && putchar('\n') == EOF)) return -1;
        ++written;
    }
    return fflush(stdout) == EOF ? -1 : written;
}

static int transcribe_mel(struct whisper_context *ctx, const AsrOptions *o, niyah_asr_mel_t *mel)
{
    if (!mel->data) {
        fprintf(stderr,"asr=whisper.cpp source=pcm16 samples=%zu exact_silence=1 segments=0\n",mel->valid_samples);
        return 0;
    }
    struct whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    size_t ticks = (mel->valid_samples + NIYAH_AUDIO_HOP_SAMPLES-1)/NIYAH_AUDIO_HOP_SAMPLES;
    if (ticks < 10) { fputs("error_stage=audio_shorter_than_100ms\n",stderr); return 1; }
    p.language = !whisper_is_multilingual(ctx) ? "en" : o->language;
    p.duration_ms = (int)(ticks*10);
    p.translate = false;
    p.print_progress = p.print_realtime = p.print_timestamps = p.print_special = false;
    int rc = whisper_set_mel(ctx,mel->data,(int)mel->frames,whisper_model_n_mels(ctx));
    free(mel->data);
    mel->data = NULL;
    if (rc != 0) { fputs("error_stage=set_native_mel\n",stderr); return 1; }
    if (whisper_full(ctx,p,NULL,0) != 0) { fputs("error_stage=speech_decode\n",stderr); return 1; }
    int segments = write_segments(ctx,!strcmp(o->format,"srt"),mel);
    if (segments < 0) { fputs("error_stage=write_transcript\n",stderr); return 1; }
    fprintf(stderr,"asr=whisper.cpp samples=%zu mel_bands=%d segments=%d language=%s\n",
            mel->valid_samples,whisper_model_n_mels(ctx),segments,
            !strcmp(p.language,"auto") ? whisper_lang_str(whisper_full_lang_id(ctx)) : p.language);
    return 0;
}

int niyah_transcribe_command(int argc, char **argv)
{
    AsrOptions o = {0};
    if (!parse_asr(argc,argv,&o)) {
        fputs("Usage: niyah transcribe --audio FILE.wav --model GGML "
              "[--language auto|CODE] [--device auto|cpu] [--format text|srt]\n",stderr);
        return 2;
    }
    niyah_wave_t *wave = NULL;
    NiyahStatus status = niyah_wave_open_ex(o.audio,&wave);
    if (status != NIYAH_OK) { fprintf(stderr,"error_stage=wave_read status=%d\n",(int)status); return 1; }
    struct whisper_context_params p = whisper_context_default_params();
    p.use_gpu = !strcmp(o.device,"auto");
    struct whisper_context *ctx = whisper_init_from_file_with_params(o.model,p);
    int rc = 1;
    niyah_asr_mel_t mel = {0};
    if (!ctx) { fputs("error_stage=speech_model_load\n",stderr); goto done; }
    if (!whisper_is_multilingual(ctx) && strcmp(o.language,"auto") && whisper_lang_id(o.language) != whisper_lang_id("en")) {
        fputs("error_stage=unsupported_model_language\n",stderr);
        goto done;
    }
    status = niyah_wave_transcription_features(wave,(size_t)whisper_model_n_mels(ctx),&mel);
    if (status != NIYAH_OK) { fprintf(stderr,"error_stage=native_mel status=%d\n",(int)status); goto done; }
    rc = transcribe_mel(ctx,&o,&mel);
done:
    free(mel.data);
    free(mel.active_frames);
    if (ctx) whisper_free(ctx);
    niyah_wave_close(wave);
    return rc;
}
