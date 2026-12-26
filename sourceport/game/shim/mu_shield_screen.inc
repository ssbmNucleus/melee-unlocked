/* Shield Color uses the same MnMaAll cameras, panel and input ownership as Codes. */
#include <mu_shield_color.h>
#include <mu_shield_palette.h>
#include <mu_slippi_stage_select.h>
#include <dolphin/gx.h>
#include <math.h>

unsigned mu_menu_input(float* x, float* y);

static const struct { const char* name; unsigned rgb; } shield_presets[] = {
    { "Default", 0 },
#define SHIELD_ROW(name, r, g, b) { name, 0x1000000u | (r << 16) | (g << 8) | b },
    MU_CSS_SHIELD_PALETTE(SHIELD_ROW)
#undef SHIELD_ROW
};
enum { FIELD, LIGHTNESS, RED, GREEN, BLUE, PRESETS, SECTIONS, SAVE, CANCEL };
enum { FIELD_X = 78, FIELD_Y = 114, FIELD_W = 258, FIELD_H = 120, LIGHT_Y = 248,
       CHANNEL_Y = 281, CHANNEL_H = 30, PRESET_X = 369, PRESET_Y = 336, STEP = 29,
       PRESET_COUNT = sizeof shield_presets / sizeof shield_presets[0] };
static struct {
    int profile, section, preset, drag, digits, direction, held;
    unsigned rgb, keys;
    MuShieldHSV hsv;
    HSD_JObj *portrait, *emblem;
    HSD_Text *art, *text;
} picker;

static void shield_select(unsigned choice)
{
    picker.rgb = choice ? choice : shield_presets[1 + oo.input_port].rgb;
    picker.hsv = shield_hsv(picker.rgb, picker.hsv.hue);
    picker.preset = -1;
    for (int i = 0; i < PRESET_COUNT; ++i)
        if (choice == shield_presets[i].rgb) picker.preset = i;
}

static void shield_begin(int profile, HSD_JObj* portrait, HSD_JObj* emblem)
{
    memset(&picker, 0, sizeof picker);
    picker.profile = profile;
    picker.portrait = portrait;
    picker.emblem = emblem;
    picker.drag = -1;
    shield_select(mu_css_shield_color(profile, ~0u));
}

static unsigned channel_value(int channel) { return picker.rgb >> (16 - 8 * channel) & 255; }
static GXColor shield_ink(unsigned rgb, u8 alpha)
{
    return (GXColor){rgb >> 16, rgb >> 8, rgb, alpha};
}

static void shield_vertex(float x, float y, GXColor c)
{
    GXPosition3f32(x, -y, 0);
    GXColor4u8(c.r, c.g, c.b, c.a);
}

static void shield_box(float x, float y, float w, float h, GXColor a, GXColor b)
{
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    shield_vertex(x, y, a);
    shield_vertex(x + w, y, b);
    shield_vertex(x + w, y + h, b);
    shield_vertex(x, y + h, a);
    GXEnd();
}

static void shield_frame(int section, float x, float y, float w, float h)
{
    GXColor a = shield_ink(picker.section == section ? 0xffc126 : 0x7185ab, 255);
    GXColor b = shield_ink(picker.section == section ? 0xfff9b1 : 0xe2efff, 255);
    shield_box(x - 3, y - 3, w + 6, h + 6, a, b);
    shield_box(x - 1, y - 1, w + 2, h + 2, shield_ink(0x080e22, 255), shield_ink(0x101a36, 255));
}

static void shield_ring(float x, float y, float r, float width, GXColor inside, GXColor edge)
{
    GXBegin(GX_TRIANGLESTRIP, GX_VTXFMT0, 130);
    for (int i = 0; i <= 64; ++i) {
        float a = i * (6.2831853f / 64), dx = cosf(a), dy = sinf(a);
        shield_vertex(x + (r - width) * dx, y + (r - width) * dy, inside);
        shield_vertex(x + r * dx, y + r * dy, edge);
    }
    GXEnd();
}

