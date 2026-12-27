/* The Mods menu's viewer: the picture on the stand, an HSD archive the host builds from the mod's
 * picture (port/runtime/host/mods_menu.cpp picture_archive), fetched once per generation into the
 * buffer the stand does not show, so the one shown stays until the next is in; the plain tile while
 * there is none; where it stands; and where the cursor is, so the host fetches the rows on screen first.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <string.h>

#include <dolphin/os.h>
#include <melee/ef/types.h>
#include <melee/ef/eflib.h>
#include <melee/lb/lbspdisplay.h>
#include <melee/lb/lb_00B0.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/mtx.h>
#include <melee/lb/lbanim.h>
#include <sysdolphin/baselib/generator.h>
#include <sysdolphin/baselib/psappsrt.h>
#include <sysdolphin/baselib/random.h>
#include <sysdolphin/baselib/memory.h>
#include <sysdolphin/baselib/initialize.h>
#include <sysdolphin/baselib/cobj.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/particle.h>
#include <sysdolphin/baselib/psdisp.h>
#include <sysdolphin/baselib/archive.h>
#include <sysdolphin/baselib/jobj.h>

#include <mu_mods_gallery.h>
#include <mu_native.h>

#include "mu_mods_gallery_internal.h"

/* The host fetches the pictures of the rows on screen and of the next screen ahead of the viewer, the
 * cursor's row first: told where the cursor is (its host row and its line on the screen) whenever the
 * row, the line or the list changes (13 [row] 2 [line]). */
int mu_mods_hint_row = -2, mu_mods_hint_line = -1, mu_mods_hint_cards = -1;
void mu_mods_hint_prefetch(int h, int selected, int line)
{
    unsigned char p[5];
    unsigned int got;
    int at = h, on = line;
    if (!mu_mods_active || mu_mods_head.status != ST_READY || (mu_mods_head.flags & FLAG_FIGHTERS) || mu_mods_head.cards <= 0) return;
    if (at < 0) {
        /* on the shim's own rows ("Search"): the host's first row is further down the screen */
        at = 0;
        on = line + (mu_mods_top - selected);
    }
    if (on < 0) on = 0;
    if (on > LIST_LINES - 1) on = LIST_LINES - 1;
    if (at == mu_mods_hint_row && on == mu_mods_hint_line && mu_mods_head.cards == mu_mods_hint_cards) return;
    mu_mods_hint_row = at;
    mu_mods_hint_line = on;
    mu_mods_hint_cards = mu_mods_head.cards;
    p[0] = SUB_PICTURE;
    p[1] = (unsigned char) (at >> 8);
    p[2] = (unsigned char) at;
    p[3] = 2;
    p[4] = (unsigned char) on;
    mu_mods_ask(p, 5, mu_mods_reply, sizeof mu_mods_reply, &got);
}

#define PIC_CAP (264u * 1024u + 4096u)
#define TILE_CAP (32u * 1024u)

static unsigned char pic_bytes[2][PIC_CAP] __attribute__((aligned(32)));
static HSD_Archive pic_archive[2];
static HSD_Joint* pic_joint[2];
int mu_mods_pic_card[2] = {-1, -1};
static unsigned int pic_generation[2];
int mu_mods_pic_shown = -1;   /* the buffer the stand shows now; -1 the tile */

/* The list owns this joint, just as it owns the text and art of its first
 * row. Reuse the idle viewer buffer for a separate copy of the draft. */
enum { MODEL_COUNT = 32, TOTAL_MODELS = MODEL_COUNT + 12 };
static HSD_JObj *preview, *world, *fighter, *bones[140], *models[TOTAL_MODELS];
static int tick, period, actor, chips, selected_chip, bank, solo, gen_count, generators[32];
static FigaTree *clips[16], *playing;
static HSD_Joint* cast[2];
static HSD_JObj* items[16];
static int member, root_motion, ends[TOTAL_MODELS], joints[TOTAL_MODELS];
static Vec3 angles[TOTAL_MODELS], sizes[TOTAL_MODELS];
static Vec3 position, offsets[TOTAL_MODELS];
static float facing, body_scale, tilt;
static unsigned model_mask, event_start, event_at, event_end;
static EF_EffectDesc* descriptors;
static u8 *costume, *common;
static u32 seed;
extern HSD_Particle* hsd_804D0908[16];

