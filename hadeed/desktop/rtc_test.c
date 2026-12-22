/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Host test of rtc.h: the weekday for fixed dates, leap years, register
 * decoding in BCD, binary, 24-hour and 12-hour modes, and text formats. */
#include "rtc.h"

#include <stdio.h>
#include <string.h>

static int cases, failures;

#define EXPECT(cond, what) do { \
    ++cases; \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, what); ++failures; } \
} while (0)

static int decodes(const struct rtc_raw *raw, unsigned status_b, unsigned hour)
{
    struct rtc_time t;
    return rtc_decode(raw, status_b, &t) && t.hour == hour;
}

int main(void)
{
    static const struct { unsigned y, m, d, wd; } dates[] = {
        {1970, 1, 1, 4}, {1999, 12, 31, 5}, {2000, 1, 1, 6}, {2000, 2, 29, 2},
        {2023, 7, 4, 2}, {2024, 2, 29, 4}, {2026, 1, 1, 4}, {2026, 12, 15, 2},
        {2038, 1, 19, 2}, {2100, 3, 1, 1},
    };
    for (unsigned i = 0; i < sizeof dates / sizeof dates[0]; ++i)
        EXPECT(rtc_weekday(dates[i].y, dates[i].m, dates[i].d) == dates[i].wd, "weekday");

    EXPECT(rtc_leap(2000) && rtc_leap(2024) && !rtc_leap(1900) && !rtc_leap(2100), "leap years");
    EXPECT(rtc_days_in_month(2024, 2) == 29 && rtc_days_in_month(2026, 2) == 28, "february");
    EXPECT(rtc_days_in_month(2026, 4) == 30 && rtc_days_in_month(2026, 12) == 31, "month lengths");

    EXPECT(rtc_bcd(0x59) == 59 && rtc_bcd(0x00) == 0 && rtc_bcd(0x26) == 26, "bcd");

    struct rtc_time t = {2026, 2, 29, 0, 0, 0};
    EXPECT(!rtc_valid(&t), "2026-02-29 rejected");
    t = (struct rtc_time){2026, 13, 1, 0, 0, 0};
    EXPECT(!rtc_valid(&t), "month 13 rejected");
    t = (struct rtc_time){2026, 12, 15, 24, 0, 0};
    EXPECT(!rtc_valid(&t), "hour 24 rejected");
    t = (struct rtc_time){1999, 12, 31, 23, 59, 59};
    EXPECT(!rtc_valid(&t), "year before the century base rejected");
    t = (struct rtc_time){2099, 12, 31, 23, 59, 59};
    EXPECT(rtc_valid(&t), "last valid second");

    const struct rtc_raw bcd = {0x07, 0x42, 0x09, 0x15, 0x12, 0x26};
    EXPECT(rtc_decode(&bcd, RTC_STATUS_B_24H, &t) && t.year == 2026 && t.month == 12 &&
           t.day == 15 && t.hour == 9 && t.minute == 42 && t.second == 7, "bcd 24-hour");
    const struct rtc_raw bin = {7, 42, 9, 15, 12, 26};
    EXPECT(rtc_decode(&bin, RTC_STATUS_B_24H | RTC_STATUS_B_BINARY, &t) && t.year == 2026 &&
           t.month == 12 && t.day == 15 && t.hour == 9 && t.minute == 42 && t.second == 7,
           "binary 24-hour");

    struct rtc_raw h = bcd;
    h.hour = 0x89; EXPECT(decodes(&h, 0, 21), "9 PM in 12-hour BCD");
    h.hour = 0x12; EXPECT(decodes(&h, 0, 0), "12 AM is hour 0");
    h.hour = 0x92; EXPECT(decodes(&h, 0, 12), "12 PM is hour 12");
    h.hour = 0x01; EXPECT(decodes(&h, 0, 1), "1 AM");
    h.hour = 0x23; EXPECT(decodes(&h, RTC_STATUS_B_24H, 23), "23 in 24-hour BCD");

    struct rtc_raw bad = bcd;
    bad.month = 0x1a; EXPECT(!rtc_decode(&bad, RTC_STATUS_B_24H, &t), "garbage BCD month rejected");
    bad = bcd; bad.minute = 0x7f; EXPECT(!rtc_decode(&bad, RTC_STATUS_B_24H, &t), "garbage BCD minute rejected");
    EXPECT(rtc_raw_equal(&bcd, &bcd) && !rtc_raw_equal(&bcd, &bad), "raw compare");

    char text[RTC_DATE_CHARS];
    EXPECT(rtc_decode(&bcd, RTC_STATUS_B_24H, &t), "decode for format");
    rtc_format_time(&t, text); EXPECT(strcmp(text, "09:42:07") == 0, "time format");
    rtc_format_date(&t, text); EXPECT(strcmp(text, "2026-12-15 Tue") == 0, "date format");

    static const struct { struct rtc_time from; int by; const char *date, *time; } moves[] = {
        {{2026, 12, 21, 23, 42, 5}, 180, "2026-12-22 Tue", "02:42:05"},
        {{2026, 12, 31, 21, 0, 0}, 180, "2027-01-01 Fri", "00:00:00"},
        {{2028, 2, 28, 22, 30, 0}, 330, "2028-02-29 Tue", "04:00:00"},
        {{2027, 1, 1, 0, 0, 0}, -1, "2026-12-31 Thu", "23:59:00"},
        {{2028, 3, 1, 4, 59, 0}, -300, "2028-02-29 Tue", "23:59:00"},
        {{2026, 12, 15, 9, 42, 7}, 0, "2026-12-15 Tue", "09:42:07"}};
    for (unsigned i = 0; i < sizeof moves / sizeof moves[0]; ++i) {
        t = moves[i].from;
        rtc_shift(&t, moves[i].by);
        rtc_format_date(&t, text); EXPECT(strcmp(text, moves[i].date) == 0, "zone date");
        rtc_format_time(&t, text); EXPECT(strcmp(text, moves[i].time) == 0, "zone time");
    }
    int zone = 1;
    EXPECT(rtc_parse_zone("+3", &zone) && zone == 180, "zone +3");
    EXPECT(rtc_parse_zone("-3:30", &zone) && zone == -210, "zone -3:30");
    EXPECT(rtc_parse_zone("0", &zone) && zone == 0, "zone 0");
    EXPECT(rtc_parse_zone("+14:00", &zone) && zone == 840, "last zone");
    static const char *const wrong[] = {"", "+", "+15", "-12:30", "+3:", "+3:5", "+3:60", "+3x", "riyadh", "+123"};
    for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; ++i)
        EXPECT(!rtc_parse_zone(wrong[i], &zone), wrong[i]);
    rtc_format_zone(180, text); EXPECT(strcmp(text, "UTC+03:00") == 0, "zone name");
    rtc_format_zone(-210, text); EXPECT(strcmp(text, "UTC-03:30") == 0, "western zone name");

    if (failures) return 1;
    printf("RTC_TEST=PASS cases=%d\n", cases);
    return 0;
}
