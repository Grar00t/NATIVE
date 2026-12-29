#ifndef HADEED_SAVED_SETTINGS_H
#define HADEED_SAVED_SETTINGS_H

#include <stddef.h>

/* What D:\HADEED.CFG keeps over a restart: one "name=value" on each line, the
 * switches as 0 or 1. The file is the user's to edit, so a line that is not
 * understood, or whose value is out of range, changes nothing. */
struct saved_settings { int dark, arabic, zone, volume, muted; };

#define SETTINGS_CHARS 96U
#define SETTINGS_ZONE_MIN (-12 * 60) /* minutes east of UTC */
#define SETTINGS_ZONE_MAX (14 * 60)

struct settings_field { const char *name; int low, high; };
#define SETTINGS_FIELDS 5U
static const struct settings_field settings_fields[SETTINGS_FIELDS] = {
    {"dark=", 0, 1}, {"arabic=", 0, 1}, {"zone=", SETTINGS_ZONE_MIN, SETTINGS_ZONE_MAX},
    {"volume=", 0, 100}, {"muted=", 0, 1},
};

static inline int *settings_value(struct saved_settings *s, unsigned field)
{
    int *const values[SETTINGS_FIELDS] = {&s->dark, &s->arabic, &s->zone, &s->volume, &s->muted};
    return values[field];
}

/* Writes the file's text and returns its length; the text always fits. */
static inline size_t settings_format(struct saved_settings s, char out[SETTINGS_CHARS])
{
    size_t n = 0;
    for (unsigned f = 0; f < SETTINGS_FIELDS; ++f) {
        const int value = *settings_value(&s, f);
        unsigned rest = value < 0 ? 0U - (unsigned)value : (unsigned)value;
        char digits[12];
        unsigned count = 0;
        for (const char *p = settings_fields[f].name; *p; ++p) out[n++] = *p;
        if (value < 0) out[n++] = '-';
        do { digits[count++] = (char)('0' + rest % 10U); rest /= 10U; } while (rest);
        while (count) out[n++] = digits[--count];
        out[n++] = '\n';
    }
    return n;
}

/* Reads the lines of a file into s, leaving what they do not set. */
static inline void settings_parse(struct saved_settings *s, const char *text, size_t size)
{
    size_t at = 0;
    while (at < size) {
        size_t end = at;
        while (end < size && text[end] != '\n' && text[end] != '\r') ++end;
        for (unsigned f = 0; f < SETTINGS_FIELDS; ++f) {
            size_t p = at;
            const char *name = settings_fields[f].name;
            while (*name && p < end && text[p] == *name) { ++name; ++p; }
            if (*name) continue;
            const int negative = p < end && text[p] == '-';
            int value = 0;
            if (negative) ++p;
            const size_t digits = p;
            while (p < end && p - digits < 4U && text[p] >= '0' && text[p] <= '9')
                value = value * 10 + (text[p++] - '0');
            if (negative) value = -value;
            if (p == end && p != digits && value >= settings_fields[f].low &&
                value <= settings_fields[f].high) *settings_value(s, f) = value;
        }
        at = end + 1U;
    }
}

#endif