/* Sample the live door meshes, including replacements and indexed costume textures. */
static void shield_picture(HSD_JObj* joint, float x, float y, float w, float h, unsigned rgb)
{
    HSD_TObj* texture = NULL;
    for (HSD_JObj* j = joint; j && !texture; j = HSD_JObjGetChild(j))
        for (HSD_DObj* d = HSD_JObjGetDObj(j); d && !texture; d = d->next)
            if (d->mobj) texture = d->mobj->tobj;
    if (!texture || !texture->imagedesc) return;
    HSD_TObjSetup(texture);
    GXSetNumTexGens(1);
    GXSetTexCoordGen2(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY, GX_DISABLE, GX_PTIDENTITY);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
    GXSetTevColor(GX_TEVREG0, shield_ink(rgb, 255));
    if (joint == picker.emblem)
        GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0);
    else GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C0, GX_CC_ZERO);
    GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
    GXSetVtxDesc(GX_VA_CLR0, GX_NONE);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32(x, -y, 0);         GXTexCoord2f32(0, 0);
    GXPosition3f32(x + w, -y, 0);     GXTexCoord2f32(1, 0);
    GXPosition3f32(x + w, -y - h, 0); GXTexCoord2f32(1, 1);
    GXPosition3f32(x, -y - h, 0);     GXTexCoord2f32(0, 1);
    GXEnd();
}

static void shield_solid(void)
{
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(0);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC);
    GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
    GXSetVtxDesc(GX_VA_TEX0, GX_NONE);
    GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
}

static void shield_draw(void* unused)
{
    GXColor white = shield_ink(0xffffff, 255), black = shield_ink(0, 255);
    GXColor tint = shield_ink(picker.rgb, 255);
    GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    shield_solid();
    shield_frame(FIELD, FIELD_X, FIELD_Y, FIELD_W, FIELD_H);
    /* Split the hue edges into strips to limit interpolation error across each diagonal. */
    GXBegin(GX_TRIANGLESTRIP, GX_VTXFMT0, 146);
    for (int i = 0; i <= 72; ++i) {
        float x = FIELD_X + i * (FIELD_W / 72.f);
        MuShieldHSV c = {i / 12.f, 1, picker.hsv.value};
        shield_vertex(x, FIELD_Y, shield_ink(shield_rgb(c), 255));
        c.saturation = 0;
        shield_vertex(x, FIELD_Y + FIELD_H, shield_ink(shield_rgb(c), 255));
    }
    GXEnd();
    float x = FIELD_X + FIELD_W * picker.hsv.hue / 6;
    float y = FIELD_Y + FIELD_H * (1 - picker.hsv.saturation);
    shield_ring(x, y, 9, 5, black, black);
    shield_ring(x, y, 8, 3, white, white);
    MuShieldHSV bright = picker.hsv;
    bright.value = 1;
    shield_frame(LIGHTNESS, FIELD_X, LIGHT_Y, FIELD_W, 16);
    shield_box(FIELD_X, LIGHT_Y, FIELD_W, 16, black, shield_ink(shield_rgb(bright), 255));
    x = FIELD_X + FIELD_W * picker.hsv.value;
    shield_box(x - 3, LIGHT_Y - 2, 6, 20, black, black);
    shield_box(x - 2, LIGHT_Y - 3, 4, 22, white, white);
    for (int i = 0; i < 3; ++i) {
        y = CHANNEL_Y + i * CHANNEL_H;
        shield_frame(RED + i, FIELD_X + 30, y, 170, 16);
        shield_box(FIELD_X + 30, y, 170, 16, shield_ink(shield_channel(picker.rgb, i, 0), 255),
                   shield_ink(shield_channel(picker.rgb, i, 255), 255));
        x = FIELD_X + 30 + 170 * channel_value(i) / 255.f;
        shield_box(x - 3, y - 2, 6, 20, black, black);
        shield_box(x - 2, y - 3, 4, 22, white, white);
    }
    for (int i = 0; i < PRESET_COUNT; ++i) {
        x = PRESET_X + i * STEP;
        GXColor c = shield_ink(shield_presets[i ? i : oo.input_port + 1].rgb, 255);
        shield_frame(i == picker.preset ? PRESETS : -1, x, PRESET_Y, 21, 21);
        shield_box(x, PRESET_Y, 21, 21, c, c);
        if (!i) shield_box(x, PRESET_Y + 10, 21, 11, white, black);
        if (i == picker.preset) shield_box(x, PRESET_Y + 26, 21, 3, white, white);
    }
    /* Back glow, selected costume, translucent shell and specular rim. */
    shield_ring(466, 191, 101, 101, shield_ink(picker.rgb, 120), shield_ink(picker.rgb, 0));
    shield_picture(picker.portrait, 406, 107, 120, 166, 0xffffff);
    shield_solid();
    shield_ring(466, 191, 90, 90, shield_ink(picker.rgb, 24), shield_ink(picker.rgb, 100));
    shield_ring(466, 191, 92, 12, shield_ink(picker.rgb, 0), tint);
    shield_ring(466, 191, 94, 2, white, tint);
    shield_ring(466, 191, 102, 8, shield_ink(picker.rgb, 140), shield_ink(picker.rgb, 0));
    shield_picture(picker.emblem, 354, 243, 78, 62, picker.rgb);
    GXSetVtxDesc(GX_VA_CLR0, GX_NONE);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXSetNumChans(0);
}

