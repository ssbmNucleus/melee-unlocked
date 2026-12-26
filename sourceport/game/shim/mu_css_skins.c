/* Installed skins as costume slots, the game's half: what the character select, the match HUD and
 * the results screen ask the host (port/runtime/host/costume_slots.h, MU_CMD_MOD_BROWSER 15 to 18).
 *
 * The select screen (mn/mncharsel.c) puts a fighter's installed skins after its retail colours in the
 * X / Y cycle. A skin keeps the retail costume it was made for as the door's costume, which is all
 * the game and the simulation ever see; the skin itself is the host's per-port record (sub 16 here,
 * served at fighter creation by shim/mu_port_costume.c). This file keeps, per select screen, each
 * fighter's slot list and the pictures: a slot's own portrait (136x188) for the door, and the stock
 * icon (24x24) of what each port's fighter wears for the HUD and the results. A picture the host has
 * not got is NULL, and the game keeps the retail one.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <string.h>

#include <dolphin/os.h>
#include <melee/lb/lbspdisplay.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/tobj.h>

#include "mu_disc.h"
#include "mu_native.h"
#include <mu_commands.h>
#include <mu_css_skin_slots.h>
#include <mu_wire.gen.h>

int mu_online_abi_command(unsigned int command, const unsigned char* payload, unsigned int size,
                          unsigned char* response, unsigned int capacity, unsigned int* response_size);

enum {
    SUB_LIST = MUW_MOD_BROWSER_OP_SKIN_LIST,
    SUB_PICK = MUW_MOD_BROWSER_OP_SKIN_PICK,
    SUB_PICTURE = MUW_MOD_BROWSER_OP_SKIN_PICTURE,
    SUB_WORN_STOCK = MUW_MOD_BROWSER_OP_WORN_STOCK,
};
enum { FIGHTERS = 26, PORTS = 4 };

#define PORTRAIT_BYTES (136 * 188 * 4)
#define STOCK_BYTES (24 * 24 * 4)
#define PORTRAITS 8   /* four doors' worth and a few more, the least recently shown replaced */

static unsigned char reply[4096] __attribute__((aligned(32)));
static unsigned int reply_size;

static int ask(const unsigned char* payload, unsigned int n)
{
    reply_size = 0;
    return mu_online_abi_command(MU_CMD_MOD_BROWSER, payload, n, reply, sizeof reply, &reply_size) == 0 && reply_size > 0 &&
           reply[0] == 1;
}

/* ---- each fighter's slots, read once a screen ---- */

static struct {
    signed char known;                /* 0 not asked, 1 read, -1 none (or the host has none) */
    unsigned char count;
    unsigned int generation;
    unsigned char costume[MU_CSS_MAX_SKINS];
    unsigned char flags[MU_CSS_MAX_SKINS];  /* 1 a portrait, 2 a stock icon */
    char name[MU_CSS_MAX_SKINS][MU_CSS_SKIN_NAME];
} lists[FIGHTERS];
static unsigned char removed[FIGHTERS], have_removed[FIGHTERS];

unsigned int mu_css_project_removed(int ckind, int colors)
{
    const unsigned char payload[4] = { SUB_LIST, (unsigned char) ckind, 0, 0 };
    unsigned int all, mask;
    if (ckind < 0 || ckind >= FIGHTERS || colors <= 0 || colors > 8) return 0;
    if (!have_removed[ckind]) {
        const int ok = ask(payload, sizeof payload) && reply_size == MUW_PROJECT_COLOR_MASK_MAX_BYTES;
        muw_project_color_mask_cursor cursor = { reply, reply_size, 0, 0 };
        muw_project_color_mask_take_status(&cursor);
        removed[ckind] = ok ? muw_project_color_mask_take_mask(&cursor) : 0;
        have_removed[ckind] = 1;
        if (removed[ckind]) OSReport("project costumes: fighter %d hides retail mask %02x\n", ckind, removed[ckind]);
    }
    all = (1u << colors) - 1;
    mask = removed[ckind] & all;
    return mask == all ? mask & ~1u : mask;
}

