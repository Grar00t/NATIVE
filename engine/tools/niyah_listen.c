/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Sulaiman Alshammari */
/*
 * niyah-listen: a text server. It loads one tokenizer and checkpoint, then
 * answers requests over TCP (default) or UDP (--udp).
 *
 *   TCP: one connection = one request. The client sends one line of UTF-8
 *        text; the reply is the generated text and a newline; then close.
 *   UDP: one datagram = one request; one datagram back to the sender.
 *
 * Security:
 *  - Listens on 127.0.0.1 unless --allow-remote is given.
 *  - If the environment variable NIYAH_LISTEN_TOKEN is set (at least 32
 *    characters), every request must start with the line "AUTH <token>".
 *    --allow-remote refuses to start without it. The token is read from the
 *    environment, never from the command line (which other users can see),
 *    and compared in constant time.
 *  - --max-per-minute N (default 60) caps generations per minute.
 *  - Over UDP a refused request gets no reply at all, so a forged source
 *    address cannot be used to bounce traffic at someone else.
 *  - Requests are at most NIYAH_LISTEN_MAX_REQUEST bytes of text, a TCP client
 *    has 10 seconds to send them, and the text is never logged.
 *  - Traffic is not encrypted: across a network, run it inside WireGuard,
 *    an SSH tunnel or a TLS proxy.
 * A refused request gets one line starting with "ERR " (TCP and loopback
 * UDP with a valid token only).
 */
#define _POSIX_C_SOURCE 200809L

#include "niyah/checkpoint.h"
#include "niyah/decode.h"
#include "niyah/generate.h"
#include "niyah/tokenizer.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define NIYAH_LISTEN_MAX_REQUEST 4096U
#define NIYAH_LISTEN_DEFAULT_PORT 7777U
#define NIYAH_LISTEN_TIMEOUT_SECONDS 10
#define NIYAH_LISTEN_MIN_TOKEN 32U
#define NIYAH_LISTEN_MAX_TOKEN 256U
#define NIYAH_LISTEN_MAX_PER_MINUTE 100000U
#define NIYAH_LISTEN_UDP_MAX_REPLY 65000U
/* AUTH line + text + newlines */
#define NIYAH_LISTEN_MAX_WIRE (NIYAH_LISTEN_MAX_REQUEST + NIYAH_LISTEN_MAX_TOKEN + 16U)

typedef struct {
    const char *tokenizer_path;
    const char *checkpoint_path;
    const char *bind_address;
    const char *prompt_prefix;
    const char *prompt_suffix;
    unsigned port;
    size_t max_new_tokens;
    size_t max_requests; /* 0: serve until stopped */
    float temperature;
    uint64_t seed;
    NiyahRepetitionConfig repetition;
    int allow_remote;
    int udp;
    size_t max_per_minute;
    const char *token; /* from NIYAH_LISTEN_TOKEN; NULL when not required */
    size_t token_len;
} ListenOptions;

typedef struct {
    NiyahTokenizer *tokenizer;
    NiyahModel model;
    NiyahKVCache cache;
    float *workspace;
    size_t workspace_count;
    uint32_t *prompt_tokens;
    uint32_t *generated;
    uint8_t *decoded;
    size_t decoded_capacity;
} ListenRuntime;

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void usage(FILE *out)
{
    fprintf(out,
        "usage: niyah-listen --tokenizer TOK --checkpoint CKPT\n"
        "    [--port N] [--bind ADDRESS] [--allow-remote]\n"
        "    [--max-new-tokens N] [--temperature F] [--seed N]\n"
        "    [--repetition-penalty F] [--repetition-window N]\n"
        "    [--prompt-prefix TEXT] [--prompt-suffix TEXT] [--max-requests N]\n"
        "    [--udp] [--max-per-minute N]\n"
        "Defaults: --port %u --bind 127.0.0.1 --max-new-tokens 128 --temperature 0\n"
        "    --max-per-minute 60, TCP.\n"
        "Send one line of text per connection (TCP) or per datagram (UDP).\n"
        "Set NIYAH_LISTEN_TOKEN (32+ characters) to require \"AUTH <token>\" as the\n"
        "first line of every request; --allow-remote requires it.\n",
        NIYAH_LISTEN_DEFAULT_PORT);
}

static int parse_size(const char *text, size_t max, size_t *out)
{
    char *end = NULL;
    unsigned long long v;
    if (text == NULL || text[0] < '0' || text[0] > '9') return 0;
    errno = 0;
    v = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || v > max) return 0;
    *out = (size_t)v;
    return 1;
}

