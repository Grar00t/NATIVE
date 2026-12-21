/* Writes the expected PERSIST.TXT and prints its size and FNV-1a hash in the
 * form the kernel logs. usage: fat32-persist-host OUT */
#include "fat32_persist.h"
#include <inttypes.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    static uint8_t data[PERSIST_BYTES];
    if (argc != 2) return 2;
    for (size_t i = 0U; i < sizeof data; ++i) data[i] = persist_byte(i);
    FILE *f = fopen(argv[1], "wb");
    if (!f) return 1;
    const size_t n = fwrite(data, 1U, sizeof data, f);
    if (fclose(f) != 0 || n != sizeof data) return 1;
    printf("bytes=%u fnv1a=%016" PRIx64 "\n", PERSIST_BYTES, persist_fnv1a(data, sizeof data));
    return 0;
}