// The entry numbers below are the order of the subtexts in shield_build.
static void shield_labels(void)
{
    HSD_Text* t = picker.text;
    GXColor gold = shield_ink(0xffdd52, 255), white = shield_ink(0xffffff, 255);
    for (int i = 0; i < 3; ++i) {
        HSD_SisLib_803A70A0(t, i, "%u", channel_value(i));
        HSD_SisLib_803A74F0(t, i, picker.section == RED + i ? &gold : &white);
    }
    HSD_SisLib_803A70A0(t, 3, "%s", picker.preset < 0 ? "Custom" : shield_presets[picker.preset].name);
    static const char* const names[] = {
        "Hue and saturation", "Brightness", "Red channel", "Green channel", "Blue channel", "Presets"
    };
    HSD_SisLib_803A70A0(t, 4, "%s", names[picker.section]);
    HSD_SisLib_803A74F0(t, 4, &gold);
}

static void shield_hint(float x, float y, int mask, const char* button, const char* label)
{
    char key[16];
    if (mu_host_button_label(oo.input_port, mask, key, sizeof key)) button = key;
    int id = HSD_SisLib_803A6B98(picker.text, x * 2, y * 2, "%s  %s", button, label);
    HSD_SisLib_803A7548(picker.text, id, .78f, .85f);
}