static int parse_float(const char *text, float *out)
{
    char *end = NULL;
    float v;
    if (text == NULL || text[0] == '\0') return 0;
    errno = 0;
    v = strtof(text, &end);
    if (errno != 0 || *end != '\0' || v != v) return 0;
    *out = v;
    return 1;
}

static int parse_options(int argc, char **argv, ListenOptions *o)
{
    memset(o, 0, sizeof(*o));
    o->bind_address = "127.0.0.1";
    o->port = NIYAH_LISTEN_DEFAULT_PORT;
    o->max_new_tokens = 128U;
    o->seed = UINT64_C(1);
    o->repetition.penalty = 1.0f;
    o->repetition.window = 64U;
    o->max_per_minute = 60U;
    for (int i = 1; i < argc; ++i) {
        const char *key = argv[i];
        const char *value = i + 1 < argc ? argv[i + 1] : NULL;
        size_t n = 0U;
        if (strcmp(key, "--allow-remote") == 0) { o->allow_remote = 1; continue; }
        if (strcmp(key, "--udp") == 0) { o->udp = 1; continue; }
        if (strcmp(key, "--help") == 0) { usage(stdout); exit(0); }
        if (value == NULL) return 0;
        ++i;
        if (strcmp(key, "--tokenizer") == 0) o->tokenizer_path = value;
        else if (strcmp(key, "--checkpoint") == 0) o->checkpoint_path = value;
        else if (strcmp(key, "--bind") == 0) o->bind_address = value;
        else if (strcmp(key, "--prompt-prefix") == 0) o->prompt_prefix = value;
        else if (strcmp(key, "--prompt-suffix") == 0) o->prompt_suffix = value;
        else if (strcmp(key, "--port") == 0) { if (!parse_size(value, 65535U, &n)) return 0; o->port = (unsigned)n; }
        else if (strcmp(key, "--max-new-tokens") == 0) { if (!parse_size(value, 1U << 20, &o->max_new_tokens) || o->max_new_tokens == 0U) return 0; }
        else if (strcmp(key, "--max-per-minute") == 0) { if (!parse_size(value, NIYAH_LISTEN_MAX_PER_MINUTE, &o->max_per_minute) || o->max_per_minute == 0U) return 0; }
        else if (strcmp(key, "--max-requests") == 0) { if (!parse_size(value, SIZE_MAX, &o->max_requests)) return 0; }
        else if (strcmp(key, "--seed") == 0) { if (!parse_size(value, SIZE_MAX, &n)) return 0; o->seed = (uint64_t)n; }
        else if (strcmp(key, "--temperature") == 0) { if (!parse_float(value, &o->temperature) || o->temperature < 0.0f) return 0; }
        else if (strcmp(key, "--repetition-penalty") == 0) { if (!parse_float(value, &o->repetition.penalty) || !(o->repetition.penalty >= 1.0f)) return 0; }
        else if (strcmp(key, "--repetition-window") == 0) { if (!parse_size(value, 1U << 20, &o->repetition.window) || o->repetition.window == 0U) return 0; }
        else return 0;
    }
    return o->tokenizer_path != NULL && o->checkpoint_path != NULL;
}

/* niyah run applies prompt sidecars after checking their digests. This server
 * does not implement that check, so it refuses a checkpoint that has them
 * unless the prefix and suffix are given on the command line. */
static int sidecar_unhandled(const ListenOptions *o)
{
    static const char *const names[] = { ".prompt-prefix", ".prompt-suffix" };
    for (size_t i = 0U; i < 2U; ++i) {
        char path[4096];
        struct stat st;
        if ((i == 0U ? o->prompt_prefix : o->prompt_suffix) != NULL) continue;
        if (snprintf(path, sizeof path, "%s%s", o->checkpoint_path, names[i]) >= (int)sizeof path) return 1;
        if (stat(path, &st) == 0) return 1;
    }
    return 0;
}

static const char *status_text(NiyahStatus s)
{
    switch (s) {
    case NIYAH_OK: return "NIYAH_OK";
    case NIYAH_ERR_INVALID_ARGUMENT: return "NIYAH_ERR_INVALID_ARGUMENT";
    case NIYAH_ERR_INVALID_CONFIG: return "NIYAH_ERR_INVALID_CONFIG";
    case NIYAH_ERR_OVERFLOW: return "NIYAH_ERR_OVERFLOW";
    case NIYAH_ERR_OUT_OF_MEMORY: return "NIYAH_ERR_OUT_OF_MEMORY";
    case NIYAH_ERR_BUFFER_TOO_SMALL: return "NIYAH_ERR_BUFFER_TOO_SMALL";
    case NIYAH_ERR_IO: return "NIYAH_ERR_IO";
    case NIYAH_ERR_CORRUPT_DATA: return "NIYAH_ERR_CORRUPT_DATA";
    case NIYAH_ERR_UNSUPPORTED_VERSION: return "NIYAH_ERR_UNSUPPORTED_VERSION";
    }
    return "unknown";
}

