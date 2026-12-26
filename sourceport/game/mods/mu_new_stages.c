/* New Stages on stage select (port/mods/new_stages.h and MU_CMD_STAGE_SELECT_EXTENSION).
 *
 * An installed new stage is a stage file made over a retail stage (its base). The stage select shows
 * the installed ones on the pages after the retail page; picking one starts a match on its base, and
 * the host serves the new stage's file for that match (and its Sudden Death). This file keeps the
 * visit's list, puts each one's picture on its icon (64x56 RGBA8 from the host, the post's picture),
 * writes its name where the retail screen shows a stage's name, and asks the host to confirm a pick.
 * Direct and Teams list installed stages from the lobby, including locked ones.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <string.h>

#include <dolphin/dvd.h>
#include <dolphin/os.h>
#include <melee/lb/lbfile.h>
#include <sysdolphin/baselib/archive.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/gobjobject.h>
#include <sysdolphin/baselib/gobjproc.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/random.h>
#include <sysdolphin/baselib/sislib.h>
#include <sysdolphin/baselib/tobj.h>

#include "mu_disc.h"
#include "mu_stage_select_extension.h"

int mu_slippi_on_online_sss(void);
#include <mu_commands.h>
#include <mu_stage_select_wire.gen.h>

int mu_online_abi_command(unsigned int command, const unsigned char* payload, unsigned int size,
                          unsigned char* response, unsigned int capacity, unsigned int* response_size);
enum { MAX = MUW_STAGE_SELECT_STATUS_RX_ENTRIES_COUNT, NAME = MUW_STAGE_SELECT_LIST_RX_ROWS_NAME_BYTES, SLOTS = 29,
       MAX_PAGES = 1 + (MAX + SLOTS - 1) / SLOTS, PAGE_REVEAL = 10 };
enum { AVAILABLE, CHECKING, COPY_NEEDED, UNSUPPORTED, SEAT_LEFT, FILE_UNAVAILABLE };
#define ICON_W 64
#define ICON_H 56
#define ICON_BYTES (ICON_W * ICON_H * 4)
#define FONT 4   /* a SIS slot the stage select leaves free */

static unsigned char reply[4096] __attribute__((aligned(32)));
static unsigned int reply_size;

static int ask(const unsigned char* payload, unsigned int n)
{
    reply_size = 0;
    return mu_online_abi_command(MU_CMD_STAGE_SELECT_EXTENSION, payload, n, reply, sizeof reply, &reply_size) == 0 &&
           reply_size >= MUW_STAGE_SELECT_RX_SIZE && muw_stage_select_rx_ok(reply) == 1;
}

/* ---- this visit's list ---- */

static struct {
    int count;
    int random;   /* Random may draw them */
    struct {
        unsigned char host;    /* the host's index */
        signed char icon;      /* 0 not asked, 1 here, -1 none (a plain tile shows) */
        unsigned char stkind;  /* the base's stage kind */
        unsigned char status;
        char name[NAME];
    } stage[MAX];
} ns;
static unsigned char icon_pixels[MAX][ICON_BYTES] __attribute__((aligned(32)));

static void text_reset(void);
static void dress_reset(void);
static void pager_reset(void);

