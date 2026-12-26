// SPDX-License-Identifier: GPL-2.0-or-later
#include "mu_ranked_day.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void check_schedule(void)
{
    /* UTC seconds, with expected windows worked out from the launcher's first
     * opening and the four-day cadence. Jan 1, 2040 is anchor day + 5739. */
    static const struct {
        long long now;
        MuRankedDay expected;
    } cases[] = {
        { 1713096000, { false, 1713189600, 1713254400 } },   /* Apr 14 12:00 */
        { 1713168000, { false, 1713189600, 1713254400 } },   /* Apr 15 08:00 */
        { 1713189540, { false, 1713189600, 1713254400 } },   /* Apr 15 13:59 */
        { 1713189600, { true,  1713168000, 1713254400 } },   /* Apr 15 14:00 */
        { 1713254340, { true,  1713168000, 1713254400 } },   /* Apr 16 07:59 */
        { 1713254400, { false, 1713513600, 1713600000 } },   /* Apr 16 08:00 */
        { 1713513540, { false, 1713513600, 1713600000 } },   /* Apr 19 07:59 */
        { 1713513600, { true,  1713513600, 1713600000 } },   /* Apr 19 08:00 */
        { 1713599999, { true,  1713513600, 1713600000 } },   /* Apr 20 07:59:59 */
        { 1713600000, { false, 1713859200, 1713945600 } },   /* Apr 20 08:00 */
        { 2209032000, { false, 2209104000, 2209190400 } },   /* Jan 1, 2040 12:00 */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const MuRankedDay actual = mu_ranked_day_schedule(cases[i].now);
        assert(actual.active == cases[i].expected.active);
        assert(actual.start == cases[i].expected.start);
        assert(actual.end == cases[i].expected.end);
    }
}

static void check_line(const char* tz, const char* next)
{
    char line[MU_RANKED_DAY_LINE_SIZE];
#ifdef _WIN32
    assert(_putenv_s("TZ", tz) == 0);
    _tzset();
#else
    assert(setenv("TZ", tz, 1) == 0);
    tzset();
#endif
    /* The same upcoming UTC window can start on different local dates. At the
     * opening instant both zones report the same active state. Keep the Slippi
     * schedule qualifier in both lines so neither speaks for queue access. */
    assert(mu_ranked_day_line(1713513540, line));
    assert(strcmp(line, next) == 0);
    assert(mu_ranked_day_line(1713513600, line));
    assert(strcmp(line, "Slippi schedule: Free Ranked now") == 0);
}

int main(void)
{
    char line[MU_RANKED_DAY_LINE_SIZE];
    check_schedule();
    check_line("JST-9", "Slippi schedule: Free Ranked starts Apr 19, 5:00 PM");
    check_line("HST10", "Slippi schedule: Free Ranked starts Apr 18, 10:00 PM");
    check_line("PST8PDT", "Slippi schedule: Free Ranked starts Apr 19, 1:00 AM");
    assert(!mu_ranked_day_line(-1, line));
    return 0;
}
