/* Optional stage-select pages. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_STAGE_SELECT_EXTENSION_H
#define MU_STAGE_SELECT_EXTENSION_H

struct HSD_JObj;
typedef struct MuStageSelectExtension {
    int (*enter)(void);
    void (*dress)(struct HSD_JObj* icon, int slot, int index);
    void (*show)(int index, int page, int pages);
    int (*pick)(int index);
    int (*random)(int retail);
    int (*online_token)(void);
    int (*toggle_random)(void);
} MuStageSelectExtension;

const MuStageSelectExtension* mu_stage_select_extension(void);
int mu_stage_request_variant(const char* path, int next);
int mu_stage_select_cycle_variant(int stage_kind, int next);

#endif
