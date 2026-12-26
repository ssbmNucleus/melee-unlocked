#ifndef MU_COLOR_OVERLAY_DRAW_H
#define MU_COLOR_OVERLAY_DRAW_H

#include <dolphin/mtx.h>
#include <melee/ft/forward.h>
#include <sysdolphin/baselib/forward.h>

void mu_color_overlay_draw_model(const Fighter* fp, HSD_GObj* gobj, HSD_JObj* model,
                                 MtxPtr view, unsigned flags);

#endif