/* Only the gallery scene uses this link. Simulate in model units, project
 * copies into the list camera so drawing never moves the next frame's particles. */
static void draw_preview(HSD_GObj* gobj, intptr_t pass)
{
    static HSD_Particle display[256 + 16];
    static HSD_psAppSRT transforms[256];
    if (!preview || pass != 2) return;
    HSD_JObjSetupMatrix(preview);
    float z = preview->mtx[2][3];
    float scale = preview->mtx[0][0];
    int n = 0;
    for (HSD_Particle* p = hsd_804D0908[0]; p && n < 256; p = p->next) {
        HSD_Particle* q = &display[n++];
        *q = *p;
        q->kind |= NoZComp;
        if (p->appsrt) {
            // Attached sparks are local to their emitter. Project its matrix
            // instead of treating the particle offset as a world position.
            HSD_psAppSRT* a = q->appsrt = &transforms[n - 1];
            *a = *p->appsrt;
            if (a->status != PS_APPSTATUS_STILL)
                HSD_MtxSRT(a->mmtx, &a->scale, (Vec3*) &a->rot, &a->translate, NULL);
            PSMTXConcat(preview->mtx, a->mmtx, a->mmtx);
            PSMTXMultVec(preview->mtx, &a->translate, &a->translate);
            a->status = PS_APPSTATUS_STILL;
            a->frameNum = 0;
        } else {
            PSMTXMultVec(preview->mtx, &p->pos, &q->pos);
            q->size *= scale;
        }
    }
    HSD_JObj* row = preview->parent;
    for (int i = 0; i < chips; ++i) {
        GXColor color;
        memcpy(&color, pic_bytes[1] + i * 4, 4);
        if (!color.a) continue;
        HSD_Particle* p = &display[n++];
        *p = (HSD_Particle) { .bank = 64, .linkNo = 15, .kind = NoZComp,
            .primCol = color, .aCmpMode = 0x33, .aCmpParam1 = 1, .aCmpParam2 = 255 };
        int list = selected_chip == 255;
        p->pos.x = row->mtx[0][3] + (list ? -7.8f + (i % 4) * 0.48f : 1.1f + (i - (chips - 1) * 0.5f) * 0.82f);
        p->pos.y = row->mtx[1][3] - (list ? 0.55f + (1 + i / 4) * 1.48f : 13.25f);
        p->pos.z = z + 2.0f;
        p->size = i == selected_chip ? 0.37f : 0.24f;
    }
    if (!n) return;
    for (int i = 0; i < n; ++i) display[i].next = i + 1 < n ? display + i + 1 : NULL;
    hsd_804D0908[15] = display;
    psDispParticles(1 << 15, 0);
    psDispParticles(1 << 15, 2);
    hsd_804D0908[15] = NULL;
}

static void clear_particles(void)
{
    for (HSD_Particle* p = hsd_804D0908[0]; p; p = p->next) {
        p->kind &= ~0x800;
        p->life = 1;
        p->cmdWait = 0;
    }
    hsd_8039CEAC(0xFFFE0000);
    while (hsd_804D78FC) {
        HSD_Generator* g = hsd_804D78FC;
        hsd_8039D4DC(g);
        if (g == hsd_804D78FC) break;
    }
}

static EF_EffectDesc* common_models(void)
{
    static EF_EffectDesc* table;
    if (common) return table;
    enum { room = 1340 * 1024 };
    unsigned char ask[] = { SUB_PICTURE, 0, 2 };
    unsigned got;
    HSD_Archive arc;
    table = NULL;
    common = OSAllocFromHeap(HSD_GetHeap(), room);
    if (!common || !mu_mods_ask(ask, 3, common, room, &got) || got < 40 ||
        HSD_ArchiveParse(&arc, common, got)) return NULL;
    DISC_PTR(int)* banks = (void*) (arc.data + arc.public_info[0].offset);
    int *cmd = DP(banks[0]), *tex = DP(banks[1]);
    if (!cmd || !tex) return NULL;
    psInitDataBankLocate((void*) cmd, (void*) tex, NULL);
    psInitDataBankLoad(0, cmd, tex, NULL, NULL);
    return table = (void*) (banks + 2);
}