static void runtime_destroy(ListenRuntime *rt)
{
    free(rt->decoded);
    free(rt->generated);
    free(rt->prompt_tokens);
    free(rt->workspace);
    niyah_kv_cache_destroy(&rt->cache);
    niyah_model_destroy(&rt->model);
    niyah_tokenizer_destroy(rt->tokenizer);
    memset(rt, 0, sizeof(*rt));
}

static int runtime_create(ListenRuntime *rt, const ListenOptions *o)
{
    NiyahStatus s;
    memset(rt, 0, sizeof(*rt));
    if ((s = niyah_tokenizer_load(o->tokenizer_path, &rt->tokenizer)) != NIYAH_OK) {
        fprintf(stderr, "error_stage=load file=%s status=%s%s\n", o->tokenizer_path, status_text(s),
                s == NIYAH_ERR_IO ? " (missing or unreadable: train one with niyah prepare or niyah tokenizer-train)" : "");
        return 0;
    }
    if ((s = niyah_checkpoint_load_model_with_tokenizer(o->checkpoint_path, rt->tokenizer, &rt->model)) != NIYAH_OK) {
        fprintf(stderr, "error_stage=load file=%s status=%s%s\n", o->checkpoint_path, status_text(s),
                s == NIYAH_ERR_IO ? " (missing or unreadable: train one with niyah-train)" : "");
        return 0;
    }
    if (rt->model.config.n_segments != 0U ||
        niyah_tokenizer_vocab_size(rt->tokenizer) != (size_t)rt->model.config.vocab_size) {
        fprintf(stderr, "error_stage=runtime_compatibility\n");
        return 0;
    }
    const size_t ctx = (size_t)rt->model.config.context_length;
    if ((s = niyah_kv_cache_create(&rt->cache, &rt->model.config)) != NIYAH_OK ||
        (s = niyah_generation_workspace_floats_with_repetition(&rt->model.config, &o->repetition, &rt->workspace_count)) != NIYAH_OK) {
        fprintf(stderr, "error_stage=runtime_create status=%d\n", (int)s);
        return 0;
    }
    rt->workspace = (float *)calloc(rt->workspace_count, sizeof(float));
    rt->prompt_tokens = (uint32_t *)calloc(ctx + 1U, sizeof(uint32_t));
    rt->generated = (uint32_t *)calloc(o->max_new_tokens, sizeof(uint32_t));
    if (rt->workspace == NULL || rt->prompt_tokens == NULL || rt->generated == NULL) {
        fprintf(stderr, "error_stage=runtime_create status=out_of_memory\n");
        return 0;
    }
    return 1;
}

