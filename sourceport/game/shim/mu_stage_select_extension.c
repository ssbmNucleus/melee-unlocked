/* Stage-select extension registration. SPDX-License-Identifier: GPL-2.0-or-later */
#include "mu_stage_select_extension.h"

#if MU_NEW_STAGES
extern const MuStageSelectExtension mu_stage_select_extension_optional;
#else
static int empty(void) { return 0; }
static int no_pick(int index) { (void)index; return -1; }
static void no_icon(struct HSD_JObj* icon, int slot, int index) { (void)icon; (void)slot; (void)index; }
static void no_text(int index, int page, int pages) { (void)index; (void)page; (void)pages; }
static const MuStageSelectExtension mu_stage_select_extension_optional = {
    empty, no_icon, no_text, no_pick, no_pick, empty, empty
};
#endif

const MuStageSelectExtension* mu_stage_select_extension(void)
{
    return &mu_stage_select_extension_optional;
}