/* Take a fresh list on each visit. The host gates the lobby and offline modes individually. */
static int enter(void)
{
    unsigned char payload[MUW_STAGE_SELECT_PICK_TX_SIZE];
    unsigned char list[MUW_STAGE_SELECT_LIST_TX_SIZE];
    int total, i;
    muw_stage_select_list_tx_set_op(list, MUW_STAGE_SELECT_OP_LIST);
    muw_stage_select_list_tx_set_online(list, mu_slippi_on_online_sss() != 0);
    muw_stage_select_list_tx_set_first(list, 0);
    ns.count = 0;
    ns.random = 0;
    text_reset();
    dress_reset();
    pager_reset();
    muw_stage_select_pick_tx_set_op(payload, MUW_STAGE_SELECT_OP_PICK);
    muw_stage_select_pick_tx_set_index(payload, 0xFF);
    ask(payload, sizeof payload);
    if (!ask(list, sizeof list) || reply_size < MUW_STAGE_SELECT_LIST_RX_MIN_SIZE) {
        return 0;
    }
    ns.random = muw_stage_select_list_rx_random(reply) != 0;
    total = muw_stage_select_list_rx_total(reply);
    if (total > MAX) total = MAX;
    for (i = 0; i < total; i++) {
        const int offset = i % MUW_STAGE_SELECT_LIST_RX_ROWS_COUNT;
        if (i && !offset) {
            muw_stage_select_list_tx_set_first(list, i);
            if (!ask(list, sizeof list) || reply_size < MUW_STAGE_SELECT_LIST_RX_MIN_SIZE ||
                muw_stage_select_list_rx_total(reply) != total) {
                break;
            }
        }
        if (MUW_STAGE_SELECT_LIST_RX_MIN_SIZE + (unsigned int) (offset + 1) * MUW_STAGE_SELECT_LIST_RX_ROWS_STRIDE > reply_size) {
            break;
        }
        ns.stage[i].stkind = muw_stage_select_list_rx_rows_stage_kind(reply, offset);
        ns.stage[i].status = muw_stage_select_list_rx_rows_status(reply, offset);
        memcpy(ns.stage[i].name, muw_stage_select_list_rx_rows_name(reply, offset), NAME);
        ns.stage[i].name[NAME - 1] = '\0';
        ns.stage[i].host = (unsigned char) i;
        ns.stage[i].icon = 0;
    }
    ns.count = i;
    if (i > 0) {
        OSReport("new stages: the stage select shows %d new stage%s on %d page%s (Random %s them)\n", i,
                 i == 1 ? "" : "s", (i + SLOTS - 1) / SLOTS, i > SLOTS ? "s" : "",
                 ns.random ? "may draw" : "skips");
    }
    return i;
}

/* ---- the icons ---- */

/* One picture from the host, in parts (as mu_css_skins.c fetch). */
static int fetch_icon(int index)
{
    unsigned char payload[MUW_STAGE_SELECT_ICON_TX_SIZE];
    unsigned int at = 0;
    muw_stage_select_icon_tx_set_op(payload, MUW_STAGE_SELECT_OP_ICON);
    muw_stage_select_icon_tx_set_index(payload, ns.stage[index].host);
    while (at < ICON_BYTES) {
        unsigned int part;
        muw_stage_select_icon_tx_set_offset(payload, at);
        if (!ask(payload, sizeof payload) || reply_size <= MUW_STAGE_SELECT_ICON_RX_SIZE ||
            muw_stage_select_icon_rx_width(reply) != ICON_W || muw_stage_select_icon_rx_height(reply) != ICON_H ||
            muw_stage_select_icon_rx_bytes(reply) != ICON_BYTES)
        {
            return 0;
        }
        part = reply_size - MUW_STAGE_SELECT_ICON_RX_SIZE;
        if (part > ICON_BYTES - at) {
            return 0;
        }
        memcpy(icon_pixels[index] + at, reply + MUW_STAGE_SELECT_ICON_RX_SIZE, part);
        at += part;
    }
    return 1;
}

/* A grey tile (GX RGBA8: per 4x4 block, 32 bytes of AR then 32 of GB) for a picture the host has not. */
static void plain_icon(int index)
{
    unsigned char* px = icon_pixels[index];
    int block;
    for (block = 0; block < ICON_BYTES / 64; block++) {
        memset(px + block * 64, 0, 32);
        memset(px + block * 64 + 32, 0x50, 32);
        {
            int i;
            for (i = 0; i < 16; i++) {
                px[block * 64 + i * 2] = 0xFF;          /* A */
                px[block * 64 + i * 2 + 1] = 0x50;      /* R */
            }
        }
    }
}

