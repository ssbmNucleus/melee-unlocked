// Native L-cancel flash choices, without a game or graphics device.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "mu_lcancel_flash.h"
#include <cstdio>
int failures = 0;
void check(bool condition, const char* text) {
    std::printf("%s %s\n", condition ? "ok" : "FAIL", text);
    failures += !condition;
}
int main() {
    check(mu_lcancel_renderer_reports(MU_LCFLASH_MU_SUCCESS, 1) &&
          !mu_lcancel_renderer_reports(MU_LCFLASH_MU_SUCCESS, 0), "native success reports only successes");
    check(mu_lcancel_renderer_reports(MU_LCFLASH_MU_BOTH, 1) &&
          mu_lcancel_renderer_reports(MU_LCFLASH_MU_BOTH, 0), "native both reports successes and misses");
    return failures ? 1 : 0;
}
