// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
//
// Decimal numbers with six places, kept as whole millionths: 0.1 + 0.2 is
// exactly 0.3. The kernel uses no floating point. Products and quotients are
// rounded half away from zero; a result out of range is an error, never a
// wrapped value.
#pragma once
#include <stdint.h>

namespace ui {

using Number = int64_t;
constexpr int number_places = 6;
constexpr Number number_one = 1'000'000;
constexpr int number_chars = 24; // the longest text and its terminator

// a * b / c through a 128-bit product. False when it does not fit or c is 0.
inline bool multiply_divide(Number a, Number b, Number c, Number &out)
{
    if (c == 0) return false;
    const bool negative = ((a < 0) != (b < 0)) != (c < 0);
    const auto size = [](Number v) { return v < 0 ? 0 - static_cast<uint64_t>(v) : static_cast<uint64_t>(v); };
    const uint64_t divisor = size(c);
    uint64_t low = size(a), high;
    __asm__("mulq %2" : "+a"(low), "=d"(high) : "r"(size(b)) : "cc");
    if (__builtin_add_overflow(low, divisor / 2, &low)) ++high;
    if (high >= divisor) return false;
    uint64_t rest;
    __asm__("divq %2" : "+a"(low), "=d"(rest) : "r"(divisor), "1"(high) : "cc");
    if (low > static_cast<uint64_t>(INT64_MAX)) return false;
    out = negative ? -static_cast<Number>(low) : static_cast<Number>(low);
    return true;
}

// Reads digits[.digits] and moves s past them. False when there is no digit
// or the number is out of range.
inline bool read_number(const char *&s, Number &out)
{
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (!digit(*s) && !(*s == '.' && digit(s[1]))) return false;
    Number value = 0;
    const auto push = [&value](int d) {
        return !__builtin_mul_overflow(value, Number{10}, &value) && !__builtin_add_overflow(value, Number{d}, &value);
    };
    for (; digit(*s); ++s) if (!push(*s - '0')) return false;
    int places = 0;
    bool up = false;
    if (*s == '.')
        for (++s; digit(*s); ++s) {
            if (places < number_places) { if (!push(*s - '0')) return false; }
            else if (places == number_places) up = *s >= '5';
            if (places <= number_places) ++places;
        }
    for (; places < number_places; ++places) if (!push(0)) return false;
    if (up && __builtin_add_overflow(value, Number{1}, &value)) return false;
    out = value;
    return true;
}

inline void write_number(Number value, char (&out)[number_chars])
{
    char back[number_chars];
    int n = 0, used = 0;
    uint64_t rest = value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value);
    bool shown = false;
    for (int place = 0; place < number_places; ++place, rest /= 10) {
        const char d = static_cast<char>('0' + rest % 10);
        if (shown || d != '0') { back[n++] = d; shown = true; }
    }
    if (shown) back[n++] = '.';
    do { back[n++] = static_cast<char>('0' + rest % 10); rest /= 10; } while (rest);
    if (value < 0) out[used++] = '-';
    while (n) out[used++] = back[--n];
    out[used] = '\0';
}

} // namespace ui
