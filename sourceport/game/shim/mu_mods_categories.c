/* The Mods menu category table, indexed by stable host category IDs.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "mu_mods_lettering.h"

/* The Gallery's shared fighter-row wording and back action. */
#define FIGHTER_LIST \
    .legend = "L R: Fighter", \
    .fighter_row_words = "Press A for the skins of this fighter.", \
    .list_back = mu_mods_back_to_fighters

#define SKIN_PACK_WORDS \
    .pack_words = "A pack of skins.", \
    .pack_row_words = "A pack of skins. Press A for the list of them.", \
    .install_all_words = "Press A to install every skin of this pack."

/* Characters: C of Classic, h r c of Archives, a t of Data and Stadium */
static const Piece characters_label[] =
    {{F30, 32, 55}, {F26, 77, 94}, {F04, 76, 92}, {F26, 47, 60}, {F04, 76, 92}, {F26, 60, 77}, {F08, 51, 63},
     {F00, 139, 157}, {F26, 47, 60}, {F02, 131, 147}, {-1}};

const MuModsCategory mu_mods_category_characters = {
    .preview_start = 1000, .preview_end = 1049, .preview_selected = 1020, .preview_text = 0x96,
    .name = "Characters",
    .label = characters_label,
    .browse_words = "Skins for the fighters.",
    .manage_words = "Character skins you installed.",
    .heading = H_CHARACTERS,
    SKIN_PACK_WORDS,
    FIGHTER_LIST,
};

/* Fighters: F the E of Name Entry without its bottom arm, i h r of Archives, g of Regular Match,
 * t of Stadium, e s */
static const Piece fighters_label[] =
    {{F14, 94, 112, 16, 0, 102, 20}, {F26, 93, 102}, {F05, 34, 49}, {F26, 77, 94}, {F08, 51, 63},
     {F00, 139, 157}, {F26, 47, 60}, {F02, 131, 147}, {-1}};

const MuModsCategory mu_mods_category_fighters = {
    .preview_start = 2000, .preview_end = 2049, .preview_selected = 2020, .preview_text = 0x96,
    .name = "Fighters",
    .label = fighters_label,
    .browse_words = "Add fighters for offline play, Direct and Teams.",
    .manage_words = "Turn fighters on or off, or remove them.",
    .manage_toggle_look = 1,
    .list_back = mu_mods_back_to_fighters,
};

#if MU_MODS_EXTRA_CATEGORY
extern const MuModsCategory mu_mods_category_extra;
#endif

#if MU_NEW_STAGES
extern const MuModsCategory mu_mods_category_new_stages;
#endif

#ifndef MU_STAGE_SKINS_DISABLED
extern const MuModsCategory mu_mods_category_stages;
#endif

const MuModsCategory* const mu_mods_categories[MU_MODS_CATEGORIES] = {
    &mu_mods_category_characters,   /* 0 */
#ifndef MU_STAGE_SKINS_DISABLED
    [1] = &mu_mods_category_stages,
#endif
    [2] = &mu_mods_category_effects, /* "Particles" on its row */
    [3] = &mu_mods_category_fighters,
#if MU_NEW_STAGES
    [4] = &mu_mods_category_new_stages,
#endif
#if MU_MODS_EXTRA_CATEGORY
    [5] = &mu_mods_category_extra,
#endif
};
