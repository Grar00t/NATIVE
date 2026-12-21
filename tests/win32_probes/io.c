/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * Console probe: every way a program writes to stdout and stderr, then
 * fgets on stdin. */
#include "probe_win32.h"

int main(void)
{
    char line[64] = "";
    fprintf(stderr, "E1 fprintf\n");
    fputs("E2 fputs\n", stderr);
    fputc('E', stderr);
    fputc('3', stderr);
    fputc('\n', stderr);
    fwrite("E4 fwrite\n", 1, 10, stderr);
    fprintf(stdout, "O1 fprintf\n");
    puts("O2 puts");
    DWORD got = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), "E5 WriteFile\n", 13, &got, NULL);
    char *r = fgets(line, sizeof line, stdin);
    printf("fgets=%s line=[%s]\n", r ? "ok" : "NULL", line);
    return 0;
}
