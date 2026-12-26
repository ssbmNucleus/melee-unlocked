/* Offline Zelda/Sheik choice. Included by mncharsel.c: doors and hands are private to it.
 * The icon remains Zelda; a port's form changes only its cosmetics and its offline start.
 * No form state is sent to a peer or included in a rollback snapshot.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <mu_css_selector.h>
#include <mu_rank_badge.h>

static struct {
    int enabled, mode;
    u8 sheik[4], launch[4];
    struct { u8 known, costume, skin, slot_color; unsigned int generation; } pick[4][2];
    HSD_JObj* selector[4];
    f32 x_shift[4], y_shift;
    int missing_logged;
} mu_form;

static int mu_css_form_offline(void)
{
    return !(mu_game_options() & MU_OPTION_VANILLA) && !mu_replay_on() &&
           !mu_online_active() && !mu_online_pending() && !mu_slippi_in_online_mode();
}

static int mu_css_form_kind(int door)
{
    const CSSDoor* d = &mnCharSel_803F0DFC.doors[door];
    int kind = d->sel_icon < CSS_NONE ? icons[d->sel_icon].char_kind : -1;
    int drawing = mnCharSel_SquadDrawingKind(door);
    if (drawing >= 0) return drawing;
    if (mu_form.enabled && (kind == CKind_Zelda || kind == CKind_Seak)) {
        int port = mu_css_door_port(door);
        if (port >= 0 && port < 4) return mu_form.sheik[port] ? CKind_Seak : CKind_Zelda;
    }
    return kind;
}

static int mu_css_form_visible(int door)
{
    CSSDoor* d = &mnCharSel_803F0DFC.doors[door];
    int kind;
    if (!mu_form.enabled ||
        (d->p_kind != Gm_PKind_Human && d->p_kind != Gm_PKind_Cpu)) return 0;
    if (mnCharSel_804D6CF5 == 1 && door != 0 &&
        !(door == 1 && mnCharSel_804D6CB0->match_type == TRAINING_MODE)) return 0;
    kind = mu_css_form_kind(door);
    if (mnCharSel_SquadDoorBusy(door)) {
        const GmSquadMember* member = squad_form_member(door);
        if (member == NULL) return 0;
        kind = member->ckind;
    }
    return (kind == CKind_Zelda || kind == CKind_Seak) &&
           mnCharSel_803F0E8C[door].data != NULL && mnCharSel_803F0E8C[door].data->state == 0;
}

static void mu_css_form_remember(int door)
{
    int port = mu_css_door_port(door), form;
    if (!mu_css_form_visible(door) || port < 0 || port >= 4) return;
    form = mu_form.sheik[port] != 0;
    mu_form.pick[port][form].known = 1;
    mu_form.pick[port][form].costume = mnCharSel_803F0DFC.doors[door].costume;
    mu_form.pick[port][form].skin = (u8) mu_css_door_skin(door);
    mu_form.pick[port][form].slot_color = mu_door_slot[door].costume;
    mu_form.pick[port][form].generation = mu_door_slot[door].generation;
}

static void mu_css_form_select(int door, int form)
{
    CSSDoor* d = &mnCharSel_803F0DFC.doors[door];
    int port = mu_css_door_port(door), kind, color;
    unsigned int generation;
    if (squad_form_member(door) != NULL) {
        squad_select_form(door, form ? CKind_Seak : CKind_Zelda);
        return;
    }
    if (port < 0 || port >= 4 || form == mu_form.sheik[port]) return;
    mu_css_cancel_skin_press(door);
    mu_css_form_remember(door);
    mu_form.sheik[port] = form;
    kind = mu_css_form_kind(door);
    generation = mu_css_skins_generation(kind);
    mu_door_slot[door].skin = 0;
    if (mu_form.pick[port][form].known) {
        d->costume = mu_form.pick[port][form].costume;
    }
    color = mu_css_skins_teams() ? mnCharSel_804D6CB0->vs.start.players[port].color : d->costume;
    if (mu_form.pick[port][form].known && mu_form.pick[port][form].slot_color == color &&
        mu_form.pick[port][form].generation == generation)
        mu_door_slot[door].skin = mu_form.pick[port][form].skin;
    mu_door_slot[door].ckind = (s8) kind;
    mu_door_slot[door].costume = color;
    mu_door_slot[door].generation = generation;
    mu_css_door_send(door);
    mnCharSel_8025DB34((u8) door);
    mu_skin_label(door, "");
    sfxMove();
    OSReport("[css-form] port %d: %s, color %d, skin %d\n", port + 1,
             form ? "SHEIK" : "ZELDA", d->costume, mu_css_door_skin(door));
}

static void mu_css_form_build(f32 x_offset, f32 y_shift)
{
    void* css;
    int door, count = mnCharSel_804D6CB0->match_type == TRAINING_MODE ? 2 : mnCharSel_804D6CF5;
    __builtin_memset(mu_form.selector, 0, sizeof mu_form.selector);
    mu_form.y_shift = y_shift;
    if (!mu_form.enabled) return;
    /* SceneLoadCSS uses this same scene-owned archive loader online. Do not retain its
     * pointers across a CSS rebuild (name entry also rebuilds the screen). */
    css = mu_slippi_menus_enabled() ? mu_rank_badge_load_css() : NULL;
    for (door = 0; door < count; door++) {
        HSD_JObj* anchor = NULL;
        Vec3 at;
        if (mnCharSel_804D6CF5 == 1 && door == 1) {
            at.x = 15.6f;
        } else {
            lb_80011E24(mnCharSel_804D6CC0, &anchor,
                        mnCharSel_804D6CF5 == 1 ? mnCharSel_803F0EBC.tag_box_joint :
                                                mnCharSel_803F0E8C[door].name_jointl, -1);
            lb_8000B1CC(anchor, NULL, &at);
        }
        /* Translate Slippi's model and tap targets together. The scene supplies
         * the offset from NAME's center to the open corner beside HMN/CPU. */
        mu_form.x_shift[door] = at.x + x_offset - (-13.0f);
        mu_form.selector[door] = mu_css_selector_create(css, mu_form.x_shift[door]);
        if (mu_form.selector[door] == NULL) {
            if (!mu_form.missing_logged) {
                OSReport("[css-form] Slippi selector unavailable; hold A to start as Sheik\n");
                mu_form.missing_logged = 1;
            }
            break;
        }
        HSD_JObjSetTranslateY(mu_form.selector[door], -22.5f + y_shift);
        mu_css_selector_visible(mu_form.selector[door], 0);
    }
}

