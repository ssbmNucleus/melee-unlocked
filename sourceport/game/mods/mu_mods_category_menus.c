/* The Mods menu's Menus: menu mods, character select screens (the host's side:
 * port/mods/menu_archive_browser.cpp). Its list's heading reads "Screens" (the lettering has no u
 * for "Menus"). A menu mod for a screen another one has asks before it replaces it: the host's word,
 * mu_mods_gallery_viewer.c's replace_asked.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "../shim/mu_mods_categories.h"
#include "../shim/mu_mods_letter_parts.h"

/* Menus: M of 1-P Mode, e, n of Name Entry, u of Regular Match, s */
static const Piece label[] =
    {{F00, 82, 107}, {F00, 139, 157}, {F14, 112, 127}, {F05, 48, 63}, {F02, 131, 147}, {-1}};

#define HC(src, left, right) {src, left, right, 0, 0.3f}
static const Cut screens[] =
    /* Screens (Menus' list; the lettering has no u for "Menus"): S of Stadium, c r e s of Archives, n
     * of Training */
    {HC(P_STADIUM, 18, 35), HC(P_ARCHIVES, 49, 64), HC(P_ARCHIVES, 37, 48), HC(P_ARCHIVES, 113, 129),
     HC(P_ARCHIVES, 113, 129), HC(P_TRAINING, 77, 92), HC(P_ARCHIVES, 132, 145), {-1}};
#undef HC

const MuModsCategory mu_mods_category_extra = {
    .preview_start = 150, .preview_end = 199, .preview_selected = 170, .preview_text = 0x96,
    .name = "Menus",
    .label = label,
    .browse_words = "Choose a menu post and pick its parts.",
    .browse_parts = 1,
    .manage_words = "Restore installed menu parts to Default.",
    .heading_word = screens,
    .legend = "L R: Fighter",
    .pack_words = "A pack of menu mods.",
    .pack_row_words = "A pack of menu mods. Press A for the list of them.",
    .install_all_words = "Press A to install every skin of this pack.",
    .fighter_row_words = "Press A for the skins of this fighter.",
    .list_back = mu_mods_back_to_fighters,
};
