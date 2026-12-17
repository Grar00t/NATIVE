#include <stdint.h>
#include <stdio.h>

#define MULTI_BYTES 16384U

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s HELLO.TXT MULTI.BIN\n", argv[0]);
        return 2;
    }

    FILE *f1 = fopen(argv[1], "wb");
    if (!f1) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    static const char hello[] = "HADEED FAT32 OK\n";
    if (fwrite(hello, 1U, sizeof(hello) - 1U, f1) != sizeof(hello) - 1U || fclose(f1) != 0) {
        fprintf(stderr, "write failed for %s\n", argv[1]);
        return 1;
    }

    FILE *f2 = fopen(argv[2], "wb");
    if (!f2) {
        fprintf(stderr, "cannot open %s\n", argv[2]);
        return 1;
    }
    uint8_t buf[MULTI_BYTES];
    for (size_t i = 0U; i < MULTI_BYTES; ++i) {
        buf[i] = (uint8_t)((i * 7U + 3U) & 0xFFU);
    }
    if (fwrite(buf, 1U, MULTI_BYTES, f2) != MULTI_BYTES || fclose(f2) != 0) {
        fprintf(stderr, "write failed for %s\n", argv[2]);
        return 1;
    }
    return 0;
}
