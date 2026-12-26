/* Main-menu Mods entry (replaces Trophies with Browse/Manage and category menu kind 35; labels cut
 * from MnMaAll.usd in mu_mods_lettering.c, categories in mu_mods_categories.c). Disabled in Vanilla,
 * replays, or non-1.02 discs via 0xC5 sub 8. See docs/guide/areas/mods-menu-core.md. */
#include <dolphin/os.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/sislib.h>
#include <sysdolphin/baselib/tobj.h>
#include <string.h>

#include <mu_lobby_list.h>
#include <mu_menu_parts_wire.h>
#include <mu_mods_gallery.h>
#include <mu_native.h>
#include <mu_commands.h>
#include <mu_wire.gen.h>

#include "mu_mods_lettering.h"

int mu_online_abi_command(unsigned int command, const unsigned char* payload, unsigned int size,
                          unsigned char* response, unsigned int capacity, unsigned int* response_size);

#define MODS_KIND 35            /* the category menu's kind (mnmain.c) */

static int enabled;      /* this menu load: Mods in place of Trophies */
static int manage;       /* the category menu was opened from Manage */
static int gallery_mode; /* the Gallery scenes run as the mod list */
static int gallery_category;
/* The categories this release has, bit c category c (the host's release switches: MU_CMD_MOD_BROWSER
 * 8's second byte). A host without that byte has them all, as before the switches. */
static unsigned char categories_on = (1u << MU_MODS_CATEGORIES) - 1;

static unsigned char host_reply[4096];   /* the host answers into no less (MU_SLIPPI_RESPONSE_CAPACITY) */
static unsigned int host_got;

static int host_request(unsigned char ask)
{
    host_got = 0;
    return mu_online_abi_command(MU_CMD_MOD_BROWSER, &ask, 1, host_reply, sizeof host_reply, &host_got) == 0 &&
           host_got >= 1 && host_reply[0] == 1;
}

/* mnMain_Scene_OnEnter, once MnMaAll's symbols are in: the labels in place of Trophies' own. The
 * archive is the scene's, read again at each menu load, so its tables are set again each time. */
void mu_mods_menu_load(HSD_MatAnimJoint* cursor_matanim, HSD_MatAnimJoint* panel_matanim,
                       HSD_MatAnimJoint* contop_matanim)
{
    Tables cursor = {0}, panel = {0}, preview = {0};
    int i;
    static int logged;
    enabled = 0;
    mu_mods_walk(cursor_matanim, 0, 3, &cursor, 0);
    mu_mods_walk(panel_matanim, 0, 84, &panel, 0);
    if (cursor.count == 0 || panel.count == 0) {
        if (!mu_mods_composed) OSReport("[mods] menu: the menu's label tables are not where 1.02 has them; Trophies kept\n");
        mu_mods_composed = mu_mods_composed ? mu_mods_composed : -1;
        return;
    }
    if (mu_mods_composed == 0)
        mu_mods_composed = mu_mods_build(
            mu_menu_letter_source(MU_MENU_CURSOR_LETTERING, cursor_matanim, 3),
            mu_menu_letter_source(MU_MENU_PANEL_LETTERING, panel_matanim, 84));
    if (mu_mods_composed < 0) return;
    if (!host_request(MUW_MOD_BROWSER_OP_MENU_ENABLED)) {
        if (!logged++) OSReport("[mods] menu: off this run (Vanilla or a replay); Trophies as the game has it\n");
        return;
    }
    categories_on = host_got >= 2 ? host_reply[1] : (unsigned char) ((1u << MU_MODS_CATEGORIES) - 1);
    for (i = 0; i < cursor.count; ++i) {
        mu_mods_put(cursor.anim[i], 2, &mu_mods_label_desc[MODS]);
        mu_mods_put(cursor.anim[i], 15, &mu_mods_label_desc[BROWSE]);
        mu_mods_put(cursor.anim[i], 18, &mu_mods_label_desc[MANAGE]);
        /* The categories' third row (menu kind 35, row 2) shows label frame 17, which 1.02 leaves as a
         * blank 8x4 picture (Trophies' hidden third row): "Particles" there. */
        mu_mods_put(cursor.anim[i], 17, &mu_mods_label_desc[PARTICLES]);
    }
    for (i = 0; i < panel.count; ++i) mu_mods_put(panel.anim[i], 2, &mu_mods_heading_desc);
    enabled = 1;
    if (!logged++) OSReport("[mods] menu: Mods in place of Trophies (categories on: %02x)\n", (unsigned) categories_on);
    /* The Mods row's preview and the Gallery's headings: without them (another disc's pictures) the
     * menu still works, with Trophies' preview and the Gallery's own headings. */
    mu_mods_walk(contop_matanim, 0, 22, &preview, 0);
    if (mu_mods_more_composed == 0)
        mu_mods_more_composed = mu_mods_build_more(
            mu_menu_letter_source(MU_MENU_PANEL_LETTERING, panel_matanim, 84),
            mu_menu_letter_source(MU_MENU_PANEL_LETTERING, panel_matanim, 85),
            mu_menu_letter_source(MU_MENU_PREVIEW_LETTERING, contop_matanim, 22));
    if (mu_mods_more_composed > 0)
        for (i = 0; i < preview.count; ++i) mu_mods_put(preview.anim[i], 2, &mu_mods_preview_desc);
}

