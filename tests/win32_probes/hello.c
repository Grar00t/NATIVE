/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * Console probe: argv, heap, snprintf, both streams, a line of stdin and the
 * exit code. */
#include "probe_win32.h"

int main(int argc, char **argv)
{
    char line[64];
    char *buf = malloc(128);
    const DWORD t0 = GetTickCount();
    const DWORD t1 = GetTickCount();
    snprintf(buf, 128, "args=%d tick=%s", argc, t1 >= t0 ? "monotonic" : "backwards");
    printf("%s\n", buf);
    fprintf(stderr, "stderr ok\n");
    if (fgets(line, sizeof line, stdin)) printf("read: %s", line);
    free(buf);
    return argc > 1 ? atoi(argv[1]) : 0;
}
