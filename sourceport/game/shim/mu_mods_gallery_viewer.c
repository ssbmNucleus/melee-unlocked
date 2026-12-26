/* The Mods menu's viewer (ty/toy.c, the trophy viewer): one row of the list on the stand. A card's words
 * (its name, what it is, who made it, its downloads, what A does) and A to install it (Browse) or remove
 * it (Manage: the first A asks), a pack's own page (its post's words and picture; A lists its cards),
 * the words of the shim's own rows, and the spinner while the picture is on its way.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <string.h>

#include <dolphin/os.h>
#include <melee/lb/lbaudio_ax.h>
#include <sysdolphin/baselib/controller.h>
#include <sysdolphin/baselib/sislib.h>

#include <mu_lobby_list.h>
#include <mu_commands.h>
#include <mu_wire.gen.h>
#include <mu_mods_gallery.h>
#include <mu_native.h>

#include "mu_mods_categories.h"
#include "mu_mods_gallery_internal.h"

/* Manage: A in the viewer first asks ("Press A again to remove." where "A: Remove" was); a second A
 * removes. Another row, or the list again, asks anew. */
int mu_mods_remove_asked = -1;   /* the row asked about; -1 none */
int mu_mods_viewer_line;
View mu_mods_view = {-1};   /* (its fields: mu_mods_gallery_internal.h) */

static int offers_parts(const Row* r)
{
    return !mu_mods_manage && mu_mods_categories[mu_mods_category]->browse_parts &&
           (r->kind == ROW_CARD ||
            (r->kind == ROW_PACK && mu_mods_category != MU_MENU_PARTS_CATEGORY));
}

/* While the viewer's picture is on its way the stand shows nothing, and the online character select's
 * spinner (shim/mu_slippi_css.c: '+' and 'x' in turn, blue) turns where the picture will stand. A text
 * of the viewer's own words' canvas (ty/toy.c _Toy_803084A0), so it goes with them when the viewer
 * closes (HSD_SisLib_803A5E70). */
extern s32 _Toy_sbss_804D6E74;
enum { PIC_POLL = 2, SPIN_FRAMES = 15 };
#define SPIN_X (-8.55f)
#define SPIN_Y (3.0f)
#define SPIN_SIZE 0.05f
static HSD_Text* spinner;
static int spinner_on, spinner_frames;
static int retake_state, retake_picker, retake_count, retake_selected, retake_top;
static int retake_tick;
static char retake_names[MU_PORTRAIT_ROWS][MU_PORTRAIT_NAME];
static char retake_keys[MU_PORTRAIT_ROWS][MU_PORTRAIT_KEY];

static int retake_request(int card, int op, int index)
{
    unsigned char p[4 + MU_PORTRAIT_KEY] = {MUW_MOD_BROWSER_OP_PORTRAIT_RETAKE, card >> 8, card, op};
    unsigned int got, size = 4;
    if (op == MU_PORTRAIT_PICK) {
        const char* key = retake_keys[index - retake_top];
        size_t length = strlen(key);
        memcpy(p + size, key, length);
        size += length;
    } else if (op != MU_PORTRAIT_CANCEL) {
        p[size++] = index >> 8;
        p[size++] = index;
    }
    if (!mu_mods_ask(p, size, mu_mods_reply, sizeof mu_mods_reply, &got) || got == 0)
        return MU_PORTRAIT_HIDDEN;
    if (op == MU_PORTRAIT_LIST && mu_mods_reply[0] == MU_PORTRAIT_READY && got >= 3) {
        const unsigned int stride = MU_PORTRAIT_NAME + MU_PORTRAIT_KEY;
        unsigned int i, count = (got - 3) / stride;
        retake_count = mu_mods_u16_at(mu_mods_reply + 1);
        memset(retake_names, 0, sizeof retake_names);
        for (i = 0; i < count && i < MU_PORTRAIT_ROWS; ++i) {
            const unsigned char* field = mu_mods_reply + 3 + i * stride;
            mu_mods_field(retake_names[i], field, MU_PORTRAIT_NAME);
            memcpy(retake_keys[i], field + MU_PORTRAIT_NAME, MU_PORTRAIT_KEY - 1);
        }
    }
    return mu_mods_reply[0];
}

