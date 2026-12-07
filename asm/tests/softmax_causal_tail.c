#include <stdint.h>

#define ROWS 16u
#define MAX_T 32u
#define M_VALUE 0x4000u
#define POISON 0xa5a5u

extern const uint32_t nx_softmax_lut[256];
extern uint32_t nx_softmax_avx2_p16(const int32_t *scores, uint16_t *prob,
                                    uint32_t t, uint32_t m, uint32_t q0);

static _Alignas(64) int32_t scores[ROWS * MAX_T];
static _Alignas(64) uint16_t actual[ROWS * MAX_T + 8u];
static _Alignas(64) uint16_t expected[ROWS * MAX_T];

static long raw_write(const char *data, unsigned long length)
{
    long result;
    __asm__ __volatile__("syscall"
                         : "=a"(result)
                         : "a"(1L), "D"(1L), "S"(data), "d"(length)
                         : "rcx", "r11", "memory");
    return result;
}

static void write_all(const char *data, unsigned long length)
{
    while (length != 0u) {
        long n = raw_write(data, length);
        if (n <= 0)
            break;
        data += (unsigned long)n;
        length -= (unsigned long)n;
    }
}

static int avx2_available(void)
{
    uint32_t a, b, c, d;
    uint32_t xcr0_low, xcr0_high;

    __asm__ __volatile__("cpuid"
                         : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                         : "a"(1u), "c"(0u));
    if ((c & (1u << 27)) == 0u || (c & (1u << 28)) == 0u)
        return 0;
    __asm__ __volatile__("xgetbv"
                         : "=a"(xcr0_low), "=d"(xcr0_high)
                         : "c"(0u));
    (void)xcr0_high;
    if ((xcr0_low & 0x6u) != 0x6u)
        return 0;
    __asm__ __volatile__("cpuid"
                         : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                         : "a"(7u), "c"(0u));
    return (b & (1u << 5)) != 0u;
}

static uint32_t visible_keys(uint32_t q0, uint32_t row)
{
    return q0 + row + 1u;
}

static void make_case(uint32_t t, uint32_t q0)
{
    uint32_t row, key;
    for (row = 0; row < ROWS; ++row) {
        uint32_t visible = visible_keys(q0, row);
        if (visible > t)
            visible = t;
        for (key = 0; key < t; ++key) {
            uint32_t index = row * t + key;
            if (key < visible) {
                uint32_t spread = (row * 104729u + key * 7919u) % 400000u;
                scores[index] = (int32_t)(-500000 - (int32_t)spread);
            } else {
                /* Valid K2 score range, deliberately larger than visible scores. */
                scores[index] = 900000;
            }
        }
    }
}

static void scalar_reference(uint32_t t, uint32_t q0)
{
    const uint64_t numerator = 65535ull << 37;
    const uint64_t tclamp = (5888ull * 524288ull + M_VALUE - 1u) / M_VALUE;
    uint32_t row, key;

    for (row = 0; row < ROWS; ++row) {
        uint32_t visible = visible_keys(q0, row);
        int32_t maximum;
        uint32_t exponent[ MAX_T ];
        uint64_t sum = 0;
        uint64_t reciprocal;
        if (visible > t)
            visible = t;
        maximum = scores[row * t];
        for (key = 1; key < visible; ++key) {
            int32_t value = scores[row * t + key];
            if (value > maximum)
                maximum = value;
        }
        for (key = 0; key < visible; ++key) {
            uint64_t difference = (uint64_t)((int64_t)maximum - scores[row * t + key]);
            uint64_t step;
            uint32_t v, shift, e;
            if (difference > tclamp)
                difference = tclamp;
            step = difference * M_VALUE + 0x40000u;
            v = (uint32_t)(step >> 19);
            shift = v >> 8;
            e = shift >= 32u ? 0u : nx_softmax_lut[v & 255u] >> shift;
            exponent[key] = e;
            sum += e;
        }
        reciprocal = numerator / sum;
        for (key = 0; key < t; ++key) {
            uint64_t p = 0;
            if (key < visible)
                p = ((uint64_t)exponent[key] * reciprocal + (1ull << 36)) >> 37;
            expected[row * t + key] = (uint16_t)p;
        }
    }
}

static uint64_t digest(const uint16_t *values, uint32_t count)
{
    uint64_t hash = 14695981039346656037ull;
    uint32_t i;
    for (i = 0; i < count; ++i) {
        uint16_t value = values[i];
        hash = (hash ^ (uint8_t)value) * 1099511628211ull;
        hash = (hash ^ (uint8_t)(value >> 8)) * 1099511628211ull;
    }
    return hash;
}

static void append_u32(char *buffer, unsigned *length, uint32_t value)
{
    char digits[10];
    unsigned n = 0;
    do {
        digits[n++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    while (n != 0u)
        buffer[(*length)++] = digits[--n];
}

static void append_hex64(char *buffer, unsigned *length, uint64_t value)
{
    static const char hex[] = "0123456789abcdef";
    int shift;
    for (shift = 60; shift >= 0; shift -= 4)
        buffer[(*length)++] = hex[(value >> (unsigned)shift) & 15u];
}

static int run_case(uint32_t n)
{
    uint32_t t = n == 31u ? 32u : 16u;
    uint32_t q0 = n == 31u ? 15u : 0u;
    uint32_t count = ROWS * t;
    uint32_t i;
    uint64_t expected_hash, actual_hash;
    char line[128];
    unsigned length = 0;

    make_case(t, q0);
    scalar_reference(t, q0);
    for (i = 0; i < ROWS * MAX_T + 8u; ++i)
        actual[i] = POISON;
    if (nx_softmax_avx2_p16(scores, actual, t, M_VALUE, q0) != 0u)
        return 1;
    for (i = 0; i < count; ++i) {
        if (actual[i] != expected[i])
            return 1;
    }
    for (i = count; i < ROWS * MAX_T + 8u; ++i) {
        if (actual[i] != POISON)
            return 1;
    }
    expected_hash = digest(expected, count);
    actual_hash = digest(actual, count);
    if (expected_hash != actual_hash)
        return 1;

    line[length++] = 'N'; line[length++] = '=';
    append_u32(line, &length, n);
    line[length++] = " target-row-prefix="[0];
    append_u32(line, &length, n);
    line[length++] = ' ';
    line[length++] = 'o'; line[length++] = 'r'; line[length++] = 'a';
    line[length++] = 'c'; line[length++] = 'l'; line[length++] = 'e';
    line[length++] = '=';
    append_hex64(line, &length, expected_hash);
    line[length++] = ' ';
    line[length++] = 'a'; line[length++] = 'v'; line[length++] = 'x';
    line[length++] = '2'; line[length++] = '=';
    append_hex64(line, &length, actual_hash);
    line[length++] = ' ';
    line[length++] = 'P'; line[length++] = 'A'; line[length++] = 'S';
    line[length++] = 'S'; line[length++] = '\n';
    write_all(line, length);
    return 0;
}

int main(void)
{
    static const uint32_t boundaries[] = {1u, 2u, 3u, 7u, 9u, 13u, 15u, 31u};
    unsigned i;
    if (!avx2_available()) {
        write_all("SKIP: AVX2 is unavailable\n", 26u);
        return 77;
    }
    for (i = 0; i < sizeof(boundaries) / sizeof(boundaries[0]); ++i) {
        if (run_case(boundaries[i]) != 0) {
            write_all("FAIL: causal softmax boundary case\n", 36u);
            return 1;
        }
    }
    return 0;
}

/* Freestanding fixture: no libc, heap, or host imports. */