static const void* icon_of(int index)
{
    if (ns.stage[index].icon == 0) {
        ns.stage[index].icon = fetch_icon(index) ? 1 : -1;
        if (ns.stage[index].icon < 0) {
            OSReport("new stages: %s: no picture from the host; a plain tile shows\n", ns.stage[index].name);
            plain_icon(index);
        }
        if (ns.stage[index].status != AVAILABLE) {
            unsigned char* px = icon_pixels[index];
            int block, i;
            for (block = 0; block < ICON_BYTES; block += 64) {
                for (i = 0; i < 32; i += 2) {
                    const unsigned char gray = (px[block+i+1] + px[block+i+32] + px[block+i+33]) / 6;
                    px[block+i+1] = px[block+i+32] = px[block+i+33] = gray;
                }
            }
        }
    }
    return icon_pixels[index];
}

/* Per page slot, the textures that show the stage's picture (an icon's animated textures, their
 * animation taken off once so nothing puts a retail picture back) and the image description each
 * now uses. */
static struct {
    HSD_JObj* icon;
    int count;
    HSD_TObj* tobj[2];
    HSD_ImageDesc image[2];
} dressed[SLOTS];

/* A new visit's icons are new models (one may sit where an old one was). */
static void dress_reset(void)
{
    memset(dressed, 0, sizeof dressed);
}

static void find_pictures(HSD_JObj* j, int depth, int slot)
{
    HSD_JObj* child;
    if (j == NULL || depth > 6) {
        return;
    }
    if (!(j->flags & (JOBJ_PTCL | JOBJ_SPLINE))) {
        HSD_DObj* dobj;
        for (dobj = j->u.dobj; dobj != NULL; dobj = dobj->next) {
            HSD_TObj* tobj;
            for (tobj = dobj->mobj != NULL ? dobj->mobj->tobj : NULL; tobj != NULL; tobj = tobj->next) {
                if (tobj->aobj != NULL && tobj->imagedesc != NULL && dressed[slot].count < 2) {
                    const int k = dressed[slot].count++;
                    if (slot == 0 && k == 0) {
                        OSReport("new stages: an icon's picture is %dx%d, format %d\n", tobj->imagedesc->width,
                                 tobj->imagedesc->height, (int) tobj->imagedesc->format);
                    }
                    HSD_TObjRemoveAnim(tobj);
                    dressed[slot].image[k] = *tobj->imagedesc;
                    dressed[slot].image[k].width = ICON_W;
                    dressed[slot].image[k].height = ICON_H;
                    dressed[slot].image[k].format = GX_TF_RGBA8;
                    dressed[slot].image[k].mipmap = 0;
                    dressed[slot].image[k].minLOD = 0.0F;
                    dressed[slot].image[k].maxLOD = 0.0F;
                    dressed[slot].tobj[k] = tobj;
                    tobj->imagedesc = &dressed[slot].image[k];
                }
            }
        }
    }
    for (child = j->child; child != NULL; child = child->next) {
        find_pictures(child, depth + 1, slot);
    }
}

/* The icon at page slot `slot` (a stacked icon, mnstagesel.c) shows new stage `index`'s picture. */
static void dress(HSD_JObj* icon, int slot, int index)
{
    const void* pixels;
    int k;
    if (icon == NULL || slot < 0 || slot >= SLOTS || index < 0 || index >= ns.count) {
        return;
    }
    if (dressed[slot].icon != icon) {
        dressed[slot].icon = icon;
        dressed[slot].count = 0;
        find_pictures(icon, 0, slot);
        if (dressed[slot].count == 0) {
            OSReport("new stages: icon slot %d has no picture texture\n", slot);
        }
    }
    pixels = icon_of(index);
    for (k = 0; k < dressed[slot].count; k++) {
        DISC_SET(dressed[slot].image[k].image_ptr, (void*) pixels);
        dressed[slot].tobj[k]->imagedesc = &dressed[slot].image[k];
    }
}