static void shield_build(HSD_CObj* camera, int canvas)
{
    HSD_CObjSetOrtho(camera, 0, -480, 0, 640);
    HSD_CObjSetEyePosition(camera, &(Vec3){0, 0, 100});
    HSD_CObjSetInterest(camera, &(Vec3){0, 0, 0});
    picker.art = HSD_SisLib_803A6754(0, canvas);
    picker.art->render_callback = shield_draw;
    HSD_Text* t = picker.text = HSD_SisLib_803A6754(0, canvas);
    t->box_size_x = 1280;
    t->box_size_y = 960;
    t->font_size.x = t->font_size.y = .5f;
    t->default_kerning = 1;
    for (int i = 0; i < 3; ++i)
        HSD_SisLib_803A6B98(t, 584, (CHANNEL_Y + CHANNEL_H * i) * 2, "255");
    HSD_SisLib_803A6B98(t, 872, 618, "Default");
    HSD_SisLib_803A6B98(t, FIELD_X * 2, 177, "Hue and saturation");
    for (int i = 0; i < 3; ++i)
        HSD_SisLib_803A6B98(t, FIELD_X * 2, (CHANNEL_Y + CHANNEL_H * i) * 2, "%s",
                           i == 0 ? "R" : i == 1 ? "G" : "B");
    if (picker.emblem) {
        GXColor shadow = shield_ink(0x080918, 255);
        int id = HSD_SisLib_803A6B98(t, 774, 537, "0\x81\x93");
        HSD_SisLib_803A7548(t, id, 1.7f, 1.7f);
        HSD_SisLib_803A74F0(t, id, &shadow);
        id = HSD_SisLib_803A6B98(t, 770, 533, "0\x81\x93");
        HSD_SisLib_803A7548(t, id, 1.7f, 1.7f);
    }
    if (!picker.portrait) HSD_SisLib_803A6B98(t, 812, 370, "Pick a fighter");
    if (picker.profile == 4) HSD_SisLib_803A6B98(t, 868, 153, "Online");
    else HSD_SisLib_803A6B98(t, 895, 153, "P%u", oo.input_port + 1);
    shield_hint(143, 413, HSD_PAD_L, "L", "Prev");
    shield_hint(209, 413, HSD_PAD_R, "R", "Next");
    shield_hint(279, 413, HSD_PAD_X, "X", "Preset");
    shield_hint(362, 413, HSD_PAD_B, "B", "Back");
    shield_hint(436, 413, HSD_PAD_A, "A", "Save");
    shield_labels();
}

static void shield_destroy(void)
{
    HSD_SisLib_803A5CC4(picker.text);
    HSD_SisLib_803A5CC4(picker.art);
    mu_menu_input(NULL, NULL);
    memset(&picker, 0, sizeof picker);
}

static int shield_hit(float x, float y)
{
    if (x >= FIELD_X - 5 && x <= FIELD_X + FIELD_W + 5) {
        if (y >= FIELD_Y - 5 && y < LIGHT_Y - 6) return FIELD;
        if (y >= LIGHT_Y - 6 && y < CHANNEL_Y - 5) return LIGHTNESS;
        if (y >= CHANNEL_Y - 5 && y < CHANNEL_Y + 3 * CHANNEL_H - 5)
            return RED + (int) (y - CHANNEL_Y + 5) / CHANNEL_H;
    }
    if (x >= PRESET_X - 4 && x < PRESET_X + STEP * PRESET_COUNT - 4 &&
        y >= PRESET_Y - 4 && y <= PRESET_Y + 26) return PRESETS;
    if (y >= 402 && y <= 435 && x >= 355 && x < 502) return x < 432 ? CANCEL : SAVE;
    return -1;
}

static void shield_step_preset(int step)
{
    int i = picker.preset < 0 ? (step > 0 ? 1 : PRESET_COUNT - 1) :
            (picker.preset + step + PRESET_COUNT) % PRESET_COUNT;
    shield_select(shield_presets[i].rgb);
    lbAudioAx_80024030(2);
}

static float shield_axis(int value)
{
    int magnitude = value < 0 ? -value : value;
    if (magnitude < 24) return 0;
    float speed = shield_limit((magnitude - 16) / 64.f, 1);
    return (value > 0 ? 1 : -1) * speed * speed;
}

