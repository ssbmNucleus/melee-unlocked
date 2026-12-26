// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef MU_RANKED_DAY_H
#define MU_RANKED_DAY_H

#include <stdbool.h>

typedef struct MuRankedDay {
    bool active;
    long long start;
    long long end;
} MuRankedDay;

enum { MU_RANKED_DAY_LINE_SIZE = 64 };

/* The wall clock and schedule use Unix seconds. */
long long mu_ranked_day_wall_time(void);
MuRankedDay mu_ranked_day_schedule(long long now);
bool mu_ranked_day_line(long long now, char line[MU_RANKED_DAY_LINE_SIZE]);
bool mu_ranked_day_css_line(long long now, char line[MU_RANKED_DAY_LINE_SIZE]);

#endif