/* Generates the reply to text. Returns NULL with *error set when refused. */
static const uint8_t *answer(ListenRuntime *rt, const ListenOptions *o, const char *text, size_t text_size,
                             size_t *out_size, const char **error, const char **stop)
{
    const char *prefix = o->prompt_prefix != NULL ? o->prompt_prefix : "";
    const char *suffix = o->prompt_suffix != NULL ? o->prompt_suffix : "";
    const size_t ps = strlen(prefix), ss = strlen(suffix), ctx = (size_t)rt->model.config.context_length;
    char prompt[NIYAH_LISTEN_MAX_REQUEST * 2U];
    size_t encoded = 0U, needed = 0U;
    NiyahGenerationConfig config;
    NiyahGenerationResult result;
    NiyahGenerationStopReport report;

    *error = NULL;
    if (ps + text_size + ss >= sizeof prompt) { *error = "request_too_long"; return NULL; }
    memcpy(prompt, prefix, ps);
    memcpy(prompt + ps, text, text_size);
    memcpy(prompt + ps + text_size, suffix, ss);
    const size_t size = ps + text_size + ss;

    if (niyah_tokenizer_encode(rt->tokenizer, (const uint8_t *)prompt, size, NULL, 0U, &encoded) != NIYAH_OK) {
        *error = "encode"; return NULL;
    }
    if (encoded == 0U || encoded + 1U > ctx || o->max_new_tokens > ctx - (encoded + 1U)) {
        *error = "context_capacity"; return NULL;
    }
    rt->prompt_tokens[0] = NIYAH_TOKEN_BOS;
    if (niyah_tokenizer_encode(rt->tokenizer, (const uint8_t *)prompt, size, rt->prompt_tokens + 1U, encoded, &needed) != NIYAH_OK ||
        needed != encoded) {
        *error = "encode"; return NULL;
    }

    memset(&config, 0, sizeof config);
    memset(&result, 0, sizeof result);
    memset(&report, 0, sizeof report);
    config.max_new_tokens = o->max_new_tokens;
    config.eos_token = NIYAH_TOKEN_EOS;
    config.stop_on_eos = 1;
    config.sampler.temperature = o->temperature;
    config.sampler.seed = o->seed;
    niyah_kv_cache_reset(&rt->cache);
    if (niyah_generate_with_repetition_ex(&rt->model, &rt->cache, rt->prompt_tokens, encoded + 1U, &config,
            &o->repetition, rt->generated, o->max_new_tokens, &result, rt->workspace, rt->workspace_count,
            &report) != NIYAH_OK) {
        *error = "generation"; return NULL;
    }
    *stop = niyah_stop_name(report.reason);

    if (niyah_tokenizer_decode(rt->tokenizer, rt->generated, result.generated_tokens, NULL, 0U, &needed) != NIYAH_OK) {
        *error = "decode"; return NULL;
    }
    if (needed + 1U > rt->decoded_capacity) {
        uint8_t *grown = (uint8_t *)realloc(rt->decoded, needed + 1U);
        if (grown == NULL) { *error = "out_of_memory"; return NULL; }
        rt->decoded = grown;
        rt->decoded_capacity = needed + 1U;
    }
    if (niyah_tokenizer_decode(rt->tokenizer, rt->generated, result.generated_tokens, rt->decoded, needed, &needed) != NIYAH_OK) {
        *error = "decode"; return NULL;
    }
    *out_size = needed;
    return rt->decoded;
}