static void spawn_key(int link, int file, int id, HSD_JObj* joint)
{
    if (!solo && (file == bank || (!file && common_models())))
        efLib_Cb_DPtcl(link, file, id, joint);
}

static void pose(FigaTree* tree, float frame)
{
    if (tree == playing) {
        HSD_JObjReqAnimAll(fighter, frame);
        return;
    }
    HSD_JObjRemoveAnimAll(fighter);
    playing = tree;
    s8* nodes = DP(tree->nodes);
    FigaTrack* track = DP(tree->tracks);
    for (int i = 0; i < 140 && bones[i] && nodes[i] >= 0; ++i) {
        lbAnim_8001E6D8(bones[i], tree, track, nodes[i]);
        track += nodes[i];
    }
    HSD_JObjReqAnimAll(fighter, frame);
}

static void* actor_root(unsigned* cursor, unsigned got)
{
    if (*cursor + 4 > got) return NULL;
    unsigned size = mu_mods_u32_at(costume + *cursor);
    if (size > got - *cursor - 4 || size < 32) return NULL;
    u8* data = costume + *cursor + 4;
    *cursor += size + 4;
    u8* aligned = (u8*) (((uintptr_t) data + 31) & ~(uintptr_t) 31);
    *cursor += aligned - data;
    if (*cursor > got) return NULL;
    HSD_Archive archive;
    if (HSD_ArchiveParse(&archive, aligned, size) || !archive.header.nb_public) return NULL;
    return archive.data + archive.public_info[0].offset;
}

/* The host sends stock meshes, then FigaTrees, then sorted records of
 * 14 big-endian words (frame, track and up to 12 parameters). */
static void load_actor(void)
{
    enum { room = 960 * 1024 };
    unsigned char ask[] = { SUB_PICTURE, 0, 1 };
    unsigned got, cursor = 4;
    costume = OSAllocFromHeap(HSD_GetHeap(), room);
    if (!costume || !mu_mods_ask(ask, 3, costume, room, &got) || got < 12) return;
    int count = costume[2], n = costume[3];
    if (!costume[0] || count < 1 || count > 2 || n < 1 || n > 16) return;
    for (int i = 0; i < count; ++i) if (!(cast[i] = actor_root(&cursor, got))) return;
    for (int i = 0; i < n; ++i) if (!(clips[i] = actor_root(&cursor, got))) return;
    if (cursor >= got || (got - cursor) % 56) return;
    event_start = cursor;
    event_end = got;
    period = costume[0];
    actor = 1;
}

static void release_joint(HSD_JObj* j)
{
    if (!j) return;
    HSD_JObjReparent(j, NULL);
    HSD_JObjUnref(j);
}

static void change_fighter(int index)
{
    if (member == index) return;
    release_joint(fighter);
    fighter = HSD_JObjLoadJoint(cast[index]);
    member = index;
    playing = NULL;
    memset(bones, 0, sizeof bones);
    HSD_JObj* j = fighter;
    for (int i = 0; j && i < 140; ++i) {
        bones[i] = j;
        if (!(j->flags & JOBJ_INSTANCE) && j->child) j = j->child;
        else {
            while (j && !j->next) j = j->parent;
            if (j) j = j->next;
        }
    }
    if (fighter) HSD_JObjAddChild(world, fighter);
}

static HSD_JObj* start_model(int i, EF_EffectDesc* d)
{
    release_joint(models[i]);
    HSD_JObj* m = models[i] = HSD_JObjLoadJoint(DP(d->model_desc.joint));
    if (!m) return NULL;
    /* efLib_Create encodes the depth rule in the fractional lifetime. */
    if ((u32) (10.0f * d->lifetime) % 10) lb_80011C18(m, RENDER_ZMODE_ALWAYS);
    HSD_JObjAddAnimAll(m, DP(d->model_desc.animjoint), DP(d->model_desc.matanim_joint),
                      DP(d->model_desc.shapeanim_joint));
    HSD_JObjReqAnimAll(m, 0);
    HSD_JObjAddChild(world, m);
    return m;
}

