// SPDX-License-Identifier: GPL-2.0-or-later
#include "mu_ranked_day.h"

#include <stddef.h>
#include <string.h>
#include <time.h>

#ifdef MU_NATIVE
/* The console's stdio.h does not declare the platform formatter. */
int snprintf(char* buffer, size_t size, const char* format, ...);
#else
#include <stdio.h>
#endif

#if defined(MU_NATIVE) && !defined(NUCLEUS_PUBLIC_BUILD)
#include "mu_test_env.h"
/* The console's stdlib.h does not declare the platform parser. */
long long strtoll(const char* text, char** end, int base);
#endif

long long mu_ranked_day_wall_time(void)
{
#if defined(MU_NATIVE) && !defined(NUCLEUS_PUBLIC_BUILD)
    const char* fixed_time = mu_test_getenv("MELEE_TEST_RANKED_DAY_TIME");
    if (fixed_time) {
        const long long last_test_second = 253402300799LL;  /* 9999-12-31 23:59:59 UTC */
        char* end;
        const long long now = strtoll(fixed_time, &end, 10);
        if (end != fixed_time && *end == '\0' && now >= 0 && now <= last_test_second) return now;
    }
#endif
    return time(NULL);
}

/* Slippi Launcher ranked_day_status.tsx, getFullAccessTimes at
 * project-slippi/slippi-launcher fc9ddb1fb6cedba34be2eb5541b40f17c9b98e2a.
 * The first opening was six hours later than the recurring UTC anchor. */
MuRankedDay mu_ranked_day_schedule(long long now)
{
    const long long first_start = 1713189600;  /* 2024-04-15 14:00 UTC */
    const long long anchor = 1713168000;       /* 2024-04-15 08:00 UTC */
    const long long day = 24 * 60 * 60;
    if (now < first_start) {
        return (MuRankedDay) { false, first_start, anchor + day };
    }

    const long long days_since_anchor = (now - anchor) / day;
    const long long days_until_next = (4 - days_since_anchor % 4) % 4;
    const long long start = anchor + (days_since_anchor + days_until_next) * day;
    return (MuRankedDay) { days_until_next == 0, start, start + day };
}

static bool format_line(long long now, char line[MU_RANKED_DAY_LINE_SIZE], bool compact)
{
    static const char* const months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    if (now == -1) return false;

    const MuRankedDay schedule = mu_ranked_day_schedule(now);
    if (schedule.active) {
        strcpy(line, compact ? "Free Ranked now" : "Slippi schedule: Free Ranked now");
        return true;
    }

    struct tm local;
    const time_t start = schedule.start;
#ifdef _WIN32
    if (localtime_s(&local, &start) != 0) return false;
#else
    if (!localtime_r(&start, &local)) return false;
#endif
    const int hour = (local.tm_hour + 11) % 12 + 1;
    snprintf(line, MU_RANKED_DAY_LINE_SIZE, "%s%s %d, %d:%02d %s",
             compact ? "Free Ranked " : "Slippi schedule: Free Ranked starts ",
             months[local.tm_mon], local.tm_mday, hour, local.tm_min, local.tm_hour < 12 ? "AM" : "PM");
    return true;
}

bool mu_ranked_day_line(long long now, char line[MU_RANKED_DAY_LINE_SIZE])
{
    return format_line(now, line, false);
}

bool mu_ranked_day_css_line(long long now, char line[MU_RANKED_DAY_LINE_SIZE])
{
    return format_line(now, line, true);
}