/* ---- the name and page controls ---- */

static struct {
    int canvas;            /* -1 none yet */
    HSD_Text* name;        /* the shown stage's base and name */
    int name_shown;        /* the index the name shows, -1 none */
} tx;

static void text_reset(void)
{
    /* The last visit's texts went with its scene (the SIS pool is new at every scene). */
    tx.canvas = -1;
    tx.name = NULL;
    tx.name_shown = -1;
}

static void encode(char* out, int capacity, const char* ascii)
{
    int n = 0;
    for (; *ascii != '\0' && n < capacity - 3; ascii++) {
        unsigned int code = 0;
        switch (*ascii) {
        case '%': code = 0x93; break;
        case '/': code = 0x5e; break;
        case '(': code = 0x69; break;
        case ')': code = 0x6a; break;
        case '>': code = 0x84; break;
        case '<': code = 0x83; break;
        case '+': code = 0x7b; break;
        case '!': code = 0x49; break;
        case '?': code = 0x48; break;
        case ':': code = 0x46; break;
        case '-': code = 0x7c; break;
        case '.': code = 0x44; break;
        case '_': code = 0x51; break;
        case ',': code = 0x43; break;
        case '\'': code = 0x66; break;
        case '&': code = 0x95; break;
        case '#': code = 0x94; break;
        case '"': code = 0x68; break;
        case '[': code = 0x6d; break;
        case ']': code = 0x6e; break;
        case '=': code = 0x81; break;
        case '*': code = 0x96; break;
        }
        if (code != 0) {
            out[n++] = (char) 0x81;
            out[n++] = (char) code;
        } else if ((*ascii >= '0' && *ascii <= '9') || (*ascii >= 'A' && *ascii <= 'Z') ||
                   (*ascii >= 'a' && *ascii <= 'z') || *ascii == ' ')
        {
            out[n++] = *ascii;
        } else {
            out[n++] = ' ';
        }
    }
    out[n] = '\0';
}

static int canvas(void)
{
    if (tx.canvas >= 0) {
        return 1;
    }
    if (HSD_SisLib_804D1124[FONT] == NULL) {
        HSD_SisLib_803A62A0(FONT, "SdMenu.usd", "SIS_MenuData");
    }
    if (HSD_SisLib_804D1124[FONT] == NULL) {
        return 0;
    }
    /* Its own camera: the 640x480 screen, drawn over the select screen. */
    tx.canvas = HSD_SisLib_803A611C(FONT, NULL, 9, 0x14, 0, 0xF, 0, 0x13);
    return tx.canvas >= 0;
}

static HSD_Text* new_text(float size)
{
    HSD_Text* t = HSD_SisLib_803A6754(FONT, tx.canvas);
    if (t != NULL) {
        t->pos_x = 0.0F;
        t->pos_y = 0.0F;
        t->pos_z = 0.0F;
        t->font_size.x = t->font_size.y = size;
        t->default_kerning = 1;
        t->default_alignment = 0;
    }
    return t;
}

/* A line at (x, y) on the 640x480 screen, scaled `scale` times the text's size, with a dark shadow. */
static void line(HSD_Text* t, float x, float y, float scale, const GXColor* color, const char* ascii)
{
    static const GXColor shadow = { 0, 0, 0, 200 };
    const float size = t->font_size.x;
    char encoded[96];
    GXColor c;
    int id;
    encode(encoded, sizeof encoded, ascii);
    c = shadow;
    id = HSD_SisLib_803A6B98(t, (x + 2.0F) / size, (y + 2.0F) / size, "%s", encoded);
    HSD_SisLib_803A7548(t, id, scale, scale);
    HSD_SisLib_803A74F0(t, id, &c);
    c = *color;
    id = HSD_SisLib_803A6B98(t, x / size, y / size, "%s", encoded);
    HSD_SisLib_803A7548(t, id, scale, scale);
    HSD_SisLib_803A74F0(t, id, &c);
}