static void read_list(int ckind)
{
    unsigned char payload[3] = { SUB_LIST, (unsigned char) ckind, 0 };
    unsigned int count = 0, first = 0, generation = 0;
    do {
        unsigned int bytes, page, stamp, i;
        payload[2] = (unsigned char) first;
        if (!ask(payload, first == 0 ? 2 : 3) || reply_size < MU_CSS_SKIN_LIST_HEAD) {
            if (first == 0) {
                lists[ckind].known = -1;
            }
            return;
        }
        stamp = (unsigned int) reply[2] << 24 | (unsigned int) reply[3] << 16 | (unsigned int) reply[4] << 8 | reply[5];
        if (first == 0) {
            count = reply[1];
            generation = stamp;
        } else if (count != reply[1] || generation != stamp) {
            return;  /* An install or removal changed the list. Read it again on the next ask. */
        }
        bytes = reply_size - MU_CSS_SKIN_LIST_HEAD;
        page = bytes / MU_CSS_SKIN_LIST_ENTRY;
        if (bytes % MU_CSS_SKIN_LIST_ENTRY != 0 || page > MU_CSS_SKIN_LIST_PAGE ||
            page > count - first || (page == 0 && first < count))
        {
            return;
        }
        for (i = 0; i < page; ++i) {
            const unsigned char* at = reply + MU_CSS_SKIN_LIST_HEAD + i * MU_CSS_SKIN_LIST_ENTRY;
            lists[ckind].costume[first + i] = at[0];
            lists[ckind].flags[first + i] = at[1];
            memcpy(lists[ckind].name[first + i], at + 2, MU_CSS_SKIN_NAME);
            lists[ckind].name[first + i][MU_CSS_SKIN_NAME - 1] = '\0';
        }
        first += page;
    } while (first < count);
    lists[ckind].generation = generation;
    lists[ckind].count = (unsigned char) count;
    lists[ckind].known = count > 0 ? 1 : -1;
    if (count > 0) {
        OSReport("costume slots: fighter %d has %u installed skin%s after its colours\n", ckind, count, count == 1 ? "" : "s");
    }
}

int mu_css_skins_count(int ckind)
{
    if (ckind < 0 || ckind >= FIGHTERS) {
        return 0;
    }
    if (lists[ckind].known == 0) {
        read_list(ckind);
    }
    return lists[ckind].known > 0 ? lists[ckind].count : 0;
}

int mu_css_skins_costume(int ckind, int index)
{
    if (index < 1 || index > mu_css_skins_count(ckind) || (lists[ckind].flags[index - 1] & MU_CSS_SKIN_REPLACEMENT)) {
        return -1;
    }
    return lists[ckind].costume[index - 1];
}

const char* mu_css_skins_name(int ckind, int index)
{
    if (index < 1 || index > mu_css_skins_count(ckind)) {
        return "";
    }
    return lists[ckind].name[index - 1];
}

/* Changes whenever the installed skins do (any fighter's): a door's pick from an earlier visit of the
 * screen is only kept while it is the same. */
unsigned int mu_css_skins_generation(int ckind)
{
    return mu_css_skins_count(ckind) > 0 ? lists[ckind].generation : 0;
}

unsigned int mu_css_skins_read_generation(int ckind)
{
    return ckind >= 0 && ckind < FIGHTERS && lists[ckind].known > 0 ? lists[ckind].generation : 0;
}

/* A stale answer invalidates the list. The next count reads it again. */
static void put_generation(unsigned char* out, int ckind)
{
    unsigned int generation = lists[ckind].generation;
    out[0] = (unsigned char) (generation >> 24);
    out[1] = (unsigned char) (generation >> 16);
    out[2] = (unsigned char) (generation >> 8);
    out[3] = (unsigned char) generation;
}

/* ---- the picks ---- */

int mu_css_skins_pick(int port, int ckind, int index, int flags)
{
    unsigned char payload[9] = {0};
    if (ckind < 0 || ckind >= FIGHTERS || index < 0 || index > MU_CSS_MAX_SKINS) {
        return 0;
    }
    payload[0] = SUB_PICK;
    payload[1] = (unsigned char) port;
    payload[2] = (unsigned char) ckind;
    payload[3] = (unsigned char) index;
    payload[4] = (unsigned char) flags;
    if (index != 0) {
        put_generation(payload + 5, ckind);
    }
    if (ask(payload, sizeof payload)) {
        return 1;
    }
    if (reply_size > 0 && reply[0] == 2) {
        lists[ckind].known = 0;
        return -1;
    }
    return 0;
}

