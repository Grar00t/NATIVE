/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Calendar arithmetic and CMOS register decoding for the desktop clock.
 * Pure functions with no port access: rtc_test.c runs them on the host. */
#ifndef DESKTOP_RTC_H
#define DESKTOP_RTC_H

/* The CMOS year register holds two digits, so the century is fixed here.
 * The clock is valid for 2000..2099. */
#define RTC_CENTURY_BASE 2000U
#define RTC_YEAR_LAST 2099U
#define RTC_BCD_TENS_SHIFT 4U
#define RTC_BCD_ONES_MASK 0x0fU
#define RTC_STATUS_B_24H 0x02U
#define RTC_STATUS_B_BINARY 0x04U
#define RTC_PM_FLAG 0x80U
#define RTC_DAYS_PER_WEEK 7U
#define RTC_MONTHS 12U
#define RTC_HOURS_PER_HALF_DAY 12U
#define RTC_HOURS 24U
#define RTC_MINUTES 60U
#define RTC_SECONDS 60U
#define RTC_TIME_CHARS 9U   /* "HH:MM:SS" and the terminator */
#define RTC_ZONE_CHARS 10U  /* "UTC+HH:MM" and the terminator */
#define RTC_DATE_CHARS 15U  /* "YYYY-MM-DD Www" and the terminator */

struct rtc_raw { unsigned char second, minute, hour, day, month, year; };
struct rtc_time { unsigned year, month, day, hour, minute, second; };

static inline unsigned rtc_bcd(unsigned value)
{
    return (value >> RTC_BCD_TENS_SHIFT) * 10U + (value & RTC_BCD_ONES_MASK);
}

static inline int rtc_leap(unsigned year)
{
    return (year % 4U == 0U && year % 100U != 0U) || year % 400U == 0U;
}

static inline unsigned rtc_days_in_month(unsigned year, unsigned month)
{
    static const unsigned char days[RTC_MONTHS] = {31, 28, 31, 30, 31, 30,
                                                   31, 31, 30, 31, 30, 31};
    return days[month - 1U] + (month == 2U && rtc_leap(year) ? 1U : 0U);
}

static inline int rtc_valid(const struct rtc_time *t)
{
    return t->year >= RTC_CENTURY_BASE && t->year <= RTC_YEAR_LAST &&
           t->month >= 1U && t->month <= RTC_MONTHS &&
           t->day >= 1U && t->day <= rtc_days_in_month(t->year, t->month) &&
           t->hour < RTC_HOURS && t->minute < RTC_MINUTES &&
           t->second < RTC_SECONDS;
}

/* Sakamoto's method for the Gregorian calendar. 0 is Sunday. */
static inline unsigned rtc_weekday(unsigned year, unsigned month, unsigned day)
{
    static const unsigned char offset[RTC_MONTHS] = {0, 3, 2, 5, 0, 3,
                                                     5, 1, 4, 6, 2, 4};
    if (month < 3U) --year;
    return (year + year / 4U - year / 100U + year / 400U +
            offset[month - 1U] + day) % RTC_DAYS_PER_WEEK;
}

static inline const char *rtc_weekday_name(unsigned weekday)
{
    static const char *const names[RTC_DAYS_PER_WEEK] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    return names[weekday % RTC_DAYS_PER_WEEK];
}

static inline int rtc_raw_equal(const struct rtc_raw *a, const struct rtc_raw *b)
{
    return a->second == b->second && a->minute == b->minute &&
           a->hour == b->hour && a->day == b->day &&
           a->month == b->month && a->year == b->year;
}

/* status_b is CMOS register 0x0b: bit 1 selects 24-hour mode and bit 2
 * selects binary instead of BCD. Returns 1 when the result is a real date. */
