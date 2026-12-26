/* The Mods menu's New Stages descriptor. The host adapter is port/mods/new_stage_browser.cpp.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "../shim/mu_mods_lettering.h"

/* New Stages: N of Name Entry, e, w as Browse's (two v of Adventure), then Stages as above */
static const Piece label[] =
    {{F14, 7, 30, 21}, {F00, 139, 157, 16}, {F31, 51, 70, 11}, {F31, 51, 70, 24}, {F08, 31, 51, 19},
     {F08, 51, 63}, {F08, 63, 79}, {F05, 34, 49}, {F00, 139, 157}, {F02, 131, 147}, {-1}};

const MuModsCategory mu_mods_category_new_stages = {
    .preview_start = 2250, .preview_end = 2299, .preview_selected = 2270, .preview_text = 0x96,
    .name = "New Stages",
    .label = label,
    .browse_words = "New stages for Versus and Direct.",
    .manage_words = "New stages you installed.",
    .heading = H_STAGES,
    .legend = "L R: Fighter",
    .pack_words = "A pack of new stages.",
    .pack_row_words = "A pack of new stages. Press A for the list of them.",
    .install_all_words = "Press A to install every stage of this pack.",
    .fighter_row_words = "Press A for the skins of this fighter.",
    .list_back = mu_mods_back_to_fighters,
};