static Vec3 vector_at(int* v)
{
    return (Vec3){ v[0] * .001f, v[1] * .001f, v[2] * .001f };
}

static HSD_JObj* bone(int index)
{
    return index >= 0 && index < 140 ? bones[index] : NULL;
}

/* Ground bursts and flashes requested by the fighter script use EfCo,
 * independent of the editable file. Match efAsync's flat-floor spawns. */
static void common_event(int* e)
{
    int id = e[2], model = -1, turn = 0, generator = -1;
    switch (id) {
    case 0x3F3: generator = 11; break;
    case 0x3F4: generator = 72; break;
    case 0x3F5: case 0x3F6: case 0x3F7: case 0x3F8: case 0x3F9: case 0x3FA:
        model = 16 + id - 0x3F5; turn = id != 0x3F6 && id != 0x3FA; break;
    case 0x3FD: model = 3; turn = 1; break;
    case 0x3FF: model = 5; turn = 1; break;
    case 0x404: model = 24; break;
    case 0x406: model = 4; break;
    case 0x407: generator = 60; break;
    case 0x412: case 0x413:
        if (bone(e[3]) && common_models())
            hsd_8039EFAC(0, 0, id == 0x412 ? 19 : 55, bone(e[3]));
        return;
    default: return;
    }
    EF_EffectDesc* table = common_models();
    if (!table || !bone(e[3])) return;
    Vec3 rel = { e[4] * .003906f, e[5] * .003906f, e[6] * .003906f }, at;
    lb_8000B1CC(bone(e[3]), &rel, &at);
    if (generator >= 0) { efLib_CreateGenerator(generator, &at); return; }
    for (int i = MODEL_COUNT; i < TOTAL_MODELS; ++i) {
        if (models[i]) continue;
        HSD_JObj* m = start_model(i, table + model);
        if (!m) return;
        HSD_JObjSetTranslate(m, &at);
        joints[i] = -1;
        offsets[i] = at;
        ends[i] = tick + (int)table[model].lifetime;
        angles[i] = (Vec3){0, turn ? facing : 0, 0};
        sizes[i] = (Vec3){1,1,1};
        HSD_JObjAnimAll(m);
        return;
    }
}