/* Akaneia's SSS decoration centers and bubble pitch, in the select camera's world units. */
static const float pager_x = 11.75F;
static const float pager_label_y = -15.81F;
static const float pager_bubble_y = -14.41F;
static const float pager_bubble_step = 2.0F * 2.9760742F * 0.3F * 69.0F / 156.0F;

static struct {
    HSD_JObj* label;
    HSD_DObj* stock_title;
    HSD_MObj* prompt;
    HSD_JObj* bubbles[MAX_PAGES];
    HSD_ImageDesc* labels[2];
    HSD_ImageDesc* marks[2];
    int tried, page, pages, reveal;
} pager;

static void pager_reset(void)
{
    /* Scene teardown freed the joints and the process. */
    memset(&pager, 0, sizeof pager);
}

static void pager_reveal(HSD_GObj* gobj)
{
    (void) gobj;
    /* The Slippi title crossfades to ALT STAGE on Stadium. Follow its existing fade. */
    if (pager.stock_title != NULL) {
        pager.prompt->mat->alpha = pager.stock_title->mobj->mat->alpha;
    }
    if (pager.reveal < PAGE_REVEAL) {
        HSD_JObjSetScaleX(pager.label, ++pager.reveal / (float) PAGE_REVEAL);
    }
}

static HSD_DObj* stock_stage_title(void)
{
    HSD_GObj* gobj;
    for (gobj = HSD_GObjGXLinkHead[4]; gobj != NULL; gobj = gobj->next_gx) {
        HSD_JObj* border = gobj->hsd_obj;
        HSD_DObj* title;
        HSD_TObj* texture;
        /* The border precedes the icon layout at priority 0x82 in stage select. */
        if (gobj->render_priority != 0x82 || gobj->render_cb != HSD_GObj_JObjCallback || border == NULL) {
            continue;
        }
        if (mu_slippi_menus_enabled()) {
            HSD_JObj* text = border->child != NULL ? border->child->next : NULL;
            title = text != NULL ? text->u.dobj : NULL;
        } else {
            title = border->u.dobj != NULL ? border->u.dobj->next : NULL;
        }
        texture = title != NULL && title->mobj != NULL ? title->mobj->tobj : NULL;
        if (texture != NULL && texture->imagedesc != NULL &&
            texture->imagedesc->width == 232 && texture->imagedesc->height == 16) {
            return title;
        }
    }
    return NULL;
}

