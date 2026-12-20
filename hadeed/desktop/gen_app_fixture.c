/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Writes the two files the desktop check opens from the test disk: a bilingual
 * text and a 64x48 QOI picture of four flat quadrants. */
#include <stdio.h>
#include <string.h>

#define W 64
#define H 48

static int save(const char *path, const void *data, size_t size)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 1;
    const int short_write = fwrite(data, 1U, size, f) != size;
    return fclose(f) != 0 || short_write;
}

int main(int argc, char **argv)
{
    static const char note[] =
        "نظام حديد يعمل بلا نظام تشغيل آخر.\n"
        "The document window wraps long lines at spaces, and each paragraph takes the "
        "direction of its first letter.\n"
        "\n"
        "النص العربي مع English والأرقام 2026 في سطر واحد، ويلتف السطر الطويل عند المسافات "
        "دون قطع الكلمات.\n";
    static const unsigned char color[4][3] = {
        {200, 30, 30}, {30, 160, 60}, {40, 70, 200}, {240, 200, 40}};
    unsigned char qoi[14 + H * 2 * 5 + 8] = {
        'q', 'o', 'i', 'f', 0, 0, 0, W, 0, 0, 0, H, 3, 0};
    size_t n = 14;
    if (argc != 3) {
        fprintf(stderr, "usage: %s NOTE.TXT PIC.QOI\n", argv[0]);
        return 2;
    }
    for (int y = 0; y < H; ++y)
        for (int half = 0; half < 2; ++half) {
            qoi[n++] = 0xfe;
            memcpy(qoi + n, color[(y >= H / 2) * 2 + half], 3);
            n += 3;
            qoi[n++] = 0xc0 | (W / 2 - 2); /* the rest of the half row */
        }
    memset(qoi + n, 0, 7);
    qoi[n + 7] = 1;
    if (save(argv[1], note, sizeof note - 1U) || save(argv[2], qoi, n + 8U)) {
        fprintf(stderr, "cannot write the fixture\n");
        return 1;
    }
    return 0;
}