static void action_events(void)
{
    if (!tick) {
        event_at = event_start;
        for (int i = 0; i < TOTAL_MODELS; ++i) {
            release_joint(models[i]);
            models[i] = NULL;
        }
    }
    while (event_at < event_end && mu_mods_u32_at(costume + event_at) == tick) {
        int e[14];
        for (int k = 0; k < 14; ++k) e[k] = mu_mods_u32_at(costume + event_at + 4 * k);
        if (e[1] == 6) break;
        event_at += 56;
        int i = e[2];
        switch (e[1]) {
        case 0: // Action change, restart or hit stop.
            if ((unsigned)i >= costume[2] || (unsigned)e[3] >= costume[3]) break;
            root_motion = e[5];
            change_fighter(i);
            if (fighter) pose(clips[e[3]], e[4] * .001f);
            break;
        case 1: // Movement and facing supplied by the match physics callbacks.
            position = vector_at(e + 2);
            facing = e[5] * .001f;
            body_scale = e[6] * .001f;
            tilt = e[7] * .001f;
            break;
        case 2: {
            if ((unsigned)i >= 32 || !(model_mask & (1u << i))) break;
            HSD_JObj* m = start_model(i, descriptors + i);
            if (!m) break;
            ends[i] = e[3];
            joints[i] = e[4];
            offsets[i] = vector_at(e + 5);
            HSD_JObjSetTranslate(m, &offsets[i]);
            if (!joints[i]) {
                offsets[i].x -= position.x;
                offsets[i].y -= position.y;
                offsets[i].z -= position.z;
            }
            angles[i] = vector_at(e + 8);
            sizes[i] = vector_at(e + 11);
            // efSync and efAlt sample frame zero as they drain the spawn queue.
            HSD_JObjAnimAll(m);
            break;
        }
        case 3: { // Direct particle request. Children come from its own program.
            HSD_JObj* j = bone(e[3]);
            int item = e[10];
            Vec3 at = vector_at(e + 4);
            if ((unsigned)item < 16) {
                if (!items[item]) {
                    items[item] = HSD_JObjAlloc();
                    HSD_JObjAddChild(world, items[item]);
                }
                j = items[item];
                HSD_JObjSetTranslate(j, &at);
            }
            if (bank < 0 || bank != i / 1000) break;
            HSD_Generator* g = j ? hsd_8039EFAC(0, bank, i, j) : hsd_8039F05C(0, bank, i);
            if (g) {
                if (!j) g->pos = at;
                g->vel = vector_at(e + 7);
            }
            break;
        }
        case 5: // Native callbacks that rotate, stretch or move a model independently.
            if ((unsigned)i < 32) {
                if (joints[i] < 0) offsets[i] = vector_at(e + 3);
                angles[i] = vector_at(e + 6);
                sizes[i] = vector_at(e + 9);
            }
            break;
        case 4:
            if ((unsigned)i < 16 && items[i]) {
                Vec3 at = vector_at(e + 3);
                HSD_JObjSetTranslate(items[i], &at);
            }
            break;
        }
    }
    if (!fighter) return;
    HSD_JObjAnimAll(fighter);
    if (root_motion && bones[1]) {
        Vec3 zero = {0};
        HSD_JObjSetTranslate(bones[1], &zero);
    }
    HSD_JObjSetTranslate(fighter, &position);
    HSD_JObjSetRotationY(fighter, facing);
    Vec3 scale = {body_scale, body_scale, body_scale};
    HSD_JObjSetScale(fighter, &scale);
    if (bones[2]) HSD_JObjSetRotationX(bones[2], tilt);
    while (event_at < event_end && mu_mods_u32_at(costume + event_at) == tick) {
        int e[7];
        for (int k = 2; k < 7; ++k) e[k] = mu_mods_u32_at(costume + event_at + 4 * k);
        common_event(e);
        event_at += 56;
    }
    // Track the fighter with the camera, leaving particles in world units.
    float x = mu_fx_grid_beam() ? -3.4f : 0.2f;
    HSD_JObjSetTranslateX(preview, x - position.x * preview->scale.x);
    HSD_JObjSetTranslateY(preview, (mu_fx_grid_active() ? -13.85f : -12.9f) - position.y * preview->scale.y);
}

void mu_mods_paint_tick(int refresh)
{
    if (!preview) return;
    if (refresh) {
        clear_particles();
        HSD_JObjRemoveAll(preview);
        if (costume) HSD_Free(costume);
        if (common) HSD_Free(common);
        psCmdListArray[0] = 0;
        if (bank >= 0 && bank < 65) psCmdListArray[bank] = 0;
        common = costume = NULL;
        preview = NULL;
        return;
    }
    u32* old_seed = HSD_RandSeedPtr;
    HSD_RandSeedPtr = &seed;
    HSD_JObjReparent(world, NULL);
    HSD_JObjSetMtxDirtySub(world);
    if (!tick) {
        seed = 223;
        clear_particles();
        if (!actor) {
            HSD_JObjReqAnimAll(world, 0);
            if (!world->child || solo) {
                for (int i = 0; i < gen_count; ++i) hsd_8039F05C(0, bank, generators[i]);
            }
        }
    }
    HSD_JObjSetDPtclCallback(spawn_key);
    if (actor) action_events();
    for (int i = 0; i < TOTAL_MODELS; ++i) {
        HSD_JObj* m = models[i];
        if (!m) continue;
        if (actor && tick >= ends[i]) {
            release_joint(m);
            models[i] = NULL;
            continue;
        }
        HSD_JObjAnimAll(m);
        if (!actor) HSD_JObjSetRotationY(m, 1.5707963f);
        else {
            HSD_JObjSetRotationX(m, angles[i].x);
            HSD_JObjSetRotationY(m, angles[i].y);
            HSD_JObjSetRotationZ(m, angles[i].z);
            HSD_JObjSetScale(m, &sizes[i]);
            if (!bone(joints[i])) {
                HSD_JObjSetTranslate(m, &offsets[i]);
                continue;
            }
            HSD_JObj* j = bones[joints[i]];
            HSD_JObjSetupMatrix(j);
            Vec3 at = {j->mtx[0][3], j->mtx[1][3], j->mtx[2][3]};
            if (!joints[i]) {
                at.x += offsets[i].x;
                at.y += offsets[i].y;
                at.z += offsets[i].z;
            }
            HSD_JObjSetTranslate(m, &at);
        }
    }
    HSD_JObjSetDPtclCallback(NULL);
    hsd_8039CEAC(0xFFFE0000);
    hsd_8039EE24(0xFFFE0000);
    HSD_JObjReparent(world, preview);
    HSD_JObjSetMtxDirtySub(world);
    HSD_RandSeedPtr = old_seed;
    tick = (tick + 1) % period;
}

