#pragma once

// The decision behind the daily wake. It uses nothing but libc, so it is tested
// on the Mac without a board (test/host/test_schedule_due.c).

#include <stdbool.h>
#include <time.h>

// The board has no battery-backed clock and boots at 1970. An earlier year means
// NTP has not set the clock yet, and then nothing may fire.
#define SCHEDULE_FIRST_VALID_YEAR 2024

static inline bool schedule_clock_set(const struct tm *local)
{
    return local->tm_year >= SCHEDULE_FIRST_VALID_YEAR - 1900;
}

// One number per calendar day, to remember "already woke the Mac today".
static inline int schedule_day_key(const struct tm *local)
{
    return local->tm_year * 366 + local->tm_yday;
}

// True during the wake minute, once per day, on a clock that has been set.
// Matching the whole minute (not the exact second) tolerates a late tick, and a
// reboot later in the day never fires a stale wake.
static inline bool schedule_wake_due(const struct tm *local, int hour, int minute, int last_woke_day)
{
    return schedule_clock_set(local) && local->tm_hour == hour && local->tm_min == minute &&
           schedule_day_key(local) != last_woke_day;
}