static int load_pager(int pages)
{
    static unsigned char bytes[0x10000] __attribute__((aligned(32)));
    static const char path[] = "MuStagePages.dat";
    HSD_Archive archive;
    HSD_Joint *label, *bubble, *banner;
    HSD_GObj* gobj;
    HSD_JObj* root;
    HSD_JObj* prompt;
    Vec3 position = { pager_x, pager_label_y, 0.0F };
    const int entry = DVDConvertPathToEntrynum(path);
    const size_t size = entry < 0 ? 0 : lbFile_8001634C(entry);
    int i;

    pager.tried = 1;
    if (size > sizeof bytes || !lbFile_ReadRange(path, 0, bytes, size) ||
        HSD_ArchiveParse(&archive, bytes, size) != 0) {
        return 0;
    }
    label = HSD_ArchiveGetPublicAddress(&archive, "page_label");
    bubble = HSD_ArchiveGetPublicAddress(&archive, "page_bubble");
    banner = HSD_ArchiveGetPublicAddress(&archive, "page_prompt");
    pager.labels[0] = HSD_ArchiveGetPublicAddress(&archive, "melee");
    pager.labels[1] = HSD_ArchiveGetPublicAddress(&archive, "bonus");
    pager.marks[0] = HSD_ArchiveGetPublicAddress(&archive, "hollow");
    pager.marks[1] = HSD_ArchiveGetPublicAddress(&archive, "filled");
    if (!label || !bubble || !banner || !pager.labels[0] || !pager.labels[1] || !pager.marks[0] || !pager.marks[1]) {
        return 0;
    }

    root = HSD_JObjAlloc();
    prompt = HSD_JObjLoadJoint(banner);
    HSD_JObjAddChild(root, prompt);
    /* Center of the ACE menu-border banner quad in MnSlMap.usd. */
    HSD_JObjSetTranslate(prompt, &(Vec3) { 11.601695F, -16.565315F, 0.0F });
    pager.prompt = prompt->u.dobj->mobj;
    pager.stock_title = stock_stage_title();
    HSD_DObjSetFlags(pager.stock_title, DOBJ_HIDDEN);
    pager.label = HSD_JObjLoadJoint(label);
    HSD_JObjAddChild(root, pager.label);
    HSD_JObjSetTranslate(pager.label, &position);
    position.y = pager_bubble_y;
    for (i = 0; i < pages; i++) {
        position.x = pager_x + (i - (pages - 1) * 0.5F) * pager_bubble_step;
        pager.bubbles[i] = HSD_JObjLoadJoint(bubble);
        HSD_JObjAddChild(root, pager.bubbles[i]);
        HSD_JObjSetTranslate(pager.bubbles[i], &position);
    }
    gobj = GObj_Create(4, 5, 0x80);
    HSD_GObjObject_80390A70(gobj, HSD_GObj_JObjKind, root);
    GObj_SetupGXLink(gobj, HSD_GObj_JObjCallback, 4, 0x88);
    HSD_GObj_SetupProc(gobj, pager_reveal, 2);
    OSReport("new stages: loaded pager models and five textures from %s (%u bytes)\n", path, (unsigned) size);
    return 1;
}

static void show_pager(int page, int pages)
{
    int i;
    if (!pager.tried && !load_pager(pages)) {
        return;
    }
    if (pager.label == NULL || (pager.pages == pages && pager.page == page)) {
        return;
    }
    pager.page = page;
    pager.pages = pages;
    pager.reveal = 0;
    HSD_JObjSetScaleX(pager.label, 0.0F);
    pager.label->u.dobj->mobj->tobj->imagedesc = pager.labels[page != 0];
    for (i = 0; i < pages; i++) {
        pager.bubbles[i]->u.dobj->mobj->tobj->imagedesc = pager.marks[i == page];
    }
}

/* The retail select scene supplies both the visible page and the hovered slot. */
static void show(int index, int page, int pages)
{
    static const GXColor white = { 255, 255, 255, 255 }, soft = { 200, 214, 236, 255 };
    if (ns.count <= 0 || pages <= 1 || pages > MAX_PAGES) {
        return;
    }
    show_pager(page, pages);
    if (!canvas()) {
        return;
    }
    if (index >= ns.count) {
        index = -1;
    }
    if (index != tx.name_shown) {
        tx.name_shown = index;
        if (tx.name != NULL) {
            HSD_SisLib_803A5CC4(tx.name);
            tx.name = NULL;
        }
        if (index == -2 && (tx.name = new_text(0.6F)) != NULL) {
            line(tx.name, 56.0F, 340.0F, 0.9F, &soft,
                 ns.random ? "New stages in Random: On   X: Toggle"
                           : "New stages in Random: Off   X: Toggle");
        } else if (index >= 0 && (tx.name = new_text(0.6F)) != NULL) {
            const int len = (int) strlen(ns.stage[index].name);
            const float big = len <= 14 ? 1.7F : len <= 20 ? 1.35F : len <= 28 ? 1.05F : 0.85F;
            line(tx.name, 56.0F, 316.0F, big, &white, ns.stage[index].name);
            switch (ns.stage[index].status) {
            case CHECKING:
                line(tx.name, 56.0F, 340.0F, 0.9F, &soft, "Checking installed stages.");
                break;
            case COPY_NEEDED:
                line(tx.name, 56.0F, 340.0F, 0.9F, &soft, "Everyone needs the same stage file.");
                break;
            case UNSUPPORTED:
                line(tx.name, 56.0F, 340.0F, 0.9F, &soft, "A player cannot use new stages.");
                break;
            case SEAT_LEFT:
                line(tx.name, 56.0F, 340.0F, 0.9F, &soft, "A player left the lobby.");
                break;
            case FILE_UNAVAILABLE:
                line(tx.name, 56.0F, 340.0F, 0.9F, &soft, "This stage file is no longer available.");
                break;
            }
        }
    }
}

