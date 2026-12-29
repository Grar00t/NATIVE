/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * Console probe: scanf on stdin, sscanf on a string, vfprintf through a
 * program's own variadic wrapper. */
#include "probe_win32.h"

static int report(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return n;
}

int main(void)
{
    int a = 0, b = 0;
    char word[16] = "";
    unsigned hex = 0;
    const int got = scanf("%d %d %15s", &a, &b, word);
    report("scanf=%d a=%d b=%d word=%s\n", got, a, b, word);
    const int got2 = sscanf("key=0x2a rest", "key=%x", &hex);
    report("sscanf=%d hex=%u\n", got2, hex);
    return a + b;
}
