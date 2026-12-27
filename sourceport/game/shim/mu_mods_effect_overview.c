/* Particles gallery. The host owns the viewport, picker and saved choices.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <mu_effect_grid.h>
#include <string.h>
#include <dolphin/gx.h>
#include <melee/lb/lbaudio_ax.h>
#include <sysdolphin/baselib/controller.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/sislib.h>
#include <mu_mods_gallery.h>
#include "mu_mods_categories.h"
#include "mu_mods_gallery_internal.h"

static FxGrid page;
static HSD_Text* title;
static int title_tick, title_start;

/* A long post name stays readable in the single title line. Cycle at word
 * boundaries without resetting the animation or moving the selected row. */
static const char* next_title(void)
{
    static char part[57];
    const char* text = page.title + title_start;
    int n = 0, words = 1, space = 0;
    while (text[n] && n < (int)sizeof(part) - 1) {
        if (text[n] == ' ') {
            space = n;
            if (++words > FX_TITLE_WORDS) break;
        }
        ++n;
    }
    if (text[n] && text[n] != ' ' && space) n = space;
    memcpy(part, text, n);
    part[n] = 0;
    title_start = text[n] ? title_start + n + (text[n] == ' ') : 0;
    return part;
}
static const char* ports[] = {"P1", "P2", "P3", "P4", "Online"};
static const unsigned colors[] = {0xff706d, 0x79baff, 0xffdd50, 0x68e488, 0x51f1ef};
enum { WHITE = 0xffffff, YELLOW = 0xffd447, INK = 0x101733 };

int mu_fx_grid_active(void)
{
    return mu_mods_categories[mu_mods_category] == &mu_mods_category_effects &&
           (!strcmp(mu_mods_head.title, "grid") || !strcmp(mu_mods_head.title, "browse-grid"));
}

int mu_fx_grid_beam(void) { return mu_fx_grid_active() && page.beam; }

void mu_fx_grid_load(void)
{
    unsigned char ask[] = {SUB_PICTURE, 0, FX_GRID_PICTURE};
    unsigned got;
    title = NULL;
    title_tick = title_start = 0;
    memset(&page, 0, sizeof page);
    if (mu_mods_ask(ask, sizeof ask, mu_mods_reply, sizeof mu_mods_reply, &got) && got == sizeof page)
        memcpy(&page, mu_mods_reply, sizeof page);
    mu_mods_manage = !strcmp(mu_mods_head.title, "grid");
}

int mu_fx_grid_input(unsigned trigger, int l, int r)
{
    int action = trigger & HSD_PAD_B ? FX_CANCEL :
                 trigger & (HSD_PAD_A | HSD_PAD_START) ? FX_CHOOSE :
                 trigger & HSD_PAD_X ? FX_MANAGE : trigger & HSD_PAD_Z ? FX_RESET :
                 l ? FX_PREV : r ? FX_NEXT :
                 trigger & HSD_PAD_DPADLEFT ? FX_LEFT : trigger & HSD_PAD_DPADRIGHT ? FX_RIGHT :
                 trigger & HSD_PAD_DPADUP ? FX_UP : trigger & HSD_PAD_DPADDOWN ? FX_DOWN : -1;
    mu_mods_paint_tick(0);
    if (action < 0) {
        Head h;
        if (title && ++title_tick == 150) {
            HSD_SisLib_803A70A0(title, 0, "%s", next_title());
            title_tick = 0;
        }
        if (++mu_mods_list_tick < LIST_POLL) return MU_MODS_SWALLOW;
        mu_mods_list_tick = 0;
        if (!mu_mods_poll_head(&h) || h.generation == mu_mods_head.generation) return MU_MODS_SWALLOW;
    } else {
        if (!mu_mods_host_change_row(CHANGE_PICK_FIGHTER, action)) {
            if (action != FX_CANCEL) return MU_MODS_SWALLOW;
            mu_mods_paint_tick(1);
            return MU_MODS_LEAVE;
        }
        if (action != FX_CANCEL) lbAudioAx_80024030(1);
        if (action == FX_MANAGE) mu_mods_manage = 1;
        if (action == FX_CHOOSE && page.more)
            mu_mods_manage = 0;
    }
    mu_mods_paint_tick(1);
    return mu_mods_changed();
}

const char* mu_fx_grid_bar(void)
{
    if (page.empty) return "LR Fighter    A Select    X Manage";
    if (page.editing) return "Left Right    A Choose    B Cancel";
    return "LR Fighter    A Change    Z Reset    X Manage";
}

static unsigned rgb(const FxCell* cell)
{
    return (cell->rgb[0] << 16) | (cell->rgb[1] << 8) | cell->rgb[2];
}