static int send_all(int fd, const void *data, size_t size)
{
    const char *p = (const char *)data;
    while (size > 0U) {
        const ssize_t n = send(fd, p, size, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        p += n;
        size -= (size_t)n;
    }
    return 1;
}

/* Constant-time comparison: the time taken does not depend on where the
 * first difference is. */
static int token_equal(const char *a, size_t a_len, const char *b, size_t b_len)
{
    unsigned char diff = (unsigned char)(a_len != b_len);
    const size_t n = a_len < b_len ? a_len : b_len;
    for (size_t i = 0U; i < n; ++i) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0U;
}

/* Splits a request (bytes up to the end of the text line) into its text.
 * With a token, the first line must be "AUTH <token>". Returns 1 with
 * text/text_len set, or 0 with *error set. A trailing CR is dropped. */
static int parse_request(const ListenOptions *o, char *buf, size_t len, const char **text, size_t *text_len,
                         const char **error, int *proven)
{
    char *line = buf;
    char *nl;
    *proven = o->token == NULL;
    if (o->token != NULL) {
        nl = (char *)memchr(buf, '\n', len);
        if (nl == NULL || (size_t)(nl - buf) < 5U || memcmp(buf, "AUTH ", 5U) != 0) { *error = "unauthorized"; return 0; }
        {
            size_t tlen = (size_t)(nl - buf) - 5U;
            if (tlen > 0U && buf[5U + tlen - 1U] == '\r') --tlen;
            if (!token_equal(buf + 5U, tlen, o->token, o->token_len)) { *error = "unauthorized"; return 0; }
        }
        *proven = 1;
        line = nl + 1;
        len -= (size_t)(line - buf);
    }
    nl = (char *)memchr(line, '\n', len);
    if (nl != NULL) len = (size_t)(nl - line);
    if (len > 0U && line[len - 1U] == '\r') --len;
    if (len == 0U) { *error = "empty"; return 0; }
    if (len >= NIYAH_LISTEN_MAX_REQUEST) { *error = "request_too_long"; return 0; }
    *text = line;
    *text_len = len;
    return 1;
}

/* At most max_per_minute generations in any 60 seconds. */
typedef struct {
    double *times; /* ring of the last max_per_minute start times */
    size_t count;
    size_t next;
    size_t cap;
} RateLimit;

static double now_seconds(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static int rate_allow(RateLimit *r)
{
    const double t = now_seconds();
    if (r->count == r->cap) {
        if (t - r->times[r->next] < 60.0) return 0; /* the oldest of the last cap is under a minute old */
    } else {
        r->count += 1U;
    }
    r->times[r->next] = t;
    r->next = (r->next + 1U) % r->cap;
    return 1;
}

/* Reads a TCP request: up to the line holding the text (the second line when
 * a token is required). Returns its length, -1 when too long, -2 on a read
 * error or timeout. */
static long read_request(int fd, char *buf, size_t cap, size_t lines)
{
    size_t used = 0U, seen = 0U, line_start = 0U;
    for (;;) {
        const ssize_t n = recv(fd, buf + used, cap - used, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -2;
        if (n == 0) return (long)used;
        for (size_t i = used; i < used + (size_t)n; ++i) {
            if (buf[i] == '\n') {
                if (++seen == lines) return (long)(i + 1U);
                /* A first line that is not an AUTH line cannot succeed: answer
                 * now instead of waiting for a second line. */
                if (seen == 1U && (i < 5U || memcmp(buf, "AUTH ", 5U) != 0)) return (long)(i + 1U);
                line_start = i + 1U;
            }
        }
        used += (size_t)n;
        /* Refuse as soon as the line being read is too long for its kind
         * (AUTH line, or text line + CR), without waiting for more. */
        if (used - line_start >= (seen + 1U < lines ? NIYAH_LISTEN_MAX_TOKEN + 7U : NIYAH_LISTEN_MAX_REQUEST) ||
            used == cap) {
            return -1;
        }
    }
}

static void serve_tcp(int client, ListenRuntime *rt, const ListenOptions *o, RateLimit *rate)
{
    char request[NIYAH_LISTEN_MAX_WIRE];
    const struct timeval timeout = { NIYAH_LISTEN_TIMEOUT_SECONDS, 0 };
    const char *error = NULL, *stop = "none", *text = NULL;
    size_t out_size = 0U, text_len = 0U;
    const uint8_t *reply = NULL;
    int proven = 0;
    (void)setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    (void)setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    const long len = read_request(client, request, sizeof request, o->token != NULL ? 2U : 1U);
    if (len == -1) error = "request_too_long";
    else if (len == -2) error = "read_timeout";
    else if (parse_request(o, request, (size_t)len, &text, &text_len, &error, &proven)) {
        if (!rate_allow(rate)) error = "rate_limited";
        else reply = answer(rt, o, text, text_len, &out_size, &error, &stop);
    }
    if (reply != NULL) {
        (void)(send_all(client, reply, out_size) && send_all(client, "\n", 1U));
        fprintf(stderr, "request bytes_in=%zu bytes_out=%zu stop=%s\n", text_len, out_size, stop);
    } else {
        (void)(send_all(client, "ERR ", 4U) && send_all(client, error, strlen(error)) && send_all(client, "\n", 1U));
        fprintf(stderr, "request refused=%s\n", error);
    }
}

static void serve_udp(int sock, ListenRuntime *rt, const ListenOptions *o, RateLimit *rate)
{
    static char request[65536];
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof peer;
    const char *error = NULL, *stop = "none", *text = NULL;
    size_t out_size = 0U, text_len = 0U;
    const uint8_t *reply = NULL;
    int proven = 0;
    const ssize_t n = recvfrom(sock, request, sizeof request, 0, (struct sockaddr *)&peer, &peer_len);
    if (n < 0) return;
    if ((size_t)n > NIYAH_LISTEN_MAX_WIRE) {
        error = "request_too_long";
    } else if (parse_request(o, request, (size_t)n, &text, &text_len, &error, &proven)) {
        if (!rate_allow(rate)) error = "rate_limited";
        else reply = answer(rt, o, text, text_len, &out_size, &error, &stop);
    }
    if (reply != NULL && out_size > NIYAH_LISTEN_UDP_MAX_REPLY) {
        reply = NULL;
        error = "reply_too_large";
    }
    if (reply != NULL) {
        (void)sendto(sock, reply, out_size, 0, (struct sockaddr *)&peer, peer_len);
        fprintf(stderr, "request bytes_in=%zu bytes_out=%zu stop=%s\n", text_len, out_size, stop);
        return;
    }
    fprintf(stderr, "request refused=%s\n", error);
    /* Answer a refusal only to a sender that proved the token, or to this
     * machine when no token is set: never to an unproven remote address. */
    if (o->token != NULL ? proven : (ntohl(peer.sin_addr.s_addr) >> 24) == 127U) {
        char line[64];
        const int k = snprintf(line, sizeof line, "ERR %s", error);
        if (k > 0) (void)sendto(sock, line, (size_t)k, 0, (struct sockaddr *)&peer, peer_len);
    }
}

int main(int argc, char **argv)
{
    ListenOptions o;
    ListenRuntime rt;
    struct sockaddr_in addr;
    socklen_t addr_len = sizeof addr;
    const int one = 1;
    int server = -1, code = 1;
    RateLimit rate = {NULL, 0U, 0U, 0U};

    if (!parse_options(argc, argv, &o)) { usage(stderr); return 2; }
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)o.port);
    if (inet_pton(AF_INET, o.bind_address, &addr.sin_addr) != 1) {
        fprintf(stderr, "error_stage=bind_address (IPv4 dotted address expected)\n");
        return 2;
    }
    if ((ntohl(addr.sin_addr.s_addr) >> 24) != 127U && !o.allow_remote) {
        fprintf(stderr, "error_stage=bind_address %s is not a loopback address; add --allow-remote to accept other machines\n",
                o.bind_address);
        return 2;
    }
    {
        const char *token = getenv("NIYAH_LISTEN_TOKEN");
        if (token != NULL && token[0] != '\0') {
            const size_t tl = strlen(token);
            if (tl < NIYAH_LISTEN_MIN_TOKEN || tl > NIYAH_LISTEN_MAX_TOKEN || strpbrk(token, "\r\n") != NULL) {
                fprintf(stderr, "error_stage=token NIYAH_LISTEN_TOKEN must be %u to %u characters on one line\n",
                        NIYAH_LISTEN_MIN_TOKEN, NIYAH_LISTEN_MAX_TOKEN);
                return 2;
            }
            o.token = token;
            o.token_len = tl;
        }
    }
    if (o.allow_remote && o.token == NULL) {
        fprintf(stderr, "error_stage=token --allow-remote needs NIYAH_LISTEN_TOKEN (32+ random characters),"
                        " e.g. export NIYAH_LISTEN_TOKEN=$(head -c 32 /dev/urandom | base64)\n");
        return 2;
    }
    if (sidecar_unhandled(&o)) {
        fprintf(stderr, "error_stage=prompt_contract the checkpoint has prompt sidecars; pass --prompt-prefix and --prompt-suffix\n");
        return 2;
    }
    if (!runtime_create(&rt, &o)) { runtime_destroy(&rt); return 1; }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    sa.sa_handler = SIG_IGN;
    (void)sigaction(SIGPIPE, &sa, NULL);

    rate.cap = o.max_per_minute;
    rate.times = (double *)calloc(rate.cap, sizeof(double));
    if (rate.times == NULL) {
        fprintf(stderr, "error_stage=runtime_create status=out_of_memory\n");
        goto done;
    }
    server = socket(AF_INET, o.udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    if (server < 0 || setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0 ||
        bind(server, (struct sockaddr *)&addr, sizeof addr) != 0 || (!o.udp && listen(server, 16) != 0) ||
        getsockname(server, (struct sockaddr *)&addr, &addr_len) != 0) {
        const int err = errno;
        fprintf(stderr, "error_stage=listen errno=%d (%s)%s\n", err, strerror(err),
                err == EADDRINUSE ? " - another niyah-listen (or other program) already uses this port" : "");
        goto done;
    }
    fprintf(stderr, "LISTEN_READY address=%s port=%u transport=%s auth=%s max_per_minute=%zu\n", o.bind_address,
            (unsigned)ntohs(addr.sin_port), o.udp ? "udp" : "tcp", o.token != NULL ? "token" : "none", o.max_per_minute);
    if (o.allow_remote) fprintf(stderr, "warning=remote_clients_allowed traffic_is_not_encrypted\n");

    for (size_t served = 0U; !g_stop && (o.max_requests == 0U || served < o.max_requests); ++served) {
        if (o.udp) {
            serve_udp(server, &rt, &o, &rate);
            continue;
        }
        const int client = accept(server, NULL, NULL);
        if (client < 0 && errno == EINTR) {
            --served; /* a signal, not a request; the loop re-checks g_stop */
            continue;
        }
        if (client < 0) {
            fprintf(stderr, "error_stage=accept errno=%d\n", errno);
            goto done;
        }
        serve_tcp(client, &rt, &o, &rate);
        (void)close(client);
    }
    code = 0;
done:
    if (server >= 0) (void)close(server);
    free(rate.times);
    runtime_destroy(&rt);
    return code;
}
