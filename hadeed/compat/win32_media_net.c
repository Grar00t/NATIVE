/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
/* Original MIT-clean Win32 media & networking DLL exports:
 *   msimg32.dll  (AlphaBlend, TransparentBlt)
 *   winmm.dll    (waveOut*, timeGetTime)
 *   ws2_32.dll   (WSA*, socket, connect, send, recv, closesocket, select, getaddrinfo)
 *   winhttp.dll  (WinHttpOpen/Connect/OpenRequest/Send/Receive/Query/Read/Close)
 *
 * Every I/O path dispatches strictly through win32_platform_hooks_t to the real
 * kernel audio ring, TCP/DNS/HTTP stack, and framebuffer hooks. When a host hook
 * is absent, calls fail cleanly with the matching Win32/WSA error code. */
#include "win32_internal.h"
#include "user32_internal.h"

/* ---- Shared small helpers ---- */

static uint32_t mn_parse_ipv4(const char *s, int *ok)
{
    uint32_t parts[4] = {0U, 0U, 0U, 0U};
    int idx = 0;
    if (s == NULL || s[0] == '\0') {
        if (ok) *ok = 0;
        return 0U;
    }
    while (*s != '\0' && idx < 4) {
        if (*s < '0' || *s > '9') {
            if (ok) *ok = 0;
            return 0U;
        }
        uint32_t v = 0U;
        while (*s >= '0' && *s <= '9') {
            v = v * 10U + (uint32_t)(*s - '0');
            if (v > 255U) {
                if (ok) *ok = 0;
                return 0U;
            }
            ++s;
        }
        parts[idx++] = v;
        if (idx < 4) {
            if (*s != '.') {
                if (ok) *ok = 0;
                return 0U;
            }
            ++s;
        }
    }
    if (idx != 4 || *s != '\0') {
        if (ok) *ok = 0;
        return 0U;
    }
    if (ok) *ok = 1;
    return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
}