static int toggle_random(void)
{
    unsigned char payload[MUW_STAGE_SELECT_RANDOM_TX_SIZE];
    muw_stage_select_random_tx_set_op(payload, MUW_STAGE_SELECT_OP_RANDOM);
    muw_stage_select_random_tx_set_enabled(payload, ns.random == 0);
    if (!ask(payload, sizeof payload) || reply_size != MUW_STAGE_SELECT_RANDOM_RX_SIZE) return 0;
    ns.random = muw_stage_select_random_rx_enabled(reply) != 0;
    tx.name_shown = -1;   /* redraw the Random hint */
    return 1;
}

/* ---- the pick, Random ---- */

/* New stage `index` is picked: the host serves it in the next match. Its base's stage kind, or -1
 * (the host refused: the error sound plays). */
static int online_token(void)
{
    /* Only read immediately after a successful pick. */
    return muw_stage_select_pick_rx_token(reply);
}

static int pick(int index)
{
    unsigned char payload[MUW_STAGE_SELECT_PICK_TX_SIZE];
    if (index < 0 || index >= ns.count) {
        return -1;
    }
    muw_stage_select_pick_tx_set_op(payload, MUW_STAGE_SELECT_OP_PICK);
    muw_stage_select_pick_tx_set_index(payload, ns.stage[index].host);
    if (!ask(payload, sizeof payload) || reply_size != MUW_STAGE_SELECT_PICK_RX_SIZE) {
        const unsigned int status = reply_size == MUW_STAGE_SELECT_PICK_REFUSED_RX_SIZE
            ? muw_stage_select_pick_refused_rx_status(reply) : FILE_UNAVAILABLE;
        if (ns.stage[index].status == AVAILABLE) ns.stage[index].icon = 0;
        ns.stage[index].status = status <= FILE_UNAVAILABLE ? status : FILE_UNAVAILABLE;
        tx.name_shown = -1;
        OSReport("new stages: the host refused %s\n", ns.stage[index].name);
        return -1;
    }
    OSReport("new stages: %s picked; stage kind %d, online token %d\n", ns.stage[index].name,
             (int) ns.stage[index].stkind, online_token());
    return ns.stage[index].stkind;
}

/* Random, with `retail` retail stages it may draw: a new stage's index when the setting lets Random
 * draw them and the draw lands on one (each stage, new or retail, as likely), else -1. */
static int pick_random(int retail)
{
    const unsigned char op = MUW_STAGE_SELECT_OP_STATUS;
    int i, count = 0, r;
    if (!ns.random || ns.count <= 0 || retail < 0) {
        return -1;
    }
    if (!ask(&op, MUW_STAGE_SELECT_STATUS_TX_SIZE) ||
        reply_size < MUW_STAGE_SELECT_STATUS_RX_MIN_SIZE + (unsigned int) ns.count) return -1;
    for (i = 0; i < ns.count; ++i) count += muw_stage_select_status_rx_entries(reply, i) == AVAILABLE;
    if (!count) return -1;
    r = HSD_Randi(retail + count);
    for (i = 0; i < ns.count; ++i) {
        if (muw_stage_select_status_rx_entries(reply, i) == AVAILABLE && r-- == 0) return i;
    }
    return -1;
}

const MuStageSelectExtension mu_stage_select_extension_optional = {
    .enter = enter,
    .dress = dress,
    .show = show,
    .pick = pick,
    .random = pick_random,
    .online_token = online_token,
    .toggle_random = toggle_random,
};
