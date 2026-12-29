/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Sulaiman Alshammari */
/* niyah-listen end to end over TCP and UDP: replies match `niyah run`,
 * refusals, loopback rule, token authentication, rate limit. */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_failed;
#define CHECK(c, what) do { if (!(c)) { ++g_failed; fprintf(stderr, "FAIL: %s\n", what); } } while (0)

static const char *g_listen, *g_cli, *g_tok, *g_ckpt;
static const char *const PROMPT = "\xd9\x85\xd9\x86 \xd9\x8a\xd9\x85\xd9\x84\xd9\x83"; /* من يملك */
static const char *const TOKEN = "0123456789abcdef0123456789abcdef-token";

/* Starts the server with extra arguments (NULL-terminated) and, if token is
 * not NULL, NIYAH_LISTEN_TOKEN set. */
static pid_t start(const char *const *extra, const char *token, int *err_fd)
{
    int fds[2];
    if (pipe(fds) != 0) return -1;
    const pid_t pid = fork();
    if (pid == 0) {
        const char *argv[40];
        int a = 0, i;
        argv[a++] = g_listen;
        argv[a++] = "--tokenizer"; argv[a++] = g_tok;
        argv[a++] = "--checkpoint"; argv[a++] = g_ckpt;
        argv[a++] = "--port"; argv[a++] = "0";
        argv[a++] = "--max-new-tokens"; argv[a++] = "16";
        for (i = 0; extra != NULL && extra[i] != NULL && a < 38; ++i) argv[a++] = extra[i];
        argv[a] = NULL;
        if (token != NULL) setenv("NIYAH_LISTEN_TOKEN", token, 1);
        else unsetenv("NIYAH_LISTEN_TOKEN");
        dup2(fds[1], 2);
        close(fds[0]);
        close(fds[1]);
        execv(g_listen, (char *const *)argv);
        _exit(127);
    }
    close(fds[1]);
    *err_fd = fds[0];
    return pid;
}

static unsigned ready_port(int fd)
{
    char buf[4096];
    size_t used = 0U;
    while (used + 1U < sizeof buf) {
        const ssize_t n = read(fd, buf + used, 1U);
        if (n <= 0) break;
        if (buf[used++] == '\n') {
            buf[used] = '\0';
            const char *p = strstr(buf, "LISTEN_READY");
            if (p != NULL && (p = strstr(p, "port=")) != NULL) return (unsigned)strtoul(p + 5, NULL, 10);
            used = 0U;
        }
    }
    return 0U;
}