void mu_css_skins_cancel_cycle(int port, int online)
{
    const unsigned char payload[] = { SUB_PICK, (unsigned char) port, (unsigned char) online };
    ask(payload, sizeof payload);
}

/* A single press can pass many refused skins. Send their order once and poll without waiting. */
int mu_css_skins_cycle(int port, int ckind, int team_color, int online,
                       const unsigned char* candidates, int count, int* selected)
{
    unsigned char payload[10 + MU_CSS_MAX_SKINS] = { SUB_PICK };
    *selected = 0;
    if (count <= 0 || count > MU_CSS_MAX_SKINS || ckind < 0 || ckind >= FIGHTERS) {
        return 0;
    }
    payload[1] = (unsigned char) port;
    payload[2] = (unsigned char) ckind;
    payload[3] = (unsigned char) (online ? team_color : -1);
    payload[4] = (unsigned char) online;
    put_generation(payload + 5, ckind);
    payload[9] = (unsigned char) count;
    memcpy(payload + 10, candidates, (unsigned int) count);
    if (ask(payload, (unsigned int) (10 + count)) && reply_size >= 2) {
        *selected = reply[1];
        return 1;
    }
    if (reply_size > 0 && reply[0] == 2) {
        lists[ckind].known = 0;
        return -1;
    }
    return reply_size > 0 && reply[0] == 3 ? 2 : 0;
}

/* ---- the portraits ---- */

static unsigned char portrait_pixels[PORTRAITS][PORTRAIT_BYTES] __attribute__((aligned(32)));
static struct {
    signed char ckind, have;         /* have: 1 here, -1 the host has none; ckind -1: a free entry */
    short index;                    /* 1..255 installed skins, -1 - color for a retail portrait */
    unsigned int used, generation;
} portrait_slot[PORTRAITS];
static unsigned int portrait_clock;

/* One picture from the host, in parts: `payload` asks for it from offset 0 (its last three bytes are
 * the offset), `size` bytes of a `width` x `height` RGBA8 texture. */
static int fetch(unsigned char* payload, unsigned int n, unsigned char* out, unsigned int size, unsigned int width,
                 unsigned int height)
{
    unsigned int at = 0;
    while (at < size) {
        unsigned int part;
        payload[n - 3] = (unsigned char) (at >> 16);
        payload[n - 2] = (unsigned char) (at >> 8);
        payload[n - 1] = (unsigned char) at;
        if (!ask(payload, n) || reply_size <= 8 || ((unsigned int) reply[1] << 8 | reply[2]) != width ||
            ((unsigned int) reply[3] << 8 | reply[4]) != height ||
            ((unsigned int) reply[5] << 16 | (unsigned int) reply[6] << 8 | reply[7]) != size)
        {
            return 0;
        }
        part = reply_size - 8;
        if (part > size - at) {
            return 0;
        }
        memcpy(out + at, reply + 8, part);
        at += part;
    }
    return 1;
}

static const void* read_portrait(int ckind, int index)
{
    unsigned char payload[11] = { SUB_PICTURE, (unsigned char) ckind };
    unsigned int generation = index > 0 ? lists[ckind].generation : 0;
    int i, pick = -1;
    ++portrait_clock;
    for (i = 0; i < PORTRAITS; i++) {
        if (portrait_slot[i].ckind == ckind && portrait_slot[i].index == index &&
            portrait_slot[i].generation == generation) {
            portrait_slot[i].used = portrait_clock;
            return portrait_slot[i].have > 0 ? portrait_pixels[i] : NULL;
        }
    }
    /* A free entry, else the one shown longest ago (the doors show at most four, every frame). */
    for (i = 0; i < PORTRAITS; i++) {
        if (portrait_slot[i].ckind < 0) {
            pick = i;
            break;
        }
        if (pick < 0 || portrait_slot[i].used < portrait_slot[pick].used) {
            pick = i;
        }
    }
    portrait_slot[pick].ckind = (signed char) ckind;
    portrait_slot[pick].index = (short) index;
    portrait_slot[pick].used = portrait_clock;
    portrait_slot[pick].generation = generation;
    payload[2] = (unsigned char) (index > 0 ? index : -1 - index);
    payload[3] = (unsigned char) (index > 0 ? 1 : 3);
    if (index > 0) {
        put_generation(payload + 4, ckind);
    }
    portrait_slot[pick].have = fetch(payload, sizeof payload, portrait_pixels[pick], PORTRAIT_BYTES, 136, 188) ? 1 : -1;
    if (portrait_slot[pick].have < 0 && index > 0) {
        const int status = reply_size > 0 ? reply[0] : 0;
        if (status == 3) {   /* the project picture is being prepared */
            portrait_slot[pick].ckind = -1;
            return NULL;
        }
        if (status == 2) {
            lists[ckind].known = 0;
        }
        OSReport("costume slots: fighter %d slot %d: no portrait from the host; the retail one shows\n", ckind, index);
    }
    return portrait_slot[pick].have > 0 ? portrait_pixels[pick] : NULL;
}