void mu_mods_paint_preview(HSD_JObj* row)
{
    unsigned char ask[] = { SUB_PICTURE, 0, 0 };
    unsigned char* buf = pic_bytes[0];
    HSD_Archive* arc = &pic_archive[0];
    unsigned got, size, mask;
    if (!row) { preview = NULL; common = costume = NULL; return; }
    if (preview) return;
    mu_mods_pic_card[0] = mu_mods_pic_card[1] = -1;
    pic_joint[0] = pic_joint[1] = NULL;
    if (!mu_mods_ask(ask, sizeof ask, buf, PIC_CAP, &got) || got < 12 || (buf[0] != 1 && buf[0] != 2)) return;
    const int article = buf[0] == 2;
    mask = mu_mods_u32_at(buf + 1);
    size = mu_mods_u32_at(buf + 5);
    if (size > got - 12 || size < 40) return;
    chips = buf[9 + size];
    selected_chip = buf[10 + size];
    unsigned at = 11 + size + 4 * chips;
    if (chips > 16 || at >= got) return;
    memcpy(pic_bytes[1], buf + 11 + size, 4 * chips);
    solo = buf[at++];
    gen_count = 0;
    for (; at + 4 <= got && gen_count < 32; at += 4)
        generators[gen_count++] = mu_mods_u32_at(buf + at);
    memmove(buf, buf + 9, size);
    if (HSD_ArchiveParse(arc, buf, size) != 0) return;
    /* A checked fighter joint can use the same viewer without spawning an item.
     * The host sends its offset instead of an Ef model mask. */
    static EF_EffectDesc single;
    descriptors = (EF_EffectDesc*) (arc->data + 8);
    if (article) {
        if (gen_count || mask > arc->header.data_size || sizeof(HSD_Joint) > arc->header.data_size - mask) return;
        DISC_SET(single.model_desc.joint, arc->data + mask);
        descriptors = &single;
        mask = 1;
    }
    /* Short list rebuilds can keep the same scene and camera. */
    HSD_GObj* link = HSD_GObjPLinkHead[15];
    while (link && link->render_cb != draw_preview) link = link->next;
    if (!link) {
        link = GObj_Create(14, 15, 0);
        if (!link) return;
        GObj_SetupGXLink(link, draw_preview, 0x39, 1);
        hsd_8039D354(0);
        hsd_80398A08(0);
        psInitAppSRT(0, sizeof(HSD_psAppSRT));
    }
    bank = gen_count ? generators[0] / 1000 : -1;
    if (bank >= 0 && bank < 65) {
        DISC_PTR(int)* banks = (void*) arc->data;
        int* cmd = DP(banks[0]);
        int* tex = DP(banks[1]);
        if (!cmd || !tex) return;
        psInitDataBankLocate((void*) cmd, (void*) tex, NULL);
        psInitDataBankLoad(bank, cmd, tex, NULL, NULL);
    }
    /* tylist's camera clips immediately below the last row. Use its full
     * ten-line window on this page. The camera is freed with the list. */
    for (HSD_GObj* g = HSD_GObjPLinkHead[2]; g; g = g->next) {
        if (g->obj_kind == HSD_GObj_CameraKind && (g->gxlink_prios & (1ULL << 0x39))) {
            HSD_CObj* camera = g->hsd_obj;
            camera->scissor.bottom = 0x18A;
        }
    }
    /* The gallery keeps an extra row beyond its clip for scrolling. */
    HSD_JObj* spare = row;
    for (int i = 0; spare && i < mu_mods_row_count; i++) spare = spare->next;
    if (spare) HSD_JObjSetFlagsAll(spare, JOBJ_HIDDEN);
    preview = HSD_JObjAlloc();
    world = HSD_JObjAlloc();
    HSD_JObjAddChild(row, preview);
    HSD_JObjAddChild(preview, world);
    actor = 0;
    period = mask ? 60 : 40;
    member = -1;
    fighter = NULL;
    memset(items, 0, sizeof items);
    memset(models, 0, sizeof models);
    model_mask = mask;
    if (!solo) load_actor();
    float scale = actor ? 0.125f : mask == 1 ? 0.135f : 0.16f;
    if (mu_fx_grid_active() && article) scale = 0.165f;
    HSD_JObjSetScaleX(preview, scale);
    HSD_JObjSetScaleY(preview, scale);
    HSD_JObjSetScaleZ(preview, scale);
    HSD_JObjSetTranslateX(preview, 1.1f);
    HSD_JObjSetTranslateY(preview, !mask || (solo && (article || mask == 2)) ? -11.55f : -12.9f);
    HSD_JObjSetTranslateZ(preview, 1.0f);
    if (!actor) {
        for (unsigned i = 0; i < 32 && 40 + (i + 1) * sizeof(EF_EffectDesc) <= size; ++i) {
            if (!(mask & (1u << i)) || !start_model(i, descriptors + i)) continue;
            float life = descriptors[i].lifetime;
            if (life > period && life < 240) period = (int) life;
        }
    }
    tick = 0;
    mu_mods_paint_tick(0);
}

