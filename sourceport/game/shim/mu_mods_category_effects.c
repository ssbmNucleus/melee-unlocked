/* Particles: the grid, editor, shared archives and installed cards use the Gallery.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <string.h>

#include <dolphin/os.h>
#include <sysdolphin/baselib/sislib.h>

#include "mu_mods_gallery_internal.h"
#include "mu_mods_lettering.h"

/* Particles (the effects: no f on the disc): P of 1-P Mode, a of Data, r i c of Archives, t of
 * Stadium, l of Classic, e s */
static const Piece label[] =
    {{F00, 53, 76}, {F04, 76, 92}, {F26, 47, 60}, {F08, 51, 63}, {F26, 93, 102}, {F26, 60, 77}, {F30, 55, 64},
     {F00, 139, 157}, {F02, 131, 147}, {-1}};

/* B: one step back from posts, the editor or "All installed",
 * the host knowing where; the first list (no filter) leaves, as the game's B does. */
static int list_back(void)
{
    if (!(mu_mods_head.flags & FLAG_FILTER) && strcmp(mu_mods_head.title, "All installed") != 0) return 0;
    int remember = !strcmp(mu_mods_head.title, "folders") || !strcmp(mu_mods_head.title, "create");
    if (!strcmp(mu_mods_head.title, "paint") || !strcmp(mu_mods_head.title, "layers"))
        mu_mods_paint_tick(1);
    if (!mu_mods_host_change_row(CHANGE_FIGHTERS, remember ? mu_mods_host_row(mu_mods_start_row) : -1)) {
        if (strcmp(mu_mods_head.title, "paint") && strcmp(mu_mods_head.title, "layers")) return 0;
        mu_mods_changed();   /* B during a save rebuilds the same six rows */
        return 1;
    }
    OSReport("[mods] list: back from %s\n", mu_mods_head.filter[0] ? mu_mods_head.filter : mu_mods_head.title);
    mu_mods_changed();
    return 1;
}

/* The viewer's words on a move, a move's effect, and Manage's fighters; 0 for the fighters' list (the
 * category's words). */
static int row_words(HSD_Text* name, HSD_Text* about, HSD_Text* line1, HSD_Text* line2, const Row* r)
{
    static char words[600];
    const char* text;
    if (r->kind != ROW_FIGHTER) return 0;
    if (strcmp(mu_mods_head.title, "cycle") == 0) {
        text = "Press A to show the next effect for this move: each one you installed that changes it, then the "
               "standard one.";
    } else if (strcmp(mu_mods_head.title, "files") == 0) {
        text = strcmp(r->name, "Create effect") == 0 ? "Mix colors for a move and save them for one player." :
               strcmp(r->name, "All installed") == 0 ? "Every effect you installed. Press A for the list, to remove one."
                                                     : "Press A for this fighter's moves and the effect each one shows.";
    } else {
        return 0;
    }
    mu_mods_fit_name(name, r->name);
    mu_mods_wrap(words, 0, sizeof words, text, 44, 7);
    mu_mods_set_words(about, words);
    mu_mods_set_words(line1, r->right);
    mu_mods_set_words(line2, "");
    mu_mods_view.card = -1;
    return 1;
}

const MuModsCategory mu_mods_category_effects = {
    .preview_start = 1100, .preview_end = 1149, .preview_selected = 1120, .preview_text = 0x98,
    .name = "Effects",
    .label = label,
    .browse_words = "Effects for the fighters.",
    .manage_words = "Effects you installed.",
    .heading = H_PARTICLES,
    .browse_parts = 1,
    .legend = "L R: Fighter",
    .pack_words = "A pack of effects.",
    .pack_row_words = "A pack of effects. Press A for the list of them.",
    .install_all_words = "Press A to install every effect of this pack.",
    .fighter_row_words = "Press A for the effects of this fighter.",
    .list_back = list_back,
    .row_words = row_words,
};