static void shield_adjust(const HSD_PadStatus* pad, unsigned typed, int drag, float x, float y)
{
    float dx = shield_axis(pad->stickX), dy = shield_axis(pad->stickY);
    int section = picker.section;
    if (section <= LIGHTNESS) {
        MuShieldHSV* c = &picker.hsv;
        if (section == FIELD) {
            if (!drag && !dx && !dy) return;
            c->hue = shield_limit(drag ? 6 * (x - FIELD_X) / FIELD_W : c->hue + dx * .083f, 6);
            c->saturation = shield_limit(drag ? 1 - (y - FIELD_Y) / FIELD_H : c->saturation + dy * .018f, 1);
        } else {
            if (!drag && !dx && !dy) return;
            c->value = shield_limit(drag ? (x - FIELD_X) / FIELD_W : c->value + (dx ? dx : dy) * .018f, 1);
        }
        picker.rgb = shield_rgb(*c);
        picker.preset = -1;
        return;
    }
    int dir = dx > 0 ? 1 : dx < 0 ? -1 : 0;
    if (dir != picker.direction) picker.held = 0;
    picker.direction = dir;
    int step = 0;
    if (dir && (picker.held++ == 0 || (picker.held > 14 && picker.held % (section == PRESETS ? 9 : 2) == 0)))
        step = dir;
    if (section == PRESETS) {
        if (drag) shield_select(shield_presets[(int) (x - PRESET_X + 4) / STEP].rgb);
        else if (step) shield_step_preset(step);
        return;
    }
    int channel = section - RED;
    int value = channel_value(channel);
    if (drag) {
        value = (int) ((x - FIELD_X - 30) * 255 / 170 + .5f);
        picker.digits = 0;
    } else if (typed & 1024) {
        value /= 10;
        picker.digits = value ? 1 : 0;
    } else if (typed) {
        if (picker.digits == 3) picker.digits = 0;
        value = (picker.digits++ ? value * 10 : 0) + __builtin_ctz(typed);
    } else if (step) {
        picker.digits = 0;
        value += step * (picker.held > 35 ? 8 : picker.held > 15 ? 3 : 1);
    } else return;
    shield_select(shield_channel(picker.rgb, channel, value));
}

/* -1 keeps the editor open. Only an explicit confirmation reaches the store. */
static int shield_input(const HSD_PadStatus* pad)
{
    float x = -1, y = -1;
    unsigned keys = mu_menu_input(&x, &y);
    unsigned pressed = keys & ~picker.keys;
    picker.keys = keys;
    x *= 640;
    y *= 480;
    int hit = pressed & 2048 ? shield_hit(x, y) : -1;
    unsigned down = pad->trigger;
    if ((pressed & 2048) && y >= 402 && y <= 435 && x >= 136 && x < 355)
        down |= x < 202 ? HSD_PAD_L : x < 272 ? HSD_PAD_R : HSD_PAD_X;
    if (pad->err || (down & HSD_PAD_B) || hit == CANCEL) return 0;
    if ((down & (HSD_PAD_A | HSD_PAD_START)) || hit == SAVE) {
        mu_css_shield_color(picker.profile, picker.preset == 0 ? 0 : picker.rgb);
        return 1;
    }
    unsigned before = picker.rgb;
    int previous = picker.section, preset = picker.preset;
    if (!(keys & 2048)) picker.drag = -1;
    if (hit >= 0) {
        picker.section = hit;
        picker.drag = hit == PRESETS || (hit >= RED && (x > FIELD_X + 211 || x < FIELD_X + 23)) ? -1 : hit;
        picker.digits = 0;
    }
    if (down & (HSD_PAD_L | HSD_PAD_R | HSD_PAD_DPADUP | HSD_PAD_DPADDOWN)) {
        int step = down & (HSD_PAD_L | HSD_PAD_DPADUP) ? -1 : 1;
        picker.section = (picker.section + step + SECTIONS) % SECTIONS;
        picker.drag = -1;
    }
    if (previous != picker.section) {
        picker.digits = picker.held = 0;
        lbAudioAx_80024030(2);
    }
    if (down & HSD_PAD_XY) {
        picker.digits = 0;
        shield_step_preset(down & HSD_PAD_X ? 1 : -1);
    } else {
        shield_adjust(pad, pressed & 2047, picker.drag >= 0 || hit == PRESETS, x, y);
    }
    if (previous != picker.section || preset != picker.preset || before != picker.rgb) {
        shield_labels();
        if (mu_test_getenv("MELEE_TEST_SHIELD_PICKER"))
            OSReport("shield test edit %d %d %u %u %u\n", picker.profile, picker.section,
                     channel_value(0), channel_value(1), channel_value(2));
    }
    return -1;
}
