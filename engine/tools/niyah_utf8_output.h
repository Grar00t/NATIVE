#ifndef NIYAH_UTF8_OUTPUT_H
#define NIYAH_UTF8_OUTPUT_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#if defined(NIYAH_UTF8_OUTPUT_EXPORT)
#define NIYAH_UTF8_API
#else
#define NIYAH_UTF8_API static inline
#endif

/* Trim only an incomplete prefix that can still become a valid Unicode scalar. */
NIYAH_UTF8_API size_t niyah_utf8_truncated_suffix(const uint8_t *bytes, size_t length)
{
    size_t start;
    size_t actual;
    size_t expected = 0U;
    uint8_t lead;
    uint8_t min_second = UINT8_C(0x80);
    uint8_t max_second = UINT8_C(0xBF);
    size_t i;

    if (bytes == NULL || length == 0U) {
        return 0U;
    }

    start = length - 1U;
    while (start > 0U && (bytes[start] & UINT8_C(0xC0)) == UINT8_C(0x80) && (length - start) < 4U) {
        --start;
    }

    lead = bytes[start];
    actual = length - start;

    if (lead >= UINT8_C(0xC2) && lead <= UINT8_C(0xDF)) {
        expected = 2U; /* Arabic and standard 2-byte sequences */
    } else if (lead >= UINT8_C(0xE0) && lead <= UINT8_C(0xEF)) {
        expected = 3U;
        if (lead == UINT8_C(0xE0)) {
            min_second = UINT8_C(0xA0);
        } else if (lead == UINT8_C(0xED)) {
            max_second = UINT8_C(0x9F);
        }
    } else if (lead >= UINT8_C(0xF0) && lead <= UINT8_C(0xF4)) {
        expected = 4U;
        if (lead == UINT8_C(0xF0)) {
            min_second = UINT8_C(0x90);
        } else if (lead == UINT8_C(0xF4)) {
            max_second = UINT8_C(0x8F);
        }
    } else {
        return 0U; /* Invalid lead byte or ASCII */
    }

    if (actual >= expected) {
        return 0U; /* Complete sequence */
    }

    /* Already overlong, surrogate, or out-of-range prefixes must fail validation,
     * even if the generation budget ended before their final continuation. */
    if (actual > 1U &&
        (bytes[start + 1U] < min_second || bytes[start + 1U] > max_second)) {
        return 0U;
    }

    for (i = start + 1U; i < length; ++i) {
        if ((bytes[i] & UINT8_C(0xC0)) != UINT8_C(0x80)) {
            return 0U; /* Corrupt byte sequence */
        }
    }

    return actual;
}

/* Validates complete UTF-8 streams and handles boundary truncation safely. */
NIYAH_UTF8_API bool niyah_utf8_output_valid(const uint8_t *bytes,
                                            size_t length,
                                            size_t *invalid_offset)
{
    size_t i = 0U;

    if (invalid_offset == NULL) {
        return false;
    }
    *invalid_offset = 0U;

    if (bytes == NULL) {
        return length == 0U;
    }

    while (i < length) {
        const uint8_t b = bytes[i];
        size_t needed = 0U;
        uint8_t min_second = 0x80U;
        uint8_t max_second = 0xBFU;
        size_t j;

        if (b <= 0x7FU) {
            ++i;
            continue;
        }
        if (b >= 0xC2U && b <= 0xDFU) {
            needed = 2U;
        } else if (b == 0xE0U) {
            needed = 3U;
            min_second = 0xA0U;
        } else if (b >= 0xE1U && b <= 0xECU) {
            needed = 3U;
        } else if (b == 0xEDU) {
            needed = 3U;
            max_second = 0x9FU;
        } else if (b >= 0xEEU && b <= 0xEFU) {
            needed = 3U;
        } else if (b == 0xF0U) {
            needed = 4U;
            min_second = 0x90U;
        } else if (b >= 0xF1U && b <= 0xF3U) {
            needed = 4U;
        } else if (b == 0xF4U) {
            needed = 4U;
            max_second = 0x8FU;
        } else {
            *invalid_offset = i;
            return false;
        }

        if (needed > length - i ||
            bytes[i + 1U] < min_second ||
            bytes[i + 1U] > max_second) {
            *invalid_offset = i;
            return false;
        }
        for (j = 2U; j < needed; ++j) {
            if (bytes[i + j] < 0x80U || bytes[i + j] > 0xBFU) {
                *invalid_offset = i;
                return false;
            }
        }
        i += needed;
    }
    return true;
}

/* Safe buffer slicing workflow for strict mode execution. */
NIYAH_UTF8_API void niyah_utf8_apply_strict_slicing(uint8_t *decoded, size_t *decoded_size)
{
    if (decoded == NULL || decoded_size == NULL || *decoded_size == 0U) {
        return;
    }

    size_t suffix = niyah_utf8_truncated_suffix(decoded, *decoded_size);
    if (suffix > 0U && suffix <= *decoded_size) {
        *decoded_size -= suffix; /* Strip trailing dangling lead bytes safely */
    }
}

#endif /* NIYAH_UTF8_OUTPUT_H */