void mu_mods_spinner_gone(void)
{
    spinner = NULL;
    spinner_on = 0;
    if (retake_picker) retake_request(0, MU_PORTRAIT_CANCEL, 0);
    retake_state = MU_PORTRAIT_HIDDEN;
    retake_picker = retake_count = retake_selected = retake_top = retake_tick = 0;
}

static int retake_input(int card, unsigned int* trigger)
{
    const int previous = retake_state;
    const int was_picker = retake_picker, was_selected = retake_selected;
    if (*trigger & HSD_PAD_B) {
        if (retake_picker) retake_request(card, MU_PORTRAIT_CANCEL, 0);
        retake_picker = 0;
        *trigger &= ~HSD_PAD_A;
        return 0;  /* the viewer handles B after this call */
    }
    if (*trigger & HSD_PAD_Z) {
        if (retake_picker) {
            retake_request(card, MU_PORTRAIT_CANCEL, 0);
            retake_picker = 0;
            lbAudioAx_80024030(0);
        } else if (retake_state == MU_PORTRAIT_READY || retake_state == MU_PORTRAIT_FAILED ||
                   retake_state == MU_PORTRAIT_SAVED) {
            retake_picker = 1;
            retake_selected = retake_top = 0;
            retake_state = retake_request(card, MU_PORTRAIT_OPEN, 0);
            lbAudioAx_80024030(1);
        } else if (retake_state == MU_PORTRAIT_OFFLINE) {
            lbAudioAx_80024030(3);
        }
        retake_tick = 0;
    } else if (retake_picker && retake_state == MU_PORTRAIT_READY) {
        if (*trigger & HSD_PAD_A) {
            retake_state = retake_request(card, MU_PORTRAIT_PICK, retake_selected);
            lbAudioAx_80024030(1);
        } else if ((*trigger & HSD_PAD_DPADUP) && retake_selected > 0) {
            --retake_selected;
        } else if ((*trigger & HSD_PAD_DPADDOWN) && retake_selected + 1 < retake_count) {
            ++retake_selected;
        }
        if (retake_selected < retake_top) retake_top = retake_selected;
        if (retake_selected >= retake_top + MU_PORTRAIT_ROWS)
            retake_top = retake_selected - MU_PORTRAIT_ROWS + 1;
    }
    if (retake_picker || was_picker) *trigger &= ~HSD_PAD_A;
    if (retake_tick == 0 || was_selected != retake_selected)
        retake_state = retake_request(card, retake_picker ? MU_PORTRAIT_LIST : MU_PORTRAIT_STATUS, retake_top);
    retake_tick = (retake_tick + 1) % 12;
    if (retake_state == MU_PORTRAIT_SAVED || retake_state == MU_PORTRAIT_OFFLINE)
        retake_picker = 0;
    if (retake_state == MU_PORTRAIT_SAVED && previous != MU_PORTRAIT_SAVED)
        lbAudioAx_80024030(1);
    return previous != retake_state || was_picker != retake_picker || was_selected != retake_selected;
}

static void retake_words(HSD_Text* about, HSD_Text* line1, HSD_Text* line2)
{
    static const GXColor normal = {255, 255, 255, 255}, dim = {159, 159, 159, 255};
    if (retake_state == MU_PORTRAIT_HIDDEN) return;
    if (retake_picker) {
        char words[MU_PORTRAIT_ROWS * (MU_PORTRAIT_NAME + 3) + 1] = "";
        int i;
        if (retake_state == MU_PORTRAIT_READY) {
            for (i = 0; i < MU_PORTRAIT_ROWS && retake_names[i][0]; ++i) {
                strcat(words, i == retake_selected - retake_top ? "- " : "  ");
                strcat(words, retake_names[i]);
                strcat(words, "\n");
            }
        }
        mu_mods_set_words(about, retake_state == MU_PORTRAIT_RENDERING ? "Rendering portrait..." :
                          retake_state == MU_PORTRAIT_CHECKING ? "Loading saved poses..." :
                          retake_state == MU_PORTRAIT_FAILED ? "Could not retake this portrait." : words);
        mu_mods_set_words(line1, retake_state == MU_PORTRAIT_READY ? "D-Pad: Choose a pose" : "");
        mu_mods_set_words(line2, retake_state == MU_PORTRAIT_READY ? "A: Use pose    Z: Back" : "Z: Back");
        return;
    }
    /* The retail viewer initialized active_color before it asked us for these words. */
    line1->active_color = line1->text_color =
        retake_state == MU_PORTRAIT_OFFLINE || retake_state == MU_PORTRAIT_CHECKING ? dim : normal;
    mu_mods_set_words(line1, retake_state == MU_PORTRAIT_OFFLINE ? "Z: Retake portrait" :
                      retake_state == MU_PORTRAIT_CHECKING ? "Checking SSBM Nucleus..." :
                      retake_state == MU_PORTRAIT_RENDERING ? "Rendering portrait..." :
                      retake_state == MU_PORTRAIT_SAVED ? "Portrait saved.   Z: Retake portrait" : "Z: Retake portrait");
    if (retake_state == MU_PORTRAIT_OFFLINE)
        mu_mods_set_words(about, "SSBM Nucleus isn't running");
}