void mu_mods_gallery_panel(HSD_JObj* panel)
{
    if (mu_lobby_list_on()) {   /* the lobby list's own headings (shim/mu_lobby_list.c) */
        mu_lobby_list_panel(panel);
        return;
    }
    if (!gallery_mode || !enabled || mu_mods_composed <= 0 || mu_mods_more_composed <= 0 || panel == NULL) return;
    mu_mods_swap_panel_pictures(panel, 0);
}

int mu_mods_menu_on(void)
{
    return enabled;
}

/* The category menu (kind 35) lists visible categories in table order (mu_mods_categories.h). */
#define CATEGORY_ROWS MU_MODS_CATEGORIES

static int category_on(int category)
{
    return category >= 0 && category < CATEGORY_ROWS && mu_mods_categories[category] && ((categories_on >> category) & 1);
}

/* Browse keeps a dimmed preview of disabled categories except Fighters. Manage omits them all. */
static int category_visible(int i)
{
    if (manage || mu_mods_categories[i] == &mu_mods_category_fighters) return category_on(i);
    return mu_mods_categories[i] != NULL;
}

int mu_mods_menu_category(int row)
{
    int i, n = 0;
    if (row < 0) return -1;
    for (i = 0; i < CATEGORY_ROWS; i++) {
        if (category_visible(i) && n++ == row) return i;
    }
    return -1;
}

static int category_row(int category)
{
    int i, n = 0;
    for (i = 0; i < CATEGORY_ROWS && i < category; i++) n += category_visible(i);
    return n;
}

int mu_mods_menu_rows(void)
{
    return category_row(CATEGORY_ROWS);
}

int mu_mods_menu_available(int row)
{
    return category_on(mu_mods_menu_category(row));
}

/* Rows of the category menu (kind 35): their labels, set after the game set the row's frame. */
void mu_mods_menu_label(HSD_JObj* label, int menu_kind, int selection)
{
    HSD_DObj* dobj;
    HSD_ImageDesc* picture;
    const int category = mu_mods_menu_category(selection);
    if (!enabled || label == NULL || menu_kind != MODS_KIND || category < 0) return;
    /* a category this release has off: its label dimmed, as the menus dim a locked row */
    picture = category_on(category) ? &mu_mods_label_desc[CHARACTERS + category] : &mu_mods_label_dim_desc[category];
    for (dobj = label->u.dobj; dobj != NULL; dobj = dobj->next) {
        HSD_TObj* texture;
        if (dobj->mobj == NULL) continue;
        for (texture = dobj->mobj->tobj; texture != NULL; texture = texture->next) {
            const HSD_ImageDesc* now = texture->imagedesc;
            if (now != NULL && now->width == LW && now->height == LH && now->format == GX_TF_IA4)
                texture->imagedesc = picture;
        }
    }
}

