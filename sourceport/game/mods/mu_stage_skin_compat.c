/* Stage skin entry points already available to native fighter plugins.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <mu_commands.h>
#include <mu_match_content.h>
#include <mu_stage_select_extension.h>

void mu_stage_skin_match(int stage_kind)
{
    mu_match_content_begin(stage_kind);
}

int mu_stage_skin_cycle(const char* path, int next)
{
    return path && mu_stage_request_variant(path, next) == MU_STAGE_VARIANT_CHANGED;
}