static unsigned char tile_bytes[TILE_CAP] __attribute__((aligned(32)));
static HSD_Archive tile_archive;
static HSD_Joint* tile_joint;
static int tile_tried;

/* A picture archive of the host's reply (1, generation, size, the archive) into `buffer`. */
static HSD_Joint* take_picture_of(unsigned char* buffer, unsigned int capacity, HSD_Archive* archive, int row,
                                  unsigned int* generation, int pack);
static HSD_Joint* take_picture(unsigned char* buffer, unsigned int capacity, HSD_Archive* archive, int row,
                               unsigned int* generation)
{
    return take_picture_of(buffer, capacity, archive, row, generation, 0);
}

/* The gallery recycles ten rows and two spares. The list owns their joints.
 * Each 24x24 stock picture has a separate slice of the idle viewer buffer. */
void mu_mods_folder_icon(HSD_JObj* row, int card)
{
    enum { ICON_BYTES = 4096 };
    static struct { HSD_JObj *row, *icon; int card; } slots[LIST_LINES + 2];
    if (!row) {
        memset(slots, 0, sizeof slots);
        return;
    }
    for (int i = 0; i < LIST_LINES + 2; ++i) {
        if (slots[i].row && slots[i].row != row) continue;
        if (slots[i].row && slots[i].card == card) return;
        if (slots[i].icon) HSD_JObjRemove(slots[i].icon);
        slots[i].row = row;
        slots[i].card = card;
        mu_mods_pic_card[1] = -1;
        pic_joint[1] = NULL;
        unsigned generation;
        HSD_Joint* joint = take_picture(pic_bytes[1] + i * ICON_BYTES, ICON_BYTES, &pic_archive[1], card, &generation);
        HSD_JObj* icon = slots[i].icon = joint ? HSD_JObjLoadJoint(joint) : NULL;
        if (!icon) return;
        HSD_JObjSetScaleX(icon, 1.15f);
        HSD_JObjSetTranslateX(icon, -8.1f);
        HSD_JObjSetTranslateY(icon, -0.5f);
        HSD_JObjSetTranslateZ(icon, 0.1f);
        HSD_JObjAddChild(row, icon);
        return;
    }
}

