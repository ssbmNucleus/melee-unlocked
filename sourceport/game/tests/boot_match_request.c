/* An ordinary --match override must not bypass the menus, while --boot-match must. */
#include <assert.h>
#include <stddef.h>

#include "mu_host.h"

static const MuMatchOverride* requested;
static const MuMatchOverride* query(void) { return requested; }
static MuHostApi host;
static const MuHostApi* mu_host = &host;

#include "mu_boot_match_requested_body.h"

int main(void)
{
    MuMatchOverride match = {0};
    assert(!mu_boot_match_requested());   /* older host */
    host.match_override = query;
    assert(!mu_boot_match_requested());   /* no scripted match */
    requested = &match;
    assert(!mu_boot_match_requested());   /* --match alone */
    match.boot = 1;
    assert(mu_boot_match_requested());    /* --boot-match */
    match.boot = 0;
    assert(!mu_boot_match_requested());   /* another ordinary override */
    return 0;
}