const void* mu_css_skins_portrait(int ckind, int index)
{
    if (index < 1 || index > mu_css_skins_count(ckind) || !(lists[ckind].flags[index - 1] & 1)) {
        return NULL;
    }
    return read_portrait(ckind, index);
}

const void* mu_css_project_portrait(int ckind, int color)
{
    int i, count = mu_css_skins_count(ckind);
    for (i = 0; i < count && (lists[ckind].flags[i] & MU_CSS_SKIN_REPLACEMENT); ++i)
        if (lists[ckind].costume[i] == color) return mu_css_skins_portrait(ckind, i + 1);
    return NULL;
}

const void* mu_css_sheik_portrait(int costume)
{
    return costume >= 0 && costume < 5 ? read_portrait(19, -1 - costume) : NULL;
}

/* A select screen is built: the slot lists are read again (the Mods menu may have installed or removed
 * skins since), the portraits likewise, and the host forgets every pick (the screen sends its
 * doors' picks again, so a port nobody picked a skin for, a CPU's included, wears its retail colour). */
void mu_css_skins_screen(void)
{
    unsigned char payload[2] = { SUB_PICK, 0xFF };
    int i;
    for (i = 0; i < FIGHTERS; i++) {
        lists[i].known = 0;
        have_removed[i] = 0;
    }
    for (i = 0; i < PORTRAITS; i++) {
        portrait_slot[i].ckind = -1;
        portrait_slot[i].have = 0;
    }
    ask(payload, 2);
}

/* ---- the stock icon each port's fighter wears (the HUD, the results) ---- */

/* The player's own skin's icon (its costume slot), or an opponent's skin's, which the host fetches from
 * SSBM Nucleus once that skin is ready and may still be getting when the match starts: the host then
 * answers 2, and the icon is asked for again every STOCK_RETRY asks (the HUD asks about once a frame
 * per port) until it is there or the host says there is none. Nothing waits; the retail icon shows
 * meanwhile. */
#define STOCK_RETRY 30

static unsigned char stock_pixels[PORTS][STOCK_BYTES] __attribute__((aligned(32)));
static signed char stock_have[PORTS];   /* 0 ask, 1 here, -1 none, -2 on its way */
static unsigned char stock_wait[PORTS]; /* asks since the host said "on its way" */

/* shim/mu_port_costume.c, as a port's fighter is created: what it wears may have changed. */
void mu_css_skins_port_created(int port)
{
    if (port >= 0 && port < PORTS) {
        stock_have[port] = 0;
    }
}

const void* mu_css_skins_worn_stock(int port)
{
    unsigned char payload[5];
    int waiting;
    if (port < 0 || port >= PORTS) {
        return NULL;
    }
    waiting = stock_have[port] == -2;
    if (waiting && ++stock_wait[port] < STOCK_RETRY) {
        return NULL;
    }
    if (waiting || stock_have[port] == 0) {
        payload[0] = SUB_WORN_STOCK;
        payload[1] = (unsigned char) port;
        if (fetch(payload, 5, stock_pixels[port], STOCK_BYTES, 24, 24)) {
            stock_have[port] = 1;
            OSReport("costume slots: port %d: its skin's own stock icon%s\n", port, waiting ? " (it came during the match)" : "");
        } else if (reply_size >= 1 && reply[0] == 2) {
            if (!waiting) {
                OSReport("costume slots: port %d: its skin's stock icon is on its way; the retail one meanwhile\n", port);
            }
            stock_have[port] = -2;
            stock_wait[port] = 0;
        } else {
            stock_have[port] = -1;
        }
    }
    return stock_have[port] > 0 ? stock_pixels[port] : NULL;
}