static void spinner_frame(int on)
{
    static const char glyph[2][3] = { { (char) 0x81, 0x7B, 0 }, { (char) 0x81, 0x7E, 0 } };
    GXColor blue = { 0x3C, 0xBC, 0xFF, 0xFF };
    if (on && spinner == NULL) {
        /* (a text with its own words buffer, as FG_CreateSubtext's: mu_slippi_css.c text_struct) */
        spinner = HSD_SisLib_803A6754(3, _Toy_sbss_804D6E74);
        if (spinner == NULL) return;
        spinner->pos_x = SPIN_X;
        spinner->pos_y = SPIN_Y;
        spinner->pos_z = 17.2f;
        spinner->font_size.x = SPIN_SIZE;
        spinner->font_size.y = SPIN_SIZE;
        spinner->default_kerning = 1;
        HSD_SisLib_803A6B98(spinner, 0.0f, 0.0f, "");
        HSD_SisLib_803A74F0(spinner, 0, &blue);
        spinner_on = 0;
        spinner_frames = 0;
    }
    if (spinner == NULL) return;
    if (!on) {
        if (spinner_on) HSD_SisLib_803A70A0(spinner, 0, (char*) "");
        spinner_on = 0;
        return;
    }
    if (!spinner_on || spinner_frames % SPIN_FRAMES == 0) {
        HSD_SisLib_803A70A0(spinner, 0, (char*) "%s", glyph[(spinner_frames / SPIN_FRAMES) & 1]);
    }
    spinner_on = 1;
    spinner_frames++;
}

/* The host's words for the viewer's row; 1 when they changed, -1 when the host's row is no longer a
 * card (the list changed under the viewer: a post turned out to be a pack). */
