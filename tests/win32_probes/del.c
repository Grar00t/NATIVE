/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * File probe: DeleteFileA, FlushFileBuffers and CREATE_NEW on VICTIM.TXT and
 * GONE.BIN of a FAT32 D:, and writes. Leaves VICTIM.TXT new and empty,
 * GONE.BIN deleted, "one two" and a newline in WROTE.TXT, and 5000 bytes of
 * 'w' in SUB/DEEP.TXT. C streams leave 3000 of 'c' and a newline in CRT.TXT, and
 * "at exit" in LEFT.TXT, which is never closed. */
#include "probe_win32.h"

static int failures;

static void check(const char *what, int ok)
{
    printf("DEL %s %s error=%lu\n", ok ? "ok  " : "FAIL", what, GetLastError());
    if (!ok) ++failures;
}

static HANDLE open_file(const char *name, DWORD creation)
{
    return CreateFileA(name, GENERIC_READ, FILE_SHARE_ALL, NULL, creation, 0, NULL);
}

static HANDLE open_for(const char *name, DWORD access, DWORD creation)
{
    return CreateFileA(name, access, FILE_SHARE_ALL, NULL, creation, 0, NULL);
}

static int put(HANDLE h, const char *s, DWORD n)
{
    DWORD done = 99;
    return WriteFile(h, s, n, &done, NULL) && done == n && GetLastError() == 0;
}

static void check_writes(void)
{
    static volatile char block[5000]; /* volatile: no memset to import */
    char got[16];
    DWORD n = 0;
    HANDLE h = open_for("D:\\WROTE.TXT", GENERIC_READ | GENERIC_WRITE, CREATE_ALWAYS);
    check("create always, new file", h != INVALID_HANDLE_VALUE && GetLastError() == 0);
    check("write", put(h, "old content", 11));
    check("close written file", CloseHandle(h));
    h = open_for("D:\\WROTE.TXT", GENERIC_READ | GENERIC_WRITE, CREATE_ALWAYS);
    check("create always, existing file", h != INVALID_HANDLE_VALUE && GetLastError() == 183);
    check("write after truncate", put(h, "one", 3));
    HANDLE a = open_for("D:\\WROTE.TXT", FILE_APPEND_DATA, OPEN_ALWAYS);
    check("open always for append", a != INVALID_HANDLE_VALUE && GetLastError() == 183);
    check("append", put(a, " two\n", 5));
    check("read what another handle wrote", ReadFile(h, got, sizeof got, &n, NULL) && n == 5 && got[1] == 't');
    check("flush writes", FlushFileBuffers(a) && CloseHandle(a) && CloseHandle(h));
    h = open_for("D:\\WROTE.TXT", GENERIC_READ, OPEN_EXISTING);
    check("read back", ReadFile(h, got, sizeof got, &n, NULL) && n == 8 && got[0] == 'o' && got[7] == '\n');
    check("write to a read-only handle", !WriteFile(h, "x", 1, &n, NULL) && n == 0 && GetLastError() == 5);
    check("close read handle", CloseHandle(h));
    for (int i = 0; i < 5000; ++i) block[i] = 'w';
    h = open_for("D:\\SUB\\DEEP.TXT", GENERIC_WRITE, CREATE_NEW);
    check("create new for writing", h != INVALID_HANDLE_VALUE && GetLastError() == 0);
    check("write several clusters", put(h, (const char *)block, 5000) && CloseHandle(h));
    check("truncate missing file", open_for("D:\\NONE.TXT", GENERIC_WRITE, TRUNCATE_EXISTING) ==
          INVALID_HANDLE_VALUE && GetLastError() == 2);
    check("truncate missing file in SUB", open_for("D:\\SUB\\NONE.TXT", GENERIC_WRITE, TRUNCATE_EXISTING) ==
          INVALID_HANDLE_VALUE && GetLastError() == 2);
    check("truncate in missing directory", open_for("D:\\NODIR\\A.TXT", GENERIC_WRITE, TRUNCATE_EXISTING) ==
          INVALID_HANDLE_VALUE && GetLastError() == 3);
    check("create always in missing directory", open_for("D:\\NODIR\\A.TXT", GENERIC_WRITE, CREATE_ALWAYS) ==
          INVALID_HANDLE_VALUE && GetLastError() == 3);
}

static void check_streams(void)
{
    static char text[3001];
    char got[8] = { 0 };
    for (int i = 0; i < 3000; ++i) text[i] = 'c';
    FILE *f = fopen("D:\\CRT.TXT", "w");
    check("fopen for writing", f != NULL);
    if (f == NULL) return;
    check("fprintf past 1 KiB", fprintf(f, "%s\n", text) == 3001);
    check("fclose", fclose(f) == 0);
    HANDLE h = open_file("D:\\CRT.TXT", OPEN_EXISTING);
    DWORD n = 0;
    check("CreateFileA sees the stream's file", ReadFile(h, got, 4, &n, NULL) && n == 4 && got[3] == 'c' &&
          GetFileSize(h, NULL) == 3001 && CloseHandle(h));
    f = fopen("D:\\TEMP.TXT", "w");
    check("remove", f != NULL && fclose(f) == 0 && remove("D:\\TEMP.TXT") == 0 &&
          open_file("D:\\TEMP.TXT", OPEN_EXISTING) == INVALID_HANDLE_VALUE);
    check("fopen in missing directory", fopen("D:\\NODIR\\A.TXT", "w") == NULL);
    f = fopen("LEFT.TXT", "w");
    check("a file left open", f != NULL && fputs("at exit\n", f) >= 0);
}

int main(void)
{
    HANDLE h = open_file("D:\\VICTIM.TXT", OPEN_EXISTING);
    check("open existing", h != INVALID_HANDLE_VALUE);
    check("flush", FlushFileBuffers(h) && GetLastError() == 0);
    check("delete while open is refused", !DeleteFileA("d:/victim.txt") && GetLastError() == 32);
    check("close", CloseHandle(h));
    check("flush closed handle", !FlushFileBuffers(h) && GetLastError() == 6);
    check("delete", DeleteFileA("D:\\VICTIM.TXT") && GetLastError() == 0);
    check("deleted file is gone", open_file("D:\\VICTIM.TXT", OPEN_EXISTING) == INVALID_HANDLE_VALUE &&
          GetLastError() == 2);
    check("delete missing", !DeleteFileA("D:\\VICTIM.TXT") && GetLastError() == 2);
    h = open_file("D:\\VICTIM.TXT", CREATE_NEW);
    check("create new after delete", h != INVALID_HANDLE_VALUE && GetLastError() == 0);
    check("flush new file", FlushFileBuffers(h));
    check("close new file", CloseHandle(h));
    check("create new again", open_file("D:\\VICTIM.TXT", CREATE_NEW) == INVALID_HANDLE_VALUE &&
          GetLastError() == 80);
    check("create new in missing directory",
          open_file("D:\\NODIR\\A.TXT", CREATE_NEW) == INVALID_HANDLE_VALUE && GetLastError() == 3);
    check("delete directory", !DeleteFileA("D:\\SUB") && GetLastError() == 5);
    check("delete on unmounted drive", !DeleteFileA("C:\\VICTIM.TXT") && GetLastError() == 21);
    check("delete by bare name is on D:", DeleteFileA("GONE.BIN"));
    check_writes();
    check_streams();
    if (failures == 0) puts("DEL_PROBE=PASS");
    return failures;
}
