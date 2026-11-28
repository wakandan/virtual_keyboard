// Host tests for the daily wake decision (main/schedule_due.h). No board needed:
//   cc -Wall -Wextra -Imain -o /tmp/test_schedule_due test/host/test_schedule_due.c && /tmp/test_schedule_due
#ifdef NDEBUG
#error "These tests are asserts; do not build them with -DNDEBUG"
#endif

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "schedule_due.h"

#define WAKE_HOUR 6
#define WAKE_MINUTE 0
#define NEVER_WOKE (-1)

// A local-time struct tm with tm_yday filled in (timegm normalises it).
static struct tm at(int year, int month, int day, int hour, int min, int sec)
{
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = min;
    tm.tm_sec = sec;
    timegm(&tm);
    return tm;
}

static bool due(const struct tm *tm, int last_woke_day)
{
    return schedule_wake_due(tm, WAKE_HOUR, WAKE_MINUTE, last_woke_day);
}

// Intent: the wake fires whether the 1 Hz loop lands on the first or the last
// second of the wake minute, so a late tick still wakes the Mac.
static void test_fires_anywhere_in_the_wake_minute(void)
{
    struct tm first = at(2026, 11, 25, 6, 0, 0);
    struct tm last = at(2026, 11, 25, 6, 0, 59);
    assert(due(&first, NEVER_WOKE));
    assert(due(&last, NEVER_WOKE));
}

// Intent: one second either side of the wake minute does nothing, so there is
// no early wake and no late one.
static void test_does_not_fire_outside_the_minute(void)
{
    struct tm before = at(2026, 11, 25, 5, 59, 59);
    struct tm after = at(2026, 11, 25, 6, 1, 0);
    assert(!due(&before, NEVER_WOKE));
    assert(!due(&after, NEVER_WOKE));
}

// Intent: once today's wake is recorded, the rest of the minute (60 more ticks)
// must not wake the Mac again.
static void test_fires_once_per_day(void)
{
    struct tm first = at(2026, 11, 25, 6, 0, 0);
    struct tm later = at(2026, 11, 25, 6, 0, 30);
    assert(!due(&later, schedule_day_key(&first)));
}

// Intent: tomorrow's wake fires after today's was recorded, across a month end,
// a year end, and the leap year's day 366. The last pair is the same calendar
// date a year apart: the day key must carry the year, not just the day of year.
static void test_fires_again_on_the_next_day(void)
{
    struct tm today[] = {at(2026, 11, 24, 6, 0, 5), at(2026, 12, 31, 6, 0, 5), at(2028, 12, 31, 6, 0, 5),
                         at(2026, 11, 25, 6, 0, 5)};
    struct tm tomorrow[] = {at(2026, 11, 25, 6, 0, 5), at(2027, 1, 1, 6, 0, 5), at(2029, 1, 1, 6, 0, 5),
                            at(2027, 11, 25, 6, 0, 5)};
    for (size_t i = 0; i < sizeof today / sizeof today[0]; i++) {
        assert(due(&tomorrow[i], schedule_day_key(&today[i])));
    }
}

// Intent: the board boots at 1970 with no clock until NTP answers. Six hours of
// uptime reads 06:00 in 1970 and must not wake the Mac; nor may any pre-2024 date.
static void test_does_not_fire_on_an_unset_clock(void)
{
    struct tm boot_clock = at(1970, 1, 1, 6, 0, 0);
    struct tm too_old = at(2023, 12, 31, 6, 0, 0);
    assert(!due(&boot_clock, NEVER_WOKE));
    assert(!due(&too_old, NEVER_WOKE));
}

// Intent: a reboot or OTA later in the day starts with nothing recorded, and must
// not fire a stale wake at someone who is using the Mac.
static void test_reboot_later_in_the_day_does_not_fire(void)
{
    struct tm afternoon = at(2026, 11, 25, 15, 0, 0);
    struct tm same_minute_other_hour = at(2026, 11, 25, 18, 0, 0);
    assert(!due(&afternoon, NEVER_WOKE));
    assert(!due(&same_minute_other_hour, NEVER_WOKE));
}

// Intent: the "clock set" test (used by the status line) flips exactly at the
// first valid year.
static void test_clock_set_threshold(void)
{
    struct tm last_invalid = at(2023, 12, 31, 23, 59, 59);
    struct tm first_valid = at(2024, 1, 1, 0, 0, 0);
    assert(!schedule_clock_set(&last_invalid));
    assert(schedule_clock_set(&first_valid));
}

int main(void)
{
    test_fires_anywhere_in_the_wake_minute();
    test_does_not_fire_outside_the_minute();
    test_fires_once_per_day();
    test_fires_again_on_the_next_day();
    test_does_not_fire_on_an_unset_clock();
    test_reboot_later_in_the_day_does_not_fire();
    test_clock_set_threshold();
    printf("OK: 7 tests passed\n");
    return 0;
}