static int read_detail(int row)
{
    unsigned char p[3];
    unsigned int got, file_id;
    const Row* r = &mu_mods_rows[row];
    char name[48], what[48], author[48], downloads[48], line[48];
    static char about[400];
    int was_state = mu_mods_view.state, changed_words;
    if (r->kind != ROW_CARD) return 0;
    p[0] = SUB_DETAIL;
    p[1] = (unsigned char) (r->card >> 8);
    p[2] = (unsigned char) r->card;
    if (!mu_mods_ask(p, 3, mu_mods_reply, sizeof mu_mods_reply, &got) || got < 1) return 0;
    if (muw_mod_browser_gallery_detail_rx_status(mu_mods_reply) == 0xFF) return -1;
    if (got < MUW_MOD_BROWSER_GALLERY_DETAIL_RX_MIN_SIZE) return 0;
    mu_mods_field(name, muw_mod_browser_gallery_detail_rx_name(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_NAME_BYTES);
    mu_mods_field(what, muw_mod_browser_gallery_detail_rx_kind(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_KIND_BYTES);
    mu_mods_field(author, muw_mod_browser_gallery_detail_rx_author(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_AUTHOR_BYTES);
    mu_mods_field(downloads, muw_mod_browser_gallery_detail_rx_downloads(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_DOWNLOADS_BYTES);
    mu_mods_field(line, muw_mod_browser_gallery_detail_rx_line(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_LINE_BYTES);
    mu_mods_field(about, muw_mod_browser_gallery_detail_rx_about(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_ABOUT_BYTES);
    file_id = got >= MUW_MOD_BROWSER_GALLERY_DETAIL_RX_CONFIRM ? muw_mod_browser_gallery_detail_rx_file_id(mu_mods_reply) : 0;
    changed_words = mu_mods_view.card != r->card || was_state != (int) muw_mod_browser_gallery_detail_rx_status(mu_mods_reply) ||
                    strcmp(line, mu_mods_view.line) != 0 || strcmp(name, mu_mods_view.name) != 0 ||
                    strcmp(what, mu_mods_view.what) != 0 || file_id != mu_mods_view.file_id;
    if (mu_mods_view.pack) changed_words = 1;   /* (the words were a pack's) */
    mu_mods_view.pack = 0;
    mu_mods_view.card = r->card;
    mu_mods_view.file_id = file_id;
    mu_mods_view.state = (unsigned char) muw_mod_browser_gallery_detail_rx_status(mu_mods_reply);
    mu_mods_view.pic_status = (unsigned char) muw_mod_browser_gallery_detail_rx_picture(mu_mods_reply);
    mu_mods_view.pic_generation = muw_mod_browser_gallery_detail_rx_generation(mu_mods_reply);
    strcpy(mu_mods_view.name, name);
    strcpy(mu_mods_view.what, what);
    strcpy(mu_mods_view.author, author);
    strcpy(mu_mods_view.downloads, downloads);
    strcpy(mu_mods_view.line, line);
    strcpy(mu_mods_view.about, about);
    if (changed_words && r->state != mu_mods_view.state) {
        mu_mods_rows[row].state = mu_mods_view.state;   /* the list shows it when it is back */
    }
    return changed_words;
}

/* A pack's row: its post's words and its own picture's state (12 [row] 1: 1, picture status, generation,
 * name, by, downloads, count, description). 1 when they changed, -1 when the row is no longer a pack. */
static int read_pack_detail(int row)
{
    unsigned char p[4];
    unsigned int got;
    const Row* r = &mu_mods_rows[row];
    char name[48], author[48], downloads[48], count[48];
    static char about[400];
    int changed_words;
    if (r->kind != ROW_PACK) return 0;
    p[0] = SUB_DETAIL;
    p[1] = (unsigned char) (r->card >> 8);
    p[2] = (unsigned char) r->card;
    p[3] = 1;
    if (!mu_mods_ask(p, 4, mu_mods_reply, sizeof mu_mods_reply, &got) || got < 1) return 0;
    if (muw_mod_browser_gallery_pack_rx_status(mu_mods_reply) == 0xFF) return -1;
    if (got < MUW_MOD_BROWSER_GALLERY_PACK_RX_SIZE) return 0;
    mu_mods_field(name, muw_mod_browser_gallery_pack_rx_name(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_PACK_RX_NAME_BYTES);
    mu_mods_field(author, muw_mod_browser_gallery_pack_rx_author(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_PACK_RX_AUTHOR_BYTES);
    mu_mods_field(downloads, muw_mod_browser_gallery_pack_rx_downloads(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_PACK_RX_DOWNLOADS_BYTES);
    mu_mods_field(count, muw_mod_browser_gallery_pack_rx_count(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_PACK_RX_COUNT_BYTES);
    mu_mods_field(about, muw_mod_browser_gallery_pack_rx_about(mu_mods_reply), MUW_MOD_BROWSER_GALLERY_PACK_RX_ABOUT_BYTES);
    changed_words = mu_mods_view.card != r->card || !mu_mods_view.pack || strcmp(name, mu_mods_view.name) != 0 ||
                    strcmp(author, mu_mods_view.author) != 0 || strcmp(downloads, mu_mods_view.downloads) != 0 ||
                    strcmp(count, mu_mods_view.count) != 0 || strcmp(about, mu_mods_view.about) != 0;
    mu_mods_view.card = r->card;
    mu_mods_view.pack = 1;
    mu_mods_view.file_id = 0;
    mu_mods_view.state = r->state;
    mu_mods_view.pic_status = (unsigned char) muw_mod_browser_gallery_pack_rx_picture(mu_mods_reply);
    mu_mods_view.pic_generation = muw_mod_browser_gallery_pack_rx_generation(mu_mods_reply);
    strcpy(mu_mods_view.name, name);
    mu_mods_view.what[0] = 0;
    strcpy(mu_mods_view.author, author);
    strcpy(mu_mods_view.downloads, downloads);
    strcpy(mu_mods_view.count, count);
    mu_mods_view.line[0] = 0;
    strcpy(mu_mods_view.about, about);
    return changed_words;
}

/* A pack's own page: its title, its post's description, who made it and its downloads, its count and
 * what A does. 0 when the host has none of it yet (the words of before stand). */
static int pack_words(HSD_Text* name, HSD_Text* about, HSD_Text* line1, HSD_Text* line2, int row)
{
    static char words[600];
    char both[100];
    const Row* r = &mu_mods_rows[row];
    if (mu_mods_view.card != r->card || !mu_mods_view.pack) read_pack_detail(row);
    if (mu_mods_view.card != r->card || !mu_mods_view.pack) return 0;
    mu_mods_fit_name(name, mu_mods_view.name);
    if (mu_mods_view.about[0]) {
        mu_mods_wrap(words, 0, sizeof words, mu_mods_view.about, 44, 7);
    } else {
        strcpy(words, mu_mods_categories[mu_mods_category]->pack_words);
    }
    mu_mods_set_words(about, words);
    strcpy(both, mu_mods_view.author);
    if (mu_mods_view.author[0] && mu_mods_view.downloads[0]) strcat(both, "  -  ");
    strcat(both, mu_mods_view.downloads);
    mu_mods_set_words(line1, both);
    strcpy(both, mu_mods_view.count[0] ? mu_mods_view.count : r->right);
    strcat(both, offers_parts(r) ? "  -  A: Install" : "  -  A: Show the list");
    mu_mods_set_words(line2, both);
    return 1;
}

/* The viewer on a pack's row: its words and picture polled (the picture every PIC_POLL frames while it
 * is on its way), the spinner meanwhile. */
static int pack_viewer(int row, int inspecting)
{
    int result = MU_MODS_RETAIL;
    spinner_frame(!inspecting && (mu_mods_view.card != mu_mods_rows[row].card || !mu_mods_view.pack || mu_mods_view.pic_status == ST_LOADING));
    if (++mu_mods_view.tick >= (mu_mods_view.pic_status == ST_LOADING || mu_mods_view.card != mu_mods_rows[row].card ? PIC_POLL : VIEW_POLL)) {
        int words;
        mu_mods_view.tick = 0;
        words = read_pack_detail(row);
        if (words < 0) {
            OSReport("[mods] viewer: row %d is no longer a pack; back to the list\n", row);
            mu_mods_view.card = -1;
            if (!mu_mods_sync_rows(1, NULL)) return MU_MODS_RETAIL;
            mu_mods_fresh = 1;
            mu_mods_start_row = row < mu_mods_row_count ? row : 0;
            mu_mods_start_line = row < LIST_LINES ? row : LIST_LINES - 1;
            mu_mods_list_tick = 0;
            return MU_MODS_TO_LIST_NEW;
        }
        if (words > 0) result = MU_MODS_WORDS;
        if (mu_mods_view.pack && mu_mods_view.card == mu_mods_rows[row].card) mu_mods_want_picture(row);
    }
    if (mu_mods_view.redraw && !inspecting) {
        mu_mods_view.redraw = 0;
        return MU_MODS_REDRAW;
    }
    return result;
}

void mu_mods_gallery_words(HSD_Text* name, HSD_Text* about, HSD_Text* line1, HSD_Text* line2, int row)
{
    static char words[600];
    const Row* r;
    int at = 0;
    if (!mu_mods_gallery_running() || row < 0 || row >= mu_mods_row_count) return;
    r = &mu_mods_rows[row];
    if (r->kind == ROW_PACK && pack_words(name, about, line1, line2, row)) return;
    if (r->kind != ROW_CARD) {
        char now[sizeof mu_mods_head.filter + 8];
        now[0] = 0;
        if ((r->kind == ROW_SEARCH || r->kind == ROW_END_SEARCH) && (mu_mods_head.flags & FLAG_SEARCH)) {
            strcpy(now, "Now: ");
            strcat(now, mu_mods_head.filter);
        }
        if (mu_mods_categories[mu_mods_category]->row_words != NULL &&
            mu_mods_categories[mu_mods_category]->row_words(name, about, line1, line2, r))
        {
            return;   /* the category's own (Stages: its six, and a stage pool's "Vanilla") */
        }
        mu_mods_fit_name(name, r->name);
        mu_mods_set_words(about, r->kind == ROW_MESSAGE ? (mu_mods_head.status == ST_ERROR ? "Press A to try again." : "") :
                         r->kind == ROW_PACK ? mu_mods_categories[mu_mods_category]->pack_row_words :
                         r->kind == ROW_INSTALL_ALL ? mu_mods_categories[mu_mods_category]->install_all_words :
                         r->kind == ROW_SEARCH ? "Press A to look for posts by words in their title or creator." :
                         r->kind == ROW_END_SEARCH ? "Press A to list all the posts again." :
                         r->kind == ROW_FIGHTER ? mu_mods_categories[mu_mods_category]->fighter_row_words :
                         (mu_mods_head.flags & FLAG_MORE_FAILED) ? "Press A to try again." : "");
        mu_mods_set_words(line1, r->kind == ROW_PACK ? r->right : now);
        mu_mods_set_words(line2, "");
        mu_mods_view.card = -1;
        return;
    }
    if (mu_mods_view.pack) mu_mods_view.card = -1;   /* (the words were a pack's) */
    if (mu_mods_view.card != r->card) read_detail(row);
    if (mu_mods_view.card != r->card) {
        mu_mods_fit_name(name, r->name);
        mu_mods_set_words(about, "Loading...");
        mu_mods_set_words(line1, "");
        mu_mods_set_words(line2, mu_mods_remove_asked == row ? "Press A again to remove." : "");
        return;
    }
    mu_mods_fit_name(name, mu_mods_view.name);
    /* A failure's reason leads the words ("SSBM Nucleus is slow right now."); A tries again. */
    if (mu_mods_view.state == CARD_FAILED && mu_mods_view.line[0]) {
        at = mu_mods_wrap(words, 0, sizeof words, mu_mods_view.line, 44, 2);
        words[at++] = '\n';
    }
    /* A failure: the host's line and, where the description was, its reason; not what the card is. */
    if (mu_mods_view.what[0] && mu_mods_view.state != CARD_FAILED) {
        const int n = (int) strlen(mu_mods_view.what);
        memcpy(words + at, mu_mods_view.what, n);
        at += n;
        if (mu_mods_view.about[0]) words[at++] = '\n';
    }
    mu_mods_wrap(words, at, sizeof words, mu_mods_view.about, 44, mu_mods_view.state == CARD_FAILED ? 5 : 7);
    mu_mods_set_words(about, words);
    if (mu_mods_view.author[0] && mu_mods_view.downloads[0]) {
        char both[100];
        strcpy(both, mu_mods_view.author);
        strcat(both, "  -  ");
        strcat(both, mu_mods_view.downloads);
        mu_mods_set_words(line1, both);
    } else {
        mu_mods_set_words(line1, mu_mods_view.author[0] ? mu_mods_view.author : mu_mods_view.downloads);
    }
    mu_mods_set_words(line2, mu_mods_remove_asked == row    ? "Press A again to remove."
                     : offers_parts(r) ? "A: Install"
                     : mu_mods_view.state == CARD_FAILED ? "A: Try again" : mu_mods_view.line);
    if (mu_mods_manage) retake_words(about, line1, line2);
}

int mu_mods_gallery_viewer(int row, int inspecting, unsigned int trigger)
{
    const Row* r;
    int result = MU_MODS_RETAIL;
    if (!mu_mods_gallery_running()) return MU_MODS_RETAIL;
    if (mu_mods_open_on_list) {
        mu_mods_open_on_list = 0;
        return MU_MODS_TO_LIST;
    }
    if (mu_lobby_list_leaving()) return MU_MODS_TO_LIST;   /* a lobby joined: the list, which leaves */
    if (row < 0 || row >= mu_mods_row_count) return MU_MODS_RETAIL;
    r = &mu_mods_rows[row];
    if (row != mu_mods_view.row) {
        mu_mods_view.row = row;
        mu_mods_view.tick = VIEW_POLL;   /* ask at once */
        mu_mods_view.redraw = 0;
        mu_mods_remove_asked = -1;
        if (retake_picker) retake_request(0, MU_PORTRAIT_CANCEL, 0);
        retake_state = MU_PORTRAIT_HIDDEN;
        retake_picker = retake_tick = 0;
    }
    if (!inspecting && mu_mods_manage && r->kind == ROW_CARD && !mu_lobby_list_on() &&
        retake_input(r->card, &trigger)) {
        mu_mods_remove_asked = -1;
        result = MU_MODS_WORDS;
    }
    if (!inspecting && (trigger & HSD_PAD_A) && offers_parts(r)) {
        return mu_mods_open_parts(row);
    }
    if (!inspecting && (trigger & HSD_PAD_A) && r->kind == ROW_CARD && mu_mods_manage && mu_mods_remove_asked != row &&
        !mu_lobby_list_on() &&   /* the lobby list opens as a whole list, as Manage: there A joins at once */
        !(mu_mods_view.card == r->card && (mu_mods_view.state == CARD_REMOVING || mu_mods_view.state == CARD_REMOVED)))
    {
        /* Manage: the first A only asks. */
        mu_mods_remove_asked = row;
        lbAudioAx_80024030(1);
        OSReport("[mods] viewer: row %d: A once, \"Press A again to remove.\" (nothing removed yet)\n", row);
        return MU_MODS_WORDS;
    }
    if (!inspecting && (trigger & HSD_PAD_A)) {
        if (r->kind == ROW_CARD) {
            /* The card the words show (its file id): the host refuses a row that is another card now. */
            unsigned char p[7];
            unsigned int got;
            const unsigned int id = mu_mods_view.card == r->card ? mu_mods_view.file_id : 0;
            mu_mods_remove_asked = -1;
            p[0] = SUB_ACTION;
            p[1] = (unsigned char) (r->card >> 8);
            p[2] = (unsigned char) r->card;
            p[3] = (unsigned char) (id >> 24);
            p[4] = (unsigned char) (id >> 16);
            p[5] = (unsigned char) (id >> 8);
            p[6] = (unsigned char) id;
            if (mu_mods_ask(p, id != 0 ? 7 : 3, mu_mods_reply, sizeof mu_mods_reply, &got) && got >= 1 && mu_mods_reply[0] == 1) {
                lbAudioAx_80024030(1);
                mu_mods_view.tick = VIEW_POLL;
            } else {
                lbAudioAx_80024030(3);   /* refused (installed already, or on its way) */
            }
        } else if (r->kind == ROW_INSTALL_ALL) {
            mu_mods_row_action(r, row, 0);
        } else if (r->kind == ROW_SEARCH) {
            /* The list first, which then leaves for the name entry. */
            lbAudioAx_80024030(1);
            mu_mods_leave_for_search = 1;
            return MU_MODS_TO_LIST;
        } else if (r->kind != ROW_MESSAGE || mu_mods_head.status == ST_ERROR) {
            const int done = mu_mods_row_action(r, row, r->kind == ROW_PACK ? mu_mods_viewer_line : 0);
            if (done == MU_MODS_REBUILD || done == MU_MODS_MOVED) return MU_MODS_TO_LIST_NEW;
        }
    }
    if (r->kind == ROW_PACK) return pack_viewer(row, inspecting);
    if (r->kind != ROW_CARD) {
        spinner_frame(0);
        return MU_MODS_RETAIL;
    }
    /* The spinner while the picture is on its way; the host asked every PIC_POLL frames meanwhile. */
    spinner_frame(!inspecting && (mu_mods_view.card != r->card || mu_mods_view.pack || mu_mods_view.pic_status == ST_LOADING));
    if (++mu_mods_view.tick >= (mu_mods_view.card != r->card || mu_mods_view.pic_status == ST_LOADING ? PIC_POLL : VIEW_POLL)) {
        int words;
        mu_mods_view.tick = 0;
        words = read_detail(row);
        if (words < 0) {
            /* The row is no longer a card (its post is a pack after all): back to the list, built
             * anew, on the same row. */
            OSReport("[mods] viewer: row %d is no longer a card; back to the list\n", row);
            mu_mods_view.card = -1;
            if (!mu_mods_sync_rows(1, NULL)) return MU_MODS_RETAIL;
            mu_mods_fresh = 1;
            mu_mods_start_row = row < mu_mods_row_count ? row : 0;
            mu_mods_start_line = row < LIST_LINES ? row : LIST_LINES - 1;
            mu_mods_list_tick = 0;
            return MU_MODS_TO_LIST_NEW;
        }
        if (words) result = MU_MODS_WORDS;
        /* A picture the stand does not show yet: fetched once per generation. */
        if (mu_mods_view.card == r->card && !mu_mods_view.pack) mu_mods_want_picture(row);
    }
    if (mu_mods_view.redraw && !inspecting) {
        mu_mods_view.redraw = 0;
        return MU_MODS_REDRAW;
    }
    return result;
}