/* One texture shows the 24x24 picture: its image description is a copy of the one it had, kept in
 * `image`, with the picture's pixels. */
static void show_stock(HSD_TObj* tobj, HSD_ImageDesc* image, const void* pixels)
{
    if (tobj == NULL || tobj->imagedesc == NULL) {
        return;
    }
    if (tobj->imagedesc != image) {
        *image = *tobj->imagedesc;
    }
    image->width = 24;
    image->height = 24;
    image->format = GX_TF_RGBA8;
    image->mipmap = 0;
    DISC_SET(image->image_ptr, (void*) pixels);
    tobj->imagedesc = image;
}

/* ifstock.c fn_802F94E0, as `player`'s stock row is drawn: the row's seven icons (joints 1 to 7) show
 * the skin's own stock icon. The retail animation picks its own image again whenever it runs, so the
 * picture is put back at every draw (as mexft/common/mu_ak_hud.c does for an installed fighter). */
void mu_css_skins_hud_stock(HSD_JObj* root, int player)
{
    static HSD_ImageDesc image[PORTS];
    const void* pixels;
    int i;
    if (root == NULL || player < 0 || player >= PORTS || (pixels = mu_css_skins_worn_stock(player)) == NULL) {
        return;
    }
    for (i = 0; i < 7; i++) {
        HSD_JObj* icon = NULL;
        lb_80011E24(root, &icon, i + 1, -1);
        if (icon == NULL || (icon->flags & (JOBJ_PTCL | JOBJ_SPLINE)) || icon->u.dobj == NULL || icon->u.dobj->mobj == NULL) {
            continue;
        }
        show_stock(icon->u.dobj->mobj->tobj, &image[player], pixels);
    }
}

/* The stock icon textures of `j` and the joints under it (not its siblings): a texture the size of
 * a stock icon, its animation taken off so nothing puts the retail picture back. */
static int results_walk(HSD_JObj* j, int depth, HSD_ImageDesc* image, const void* pixels)
{
    int changed = 0;
    HSD_JObj* child;
    if (j == NULL || depth > 8) {
        return 0;
    }
    if (!(j->flags & (JOBJ_PTCL | JOBJ_SPLINE))) {
        HSD_DObj* dobj;
        for (dobj = j->u.dobj; dobj != NULL; dobj = dobj->next) {
            HSD_TObj* tobj = dobj->mobj != NULL ? dobj->mobj->tobj : NULL;
            if (tobj != NULL && tobj->imagedesc != NULL &&
                ((tobj->imagedesc->width == 24 && tobj->imagedesc->height == 24) || tobj->imagedesc == image))
            {
                HSD_TObjRemoveAnim(tobj);
                show_stock(tobj, image, pixels);
                changed++;
            }
        }
    }
    for (child = j->child; child != NULL; child = child->next) {
        changed += results_walk(child, depth + 1, image, pixels);
    }
    return changed;
}

/* gmresultplayer.c, once a panel's stock icon (`jobj`, the panel's joint 7) has its frame: the
 * panel of `port` shows the skin's own stock icon. */
void mu_css_skins_results_stock(HSD_JObj* jobj, int port)
{
    static HSD_ImageDesc image[PORTS];
    const void* pixels;
    int changed;
    if (jobj == NULL || port < 0 || port >= PORTS) return;
#ifdef MU_FIGHTER_PLUGINS
    extern const void* mu_ak_results_icon(int);
    pixels = mu_ak_results_icon(port);
    if (!pixels)
#endif
        pixels = mu_css_skins_worn_stock(port);
    if (!pixels) return;
    changed = results_walk(jobj, 0, &image[port], pixels);
    OSReport("costume slots: results panel %d shows its skin's stock icon (%d texture%s)\n", port, changed,
             changed == 1 ? "" : "s");
}