static inline int rtc_decode(const struct rtc_raw *raw, unsigned status_b,
                             struct rtc_time *out)
{
    const int binary = (status_b & RTC_STATUS_B_BINARY) != 0U;
    const int h24 = (status_b & RTC_STATUS_B_24H) != 0U;
    unsigned hour = raw->hour;
    const int pm = !h24 && (hour & RTC_PM_FLAG) != 0U;
    if (!h24) hour &= ~(unsigned)RTC_PM_FLAG;
    if (!binary) hour = rtc_bcd(hour);
    if (!h24) hour = hour % RTC_HOURS_PER_HALF_DAY + (pm ? RTC_HOURS_PER_HALF_DAY : 0U);
    out->hour = hour;
    out->second = binary ? raw->second : rtc_bcd(raw->second);
    out->minute = binary ? raw->minute : rtc_bcd(raw->minute);
    out->day = binary ? raw->day : rtc_bcd(raw->day);
    out->month = binary ? raw->month : rtc_bcd(raw->month);
    out->year = RTC_CENTURY_BASE + (binary ? raw->year : rtc_bcd(raw->year));
    return rtc_valid(out);
}

/* Minutes east of UTC that zones in use span. */
#define RTC_ZONE_FIRST (-12 * 60)
#define RTC_ZONE_LAST (14 * 60)

/* t moved by a zone offset in minutes, across days, months and years. */
static inline void rtc_shift(struct rtc_time *t, int minutes)
{
    const int day = (int)(RTC_HOURS * RTC_MINUTES);
    int at = (int)(t->hour * RTC_MINUTES + t->minute) + minutes;
    if (at < 0) {
        at += day;
        if (--t->day == 0U) {
            if (--t->month == 0U) { t->month = RTC_MONTHS; --t->year; }
            t->day = rtc_days_in_month(t->year, t->month);
        }
    } else if (at >= day) {
        at -= day;
        if (++t->day > rtc_days_in_month(t->year, t->month)) {
            t->day = 1U;
            if (++t->month > RTC_MONTHS) { t->month = 1U; ++t->year; }
        }
    }
    t->hour = (unsigned)at / RTC_MINUTES;
    t->minute = (unsigned)at % RTC_MINUTES;
}

/* "+3", "-5", "+5:30" or "0" to minutes. 0 when it is none of these. */
static inline int rtc_parse_zone(const char *s, int *minutes)
{
    const int west = *s == '-';
    int part[2] = {0, 0};
    if (*s == '+' || *s == '-') ++s;
    for (int i = 0; i < 2; ++i) {
        int digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 2) { part[i] = part[i] * 10 + *s++ - '0'; ++digits; }
        if (!digits || (i && digits != 2)) return 0;
        if (*s != ':' || i) break;
        ++s;
    }
    const int value = (west ? -1 : 1) * (part[0] * (int)RTC_MINUTES + part[1]);
    if (*s || part[1] >= (int)RTC_MINUTES || value < RTC_ZONE_FIRST || value > RTC_ZONE_LAST) return 0;
    *minutes = value;
    return 1;
}

static inline void rtc_put2(char *out, unsigned value)
{
    out[0] = (char)('0' + value / 10U % 10U);
    out[1] = (char)('0' + value % 10U);
}

/* "HH:MM:SS" */
static inline void rtc_format_time(const struct rtc_time *t, char out[RTC_TIME_CHARS])
{
    rtc_put2(out, t->hour); out[2] = ':';
    rtc_put2(out + 3, t->minute); out[5] = ':';
    rtc_put2(out + 6, t->second); out[8] = '\0';
}

/* "UTC+HH:MM" */
static inline void rtc_format_zone(int minutes, char out[RTC_ZONE_CHARS])
{
    const unsigned size = (unsigned)(minutes < 0 ? -minutes : minutes);
    out[0] = 'U'; out[1] = 'T'; out[2] = 'C';
    out[3] = minutes < 0 ? '-' : '+';
    rtc_put2(out + 4, size / RTC_MINUTES);
    out[6] = ':';
    rtc_put2(out + 7, size % RTC_MINUTES);
    out[9] = '\0';
}

/* "YYYY-MM-DD Www" */
static inline void rtc_format_date(const struct rtc_time *t, char out[RTC_DATE_CHARS])
{
    const char *name = rtc_weekday_name(rtc_weekday(t->year, t->month, t->day));
    rtc_put2(out, t->year / 100U); rtc_put2(out + 2, t->year % 100U);
    out[4] = '-'; rtc_put2(out + 5, t->month);
    out[7] = '-'; rtc_put2(out + 8, t->day);
    out[10] = ' ';
    out[11] = name[0]; out[12] = name[1]; out[13] = name[2]; out[14] = '\0';
}

#endif