/* The Gallery's first SIS row draws the cell backgrounds before any names.
 * Coordinates are in list units from the fighter heading, 1.5 per row. */
static float left, top, depth;
static float step(void) { return 16.5f / FX_COLUMNS; }
static float cell(int p) { return 5.1f + step() * p; }

static GXColor ink(unsigned c) { return (GXColor){c >> 16, c >> 8, c, 255}; }

static void vertex(float x, float y, unsigned color)
{
    GXPosition3f32(left + x, -top - y, depth);
    GXColor4u8(color >> 16, color >> 8, color, 255);
}

static void box(float x, float y, float w, float h, unsigned a, unsigned b)
{
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    vertex(x, y, a); vertex(x+w, y, a);
    vertex(x+w, y+h, b); vertex(x, y+h, b);
    GXEnd();
}

static void oval(float x, float y, float w, float h, unsigned color)
{
    GXBegin(GX_TRIANGLESTRIP, GX_VTXFMT0, 18);
    for (int i = -4; i <= 4; ++i) {
        float r = h * __builtin_sqrtf(1 - i*i / 16.f);
        vertex(x + w*i/4, y-r, color);
        vertex(x + w*i/4, y+r, color);
    }
    GXEnd();
}

static void marker(float x, float y, int send)
{
    unsigned c = send ? 0xbaffdd : 0xff987d;
    if (send) {
        box(x-.46f,y-.05f,.36f,.1f,c,c);
        GXBegin(GX_TRIANGLES, GX_VTXFMT0, 3);
        vertex(x-.18f,y-.19f,c); vertex(x+.06f,y,c); vertex(x-.18f,y+.19f,c);
        GXEnd();
        oval(x+.25f,y-.16f,.13f,.13f,c);
        oval(x+.25f,y+.16f,.21f,.14f,c);
    } else {
        oval(x,y-.1f,.19f,.22f,c);
        oval(x,y-.1f,.1f,.12f,INK);
        box(x-.26f,y-.06f,.52f,.36f,c,c);
        box(x-.04f,y+.04f,.08f,.16f,INK,INK);
    }
}

static void grid(void* obj)
{
    HSD_Text* t = ((HSD_GObj*)obj)->user_data;
    left = t->pos_x;
    top = t->pos_y + .54f;
    depth = t->pos_z;
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(0);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC);
    GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
    GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GXSetVtxDesc(GX_VA_TEX0, GX_NONE);
    GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    int blank = page.empty, n = page.count;
    float w = step() - .09f;
    box(-.66f,-1.05f,23.3f,1.78f,0,0);
    for (int p = 0; p < FX_COLUMNS; ++p) {
        float x = cell(p);
        box(x, .58f, w, .075f, colors[p], colors[p]);
        if (p == 4) {
            box(x,-.54f,w,1.12f,0x174756,0x06232f);
            oval(x+.5f,0,.34f,.34f,colors[p]);
            oval(x+.5f,0,.27f,.27f,INK);
            oval(x+.5f,0,.15f,.31f,colors[p]);
            oval(x+.5f,0,.085f,.26f,INK);
            box(x+.2f,-.035f,.60f,.07f,colors[p],colors[p]);
        }
    }
    for (int i = 0; i < n; ++i) {
        float y = (i+1)*1.5f;
        int row = !blank && i == page.row;
        box(.02f,y-.64f,4.99f,1.30f,row ? 0xffffff : 0x3e495f,row ? 0xbfc8dc : 0x1d2436);
        for (int p = 0; p < FX_COLUMNS; ++p) {
            float x = cell(p);
            const FxCell* item = &page.lines[i].cells[p];
            int focus = row && p == page.column;
            unsigned edge = page.editing ? YELLOW : WHITE;
            if (focus) box(x-.03f,y-.71f,w+.06f,1.44f,edge,edge);
            float d = focus ? .07f : 0;
            box(x+d,y-.64f+d,w-2*d,1.30f-2*d,focus ? 0x515c7e : p == 4 ? 0x163f4d : 0x2a334d,
                p == 4 ? 0x081f2d : 0x0c1225);
            if (blank) continue;
            if (!item->label[0]) {
                box(x+w/2-.28f,y-.04f,.56f,.08f,0x818aa5,0x818aa5);
            } else {
                unsigned color = rgb(item);
                box(x+.15f,y+.30f,w-(p == 4 ? 1.22f : .30f),.17f,color,color);
                if (p == 4) marker(x+w-.55f,y,item->shareable);
            }
        }
    }
    if (!blank && (page.above || page.below)) {
        for (int d = -1; d <= 1; d += 2) {
            if (!(d < 0 ? page.above : page.below)) continue;
            float y = d < 0 ? 1.4f : n * 1.5f;
            GXBegin(GX_TRIANGLES, GX_VTXFMT0, 3);
            vertex(22.12f,y+.24f*d,YELLOW);
            vertex(21.9f,y-.12f*d,YELLOW);
            vertex(22.34f,y-.12f*d,YELLOW);
            GXEnd();
        }
    }
    if (blank) {
        float y = (n+1)*1.5f;
        box(6.68f,y-.64f,8.24f,1.35f,0xfff4a1,0xffbf2c);
        box(7.36f,y-.055f,.64f,.14f,INK,INK);
        box(7.61f,y-.30f,.14f,.64f,INK,INK);
    } else if (page.editing) {
        int total = page.options;
        for (int i = 0; i < total; ++i) {
            const FxCell* chip = &page.swatches[i];
            float x = 10.8f + (i-(total-1)*.5f)*1.33f;
            if (i == page.choice) box(x-.62f,10.06f,1.24f,.87f,YELLOW,YELLOW);
            unsigned c = chip->label[0] == '+' ? 0x23314c : chip->label[0] ? rgb(chip) : 0x979caf;
            box(x-.51f,10.17f,1.02f,.65f,c,c);
            if (chip->label[0] == '+') {
                box(x-.22f,10.45f,.44f,.09f,WHITE,WHITE);
                box(x-.045f,10.27f,.09f,.44f,WHITE,WHITE);
            }
        }
        for (int s = -1; s <= 1; s += 2) {
            float x = 10.8f + s*(total*.665f+.45f);
            GXBegin(GX_TRIANGLES, GX_VTXFMT0, 3);
            vertex(x+s*.39f,10.5f,YELLOW); vertex(x,10.18f,YELLOW); vertex(x,10.82f,YELLOW);
            GXEnd();
        }
    }
    GXSetVtxDesc(GX_VA_CLR0, GX_NONE);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXSetNumChans(0);
    GXSetNumTexGens(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
}