/* Human doors use their own hand. Any active hand can operate a CPU door,
 * including the single hand on the Training select. */
static int mu_css_form_hits(struct CSSCursorData* cursor, int door)
{
    int hand = cursor->x4;
    if (hand != door && mnCharSel_803F0DFC.doors[door].p_kind != Gm_PKind_Cpu) return 0;
    if (!mu_form.enabled || mnCharSel_804D6CF6 != 0 ||
        cursor->x5 == 1 || cursor->x5 == 3 || mu_cpu_ai_hand_busy(hand) ||
        mnCharSel_803F0E8C[hand].data == NULL || mnCharSel_803F0E8C[hand].data->state != 0 ||
        mu_css_codes_over_button(cursor->xC, cursor->x10) ||
        mu_form.selector[door] == NULL || !mu_css_form_visible(door)) return 0;
    if (mnCharSel_SquadHandBusy(hand)) return 0;
    return mu_css_selector_hit(cursor->xC, cursor->x10 - mu_form.y_shift,
                               mu_form.x_shift[door]);
}

static void mu_css_form_frame(void)
{
    int door;
    for (door = 0; door < 4; door++) {
        HSD_JObj* j = mu_form.selector[door];
        int visible = mu_css_form_visible(door);
        const GmSquadMember* member = squad_form_member(door);
        if (j != NULL) {
            int hand, hits = 0, has_hand = 0;
            for (hand = 0; visible && hand < mnCharSel_804D6CF5; hand++) {
                struct CSSCursorData* cursor = mnCharSel_804A0BC0[hand];
                if (cursor == NULL || cursor->x5 == 3) continue;
                if (hand == door || mnCharSel_803F0DFC.doors[door].p_kind == Gm_PKind_Cpu)
                    has_hand = 1;
                hits |= mu_css_form_hits(cursor, door);
            }
            mu_css_selector_visible(j, visible && has_hand);
            if (visible && has_hand) {
                int kind = mu_css_form_kind(door);
                if (member != NULL) kind = member->ckind;
                mu_css_selector_alphas(j, kind, hits & 2 ? 2 : hits);
            }
        }
        if (member != NULL) continue;
        if (visible) mu_css_form_remember(door);
    }
}

/* Consume A before retail door/name clicks so one press only picks a form. */
static int mu_css_form_hand(struct CSSCursorData* cursor, u32 trigger)
{
    int door;
    for (door = 0; door < 4; door++) {
        int hits = mu_css_form_hits(cursor, door);
        if (hits == 0) continue;
        cursor->x8 = 1;
        if (!(trigger & HSD_PAD_A)) return 0;
        mu_css_form_select(door, (hits & 2) != 0);
        return 1;
    }
    return 0;
}

static void mu_css_form_exit(void)
{
    int door, count = mnCharSel_804D6CB0->match_type == TRAINING_MODE ? 2 : mnCharSel_804D6CF5;
    __builtin_memset(mu_form.launch, 0, sizeof mu_form.launch);
    mu_form.mode = gm_GetCurrentGameMode();
    if (!mu_form.enabled) return;
    for (door = 0; door < count; door++) {
        const CSSDoor* d = &mnCharSel_803F0DFC.doors[door];
        int port = mu_css_door_port(door);
        /* Read the real coin, even when the door is previewing a squad token. */
        if (port >= 0 && port < 4 &&
            (d->p_kind == Gm_PKind_Human || d->p_kind == Gm_PKind_Cpu) &&
            (mu_css_form_kind(door) == CKind_Zelda || mu_css_form_kind(door) == CKind_Seak))
            mu_form.launch[port] = mu_form.sheik[port];
    }
}

/* gmvs.c, after the unchanged retail hold-A path, before fighter creation. */
int mu_css_start_sheik(int port, int ckind)
{
    return port >= 0 && port < 4 && ckind == CKind_Zelda && mu_form.launch[port] &&
           mu_form.mode == gm_GetCurrentGameMode() && mu_css_form_offline();
}

MU_EXCLUSIONS(css_form, MU_EXCLUDE(mu_form))
