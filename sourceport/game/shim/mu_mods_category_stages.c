/* The Mods menu's Stages: A opens a stage's posts in Browse or its installed looks in Manage.
 * Z toggles each look, and A also toggles Vanilla. L and R step between stages, B goes back.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <sysdolphin/baselib/sislib.h>

#include "mu_mods_gallery_internal.h"
#include "mu_mods_lettering.h"

/* Stages: S t a of Stadium, g of Regular Match */
static const Piece label[] =
    {{F08, 31, 51}, {F08, 51, 63}, {F08, 63, 79}, {F05, 34, 49}, {F00, 139, 157}, {F02, 131, 147}, {-1}};

/* B in a stage's posts or its Manage list: back to the stages. */
static int list_back(void)
{
    if ((mu_mods_head.flags & FLAG_FILTER) && !(mu_mods_head.flags & FLAG_FIGHTERS)) {
        if (!mu_mods_host_change(CHANGE_FIGHTERS)) return 0;
        OSReport("[mods] list: back to the stages\n");
        mu_mods_changed();
        return 1;
    }
    return 0;
}

/* The viewer's words on one of the six stages, and on a stage pool's "Vanilla" (Manage); 0 for the
 * other rows that are no card (their words are the row's fields). */
static int row_words(HSD_Text* name, HSD_Text* about, HSD_Text* line1, HSD_Text* line2, const Row* r)
{
    static char words[600];
    if (r->kind == ROW_FIGHTER || (mu_mods_manage && r->kind == ROW_INSTALL_ALL)) {
        mu_mods_fit_name(name, r->kind == ROW_INSTALL_ALL ? "Vanilla - the standard stage" : r->name);
        mu_mods_wrap(words, 0, sizeof words,
             r->kind == ROW_INSTALL_ALL
                 ? "Press Z or A to turn the original look on or off. Keep at least one look on."
             : !mu_mods_manage ? "Press A for the skins of this stage."
             : "Press A to open this stage. Press Z on a look to turn it on or off.",
             44, 7);
        mu_mods_set_words(about, words);
        mu_mods_set_words(line1, r->right);
        mu_mods_set_words(line2, "");
        mu_mods_view.card = -1;
        return 1;
    }
    return 0;
}

const MuModsCategory mu_mods_category_stages = {
    .preview_start = 1150, .preview_end = 1199, .preview_selected = 1170, .preview_text = 0x99,
    .name = "Stages",
    .label = label,
    .browse_words = "Skins for the stages.",
    .manage_words = "Turn installed stage skins and the original look on or off.",
    .heading = H_STAGES,
    .legend = "L R: Stage",
    .pack_words = "A pack of skins.",
    .pack_row_words = "A pack of skins. Press A for the list of them.",
    .install_all_words = "Press A to install every skin of this pack.",
    .fighter_row_words = "Press A for the skins of this fighter.",
    .manage_toggle_look = 1,
    .list_back = list_back,
    .row_words = row_words,
};