/* `pack`: a pack's row's own picture (13 [row] 1). */
static HSD_Joint* take_picture_of(unsigned char* buffer, unsigned int capacity, HSD_Archive* archive, int row,
                                  unsigned int* generation, int pack)
{
    unsigned char p[4];
    unsigned int got = 0, size;
    HSD_Joint* joint;
    p[0] = SUB_PICTURE;
    p[1] = (unsigned char) (row >> 8);
    p[2] = (unsigned char) row;
    p[3] = 1;
    if (!mu_mods_ask(p, pack ? 4 : 3, buffer, capacity, &got) || got < 9 || buffer[0] != 1) return NULL;
    size = mu_mods_u32_at(buffer + 5);
    if (size < 0x20 || size > got - 9) return NULL;
    *generation = mu_mods_u32_at(buffer + 1);
    memmove(buffer, buffer + 9, size);
    if (HSD_ArchiveParse(archive, buffer, size) != 0) return NULL;
    joint = HSD_ArchiveGetPublicAddress(archive, "mu_mods_picture_joint");
    if (joint == NULL) OSReport("[mods] a picture without its joint (%u bytes)\n", size);
    return joint;
}

static HSD_Joint* tile(void)
{
    unsigned int generation;
    if (!tile_tried) {
        tile_tried = 1;
        tile_joint = take_picture(tile_bytes, TILE_CAP, &tile_archive, 0xFFFF, &generation);
        if (tile_joint == NULL) OSReport("[mods] the stand's plain tile did not load\n");
    }
    return tile_joint;
}

HSD_Joint* mu_mods_gallery_joint(int row)
{
    if (!mu_mods_gallery_running()) return NULL;
    mu_mods_pic_shown = -1;
    if (row >= 0 && row < mu_mods_row_count && (mu_mods_rows[row].kind == ROW_CARD || mu_mods_rows[row].kind == ROW_PACK) &&
        mu_mods_view.pack == (mu_mods_rows[row].kind == ROW_PACK))
    {
        int b;
        for (b = 0; b < 2; b++) {
            if (pic_joint[b] != NULL && mu_mods_pic_card[b] == mu_mods_rows[row].card && mu_mods_view.card == mu_mods_rows[row].card &&
                pic_generation[b] == mu_mods_view.pic_generation)
            {
                mu_mods_pic_shown = b;
                return pic_joint[b];
            }
        }
    }
    return tile();
}

/* Where the picture stands: the trophy data's fields (Toy_803060BC) 0 to 5 and the panel icon (8). */
int mu_mods_gallery_placement(int field, float* value)
{
    if (!mu_mods_gallery_running()) return 0;
    switch (field) {
    case 0: case 2: *value = 0.0f; return 1;
    case 1: *value = 0.6f; return 1;
    case 3: *value = 11.0f; return 1;
    case 4: *value = 1.0f; return 1;
    case 5: *value = 180.0f; return 1;  /* Face the trophy camera with the readable side. */
    case 8: *value = 0.0f; return 1;
    default: return 0;
    }
}

/* The row's picture (a card's, or a pack's own) into the free buffer when the stand does not show the
 * one the host has now (fetched once per generation); mu_mods_view.redraw when the stand should show it. */
static int load_picture(int row);
void mu_mods_want_picture(int row)
{
    const Row* r = &mu_mods_rows[row];
    const int b = mu_mods_pic_shown;
    if (mu_mods_view.pic_status == ST_LOADING) return;
    if (b < 0 || mu_mods_pic_card[b] != r->card || pic_generation[b] != mu_mods_view.pic_generation) {
        const int other = b == 0 ? 1 : 0;
        if (!(mu_mods_pic_card[other] == r->card && pic_generation[other] == mu_mods_view.pic_generation && pic_joint[other] != NULL)) {
            if (load_picture(row)) mu_mods_view.redraw = 1;
        } else {
            mu_mods_view.redraw = 1;
        }
    }
}

/* The free buffer gets the row's picture; 1 when the stand should show it now. */
static int load_picture(int row)
{
    const int b = mu_mods_pic_shown == 0 ? 1 : 0;
    unsigned int generation = 0;
    pic_joint[b] = NULL;
    mu_mods_pic_card[b] = -1;
    pic_joint[b] = take_picture_of(pic_bytes[b], PIC_CAP, &pic_archive[b], mu_mods_rows[row].card, &generation,
                                   mu_mods_rows[row].kind == ROW_PACK);
    if (pic_joint[b] == NULL) return 0;
    mu_mods_pic_card[b] = mu_mods_rows[row].card;
    pic_generation[b] = generation;
    mu_mods_view.pic_generation = generation;
    return 1;
}
