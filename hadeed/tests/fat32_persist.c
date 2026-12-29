/* The kernel side of fat32-persist-boot: the first boot writes through the
 * terminal commands and the file API, the second only reads. */
#include "fat32_persist.h"
#include "fat32.h"
#include "hw_io.h"

static uint8_t want[PERSIST_BYTES], got[PERSIST_BYTES + 1U];

static int holds(const struct fat32_fs *fs, const char *path, const uint8_t *data, size_t size)
{
    size_t n = 0U;
    if (fat32_read_file(fs, path, got, sizeof got, &n) != FAT32_OK || n != size) return 0;
    for (size_t i = 0U; i < size; ++i)
        if (got[i] != data[i]) return 0;
    return 1;
}

static int holds_text(const struct fat32_fs *fs, const char *path, const char *text)
{
    size_t n = 0U;
    while (text[n]) ++n;
    return holds(fs, path, (const uint8_t *)text, n);
}

static int failed(void (*log)(const char *), const char *what)
{
    log("FAT32_PERSIST_FAIL ");
    log(what);
    log("\n");
    return -1;
}

/* Logs the size and hash of the bytes read back, not of the expected ones. */
static int check_all(const struct fat32_fs *fs, void (*log)(const char *))
{
    static const char hex[] = "0123456789abcdef";
    struct fat32_dirent entry;
    char number[24];
    size_t n = 0U, digits = 0U;

    for (size_t i = 0U; i < PERSIST_BYTES; ++i) want[i] = persist_byte(i);
    if (fat32_stat(fs, "D:\\TESTDIR", &entry) != FAT32_OK || !(entry.attr & FAT32_ATTR_DIRECTORY))
        return failed(log, "TESTDIR");
    if (!holds_text(fs, "D:\\TESTDIR\\SHELL.TXT", "hello\nworld\n")) return failed(log, "SHELL.TXT");
    if (fat32_stat(fs, "D:\\TMP.TXT", &entry) != FAT32_ERR_NOT_FOUND) return failed(log, "TMP.TXT");
    if (fat32_read_file(fs, "D:\\TESTDIR\\PERSIST.TXT", got, sizeof got, &n) != FAT32_OK)
        return failed(log, "PERSIST.TXT read");
    const uint64_t hash = persist_fnv1a(got, n);
    log("FAT32_PERSIST bytes=");
    size_t v = n;
    do { number[sizeof number - 2U - digits++] = (char)('0' + v % 10U); v /= 10U; } while (v);
    number[sizeof number - 1U] = '\0';
    log(number + sizeof number - 1U - digits);
    log(" fnv1a=");
    for (unsigned i = 0U; i < 16U; ++i) number[i] = hex[(hash >> (60U - 4U * i)) & 0xFU];
    number[16] = '\0';
    log(number);
    log("\n");
    return holds(fs, "D:\\TESTDIR\\PERSIST.TXT", want, PERSIST_BYTES) ? 0 : failed(log, "PERSIST.TXT bytes");
}

int fat32_persist_write(const struct fat32_fs *fs, void (*run)(const char *), void (*log)(const char *))
{
    static const char path[] = "D:\\TESTDIR\\PERSIST.TXT";
    struct fat32_dirent entry;
    if (!fs || !fs->write_sector || !fs->flush) return failed(log, "D: is not writable");
    for (size_t i = 0U; i < PERSIST_BYTES; ++i) want[i] = persist_byte(i);

    run("mkdir D:\\TESTDIR");
    if (fat32_write_file(fs, path, 0U, want, PERSIST_PART1, FAT32_WRITE_CREATE | FAT32_WRITE_TRUNC) != FAT32_OK ||
        fat32_write_file(fs, path, 0U, want + PERSIST_PART1, PERSIST_PART2 - PERSIST_PART1, FAT32_WRITE_APPEND) != FAT32_OK ||
        fat32_write_file(fs, path, 0U, want + PERSIST_PART2, PERSIST_BYTES - PERSIST_PART2, FAT32_WRITE_APPEND) != FAT32_OK)
        return failed(log, "PERSIST.TXT write");
    run("write D:\\TESTDIR\\SHELL.TXT hello");
    run("append D:\\TESTDIR\\SHELL.TXT world");
    run("write D:\\TMP.TXT first");
    if (!holds_text(fs, "D:\\TMP.TXT", "first\n")) return failed(log, "TMP.TXT create");
    run("write D:\\TMP.TXT second text");
    if (!holds_text(fs, "D:\\TMP.TXT", "second text\n")) return failed(log, "TMP.TXT overwrite");
    run("rm D:\\TMP.TXT");
    if (fat32_stat(fs, "D:\\TMP.TXT", &entry) != FAT32_ERR_NOT_FOUND) return failed(log, "TMP.TXT rm");
    run("sync");
    if (check_all(fs, log) != 0) return -1;
    if (fat32_sync(fs) != FAT32_OK) return failed(log, "sync");
    log("FAT32_PERSIST_write=PASS\n");
    return 0;
}

int fat32_persist_verify(const struct fat32_fs *fs, void (*log)(const char *))
{
    if (!fs) return failed(log, "D: is not mounted");
    if (check_all(fs, log) != 0) return -1;
    log("FAT32_PERSIST_verify=PASS\n");
    return 0;
}

/* The ACPI soft-off port SeaBIOS sets up on QEMU's "pc" machine. */
void fat32_persist_power_off(void)
{
    hw_outw(0x604U, 0x2000U);
    for (;;) __asm__ volatile("cli; hlt");
}
