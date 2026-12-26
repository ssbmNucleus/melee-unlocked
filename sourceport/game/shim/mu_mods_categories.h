/* The Mods menu's categories (menu kind 35) each have a descriptor in the table in
 * shim/mu_mods_categories.c. The table index is the stable ID sent to the host. Browse and Manage
 * map visible rows to those IDs, skipping categories omitted by the build. The descriptor controls
 * category-specific behavior in shim/mu_mods_menu.c and shim/mu_mods_gallery*.c.
 * Which categories a release has is the host's one table, port/runtime/host/release_scope.h (handed
 * over by MU_CMD_MOD_BROWSER 8, decided by the settings file without a rebuild). Manage shows only
 * enabled categories. Browse hides disabled Fighters and dims other disabled rows ("Coming soon.").
 * Adding one: its descriptor, its line in the table and MU_MODS_CATEGORIES one more, its
 * host side and release settings, and the preview fields in its descriptor
 * (docs/guide/game-recipes.md).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_MODS_CATEGORIES_H
#define MU_MODS_CATEGORIES_H

struct HSD_Text;
struct Piece;
struct Cut;
struct Row;

enum { MU_MODS_CATEGORIES = 6 };

typedef struct MuModsCategory {
    /* The category menu (shim/mu_mods_menu.c, shim/mu_mods_lettering.c) */
    const char* name;                 /* in the log: "[mods] menu: Browse, Characters" */
    const struct Piece* label;        /* its row's label, cut from the disc's lettering ({-1} ends it) */
    const char* browse_words;         /* its row's description line in Browse (off: "Coming soon.") */
    const char* manage_words;         /* ... and in Manage */
    const struct Cut* heading_word;   /* optional custom heading */
    int preview_start, preview_end, preview_selected, preview_text;
    int heading;                      /* the Gallery panel's heading in Browse (H_..., mu_mods_lettering.h) */
    /* Its list and viewer (shim/mu_mods_gallery*.c) */
    const char* legend;               /* the bar's legend where L and R step through the fighters' list */
    const char* pack_words;           /* a pack's page whose post has no description */
    const char* pack_row_words;       /* the viewer on a pack's row, its words not read yet */
    const char* install_all_words;    /* the viewer on a pack's "Install all" */
    const char* fighter_row_words;    /* the viewer on a row of the fighters' list */
    int manage_toggle_look;          /* Z toggles a look when managing a filtered list. */
    int browse_parts;
    int (*list_back)(void);           /* B in the list, but in a pack's: 1 when it went back, 0 the game's B */
    /* The viewer's words on a row that is no card (NULL: the words above): 1 when it wrote them all. */
    int (*row_words)(struct HSD_Text* name, struct HSD_Text* about, struct HSD_Text* line1,
                     struct HSD_Text* line2, const struct Row* r);
} MuModsCategory;

extern const MuModsCategory* const mu_mods_categories[MU_MODS_CATEGORIES];
extern const MuModsCategory mu_mods_category_characters, mu_mods_category_effects, mu_mods_category_fighters;

/* B in a fighter's posts in Browse: back to the fighters (shim/mu_mods_gallery_input.c). Every
 * ordinary fighter-grouped list uses this. */
int mu_mods_back_to_fighters(void);

#endif