static size_t mn_append_u32(char *dst, size_t cap, size_t pos, uint32_t v)
{
    char rev[12];
    size_t n = 0U;
    if (v == 0U) rev[n++] = '0';
    while (v > 0U && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    while (n > 0U && pos + 1U < cap) dst[pos++] = rev[--n];
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

static uint32_t mn_bswap32(uint32_t v)
{
    return ((v & 0x000000FFU) << 24) |
           ((v & 0x0000FF00U) << 8)  |
           ((v & 0x00FF0000U) >> 8)  |
           ((v & 0xFF000000U) >> 24);
}

static uint16_t mn_bswap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

/* ---- msimg32.dll ---- */

static uint32_t mn_blend_over(uint32_t dst_bgra, uint32_t src_bgra, uint32_t src_alpha, int use_src_a)
{
    uint32_t sa = use_src_a ? (((src_bgra >> 24) * src_alpha + 127U) / 255U) : src_alpha;
    if (sa == 0U) return dst_bgra;
    if (sa >= 255U) return (src_bgra & 0x00FFFFFFU) | 0xFF000000U;
    const uint32_t inv = 255U - sa;
    const uint32_t sr = (src_bgra >> 16) & 0xFFU;
    const uint32_t sg = (src_bgra >> 8) & 0xFFU;
    const uint32_t sb = src_bgra & 0xFFU;
    const uint32_t dr = (dst_bgra >> 16) & 0xFFU;
    const uint32_t dg = (dst_bgra >> 8) & 0xFFU;
    const uint32_t db = dst_bgra & 0xFFU;
    const uint32_t r = (sr * sa + dr * inv + 127U) / 255U;
    const uint32_t g = (sg * sa + dg * inv + 127U) / 255U;
    const uint32_t b = (sb * sa + db * inv + 127U) / 255U;
    return 0xFF000000U | (r << 16) | (g << 8) | b;
}

static uint64_t mn_AlphaBlend(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const int dx = (int)(int32_t)args[1];
    const int dy = (int)(int32_t)args[2];
    const int dw = (int)(int32_t)args[3];
    const int dh = (int)(int32_t)args[4];
    const int sx = (int)(int32_t)args[6];
    const int sy = (int)(int32_t)args[7];
    const int sw = (int)(int32_t)args[8];
    const int sh = (int)(int32_t)args[9];
    const uint32_t bf = (uint32_t)args[10];
    const uint32_t src_alpha = (bf >> 16) & 0xFFU;
    const uint32_t alpha_fmt = (bf >> 24) & 0xFFU;

    if (rt == NULL || rt->hooks == NULL || rt->hooks->fb_read_row == NULL ||
        rt->hooks->fb_blit_pixels == NULL || rt->pool == NULL ||
        dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    const size_t mark = mem_pool_mark(rt->pool);
    void *s_mem = NULL, *d_mem = NULL;
    if (mem_pool_alloc(rt->pool, (size_t)sw * 4U, 4U, &s_mem) != ERR_OK ||
        mem_pool_alloc(rt->pool, (size_t)dw * 4U, 4U, &d_mem) != ERR_OK) {
        (void)mem_pool_rollback(rt->pool, mark);
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return WIN32_FALSE;
    }
    uint32_t *srow = (uint32_t *)s_mem;
    uint32_t *drow = (uint32_t *)d_mem;
    const int use_src_a = (alpha_fmt & 0x01U) != 0U;

    for (int y = 0; y < dh; ++y) {
        const int src_y = sy + (int)(((int64_t)y * sh) / dh);
        rt->hooks->fb_read_row(rt->hooks->ctx, sx, src_y, sw, srow);
        rt->hooks->fb_read_row(rt->hooks->ctx, dx, dy + y, dw, drow);
        for (int x = 0; x < dw; ++x) {
            const int src_x = (int)(((int64_t)x * sw) / dw);
            drow[x] = mn_blend_over(drow[x], srow[src_x], src_alpha, use_src_a);
        }
        rt->hooks->fb_blit_pixels(rt->hooks->ctx, dx, dy + y, dw, 1, drow, 0, 0, dw, 1);
    }
    (void)mem_pool_rollback(rt->pool, mark);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t mn_TransparentBlt(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const int dx = (int)(int32_t)args[1];
    const int dy = (int)(int32_t)args[2];
    const int dw = (int)(int32_t)args[3];
    const int dh = (int)(int32_t)args[4];
    const int sx = (int)(int32_t)args[6];
    const int sy = (int)(int32_t)args[7];
    const int sw = (int)(int32_t)args[8];
    const int sh = (int)(int32_t)args[9];
    const uint32_t key_rgb = (uint32_t)args[10];
    /* COLORREF is 0x00BBGGRR; convert to 0x00RRGGBB for comparison. */
    const uint32_t key_bgra = ((key_rgb & 0x0000FFU) << 16) |
                              (key_rgb & 0x00FF00U) |
                              ((key_rgb & 0xFF0000U) >> 16);

    if (rt == NULL || rt->hooks == NULL || rt->hooks->fb_read_row == NULL ||
        rt->hooks->fb_blit_pixels == NULL || rt->pool == NULL ||
        dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    const size_t mark = mem_pool_mark(rt->pool);
    void *s_mem = NULL, *d_mem = NULL;
    if (mem_pool_alloc(rt->pool, (size_t)sw * 4U, 4U, &s_mem) != ERR_OK ||
        mem_pool_alloc(rt->pool, (size_t)dw * 4U, 4U, &d_mem) != ERR_OK) {
        (void)mem_pool_rollback(rt->pool, mark);
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return WIN32_FALSE;
    }
    uint32_t *srow = (uint32_t *)s_mem;
    uint32_t *drow = (uint32_t *)d_mem;
    for (int y = 0; y < dh; ++y) {
        const int src_y = sy + (int)(((int64_t)y * sh) / dh);
        rt->hooks->fb_read_row(rt->hooks->ctx, sx, src_y, sw, srow);
        rt->hooks->fb_read_row(rt->hooks->ctx, dx, dy + y, dw, drow);
        for (int x = 0; x < dw; ++x) {
            const int src_x = (int)(((int64_t)x * sw) / dw);
            const uint32_t p = srow[src_x];
            if ((p & 0x00FFFFFFU) != key_bgra) {
                drow[x] = p | 0xFF000000U;
            }
        }
        rt->hooks->fb_blit_pixels(rt->hooks->ctx, dx, dy + y, dw, 1, drow, 0, 0, dw, 1);
    }
    (void)mem_pool_rollback(rt->pool, mark);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

/* ---- winmm.dll ---- */

#define MN_WAVEOUT_SLOTS      4U
#define MN_WAVEOUT_HANDLE_TAG 0x5741564500000000ULL
#define MN_MMSYSERR_NOERROR   0ULL
#define MN_MMSYSERR_BADDEVICE 2ULL
#define MN_MMSYSERR_INVALHDR  3ULL
#define MN_MMSYSERR_INVALHAND 5ULL
#define MN_MMSYSERR_INVALPARM 11ULL
#define MN_MMSYSERR_NOTSUPP   8ULL
#define MN_WHDR_DONE          0x01U
#define MN_WHDR_PREPARED      0x02U

typedef struct {
    int      open;
    uint16_t channels;
    uint32_t sample_rate;
    uint16_t bits;
    uint32_t native_obj_id;
} mn_waveout_t;

typedef struct {
    uint64_t lpData;
    uint32_t dwBufferLength;
    uint32_t dwBytesRecorded;
    uint64_t dwUser;
    uint32_t dwFlags;
    uint32_t dwLoops;
    uint64_t lpNext;
    uint64_t reserved;
} mn_wavehdr_t;

typedef struct {
    uint16_t wFormatTag;
    uint16_t nChannels;
    uint32_t nSamplesPerSec;
    uint32_t nAvgBytesPerSec;
    uint16_t nBlockAlign;
    uint16_t wBitsPerSample;
    uint16_t cbSize;
} mn_waveformatex_t;

static mn_waveout_t g_waveouts[MN_WAVEOUT_SLOTS];

static uint64_t mn_waveOutGetNumDevs(const uint64_t *args)
{
    (void)args;
    const win32_runtime_t *rt = win32_runtime_active();
    return (rt != NULL && rt->hooks != NULL && rt->hooks->audio_write != NULL) ? 1ULL : 0ULL;
}

static uint64_t mn_waveOutGetDevCapsA(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    uint8_t *caps = (uint8_t *)(uintptr_t)args[1];
    const uint32_t size = (uint32_t)args[2];
    if (rt == NULL || rt->hooks == NULL || rt->hooks->audio_write == NULL) return MN_MMSYSERR_BADDEVICE;
    if (caps == NULL || size < 52U) return MN_MMSYSERR_INVALPARM;
    memset(caps, 0, size);
    /* wMid=1, wPid=1, vDriverVersion=0x0100, szPname at +8 */
    caps[0] = 1U;
    caps[2] = 1U;
    caps[5] = 1U;
    w32_strlcpy((char *)(caps + 8U), "Hadeed Audio", 32U);
    const uint32_t fmts = 0x00000FFFU; /* 11/22/44.1 kHz PCM */
    memcpy(caps + 40U, &fmts, 4U);
    caps[44] = 2U; /* wChannels = stereo */
    const uint32_t support = 0x0004U; /* WAVECAPS_VOLUME */
    memcpy(caps + 48U, &support, 4U);
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_waveOutGetDevCapsW(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    uint8_t *caps = (uint8_t *)(uintptr_t)args[1];
    const uint32_t size = (uint32_t)args[2];
    if (rt == NULL || rt->hooks == NULL || rt->hooks->audio_write == NULL) return MN_MMSYSERR_BADDEVICE;
    if (caps == NULL || size < 84U) return MN_MMSYSERR_INVALPARM;
    memset(caps, 0, size);
    caps[0] = 1U;
    caps[2] = 1U;
    caps[5] = 1U;
    static const char pname[] = "Hadeed Audio";
    for (size_t i = 0U; pname[i] != '\0'; ++i) {
        const uint16_t ch = (uint16_t)(uint8_t)pname[i];
        memcpy(caps + 8U + i * 2U, &ch, 2U);
    }
    const uint32_t fmts = 0x00000FFFU;
    memcpy(caps + 72U, &fmts, 4U);
    caps[76] = 2U;
    const uint32_t support = 0x0004U;
    memcpy(caps + 80U, &support, 4U);
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_waveOutOpen(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    uint64_t *out_h = (uint64_t *)(uintptr_t)args[0];
    const mn_waveformatex_t *fmt = (const mn_waveformatex_t *)(uintptr_t)args[2];
    if (rt == NULL || rt->hooks == NULL || rt->hooks->audio_write == NULL) return MN_MMSYSERR_BADDEVICE;
    if (out_h == NULL || fmt == NULL || fmt->wFormatTag != 1U ||
        (fmt->nChannels != 1U && fmt->nChannels != 2U) ||
        fmt->wBitsPerSample != 16U || fmt->nSamplesPerSec == 0U)
        return MN_MMSYSERR_INVALPARM;
    uint32_t slot = 0U;
    while (slot < MN_WAVEOUT_SLOTS && g_waveouts[slot].open) ++slot;
    if (slot >= MN_WAVEOUT_SLOTS) return MN_MMSYSERR_BADDEVICE;
    g_waveouts[slot].open = 1;
    g_waveouts[slot].channels = fmt->nChannels;
    g_waveouts[slot].sample_rate = fmt->nSamplesPerSec;
    g_waveouts[slot].bits = fmt->wBitsPerSample;
    g_waveouts[slot].native_obj_id = (rt->hooks->obj_open != NULL)
        ? rt->hooks->obj_open(rt->hooks->ctx, WIN32_OBJ_DEVICE, "waveout", (uint64_t)slot)
        : 0U;
    *out_h = MN_WAVEOUT_HANDLE_TAG | (uint64_t)slot;
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_waveOutPrepareHeader(const uint64_t *args)
{
    const uint64_t h = args[0];
    const uint64_t slot = h & 0xFFFFULL;
    mn_wavehdr_t *hdr = (mn_wavehdr_t *)(uintptr_t)args[1];
    if ((h & ~0xFFFFULL) != MN_WAVEOUT_HANDLE_TAG || slot >= MN_WAVEOUT_SLOTS || !g_waveouts[slot].open)
        return MN_MMSYSERR_INVALHAND;
    if (hdr == NULL || hdr->lpData == 0ULL || args[2] < sizeof(*hdr)) return MN_MMSYSERR_INVALPARM;
    hdr->dwFlags |= MN_WHDR_PREPARED;
    hdr->dwFlags &= ~MN_WHDR_DONE;
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_waveOutUnprepareHeader(const uint64_t *args)
{
    const uint64_t h = args[0];
    const uint64_t slot = h & 0xFFFFULL;
    mn_wavehdr_t *hdr = (mn_wavehdr_t *)(uintptr_t)args[1];
    if ((h & ~0xFFFFULL) != MN_WAVEOUT_HANDLE_TAG || slot >= MN_WAVEOUT_SLOTS || !g_waveouts[slot].open)
        return MN_MMSYSERR_INVALHAND;
    if (hdr == NULL || args[2] < sizeof(*hdr)) return MN_MMSYSERR_INVALPARM;
    hdr->dwFlags &= ~MN_WHDR_PREPARED;
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_waveOutWrite(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    const uint64_t h = args[0];
    const uint64_t slot = h & 0xFFFFULL;
    mn_wavehdr_t *hdr = (mn_wavehdr_t *)(uintptr_t)args[1];
    if ((h & ~0xFFFFULL) != MN_WAVEOUT_HANDLE_TAG || slot >= MN_WAVEOUT_SLOTS || !g_waveouts[slot].open)
        return MN_MMSYSERR_INVALHAND;
    if (hdr == NULL || hdr->lpData == 0ULL || (hdr->dwFlags & MN_WHDR_PREPARED) == 0U)
        return MN_MMSYSERR_INVALHDR;
    if (rt == NULL || rt->hooks == NULL || rt->hooks->audio_write == NULL)
        return MN_MMSYSERR_NOTSUPP;
    const mn_waveout_t *wo = &g_waveouts[slot];
    const int16_t *src = (const int16_t *)(uintptr_t)hdr->lpData;
    const uint32_t frame_bytes = (uint32_t)wo->channels * 2U;
    uint32_t frames = hdr->dwBufferLength / frame_bytes;
    if (wo->channels == 2U) {
        uint32_t written = 0U;
        (void)rt->hooks->audio_write(rt->hooks->ctx, src, frames, &written);
    } else {
        /* Expand mono 16-bit PCM to stereo interleaved chunks. */
        int16_t stereo[256U * 2U];
        uint32_t pos = 0U;
        while (pos < frames) {
            uint32_t chunk = frames - pos;
            if (chunk > 256U) chunk = 256U;
            for (uint32_t i = 0U; i < chunk; ++i) {
                stereo[i * 2U] = src[pos + i];
                stereo[i * 2U + 1U] = src[pos + i];
            }
            uint32_t written = 0U;
            if (rt->hooks->audio_write(rt->hooks->ctx, stereo, chunk, &written) != 0U) break;
            pos += chunk;
        }
    }
    hdr->dwFlags |= MN_WHDR_DONE;
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_waveOutReset(const uint64_t *args)
{
    const uint64_t h = args[0];
    const uint64_t slot = h & 0xFFFFULL;
    if ((h & ~0xFFFFULL) != MN_WAVEOUT_HANDLE_TAG || slot >= MN_WAVEOUT_SLOTS || !g_waveouts[slot].open)
        return MN_MMSYSERR_INVALHAND;
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_waveOutClose(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    const uint64_t h = args[0];
    const uint64_t slot = h & 0xFFFFULL;
    if ((h & ~0xFFFFULL) != MN_WAVEOUT_HANDLE_TAG || slot >= MN_WAVEOUT_SLOTS || !g_waveouts[slot].open)
        return MN_MMSYSERR_INVALHAND;
    if (g_waveouts[slot].native_obj_id != 0U && rt != NULL && rt->hooks != NULL && rt->hooks->obj_close != NULL) {
        rt->hooks->obj_close(rt->hooks->ctx, g_waveouts[slot].native_obj_id);
    }
    g_waveouts[slot].native_obj_id = 0U;
    g_waveouts[slot].open = 0;
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_waveOutGetVolume(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    uint32_t *out = (uint32_t *)(uintptr_t)args[1];
    if (out == NULL) return MN_MMSYSERR_INVALPARM;
    if (rt == NULL || rt->hooks == NULL || rt->hooks->audio_get_volume == NULL)
        return MN_MMSYSERR_NOTSUPP;
    const uint32_t pct = rt->hooks->audio_get_volume(rt->hooks->ctx);
    const uint32_t ch = (pct > 100U ? 100U : pct) * 0xFFFFU / 100U;
    *out = (ch << 16) | ch;
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_waveOutSetVolume(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    if (rt == NULL || rt->hooks == NULL || rt->hooks->audio_set_volume == NULL)
        return MN_MMSYSERR_NOTSUPP;
    const uint32_t ch = (uint32_t)(args[1] & 0xFFFFU);
    const uint32_t pct = (ch * 100U + 32767U) / 0xFFFFU;
    rt->hooks->audio_set_volume(rt->hooks->ctx, pct > 100U ? 100U : pct);
    return MN_MMSYSERR_NOERROR;
}

static uint64_t mn_timeGetTime(const uint64_t *args)
{
    (void)args;
    const win32_runtime_t *rt = win32_runtime_active();
    if (rt == NULL || rt->hooks == NULL || rt->hooks->tick_ms == NULL) return 0ULL;
    return rt->hooks->tick_ms(rt->hooks->ctx) & 0xFFFFFFFFULL;
}

static uint32_t mn_rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t mn_rd16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static int mn_eq4(const uint8_t *p, const char *tag)
{
    return p[0] == (uint8_t)tag[0] && p[1] == (uint8_t)tag[1] &&
           p[2] == (uint8_t)tag[2] && p[3] == (uint8_t)tag[3];
}

static uint64_t mn_play_wav_bytes(const win32_runtime_t *rt, const uint8_t *wav, size_t len)
{
    if (rt == NULL || rt->hooks == NULL || rt->hooks->audio_write == NULL) return WIN32_FALSE;
    if (wav == NULL || len < 44U || !mn_eq4(wav, "RIFF") || !mn_eq4(wav + 8U, "WAVE"))
        return WIN32_FALSE;
    uint16_t channels = 0U, bits = 0U;
    const uint8_t *pcm_data = NULL;
    size_t pcm_len = 0U;
    size_t pos = 12U;
    while (pos + 8U <= len) {
        const uint32_t sz = mn_rd32_le(wav + pos + 4U);
        if (pos + 8U + sz > len) break;
        if (mn_eq4(wav + pos, "fmt ") && sz >= 16U) {
            if (mn_rd16_le(wav + pos + 8U) != 1U) return WIN32_FALSE; /* PCM only */
            channels = mn_rd16_le(wav + pos + 10U);
            bits = mn_rd16_le(wav + pos + 22U);
        } else if (mn_eq4(wav + pos, "data")) {
            pcm_data = wav + pos + 8U;
            pcm_len = (size_t)sz;
        }
        pos += 8U + (((size_t)sz + 1U) & ~(size_t)1U);
    }
    if (pcm_data == NULL || pcm_len == 0U || bits != 16U || (channels != 1U && channels != 2U))
        return WIN32_FALSE;
    const int16_t *src = (const int16_t *)(const void *)pcm_data;
    const uint32_t frames = (uint32_t)(pcm_len / ((size_t)channels * 2U));
    if (channels == 2U) {
        uint32_t written = 0U;
        (void)rt->hooks->audio_write(rt->hooks->ctx, src, frames, &written);
    } else {
        int16_t stereo[256U * 2U];
        uint32_t p = 0U;
        while (p < frames) {
            uint32_t chunk = frames - p;
            if (chunk > 256U) chunk = 256U;
            for (uint32_t i = 0U; i < chunk; ++i) {
                stereo[i * 2U] = src[p + i];
                stereo[i * 2U + 1U] = src[p + i];
            }
            uint32_t written = 0U;
            if (rt->hooks->audio_write(rt->hooks->ctx, stereo, chunk, &written) != 0U) break;
            p += chunk;
        }
    }
    return WIN32_TRUE;
}

static uint64_t mn_play_sound_impl(const void *pszSound, uint32_t fdwSound, int is_wide)
{
    const win32_runtime_t *rt = win32_runtime_active();
    if (pszSound == NULL) return WIN32_TRUE; /* stop playback */
    if (rt == NULL || rt->hooks == NULL || rt->hooks->audio_write == NULL) return WIN32_FALSE;
    if ((fdwSound & 0x0004U /* SND_MEMORY */) != 0U) {
        const uint8_t *wav = (const uint8_t *)pszSound;
        if (!mn_eq4(wav, "RIFF")) return WIN32_FALSE;
        const size_t total = (size_t)mn_rd32_le(wav + 4U) + 8U;
        if (total < 44U || total > 16U * 1024U * 1024U) return WIN32_FALSE;
        return mn_play_wav_bytes(rt, wav, total);
    }
    char path[260];
    if (is_wide) (void)u32_text_in((uint64_t)(uintptr_t)pszSound, 1, -1, path, sizeof(path));
    else w32_strlcpy(path, (const char *)pszSound, sizeof(path));
    if (path[0] == '\0' || rt->pool == NULL || rt->hooks->file_read == NULL) return WIN32_FALSE;
    const size_t mark = mem_pool_mark(rt->pool);
    const size_t cap = 512U * 1024U;
    void *mem = NULL;
    if (mem_pool_alloc(rt->pool, cap, 16U, &mem) != ERR_OK) return WIN32_FALSE;
    size_t got = 0U;
    const uint32_t err = rt->hooks->file_read(rt->hooks->ctx, path, (uint8_t *)mem, cap, &got);
    const uint64_t ok = (err == WIN32_ERROR_SUCCESS) ? mn_play_wav_bytes(rt, (const uint8_t *)mem, got) : WIN32_FALSE;
    (void)mem_pool_rollback(rt->pool, mark);
    return ok;
}

static uint64_t mn_PlaySoundA(const uint64_t *args) { return mn_play_sound_impl((const void *)(uintptr_t)args[0], (uint32_t)args[2], 0); }
static uint64_t mn_PlaySoundW(const uint64_t *args) { return mn_play_sound_impl((const void *)(uintptr_t)args[0], (uint32_t)args[2], 1); }

/* ---- ws2_32.dll ---- */

#define MN_SOCK_SLOTS       8U
#define MN_SOCK_BASE        0x100ULL
#define MN_INVALID_SOCKET   0xFFFFFFFFFFFFFFFFULL
#define MN_SOCKET_ERROR     0xFFFFFFFFFFFFFFFFULL
#define MN_WSAEINTR         10004U
#define MN_WSAEINVAL        10022U
#define MN_WSAEMFILE        10024U
#define MN_WSAENOTSOCK      10038U
#define MN_WSAEAFNOSUPPORT  10047U
#define MN_WSAEPROTONOSUPP  10043U
#define MN_WSAENETDOWN      10050U
#define MN_WSAECONNREFUSED  10061U
#define MN_WSAETIMEDOUT     10060U
#define MN_WSAHOST_NOT_FOUND 11001U

typedef struct {
    int      used;
    int      tcp_id;
    int      connected;
    uint32_t native_obj_id;
} mn_sock_t;

typedef struct {
    uint16_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    uint8_t  sin_zero[8];
} mn_sockaddr_in_t;

typedef struct {
    uint32_t ai_flags;
    uint32_t ai_family;
    uint32_t ai_socktype;
    uint32_t ai_protocol;
    uint64_t ai_addrlen;
    uint64_t ai_canonname;
    uint64_t ai_addr;
    uint64_t ai_next;
} mn_addrinfo_t;

typedef struct {
    uint32_t fd_count;
    uint32_t pad;
    uint64_t fd_array[64];
} mn_fd_set_t;

static int g_wsa_started;
static uint32_t g_wsa_err;
static mn_sock_t g_socks[MN_SOCK_SLOTS];
static char g_inet_ntoa_buf[16];
static mn_addrinfo_t g_ai_buf;
static mn_sockaddr_in_t g_ai_sa;
static uint8_t g_hostent_buf[64];
static uint32_t g_hostent_ip;
static uint64_t g_hostent_list[2];

static uint64_t mn_WSAStartup(const uint64_t *args)
{
    uint8_t *wsa = (uint8_t *)(uintptr_t)args[1];
    if (wsa == NULL) {
        g_wsa_err = MN_WSAEINVAL;
        return MN_WSAEINVAL;
    }
    memset(wsa, 0, 16U);
    const uint16_t ver = (uint16_t)args[0];
    memcpy(wsa, &ver, 2U);
    const uint16_t hi = 0x0202U;
    memcpy(wsa + 2U, &hi, 2U);
    g_wsa_started = 1;
    g_wsa_err = 0U;
    return 0ULL;
}

static uint64_t mn_WSACleanup(const uint64_t *args)
{
    (void)args;
    const win32_runtime_t *rt = win32_runtime_active();
    for (uint32_t i = 0U; i < MN_SOCK_SLOTS; ++i) {
        if (g_socks[i].used && g_socks[i].connected &&
            rt != NULL && rt->hooks != NULL && rt->hooks->net_tcp_close != NULL) {
            rt->hooks->net_tcp_close(rt->hooks->ctx, g_socks[i].tcp_id);
        }
        g_socks[i].used = 0;
        g_socks[i].connected = 0;
    }
    g_wsa_started = 0;
    return 0ULL;
}

static uint64_t mn_WSAGetLastError(const uint64_t *args) { (void)args; return (uint64_t)g_wsa_err; }
static uint64_t mn_WSASetLastError(const uint64_t *args) { g_wsa_err = (uint32_t)args[0]; return 0ULL; }
static uint64_t mn_htons(const uint64_t *args) { return (uint64_t)mn_bswap16((uint16_t)args[0]); }
static uint64_t mn_htonl(const uint64_t *args) { return (uint64_t)mn_bswap32((uint32_t)args[0]); }
static uint64_t mn_ntohs(const uint64_t *args) { return (uint64_t)mn_bswap16((uint16_t)args[0]); }
static uint64_t mn_ntohl(const uint64_t *args) { return (uint64_t)mn_bswap32((uint32_t)args[0]); }

static uint64_t mn_inet_addr(const uint64_t *args)
{
    int ok = 0;
    const uint32_t host = mn_parse_ipv4((const char *)(uintptr_t)args[0], &ok);
    return ok ? (uint64_t)mn_bswap32(host) : 0xFFFFFFFFULL;
}

static uint64_t mn_inet_ntoa(const uint64_t *args)
{
    const uint32_t net = (uint32_t)args[0];
    size_t p = 0U;
    for (int i = 0; i < 4; ++i) {
        p = mn_append_u32(g_inet_ntoa_buf, sizeof(g_inet_ntoa_buf), p, (net >> (i * 8)) & 0xFFU);
        if (i < 3 && p + 1U < sizeof(g_inet_ntoa_buf)) g_inet_ntoa_buf[p++] = '.';
    }
    g_inet_ntoa_buf[p] = '\0';
    return (uint64_t)(uintptr_t)g_inet_ntoa_buf;
}

static mn_sock_t *mn_get_sock(uint64_t s)
{
    if (s < MN_SOCK_BASE) return NULL;
    const uint64_t idx = s - MN_SOCK_BASE;
    if (idx >= MN_SOCK_SLOTS || !g_socks[idx].used) return NULL;
    return &g_socks[idx];
}

static uint64_t mn_socket(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    if (!g_wsa_started) { g_wsa_err = MN_WSAENETDOWN; return MN_INVALID_SOCKET; }
    if ((uint32_t)args[0] != 2U /* AF_INET */) { g_wsa_err = MN_WSAEAFNOSUPPORT; return MN_INVALID_SOCKET; }
    if ((uint32_t)args[1] != 1U /* SOCK_STREAM */) { g_wsa_err = MN_WSAEPROTONOSUPP; return MN_INVALID_SOCKET; }
    if (rt == NULL || rt->hooks == NULL || rt->hooks->net_tcp_open == NULL) {
        g_wsa_err = MN_WSAENETDOWN;
        return MN_INVALID_SOCKET;
    }
    for (uint32_t i = 0U; i < MN_SOCK_SLOTS; ++i) {
        if (!g_socks[i].used) {
            g_socks[i].used = 1;
            g_socks[i].tcp_id = -1;
            g_socks[i].connected = 0;
            g_socks[i].native_obj_id = (rt->hooks->obj_open != NULL)
                ? rt->hooks->obj_open(rt->hooks->ctx, WIN32_OBJ_SOCKET, "tcp_socket", (uint64_t)i)
                : 0U;
            g_wsa_err = 0U;
            return MN_SOCK_BASE + i;
        }
    }
    g_wsa_err = MN_WSAEMFILE;
    return MN_INVALID_SOCKET;
}

static uint64_t mn_connect(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    mn_sock_t *s = mn_get_sock(args[0]);
    const mn_sockaddr_in_t *sa = (const mn_sockaddr_in_t *)(uintptr_t)args[1];
    if (s == NULL) { g_wsa_err = MN_WSAENOTSOCK; return MN_SOCKET_ERROR; }
    if (sa == NULL || (uint32_t)args[2] < sizeof(*sa) || sa->sin_family != 2U) {
        g_wsa_err = MN_WSAEINVAL;
        return MN_SOCKET_ERROR;
    }
    if (rt == NULL || rt->hooks == NULL || rt->hooks->net_tcp_open == NULL) {
        g_wsa_err = MN_WSAENETDOWN;
        return MN_SOCKET_ERROR;
    }
    const uint32_t host_ip = mn_bswap32(sa->sin_addr);
    const uint16_t host_port = mn_bswap16(sa->sin_port);
    int tcp_id = -1;
    const uint32_t err = rt->hooks->net_tcp_open(rt->hooks->ctx, host_ip, host_port, &tcp_id);
    if (err != 0U || tcp_id < 0) {
        g_wsa_err = MN_WSAECONNREFUSED;
        return MN_SOCKET_ERROR;
    }
    s->tcp_id = tcp_id;
    s->connected = 1;
    g_wsa_err = 0U;
    return 0ULL;
}

static uint64_t mn_send(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    mn_sock_t *s = mn_get_sock(args[0]);
    if (s == NULL || !s->connected) { g_wsa_err = MN_WSAENOTSOCK; return MN_SOCKET_ERROR; }
    if (rt == NULL || rt->hooks == NULL || rt->hooks->net_tcp_send == NULL) {
        g_wsa_err = MN_WSAENETDOWN;
        return MN_SOCKET_ERROR;
    }
    size_t sent = 0U;
    const uint32_t err = rt->hooks->net_tcp_send(
        rt->hooks->ctx, s->tcp_id, (const uint8_t *)(uintptr_t)args[1], (size_t)(uint32_t)args[2], &sent);
    if (err != 0U) { g_wsa_err = MN_WSAETIMEDOUT; return MN_SOCKET_ERROR; }
    g_wsa_err = 0U;
    return (uint64_t)sent;
}

static uint64_t mn_recv(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    mn_sock_t *s = mn_get_sock(args[0]);
    if (s == NULL || !s->connected) { g_wsa_err = MN_WSAENOTSOCK; return MN_SOCKET_ERROR; }
    if (rt == NULL || rt->hooks == NULL || rt->hooks->net_tcp_recv == NULL) {
        g_wsa_err = MN_WSAENETDOWN;
        return MN_SOCKET_ERROR;
    }
    size_t got = 0U;
    const uint32_t err = rt->hooks->net_tcp_recv(
        rt->hooks->ctx, s->tcp_id, (uint8_t *)(uintptr_t)args[1], (size_t)(uint32_t)args[2], 5000U, &got);
    if (err != 0U) { g_wsa_err = MN_WSAETIMEDOUT; return MN_SOCKET_ERROR; }
    g_wsa_err = 0U;
    return (uint64_t)got;
}

static uint64_t mn_closesocket(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    mn_sock_t *s = mn_get_sock(args[0]);
    if (s == NULL) { g_wsa_err = MN_WSAENOTSOCK; return MN_SOCKET_ERROR; }
    if (s->connected && rt != NULL && rt->hooks != NULL && rt->hooks->net_tcp_close != NULL) {
        rt->hooks->net_tcp_close(rt->hooks->ctx, s->tcp_id);
    }
    if (s->native_obj_id != 0U && rt != NULL && rt->hooks != NULL && rt->hooks->obj_close != NULL) {
        rt->hooks->obj_close(rt->hooks->ctx, s->native_obj_id);
    }
    s->used = 0;
    s->connected = 0;
    s->tcp_id = -1;
    s->native_obj_id = 0U;
    g_wsa_err = 0U;
    return 0ULL;
}

static uint64_t mn_select(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    mn_fd_set_t *rfds = (mn_fd_set_t *)(uintptr_t)args[1];
    mn_fd_set_t *wfds = (mn_fd_set_t *)(uintptr_t)args[2];
    if (rt != NULL && rt->hooks != NULL && rt->hooks->net_poll != NULL) {
        rt->hooks->net_poll(rt->hooks->ctx);
    }
    uint32_t ready = 0U;
    if (rfds != NULL) {
        for (uint32_t i = 0U; i < rfds->fd_count && i < 64U; ++i) {
            if (mn_get_sock(rfds->fd_array[i]) != NULL) ++ready;
        }
    }
    if (wfds != NULL) {
        for (uint32_t i = 0U; i < wfds->fd_count && i < 64U; ++i) {
            if (mn_get_sock(wfds->fd_array[i]) != NULL) ++ready;
        }
    }
    g_wsa_err = 0U;
    return (uint64_t)ready;
}

static uint64_t mn_getaddrinfo(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    const char *node = (const char *)(uintptr_t)args[0];
    const char *service = (const char *)(uintptr_t)args[1];
    uint64_t *out = (uint64_t *)(uintptr_t)args[3];
    if (node == NULL || out == NULL) { g_wsa_err = MN_WSAEINVAL; return MN_WSAEINVAL; }
    *out = 0ULL;
    uint32_t host_ip = 0U;
    int ok = 0;
    host_ip = mn_parse_ipv4(node, &ok);
    if (!ok) {
        if (rt == NULL || rt->hooks == NULL || rt->hooks->net_resolve == NULL ||
            rt->hooks->net_resolve(rt->hooks->ctx, node, &host_ip) != 0U) {
            g_wsa_err = MN_WSAHOST_NOT_FOUND;
            return MN_WSAHOST_NOT_FOUND;
        }
    }
    uint16_t port = 0U;
    if (service != NULL) {
        for (size_t i = 0U; service[i] >= '0' && service[i] <= '9'; ++i)
            port = (uint16_t)(port * 10U + (uint16_t)(service[i] - '0'));
    }
    memset(&g_ai_sa, 0, sizeof(g_ai_sa));
    g_ai_sa.sin_family = 2U;
    g_ai_sa.sin_port = mn_bswap16(port);
    g_ai_sa.sin_addr = mn_bswap32(host_ip);
    memset(&g_ai_buf, 0, sizeof(g_ai_buf));
    g_ai_buf.ai_family = 2U;
    g_ai_buf.ai_socktype = 1U;
    g_ai_buf.ai_protocol = 6U;
    g_ai_buf.ai_addrlen = sizeof(g_ai_sa);
    g_ai_buf.ai_addr = (uint64_t)(uintptr_t)&g_ai_sa;
    *out = (uint64_t)(uintptr_t)&g_ai_buf;
    g_wsa_err = 0U;
    return 0ULL;
}

static uint64_t mn_freeaddrinfo(const uint64_t *args) { (void)args; return 0ULL; }

static uint64_t mn_gethostbyname(const uint64_t *args)
{
    const win32_runtime_t *rt = win32_runtime_active();
    const char *name = (const char *)(uintptr_t)args[0];
    if (name == NULL) { g_wsa_err = MN_WSAEINVAL; return 0ULL; }
    int ok = 0;
    uint32_t host_ip = mn_parse_ipv4(name, &ok);
    if (!ok) {
        if (rt == NULL || rt->hooks == NULL || rt->hooks->net_resolve == NULL ||
            rt->hooks->net_resolve(rt->hooks->ctx, name, &host_ip) != 0U) {
            g_wsa_err = MN_WSAHOST_NOT_FOUND;
            return 0ULL;
        }
    }
    memset(g_hostent_buf, 0, sizeof(g_hostent_buf));
    g_hostent_ip = mn_bswap32(host_ip);
    g_hostent_list[0] = (uint64_t)(uintptr_t)&g_hostent_ip;
    g_hostent_list[1] = 0ULL;
    const uint64_t name_ptr = (uint64_t)(uintptr_t)name;
    const uint16_t af = 2U, len = 4U;
    const uint64_t list_ptr = (uint64_t)(uintptr_t)g_hostent_list;
    memcpy(g_hostent_buf + 0U, &name_ptr, 8U);
    memcpy(g_hostent_buf + 16U, &af, 2U);
    memcpy(g_hostent_buf + 18U, &len, 2U);
    memcpy(g_hostent_buf + 24U, &list_ptr, 8U);
    return (uint64_t)(uintptr_t)g_hostent_buf;
}

/* ---- winhttp.dll ---- */

#define MN_HTTP_SLOTS 8U
#define MN_HTTP_TAG   0x4854545000000000ULL
#define MN_HTTP_BODY_CAP (64U * 1024U)

enum { MN_HTTP_NONE = 0, MN_HTTP_SESSION, MN_HTTP_CONN, MN_HTTP_REQ };

typedef struct {
    int      kind;
    int      is_https;
    char     host[128];
    uint16_t port;
    char     path[256];
    uint8_t *body;
    size_t   body_len;
    size_t   body_pos;
    uint32_t status;
} mn_http_t;

static mn_http_t g_http_handles[MN_HTTP_SLOTS];

static mn_http_t *mn_http_get(uint64_t h)
{
    const uint64_t idx = h & 0xFFFFULL;
    if ((h & ~0xFFFFULL) != MN_HTTP_TAG || idx >= MN_HTTP_SLOTS || g_http_handles[idx].kind == MN_HTTP_NONE)
        return NULL;
    return &g_http_handles[idx];
}

static uint64_t mn_http_alloc(int kind)
{
    for (uint32_t i = 0U; i < MN_HTTP_SLOTS; ++i) {
        if (g_http_handles[i].kind == MN_HTTP_NONE) {
            memset(&g_http_handles[i], 0, sizeof(g_http_handles[i]));
            g_http_handles[i].kind = kind;
            return MN_HTTP_TAG | (uint64_t)i;
        }
    }
    return 0ULL;
}

static uint64_t mn_WinHttpOpen(const uint64_t *args)
{
    (void)args;
    const uint64_t h = mn_http_alloc(MN_HTTP_SESSION);
    win32_set_last_error(win32_runtime_active(), h ? WIN32_ERROR_SUCCESS : WIN32_ERROR_NOT_ENOUGH_MEMORY);
    return h;
}

static uint64_t mn_WinHttpConnect(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (mn_http_get(args[0]) == NULL || args[1] == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    const uint64_t h = mn_http_alloc(MN_HTTP_CONN);
    if (!h) { win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY); return 0ULL; }
    mn_http_t *o = mn_http_get(h);
    (void)u32_text_in(args[1], 1, -1, o->host, sizeof(o->host));
    o->port = (uint16_t)(args[2] ? args[2] : 80U);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return h;
}

static uint64_t mn_WinHttpOpenRequest(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    mn_http_t *conn = mn_http_get(args[0]);
    if (conn == NULL || conn->kind != MN_HTTP_CONN) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    const uint64_t h = mn_http_alloc(MN_HTTP_REQ);
    if (!h) { win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY); return 0ULL; }
    mn_http_t *o = mn_http_get(h);
    w32_strlcpy(o->host, conn->host, sizeof(o->host));
    o->port = conn->port;
    /* WINHTTP_FLAG_SECURE (0x00800000) or port 443 selects BearSSL TLS 1.2. */
    o->is_https = (((uint32_t)args[6] & 0x00800000U) != 0U || conn->port == 443U) ? 1 : 0;
    if (args[2] != 0ULL) (void)u32_text_in(args[2], 1, -1, o->path, sizeof(o->path));
    if (o->path[0] == '\0') w32_strlcpy(o->path, "/", sizeof(o->path));
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return h;
}

static uint64_t mn_WinHttpSendRequest(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    mn_http_t *req = mn_http_get(args[0]);
    if (req == NULL || req->kind != MN_HTTP_REQ) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (rt == NULL || rt->hooks == NULL || rt->pool == NULL ||
        (req->is_https ? (rt->hooks->https_get == NULL) : (rt->hooks->http_get == NULL))) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_FALSE;
    }
    uint32_t ip = 0U;
    int ok = 0;
    ip = mn_parse_ipv4(req->host, &ok);
    if (!ok) {
        if (rt->hooks->net_resolve == NULL ||
            rt->hooks->net_resolve(rt->hooks->ctx, req->host, &ip) != 0U) {
            win32_set_last_error(rt, WIN32_ERROR_FILE_NOT_FOUND);
            return WIN32_FALSE;
        }
    }
    if (req->body == NULL) {
        void *mem = NULL;
        if (mem_pool_alloc(rt->pool, MN_HTTP_BODY_CAP, 16U, &mem) != ERR_OK) {
            win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
            return WIN32_FALSE;
        }
        req->body = (uint8_t *)mem;
    }
    size_t got = 0U;
    uint32_t status = 0U;
    const uint32_t err = req->is_https
        ? rt->hooks->https_get(rt->hooks->ctx, ip, req->port, req->host, req->path,
                               req->body, MN_HTTP_BODY_CAP, &got, &status)
        : rt->hooks->http_get(rt->hooks->ctx, ip, req->port, req->host, req->path,
                              req->body, MN_HTTP_BODY_CAP, &got, &status);
    if (err != 0U) {
        win32_set_last_error(rt, err);
        return WIN32_FALSE;
    }
    req->body_len = got;
    req->body_pos = 0U;
    req->status = status;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t mn_WinHttpReceiveResponse(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    mn_http_t *req = mn_http_get(args[0]);
    if (req == NULL || req->kind != MN_HTTP_REQ) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return req->status != 0U ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t mn_WinHttpQueryDataAvailable(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    mn_http_t *req = mn_http_get(args[0]);
    uint32_t *out = (uint32_t *)(uintptr_t)args[1];
    if (req == NULL || out == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    *out = (uint32_t)(req->body_len - req->body_pos);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t mn_WinHttpReadData(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    mn_http_t *req = mn_http_get(args[0]);
    uint8_t *dst = (uint8_t *)(uintptr_t)args[1];
    const uint32_t cap = (uint32_t)args[2];
    uint32_t *out = (uint32_t *)(uintptr_t)args[3];
    if (req == NULL || dst == NULL || out == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    size_t avail = req->body_len - req->body_pos;
    if (avail > cap) avail = cap;
    if (avail > 0U && req->body != NULL) {
        memcpy(dst, req->body + req->body_pos, avail);
        req->body_pos += avail;
    }
    *out = (uint32_t)avail;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t mn_WinHttpQueryHeaders(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    mn_http_t *req = mn_http_get(args[0]);
    const uint32_t info = (uint32_t)args[1];
    void *buf = (void *)(uintptr_t)args[3];
    uint32_t *len = (uint32_t *)(uintptr_t)args[4];
    if (req == NULL || buf == NULL || len == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    /* WINHTTP_QUERY_STATUS_CODE (19) | WINHTTP_QUERY_FLAG_NUMBER (0x20000000) */
    if ((info & 0xFFFFU) == 19U && (info & 0x20000000U) != 0U && *len >= 4U) {
        memcpy(buf, &req->status, 4U);
        *len = 4U;
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }
    win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
    return WIN32_FALSE;
}

static uint64_t mn_WinHttpCloseHandle(const uint64_t *args)
{
    mn_http_t *o = mn_http_get(args[0]);
    if (o == NULL) {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    o->kind = MN_HTTP_NONE;
    win32_set_last_error(win32_runtime_active(), WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

/* ---- Export table & reset ---- */

/* ---- opengl32.dll (foundational software rasterizer over framebuffer hooks) ---- */

extern uint64_t win32_trampoline_xmm[4];

#define MN_GL_CTX_TAG    0x474C435400000000ULL
#define MN_GL_MAX_VERTS  64U
#define MN_GL_COLOR_BUFFER_BIT 0x00004000U
#define MN_GL_POINTS     0x0000U
#define MN_GL_LINES      0x0001U
#define MN_GL_TRIANGLES  0x0004U
#define MN_GL_QUADS      0x0007U
#define MN_GL_VENDOR     0x1F00U
#define MN_GL_RENDERER   0x1F01U
#define MN_GL_VERSION    0x1F02U
#define MN_GL_VIEWPORT   0x0BA2U

typedef struct {
    int32_t x;
    int32_t y;
    uint32_t color;
} mn_gl_vert_t;

typedef struct {
    int      active;
    uint64_t current_ctx;
    uint64_t current_dc;
    int32_t  vp_x, vp_y, vp_w, vp_h;
    uint32_t clear_color; /* 0x00RRGGBB */
    uint32_t cur_color;   /* 0x00RRGGBB */
    uint32_t matrix_mode;
    uint32_t in_begin;
    uint32_t prim_mode;
    uint32_t vert_count;
    uint32_t last_error;
    mn_gl_vert_t verts[MN_GL_MAX_VERTS];
} mn_gl_state_t;

static mn_gl_state_t g_gl;

/* Pure-integer IEEE-754 float32 -> normalized [0..255] channel (no SSE/x87). */
static uint32_t mn_f32_to_u8(uint32_t bits)
{
    if ((bits & 0x80000000U) != 0U) return 0U;
    const int32_t exp = (int32_t)((bits >> 23) & 0xFFU) - 127;
    if (exp < -8) return 0U;
    if (exp >= 0) return 255U;
    const uint32_t mant = 0x800000U | (bits & 0x7FFFFFU);
    const uint32_t shift = (uint32_t)(-exp);
    const uint64_t scaled = ((uint64_t)mant * 255ULL) >> (23U + shift);
    return scaled > 255ULL ? 255U : (uint32_t)scaled;
}

/* Pure-integer IEEE-754 float32 -> signed int32 (clamped to [-32768, 32768]). */
static int32_t mn_f32_to_i32_scaled(uint32_t bits, int32_t scale)
{
    const int neg = (bits & 0x80000000U) != 0U;
    const int32_t exp = (int32_t)((bits >> 23) & 0xFFU) - 127;
    if (exp < -16) return 0;
    if (exp > 14) return neg ? -32768 : 32768;
    const uint32_t mant = 0x800000U | (bits & 0x7FFFFFU);
    int64_t val = (int64_t)mant * (int64_t)scale;
    if (exp >= 0) val <<= (uint32_t)exp;
    else val >>= (uint32_t)(-exp);
    val >>= 23;
    if (val > 32768) val = 32768;
    return neg ? (int32_t)-val : (int32_t)val;
}

static uint32_t mn_rgb_to_bgra(uint32_t r, uint32_t g, uint32_t b)
{
    return 0xFF000000U | ((r & 0xFFU) << 16) | ((g & 0xFFU) << 8) | (b & 0xFFU);
}

static void mn_fb_plot_line(win32_runtime_t *rt, int32_t x0, int32_t y0,
                            int32_t x1, int32_t y1, uint32_t color)
{
    if (rt == NULL || rt->hooks == NULL || rt->hooks->fb_fill_rect == NULL) return;
    int32_t dx = x1 >= x0 ? (x1 - x0) : (x0 - x1);
    int32_t dy = y1 >= y0 ? (y1 - y0) : (y0 - y1);
    const int32_t sx = x0 < x1 ? 1 : -1;
    const int32_t sy = y0 < y1 ? 1 : -1;
    int32_t err = dx - dy;
    for (int32_t steps = 0; steps < 4096; ++steps) {
        rt->hooks->fb_fill_rect(rt->hooks->ctx, x0, y0, 1, 1, color);
        if (x0 == x1 && y0 == y1) break;
        const int32_t e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

static uint64_t mn_wglCreateContext(const uint64_t *args)
{
    if (args[0] == 0ULL) return 0ULL;
    g_gl.active = 1;
    g_gl.cur_color = 0xFFFFFFFFU;
    g_gl.clear_color = 0xFF000000U;
    return MN_GL_CTX_TAG | 1ULL;
}

static uint64_t mn_wglMakeCurrent(const uint64_t *args)
{
    g_gl.current_dc = args[0];
    g_gl.current_ctx = args[1];
    return WIN32_TRUE;
}

static uint64_t mn_wglDeleteContext(const uint64_t *args)
{
    if (args[0] == g_gl.current_ctx) { g_gl.current_ctx = 0ULL; g_gl.current_dc = 0ULL; }
    g_gl.active = 0;
    return WIN32_TRUE;
}

static uint64_t mn_wglGetCurrentContext(const uint64_t *args) { (void)args; return g_gl.current_ctx; }
static uint64_t mn_wglGetCurrentDC(const uint64_t *args) { (void)args; return g_gl.current_dc; }
static uint64_t mn_wglGetProcAddress(const uint64_t *args) { (void)args; return 0ULL; }

static uint64_t mn_glViewport(const uint64_t *args)
{
    g_gl.vp_x = (int32_t)args[0];
    g_gl.vp_y = (int32_t)args[1];
    g_gl.vp_w = (int32_t)args[2];
    g_gl.vp_h = (int32_t)args[3];
    return 0ULL;
}

static uint64_t mn_glClearColor(const uint64_t *args)
{
    (void)args;
    const uint32_t r = mn_f32_to_u8((uint32_t)win32_trampoline_xmm[0]);
    const uint32_t g = mn_f32_to_u8((uint32_t)win32_trampoline_xmm[1]);
    const uint32_t b = mn_f32_to_u8((uint32_t)win32_trampoline_xmm[2]);
    g_gl.clear_color = mn_rgb_to_bgra(r, g, b);
    return 0ULL;
}

static uint64_t mn_glClear(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    if ((args[0] & MN_GL_COLOR_BUFFER_BIT) != 0ULL &&
        rt != NULL && rt->hooks != NULL && rt->hooks->fb_fill_rect != NULL) {
        int32_t w = g_gl.vp_w > 0 ? g_gl.vp_w : (rt->hooks->fb_width ? rt->hooks->fb_width(rt->hooks->ctx) : 0);
        int32_t h = g_gl.vp_h > 0 ? g_gl.vp_h : (rt->hooks->fb_height ? rt->hooks->fb_height(rt->hooks->ctx) : 0);
        if (w > 0 && h > 0) {
            rt->hooks->fb_fill_rect(rt->hooks->ctx, g_gl.vp_x, g_gl.vp_y, w, h, g_gl.clear_color);
        }
    }
    return 0ULL;
}

static uint64_t mn_glMatrixMode(const uint64_t *args) { g_gl.matrix_mode = (uint32_t)args[0]; return 0ULL; }
static uint64_t mn_glLoadIdentity(const uint64_t *args) { (void)args; return 0ULL; }
static uint64_t mn_glOrtho(const uint64_t *args) { (void)args; return 0ULL; }

static uint64_t mn_glBegin(const uint64_t *args)
{
    g_gl.in_begin = 1U;
    g_gl.prim_mode = (uint32_t)args[0];
    g_gl.vert_count = 0U;
    return 0ULL;
}

static uint64_t mn_glEnd(const uint64_t *args)
{
    (void)args;
    win32_runtime_t *rt = win32_runtime_active();
    if (g_gl.in_begin && rt != NULL && rt->hooks != NULL && rt->hooks->fb_fill_rect != NULL) {
        if (g_gl.prim_mode == MN_GL_POINTS) {
            for (uint32_t i = 0U; i < g_gl.vert_count; ++i)
                rt->hooks->fb_fill_rect(rt->hooks->ctx, g_gl.verts[i].x, g_gl.verts[i].y, 1, 1, g_gl.verts[i].color);
        } else if (g_gl.prim_mode == MN_GL_LINES) {
            for (uint32_t i = 0U; i + 1U < g_gl.vert_count; i += 2U)
                mn_fb_plot_line(rt, g_gl.verts[i].x, g_gl.verts[i].y,
                                g_gl.verts[i + 1U].x, g_gl.verts[i + 1U].y, g_gl.verts[i].color);
        } else if (g_gl.prim_mode == MN_GL_TRIANGLES || g_gl.prim_mode == MN_GL_QUADS) {
            const uint32_t step = (g_gl.prim_mode == MN_GL_QUADS) ? 4U : 3U;
            for (uint32_t i = 0U; i + step <= g_gl.vert_count; i += step) {
                int32_t minx = g_gl.verts[i].x, maxx = minx;
                int32_t miny = g_gl.verts[i].y, maxy = miny;
                for (uint32_t k = 1U; k < step; ++k) {
                    if (g_gl.verts[i + k].x < minx) minx = g_gl.verts[i + k].x;
                    if (g_gl.verts[i + k].x > maxx) maxx = g_gl.verts[i + k].x;
                    if (g_gl.verts[i + k].y < miny) miny = g_gl.verts[i + k].y;
                    if (g_gl.verts[i + k].y > maxy) maxy = g_gl.verts[i + k].y;
                }
                if (maxx > minx && maxy > miny) {
                    rt->hooks->fb_fill_rect(rt->hooks->ctx, minx, miny, maxx - minx, maxy - miny,
                                            g_gl.verts[i].color);
                }
            }
        }
    }
    g_gl.in_begin = 0U;
    g_gl.vert_count = 0U;
    return 0ULL;
}

static uint64_t mn_glColor3f(const uint64_t *args)
{
    (void)args;
    g_gl.cur_color = mn_rgb_to_bgra(mn_f32_to_u8((uint32_t)win32_trampoline_xmm[0]),
                                    mn_f32_to_u8((uint32_t)win32_trampoline_xmm[1]),
                                    mn_f32_to_u8((uint32_t)win32_trampoline_xmm[2]));
    return 0ULL;
}

static uint64_t mn_glColor3ub(const uint64_t *args)
{
    g_gl.cur_color = mn_rgb_to_bgra((uint32_t)args[0], (uint32_t)args[1], (uint32_t)args[2]);
    return 0ULL;
}

static uint64_t mn_glVertex2i(const uint64_t *args)
{
    if (g_gl.in_begin && g_gl.vert_count < MN_GL_MAX_VERTS) {
        g_gl.verts[g_gl.vert_count].x = g_gl.vp_x + (int32_t)args[0];
        g_gl.verts[g_gl.vert_count].y = g_gl.vp_y + (int32_t)args[1];
        g_gl.verts[g_gl.vert_count].color = g_gl.cur_color;
        ++g_gl.vert_count;
    }
    return 0ULL;
}

static uint64_t mn_glVertex2f(const uint64_t *args)
{
    (void)args;
    if (g_gl.in_begin && g_gl.vert_count < MN_GL_MAX_VERTS) {
        const int32_t hw = (g_gl.vp_w > 0 ? g_gl.vp_w : 640) / 2;
        const int32_t hh = (g_gl.vp_h > 0 ? g_gl.vp_h : 480) / 2;
        const int32_t nx = mn_f32_to_i32_scaled((uint32_t)win32_trampoline_xmm[0], hw);
        const int32_t ny = mn_f32_to_i32_scaled((uint32_t)win32_trampoline_xmm[1], hh);
        g_gl.verts[g_gl.vert_count].x = g_gl.vp_x + hw + nx;
        g_gl.verts[g_gl.vert_count].y = g_gl.vp_y + hh - ny;
        g_gl.verts[g_gl.vert_count].color = g_gl.cur_color;
        ++g_gl.vert_count;
    }
    return 0ULL;
}

static uint64_t mn_glNoop(const uint64_t *args) { (void)args; return 0ULL; }
static uint64_t mn_glGetError(const uint64_t *args) { (void)args; const uint32_t e = g_gl.last_error; g_gl.last_error = 0U; return e; }

static uint64_t mn_glGetString(const uint64_t *args)
{
    static const char k_vendor[] = "Hadeed";
    static const char k_renderer[] = "Hadeed Software GL 1.1";
    static const char k_version[] = "1.1.0";
    switch ((uint32_t)args[0]) {
    case MN_GL_VENDOR:   return (uint64_t)(uintptr_t)k_vendor;
    case MN_GL_RENDERER: return (uint64_t)(uintptr_t)k_renderer;
    case MN_GL_VERSION:  return (uint64_t)(uintptr_t)k_version;
    default:             return 0ULL;
    }
}

static uint64_t mn_glGetIntegerv(const uint64_t *args)
{
    int32_t *out = (int32_t *)(uintptr_t)args[1];
    if (out != NULL && (uint32_t)args[0] == MN_GL_VIEWPORT) {
        out[0] = g_gl.vp_x; out[1] = g_gl.vp_y; out[2] = g_gl.vp_w; out[3] = g_gl.vp_h;
    }
    return 0ULL;
}

/* ---- gdiplus.dll (foundational software rasterizer over framebuffer hooks) ---- */

#define MN_GP_SLOTS     16U
#define MN_GP_GFX_TAG   0x4750475800000000ULL
#define MN_GP_BRUSH_TAG 0x4750425200000000ULL
#define MN_GP_PEN_TAG   0x4750504E00000000ULL
#define MN_GP_OK        0ULL
#define MN_GP_INVAL     2ULL
#define MN_GP_OOM       3ULL

typedef struct { int used; uint64_t hdc; } mn_gp_gfx_t;
typedef struct { int used; uint32_t argb; } mn_gp_paint_t;

static int g_gp_started;
static mn_gp_gfx_t g_gp_gfx[MN_GP_SLOTS];
static mn_gp_paint_t g_gp_brushes[MN_GP_SLOTS];
static mn_gp_paint_t g_gp_pens[MN_GP_SLOTS];

static uint64_t mn_GdiplusStartup(const uint64_t *args)
{
    uint64_t *tok = (uint64_t *)(uintptr_t)args[0];
    if (tok == NULL) return MN_GP_INVAL;
    g_gp_started = 1;
    *tok = 0x47444950ULL;
    return MN_GP_OK;
}

static uint64_t mn_GdiplusShutdown(const uint64_t *args)
{
    (void)args;
    g_gp_started = 0;
    return MN_GP_OK;
}

static uint64_t mn_GdipCreateFromHDC(const uint64_t *args)
{
    uint64_t *out = (uint64_t *)(uintptr_t)args[1];
    if (out == NULL) return MN_GP_INVAL;
    for (uint32_t i = 0U; i < MN_GP_SLOTS; ++i) {
        if (!g_gp_gfx[i].used) {
            g_gp_gfx[i].used = 1;
            g_gp_gfx[i].hdc = args[0];
            *out = MN_GP_GFX_TAG | (uint64_t)i;
            return MN_GP_OK;
        }
    }
    return MN_GP_OOM;
}

static uint64_t mn_GdipDeleteGraphics(const uint64_t *args)
{
    const uint64_t idx = args[0] & 0xFFFFULL;
    if ((args[0] & ~0xFFFFULL) != MN_GP_GFX_TAG || idx >= MN_GP_SLOTS || !g_gp_gfx[idx].used)
        return MN_GP_INVAL;
    g_gp_gfx[idx].used = 0;
    return MN_GP_OK;
}

static uint64_t mn_GdipGraphicsClear(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t idx = args[0] & 0xFFFFULL;
    if ((args[0] & ~0xFFFFULL) != MN_GP_GFX_TAG || idx >= MN_GP_SLOTS || !g_gp_gfx[idx].used)
        return MN_GP_INVAL;
    if (rt != NULL && rt->hooks != NULL && rt->hooks->fb_fill_rect != NULL) {
        const int w = rt->hooks->fb_width ? rt->hooks->fb_width(rt->hooks->ctx) : 640;
        const int h = rt->hooks->fb_height ? rt->hooks->fb_height(rt->hooks->ctx) : 480;
        rt->hooks->fb_fill_rect(rt->hooks->ctx, 0, 0, w, h, (uint32_t)args[1]);
    }
    return MN_GP_OK;
}

static uint64_t mn_GdipCreateSolidFill(const uint64_t *args)
{
    uint64_t *out = (uint64_t *)(uintptr_t)args[1];
    if (out == NULL) return MN_GP_INVAL;
    for (uint32_t i = 0U; i < MN_GP_SLOTS; ++i) {
        if (!g_gp_brushes[i].used) {
            g_gp_brushes[i].used = 1;
            g_gp_brushes[i].argb = (uint32_t)args[0];
            *out = MN_GP_BRUSH_TAG | (uint64_t)i;
            return MN_GP_OK;
        }
    }
    return MN_GP_OOM;
}

static uint64_t mn_GdipDeleteBrush(const uint64_t *args)
{
    const uint64_t idx = args[0] & 0xFFFFULL;
    if ((args[0] & ~0xFFFFULL) != MN_GP_BRUSH_TAG || idx >= MN_GP_SLOTS || !g_gp_brushes[idx].used)
        return MN_GP_INVAL;
    g_gp_brushes[idx].used = 0;
    return MN_GP_OK;
}

static uint64_t mn_GdipFillRectangleI(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t gidx = args[0] & 0xFFFFULL;
    const uint64_t bidx = args[1] & 0xFFFFULL;
    if ((args[0] & ~0xFFFFULL) != MN_GP_GFX_TAG || gidx >= MN_GP_SLOTS || !g_gp_gfx[gidx].used ||
        (args[1] & ~0xFFFFULL) != MN_GP_BRUSH_TAG || bidx >= MN_GP_SLOTS || !g_gp_brushes[bidx].used)
        return MN_GP_INVAL;
    if (rt != NULL && rt->hooks != NULL && rt->hooks->fb_fill_rect != NULL) {
        rt->hooks->fb_fill_rect(rt->hooks->ctx, (int32_t)args[2], (int32_t)args[3],
                                (int32_t)args[4], (int32_t)args[5], g_gp_brushes[bidx].argb);
    }
    return MN_GP_OK;
}

static uint64_t mn_GdipCreatePen1(const uint64_t *args)
{
    uint64_t *out = (uint64_t *)(uintptr_t)args[3];
    if (out == NULL) return MN_GP_INVAL;
    for (uint32_t i = 0U; i < MN_GP_SLOTS; ++i) {
        if (!g_gp_pens[i].used) {
            g_gp_pens[i].used = 1;
            g_gp_pens[i].argb = (uint32_t)args[0];
            *out = MN_GP_PEN_TAG | (uint64_t)i;
            return MN_GP_OK;
        }
    }
    return MN_GP_OOM;
}

static uint64_t mn_GdipDeletePen(const uint64_t *args)
{
    const uint64_t idx = args[0] & 0xFFFFULL;
    if ((args[0] & ~0xFFFFULL) != MN_GP_PEN_TAG || idx >= MN_GP_SLOTS || !g_gp_pens[idx].used)
        return MN_GP_INVAL;
    g_gp_pens[idx].used = 0;
    return MN_GP_OK;
}

static uint64_t mn_GdipDrawLineI(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t gidx = args[0] & 0xFFFFULL;
    const uint64_t pidx = args[1] & 0xFFFFULL;
    if ((args[0] & ~0xFFFFULL) != MN_GP_GFX_TAG || gidx >= MN_GP_SLOTS || !g_gp_gfx[gidx].used ||
        (args[1] & ~0xFFFFULL) != MN_GP_PEN_TAG || pidx >= MN_GP_SLOTS || !g_gp_pens[pidx].used)
        return MN_GP_INVAL;
    mn_fb_plot_line(rt, (int32_t)args[2], (int32_t)args[3], (int32_t)args[4], (int32_t)args[5],
                    g_gp_pens[pidx].argb);
    return MN_GP_OK;
}

static uint64_t mn_GdipDrawRectangleI(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t gidx = args[0] & 0xFFFFULL;
    const uint64_t pidx = args[1] & 0xFFFFULL;
    if ((args[0] & ~0xFFFFULL) != MN_GP_GFX_TAG || gidx >= MN_GP_SLOTS || !g_gp_gfx[gidx].used ||
        (args[1] & ~0xFFFFULL) != MN_GP_PEN_TAG || pidx >= MN_GP_SLOTS || !g_gp_pens[pidx].used)
        return MN_GP_INVAL;
    const int32_t x = (int32_t)args[2], y = (int32_t)args[3], w = (int32_t)args[4], h = (int32_t)args[5];
    const uint32_t col = g_gp_pens[pidx].argb;
    if (w > 0 && h > 0 && rt != NULL && rt->hooks != NULL && rt->hooks->fb_fill_rect != NULL) {
        rt->hooks->fb_fill_rect(rt->hooks->ctx, x, y, w, 1, col);
        rt->hooks->fb_fill_rect(rt->hooks->ctx, x, y + h - 1, w, 1, col);
        rt->hooks->fb_fill_rect(rt->hooks->ctx, x, y, 1, h, col);
        rt->hooks->fb_fill_rect(rt->hooks->ctx, x + w - 1, y, 1, h, col);
    }
    return MN_GP_OK;
}

/* ---- Export table & reset ---- */

static const win32_export_entry_t g_media_net_exports[] = {
    { "msimg32.dll", "AlphaBlend",              0U, 11U, mn_AlphaBlend },
    { "msimg32.dll", "TransparentBlt",          0U, 11U, mn_TransparentBlt },
    { "winmm.dll",   "waveOutGetNumDevs",       0U, 0U,  mn_waveOutGetNumDevs },
    { "winmm.dll",   "waveOutGetDevCapsA",      0U, 3U,  mn_waveOutGetDevCapsA },
    { "winmm.dll",   "waveOutGetDevCapsW",      0U, 3U,  mn_waveOutGetDevCapsW },
    { "winmm.dll",   "waveOutOpen",             0U, 6U,  mn_waveOutOpen },
    { "winmm.dll",   "waveOutPrepareHeader",    0U, 3U,  mn_waveOutPrepareHeader },
    { "winmm.dll",   "waveOutUnprepareHeader",  0U, 3U,  mn_waveOutUnprepareHeader },
    { "winmm.dll",   "waveOutWrite",            0U, 3U,  mn_waveOutWrite },
    { "winmm.dll",   "waveOutReset",            0U, 1U,  mn_waveOutReset },
    { "winmm.dll",   "waveOutClose",            0U, 1U,  mn_waveOutClose },
    { "winmm.dll",   "waveOutGetVolume",        0U, 2U,  mn_waveOutGetVolume },
    { "winmm.dll",   "waveOutSetVolume",        0U, 2U,  mn_waveOutSetVolume },
    { "winmm.dll",   "timeGetTime",             0U, 0U,  mn_timeGetTime },
    { "winmm.dll",   "PlaySoundA",              0U, 3U,  mn_PlaySoundA },
    { "winmm.dll",   "PlaySoundW",              0U, 3U,  mn_PlaySoundW },
    { "ws2_32.dll",  "WSAStartup",              0U, 2U,  mn_WSAStartup },
    { "ws2_32.dll",  "WSACleanup",              0U, 0U,  mn_WSACleanup },
    { "ws2_32.dll",  "WSAGetLastError",         0U, 0U,  mn_WSAGetLastError },
    { "ws2_32.dll",  "WSASetLastError",         0U, 1U,  mn_WSASetLastError },
    { "ws2_32.dll",  "htons",                   0U, 1U,  mn_htons },
    { "ws2_32.dll",  "htonl",                   0U, 1U,  mn_htonl },
    { "ws2_32.dll",  "ntohs",                   0U, 1U,  mn_ntohs },
    { "ws2_32.dll",  "ntohl",                   0U, 1U,  mn_ntohl },
    { "ws2_32.dll",  "inet_addr",               0U, 1U,  mn_inet_addr },
    { "ws2_32.dll",  "inet_ntoa",               0U, 1U,  mn_inet_ntoa },
    { "ws2_32.dll",  "socket",                  0U, 3U,  mn_socket },
    { "ws2_32.dll",  "connect",                 0U, 3U,  mn_connect },
    { "ws2_32.dll",  "send",                    0U, 4U,  mn_send },
    { "ws2_32.dll",  "recv",                    0U, 4U,  mn_recv },
    { "ws2_32.dll",  "closesocket",             0U, 1U,  mn_closesocket },
    { "ws2_32.dll",  "select",                  0U, 5U,  mn_select },
    { "ws2_32.dll",  "getaddrinfo",             0U, 4U,  mn_getaddrinfo },
    { "ws2_32.dll",  "freeaddrinfo",            0U, 1U,  mn_freeaddrinfo },
    { "ws2_32.dll",  "gethostbyname",           0U, 1U,  mn_gethostbyname },
    { "winhttp.dll", "WinHttpOpen",             0U, 5U,  mn_WinHttpOpen },
    { "winhttp.dll", "WinHttpConnect",          0U, 4U,  mn_WinHttpConnect },
    { "winhttp.dll", "WinHttpOpenRequest",      0U, 7U,  mn_WinHttpOpenRequest },
    { "winhttp.dll", "WinHttpSendRequest",      0U, 7U,  mn_WinHttpSendRequest },
    { "winhttp.dll", "WinHttpReceiveResponse",  0U, 2U,  mn_WinHttpReceiveResponse },
    { "winhttp.dll", "WinHttpQueryDataAvailable", 0U, 2U, mn_WinHttpQueryDataAvailable },
    { "winhttp.dll", "WinHttpReadData",         0U, 4U,  mn_WinHttpReadData },
    { "winhttp.dll", "WinHttpQueryHeaders",     0U, 6U,  mn_WinHttpQueryHeaders },
    { "winhttp.dll", "WinHttpCloseHandle",      0U, 1U,  mn_WinHttpCloseHandle },
    { "opengl32.dll", "wglCreateContext",       0U, 1U,  mn_wglCreateContext },
    { "opengl32.dll", "wglMakeCurrent",         0U, 2U,  mn_wglMakeCurrent },
    { "opengl32.dll", "wglDeleteContext",       0U, 1U,  mn_wglDeleteContext },
    { "opengl32.dll", "wglGetCurrentContext",   0U, 0U,  mn_wglGetCurrentContext },
    { "opengl32.dll", "wglGetCurrentDC",        0U, 0U,  mn_wglGetCurrentDC },
    { "opengl32.dll", "wglGetProcAddress",      0U, 1U,  mn_wglGetProcAddress },
    { "opengl32.dll", "glViewport",             0U, 4U,  mn_glViewport },
    { "opengl32.dll", "glClearColor",           0U, 4U,  mn_glClearColor },
    { "opengl32.dll", "glClear",                0U, 1U,  mn_glClear },
    { "opengl32.dll", "glMatrixMode",           0U, 1U,  mn_glMatrixMode },
    { "opengl32.dll", "glLoadIdentity",         0U, 0U,  mn_glLoadIdentity },
    { "opengl32.dll", "glOrtho",                0U, 6U,  mn_glOrtho },
    { "opengl32.dll", "glBegin",                0U, 1U,  mn_glBegin },
    { "opengl32.dll", "glEnd",                  0U, 0U,  mn_glEnd },
    { "opengl32.dll", "glColor3f",              0U, 3U,  mn_glColor3f },
    { "opengl32.dll", "glColor4f",              0U, 4U,  mn_glColor3f },
    { "opengl32.dll", "glColor3ub",             0U, 3U,  mn_glColor3ub },
    { "opengl32.dll", "glColor4ub",             0U, 4U,  mn_glColor3ub },
    { "opengl32.dll", "glVertex2f",             0U, 2U,  mn_glVertex2f },
    { "opengl32.dll", "glVertex3f",             0U, 3U,  mn_glVertex2f },
    { "opengl32.dll", "glVertex2i",             0U, 2U,  mn_glVertex2i },
    { "opengl32.dll", "glEnable",               0U, 1U,  mn_glNoop },
    { "opengl32.dll", "glDisable",              0U, 1U,  mn_glNoop },
    { "opengl32.dll", "glFlush",                0U, 0U,  mn_glNoop },
    { "opengl32.dll", "glFinish",               0U, 0U,  mn_glNoop },
    { "opengl32.dll", "glGetError",             0U, 0U,  mn_glGetError },
    { "opengl32.dll", "glGetString",            0U, 1U,  mn_glGetString },
    { "opengl32.dll", "glGetIntegerv",          0U, 2U,  mn_glGetIntegerv },
    { "gdiplus.dll",  "GdiplusStartup",         0U, 3U,  mn_GdiplusStartup },
    { "gdiplus.dll",  "GdiplusShutdown",        0U, 1U,  mn_GdiplusShutdown },
    { "gdiplus.dll",  "GdipCreateFromHDC",      0U, 2U,  mn_GdipCreateFromHDC },
    { "gdiplus.dll",  "GdipDeleteGraphics",     0U, 1U,  mn_GdipDeleteGraphics },
    { "gdiplus.dll",  "GdipGraphicsClear",      0U, 2U,  mn_GdipGraphicsClear },
    { "gdiplus.dll",  "GdipCreateSolidFill",    0U, 2U,  mn_GdipCreateSolidFill },
    { "gdiplus.dll",  "GdipDeleteBrush",        0U, 1U,  mn_GdipDeleteBrush },
    { "gdiplus.dll",  "GdipFillRectangleI",     0U, 6U,  mn_GdipFillRectangleI },
    { "gdiplus.dll",  "GdipCreatePen1",         0U, 4U,  mn_GdipCreatePen1 },
    { "gdiplus.dll",  "GdipDeletePen",          0U, 1U,  mn_GdipDeletePen },
    { "gdiplus.dll",  "GdipDrawLineI",          0U, 6U,  mn_GdipDrawLineI },
    { "gdiplus.dll",  "GdipDrawRectangleI",     0U, 6U,  mn_GdipDrawRectangleI },
};

const win32_export_entry_t *win32_media_net_exports(size_t *out_count)
{
    if (out_count != NULL) {
        *out_count = sizeof(g_media_net_exports) / sizeof(g_media_net_exports[0]);
    }
    return g_media_net_exports;
}

void win32_media_net_reset(void)
{
    memset(g_waveouts, 0, sizeof(g_waveouts));
    memset(g_socks, 0, sizeof(g_socks));
    memset(g_http_handles, 0, sizeof(g_http_handles));
    memset(&g_gl, 0, sizeof(g_gl));
    memset(g_gp_gfx, 0, sizeof(g_gp_gfx));
    memset(g_gp_brushes, 0, sizeof(g_gp_brushes));
    memset(g_gp_pens, 0, sizeof(g_gp_pens));
    g_gp_started = 0;
    g_wsa_started = 0;
    g_wsa_err = 0U;
}