static void field(HSD_Text* t, float w, float size, int center)
{
    t->pos_y += (.029f - size) * 22;
    t->font_size.x = size * .95f;
    t->font_size.y = size;
    t->box_size_x = w / t->font_size.x;
    t->box_size_y = 1.04f / size;
    t->default_alignment = center;
}

static void put(HSD_Text* t, float x, unsigned color, const char* s)
{
    t->text_color = ink(color);
    HSD_SisLib_803A6B98(t, x / t->font_size.x, 0, "%s", s);
}

void mu_fx_grid_draw(HSD_Text* a, HSD_Text* b, HSD_Text* c, int row, HSD_JObj* art)
{
    int i = row - 1, blank = page.empty, n = page.count;
    float origin = a->pos_x - 3.32f;
    HSD_Text* fields[] = {a,b,c};
    for (int j = 0; j < 3; ++j) {
        HSD_Text* t = fields[j];
        mu_mods_set_words(t, "");
        t->alloc_data->end = t->alloc_data->data;
        t->sis_buffer[0] = 0;
        t->default_kerning = t->default_fitting = 1;
        t->pos_x = origin;
    }
    HSD_JObjSetFlags(art, JOBJ_HIDDEN);
    if (!row) {
        a->render_callback = grid;
        field(a, 4.88f, .030f, 0);
        put(a, .24f, YELLOW, page.fighter);
        field(b, step()-.16f, .023f, 1);
        for (int p = 0; p < 4; ++p) put(b,cell(p)+step()/2,colors[p],ports[p]);
        field(c, 2.21f, .021f, 1);
        put(c,cell(4)+2.02f,colors[4],ports[4]);
        if (!page.more) mu_mods_paint_preview(art);
    } else if (row <= n) {
        field(a, 4.53f, .023f, 0);
        put(a,.23f,!blank && i == page.row ? INK : WHITE,page.lines[i].name);
        if (blank) return;
        field(b, step()-.34f, .020f, 1);
        field(c, step()-1.34f, .020f, 1);
        b->pos_y -= .21f;
        c->pos_y -= .21f;
        for (int p = 0; p < FX_COLUMNS; ++p) {
            const FxCell* item = &page.lines[i].cells[p];
            if (*item->label) put(p == 4 ? c : b,cell(p)+(step()-(p == 4 ? 1.04f : .1f))/2,WHITE,item->label);
        }
    } else if ((blank && row == n+1) || (!blank && row == 6)) {
        field(a, 20.8f, .028f, 1);
        title_start = 0;
        put(a,10.8f,blank ? INK : YELLOW,next_title());
        title = title_start ? a : NULL;
    }
}
