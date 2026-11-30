/* A rate-limited SearXNG host: back off between attempts, not after the last.
 * nanosleep is replaced so the test records waits instead of sleeping. */
#include <time.h>
int test_nanosleep(const struct timespec *req, struct timespec *rem);
#define nanosleep test_nanosleep
#include "../Core_CPP/casper_rag.c"
#undef nanosleep
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>

static unsigned waits[16];
static int n_waits;

int test_nanosleep(const struct timespec *req, struct timespec *rem) {
    (void)rem;
    if (n_waits < 16)
        waits[n_waits++] = (unsigned)(req->tv_sec * 1000 + req->tv_nsec / 1000000);
    return 0;
}

/* Answers each of three connections with 429 and a short body. */
static void serve_rate_limited(int server) {
    static const char response[] =
        "HTTP/1.0 429 Too Many Requests\r\nContent-Length: 4\r\n\r\nbusy";
    int i;
    alarm(10);
    for (i = 0; i < RAG_MAX_ATTEMPTS; ++i) {
        char request[2048] = {0};
        size_t used = 0;
        int conn = accept(server, NULL, NULL);
        if (conn < 0) _exit(3);
        while (used < sizeof request - 1 && !strstr(request, "\r\n\r\n")) {
            ssize_t n = read(conn, request + used, sizeof request - 1 - used);
            if (n <= 0) _exit(3);
            used += (size_t)n;
        }
        if (write(conn, response, sizeof response - 1) != (ssize_t)(sizeof response - 1)) _exit(4);
        close(conn);
    }
    _exit(0);
}

int main(void) {
    struct sockaddr_in a = {0};
    socklen_t len = sizeof a;
    char host[32];
    int server = socket(AF_INET, SOCK_STREAM, 0), status = 0, i, failed = 0;
    unsigned backoff_seen[RAG_MAX_ATTEMPTS] = {0};
    pid_t child;
    RagCtx *ctx;

    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (server < 0 || bind(server, (struct sockaddr *)&a, sizeof a) || listen(server, 4) ||
        getsockname(server, (struct sockaddr *)&a, &len)) return 2;
    child = fork();
    if (child < 0) return 2;
    if (child == 0) serve_rate_limited(server);
    close(server);

    (void)snprintf(host, sizeof host, "127.0.0.1:%u", (unsigned)ntohs(a.sin_port));
    if (setenv("SEARXNG_HOST", host, 1) != 0) return 2;
    ctx = casper_rag_query("abc", RAG_BACKEND_SEARXNG, NULL);
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status)) {
        fprintf(stderr, "FAIL server did not see %d requests\n", RAG_MAX_ATTEMPTS);
        ++failed;
    }
    if (!ctx || ctx->n_results != 0) { fprintf(stderr, "FAIL query result\n"); ++failed; }

    /* Back-offs are RAG_BACKOFF_BASE_MS << k. The request spacing waits just
     * under RAG_MIN_INTERVAL_MS, because the recorded waits take no time. */
    for (i = 0; i < n_waits; ++i) {
        int k;
        for (k = 0; k < RAG_MAX_ATTEMPTS; ++k)
            if (waits[i] == (RAG_BACKOFF_BASE_MS << k)) ++backoff_seen[k];
    }
    for (i = 0; i < RAG_MAX_ATTEMPTS; ++i) {
        unsigned want = i < RAG_MAX_ATTEMPTS - 1 ? 1u : 0u;
        if (backoff_seen[i] != want) {
            fprintf(stderr, "FAIL %u ms back-off seen %u times, expected %u\n",
                    RAG_BACKOFF_BASE_MS << i, backoff_seen[i], want);
            ++failed;
        }
    }
    if (!ctx || ctx->n_steps < 2 ||
        !strstr(ctx->trace[ctx->n_steps - 2].detail, "rate-limited on all")) {
        fprintf(stderr, "FAIL final trace step\n");
        ++failed;
    }
    if (failed) {
        for (i = 0; ctx && i < ctx->n_steps; ++i) fprintf(stderr, "  trace: %s\n", ctx->trace[i].detail);
        for (i = 0; i < n_waits; ++i) fprintf(stderr, "  wait: %u ms\n", waits[i]);
    }
    casper_rag_free(ctx);
    if (!failed) puts("RAG_RETRY_REGRESSION=PASS");
    return failed ? 1 : 0;
}
