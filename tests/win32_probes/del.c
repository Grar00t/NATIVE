/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * File probe: DeleteFileA, FlushFileBuffers and CREATE_NEW on VICTIM.TXT and
 * GONE.BIN of a FAT32 D:. Leaves VICTIM.TXT new and empty, GONE.BIN deleted. */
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
    if (failures == 0) puts("DEL_PROBE=PASS");
    return failures;
}