static struct sockaddr_in loopback(unsigned port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

/* TCP: sends request, returns the whole reply in out. */
static size_t ask(unsigned port, const char *request, size_t size, char *out, size_t cap)
{
    struct sockaddr_in a = loopback(port);
    size_t got = 0U;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) != 0) { out[0] = '\0'; return 0U; }
    for (size_t sent = 0U; sent < size;) {
        const ssize_t n = send(fd, request + sent, size - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += (size_t)n;
    }
    for (;;) {
        const ssize_t n = recv(fd, out + got, cap - 1U - got, 0);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    out[got] = '\0';
    return got;
}

/* UDP: sends one datagram, waits up to `ms` for one back. Returns its size,
 * or 0 when none came. */
static size_t ask_udp(unsigned port, const char *request, size_t size, char *out, size_t cap, int ms)
{
    struct sockaddr_in a = loopback(port);
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    ssize_t n;
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    out[0] = '\0';
    if (fd < 0) return 0U;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sendto(fd, request, size, 0, (struct sockaddr *)&a, sizeof a);
    n = recv(fd, out, cap - 1U, 0);
    close(fd);
    if (n <= 0) return 0U;
    out[n] = '\0';
    return (size_t)n;
}

static int exit_code(pid_t pid)
{
    int status = 0;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
}

int main(int argc, char **argv)
{
    static char expected[65536], reply[65536], again[65536], big[4096], line[512];
    char command[8192];
    int err_fd = -1;
    unsigned port;
    pid_t pid;
    if (argc != 5) { fprintf(stderr, "usage: test_listen LISTEN CLI TOK CKPT\n"); return 2; }
    g_listen = argv[1]; g_cli = argv[2]; g_tok = argv[3]; g_ckpt = argv[4];
    signal(SIGPIPE, SIG_IGN);

    snprintf(command, sizeof command,
             "'%s' run --tokenizer '%s' --checkpoint '%s' --prompt '%s' --max-new-tokens 16 --temperature 0 2>/dev/null",
             g_cli, g_tok, g_ckpt, PROMPT);
    FILE *run = popen(command, "r");
    const size_t expected_size = run != NULL ? fread(expected, 1U, sizeof expected - 1U, run) : 0U;
    if (run != NULL) (void)pclose(run);
    CHECK(expected_size > 1U, "niyah run produced the reference answer");

    /* --- TCP, no token --- */
    {
        static const char *const extra[] = {"--max-requests", "4", NULL};
        pid = start(extra, NULL, &err_fd);
        port = ready_port(err_fd);
        CHECK(port != 0U, "server reported LISTEN_READY with a port");
        snprintf(line, sizeof line, "%s\n", PROMPT);
        const size_t n1 = ask(port, line, strlen(line), reply, sizeof reply);
        CHECK(n1 == expected_size && memcmp(reply, expected, n1) == 0, "reply equals niyah run output");
        memset(big, 'a', sizeof big);
        ask(port, big, sizeof big, again, sizeof again);
        CHECK(strcmp(again, "ERR request_too_long\n") == 0, "4096 bytes without a newline is refused");
        ask(port, "\n", 1U, again, sizeof again);
        CHECK(strcmp(again, "ERR empty\n") == 0, "an empty line is refused");
        const size_t n2 = ask(port, line, strlen(line), again, sizeof again);
        CHECK(n2 == n1 && memcmp(again, reply, n1) == 0, "a second request gets the same answer (state is reset)");
        CHECK(exit_code(pid) == 0, "server exits 0 after --max-requests");
        close(err_fd);
    }

    /* --- startup refusals --- */
    {
        static const char *const remote[] = {"--bind", "0.0.0.0", NULL};
        static const char *const remote_allowed[] = {"--bind", "127.0.0.1", "--allow-remote", NULL};
        pid = start(remote, NULL, &err_fd);
        CHECK(exit_code(pid) == 2, "a non-loopback address is refused without --allow-remote");
        close(err_fd);
        pid = start(remote_allowed, NULL, &err_fd);
        CHECK(exit_code(pid) == 2, "--allow-remote is refused without NIYAH_LISTEN_TOKEN");
        close(err_fd);
        pid = start(NULL, "too-short", &err_fd);
        CHECK(exit_code(pid) == 2, "a token under 32 characters is refused");
        close(err_fd);
    }

    /* --- TCP with token --- */
    {
        static const char *const extra[] = {"--max-requests", "4", NULL};
        pid = start(extra, TOKEN, &err_fd);
        port = ready_port(err_fd);
        snprintf(line, sizeof line, "%s\n", PROMPT);
        ask(port, line, strlen(line), again, sizeof again);
        CHECK(strcmp(again, "ERR unauthorized\n") == 0, "no AUTH line is refused");
        snprintf(line, sizeof line, "AUTH %sX\n%s\n", TOKEN, PROMPT);
        ask(port, line, strlen(line), again, sizeof again);
        CHECK(strcmp(again, "ERR unauthorized\n") == 0, "a wrong token is refused");
        snprintf(line, sizeof line, "AUTH %.31s\n%s\n", TOKEN, PROMPT);
        ask(port, line, strlen(line), again, sizeof again);
        CHECK(strcmp(again, "ERR unauthorized\n") == 0, "a prefix of the token is refused");
        snprintf(line, sizeof line, "AUTH %s\r\n%s\n", TOKEN, PROMPT);
        const size_t n = ask(port, line, strlen(line), again, sizeof again);
        CHECK(n == expected_size && memcmp(again, expected, n) == 0, "the right token gets the same answer as niyah run");
        CHECK(exit_code(pid) == 0, "token server exits 0");
        close(err_fd);
    }

    /* --- rate limit --- */
    {
        static const char *const extra[] = {"--max-requests", "3", "--max-per-minute", "2", NULL};
        pid = start(extra, NULL, &err_fd);
        port = ready_port(err_fd);
        snprintf(line, sizeof line, "%s\n", PROMPT);
        ask(port, line, strlen(line), again, sizeof again);
        ask(port, line, strlen(line), again, sizeof again);
        ask(port, line, strlen(line), again, sizeof again);
        CHECK(strcmp(again, "ERR rate_limited\n") == 0, "the third request in a minute is refused at 2 per minute");
        CHECK(exit_code(pid) == 0, "rate-limited server exits 0");
        close(err_fd);
    }

    /* --- UDP --- */
    {
        static const char *const extra[] = {"--udp", "--max-requests", "3", NULL};
        pid = start(extra, TOKEN, &err_fd);
        port = ready_port(err_fd);
        snprintf(line, sizeof line, "%s\n", PROMPT);
        CHECK(ask_udp(port, line, strlen(line), again, sizeof again, 1500) == 0U,
              "UDP without the token gets no reply at all");
        snprintf(line, sizeof line, "AUTH %s\n%s", TOKEN, PROMPT);
        const size_t n = ask_udp(port, line, strlen(line), again, sizeof again, 5000);
        /* A UDP reply carries the text without the TCP line ending. */
        CHECK(n + 1U == expected_size && memcmp(again, expected, n) == 0, "UDP with the token gets the niyah run answer");
        snprintf(line, sizeof line, "AUTH %s\n\n", TOKEN);
        ask_udp(port, line, strlen(line), again, sizeof again, 5000);
        CHECK(strcmp(again, "ERR empty") == 0, "an authenticated empty UDP request gets an ERR reply");
        CHECK(exit_code(pid) == 0, "UDP server exits 0 after --max-requests");
        close(err_fd);
    }

    printf("NIYAH_LISTEN_TEST=%s\n", g_failed == 0 ? "PASS" : "FAIL");
    return g_failed != 0;
}