void mu_mods_menu_describe(HSD_Text* text, int menu_kind, int selection)
{
    const char* words_now = NULL;
    if (!enabled || text == NULL) return;
    if (menu_kind == 0 && selection == 2) {
        words_now = "Skins and effects.";
    } else if (menu_kind == 3 && selection == 0) {
        words_now = "Find mods on SSBM Nucleus.";
    } else if (menu_kind == 3 && selection == 3) {
        words_now = "The mods you installed.";
    } else if (menu_kind == MODS_KIND) {
        /* the category's own words (mu_mods_categories.h); one this release has off is coming soon */
        const int category = mu_mods_menu_category(selection);
        if (category >= 0 && !category_on(category)) {
            words_now = "Coming soon.";
        } else if (category >= 0) {
            words_now = manage ? mu_mods_categories[category]->manage_words
                               : mu_mods_categories[category]->browse_words;
        }
    }
    if (words_now != NULL) mu_slippi_menu_description(text, words_now);
}

void mu_mods_menu_set_manage(int from_manage)
{
    manage = from_manage != 0;
}

int mu_mods_menu_manage(void)
{
    return manage;
}

static const char* category_name(int category)
{
    return category >= 0 && category < CATEGORY_ROWS && mu_mods_categories[category] ? mu_mods_categories[category]->name : "?";
}

/* A category's row picked: the Gallery's scenes start as the mod list of it. */
void mu_mods_menu_open(int row)
{
    const int category = mu_mods_menu_category(row);
    gallery_mode = 1;
    gallery_category = category < 0 ? 0 : category;
    mu_mods_gallery_open(manage, gallery_category);
    OSReport("[mods] menu: %s, %s\n", manage ? "Manage" : "Browse", category_name(gallery_category));
}

/* The Teams submenu's Lobbies (shim/mu_lobby_list.c): the Gallery's scenes as the lobby list, which
 * the host answers for (MU_CMD_MOD_BROWSER 9 to 14 while it is open) as a whole list, as Manage's. */
void mu_mods_menu_open_lobbies(void)
{
    gallery_mode = 1;
    gallery_category = 0;
    mu_mods_gallery_open(1, 0);
}

int mu_mods_gallery(void)
{
    return gallery_mode;
}

int mu_mods_gallery_category(void)
{
    return gallery_category;
}

/* Back in the menus after the Gallery's scenes (gm/gmmenumode.c): the category menu, on that row
 * (or, when the list's "Search" row left it, the name entry: mnMain_Scene_OnEnter asks
 * mu_mods_menu_take_search). */
int mu_mods_menu_return(unsigned char* menu_kind, unsigned char* selection)
{
    if (!gallery_mode) return 0;
    if (mu_lobby_list_on()) {   /* the lobby list: back to the Teams submenu (shim/mu_lobby_list.c) */
        gallery_mode = 0;
        mu_mods_gallery_close();
        return mu_lobby_list_return(menu_kind, selection);
    }
    gallery_mode = 0;
    mu_mods_gallery_close();
    *menu_kind = MODS_KIND;
    *selection = (unsigned char) category_row(gallery_category);
    return 1;
}

/* ---- Browse's search: the Gallery is left for the menus' name entry, and comes back ---- */

static int search_pending;

void mu_mods_menu_want_search(void)
{
    search_pending = gallery_mode && !manage;
}

int mu_mods_menu_take_search(void)
{
    const int was = search_pending;
    search_pending = 0;
    return was && enabled;
}

void mu_mods_menu_reopen(void)
{
    gallery_mode = 1;
    mu_mods_gallery_reopen();
    OSReport("[mods] menu: back to Browse, %s\n", category_name(gallery_category));
}
