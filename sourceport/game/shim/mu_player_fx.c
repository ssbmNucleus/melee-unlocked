/* The retail archive anchors its selected draw payloads. No extra banks,
 * generators, animation objects, or simulation heap allocations are made.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <string.h>

#include <dolphin/os.h>
#include <dolphin/gx.h>
#include <sysdolphin/baselib/state.h>
#include <sysdolphin/baselib/pobj.h>
#include <melee/ef/eflib.h>
#include <melee/ef/types.h>
#include <melee/ft/types.h>
#include <melee/it/types.h>
#include <melee/it/kinds/itlinkhookshot.h>
#include <sysdolphin/baselib/archive.h>
#include <sysdolphin/baselib/aobj.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/lobj.h>
#include <sysdolphin/baselib/psstructs.h>

#include <mu_player_fx.h>
#include <mu_effect_mesh.h>
#include <mu_test_env.h>
#include <mu_wire_calls.h>

unsigned int mu_online_effect_trace_loads(void);
int mu_replay_match_frame(void);
unsigned int mu_mem1_size(void);
/* Host C runtime. The game's MSL library has no calloc. */
void* calloc(size_t count, size_t size);

enum { PORTS = 4, MAX_BINDINGS = 32 };
typedef struct {
    const u8* base;
    u32 data_size;
    u8* records;
    u8* end;
    char file[32];
    bool shared;
} Binding;

static Binding bindings[MAX_BINDINGS];
/* GX references console addresses from the game image or MEM1. The aligned
 * image range is demand-zero and the active prefix holds only picked bytes. */
static u8 draw_storage[MU_FX_LIMIT] __attribute__((aligned(MU_FX_ALIGN)));
static unsigned binding_count, retained;
// Only drawing needs the loop count. The live retail AObj gives the
// phase (including hit pauses) but wraps at its own, often different end.
typedef struct {
    const HSD_JObj* root;
    const u8* data;
    int frame;
    unsigned phase, age;
} DrawClock;
static DrawClock draw_clocks[64];
static int spawn_owner = -1;
static int draw_owner = -1;
static bool trace;
unsigned char mu_fx_particle_picks;

/* HSD_ObjAlloc gives each live particle a nonoverlapping sizeof(HSD_Particle)
 * slot in MEM1. Dividing its offset by that size gives a unique bucket even
 * when the allocator interleaves particle slots with other objects. The
 * sidecar uses host memory, and only its draw endpoints join the checkpoints. */
typedef struct {
    u32 lifetime;
    GXColor from[2], to[2];
    unsigned channels;
} ParticleDraw;
static ParticleDraw* particle_draws;
static unsigned particle_draw_count, particle_trace;
MU_EXCLUSIONS(player_fx, MU_EXCLUDE(draw_clocks), MU_EXCLUDE(draw_storage), MU_EXCLUDE(bindings), MU_EXCLUDE(binding_count), MU_EXCLUDE(retained),
              MU_EXCLUDE(spawn_owner), MU_EXCLUDE(draw_owner), MU_EXCLUDE(trace), MU_EXCLUDE(mu_fx_particle_picks),
              MU_EXCLUDE(particle_draws), MU_EXCLUDE(particle_draw_count), MU_EXCLUDE(particle_trace))

static unsigned particle_bytes(void)
{
    return particle_draw_count * sizeof(*particle_draws);
}

static u8* particle_dirty_pages(void)
{
    return (unsigned char*) particle_draws + particle_bytes();
}

static unsigned particle_pages(void)
{
    return (particle_bytes() + MU_SNAPSHOT_PAGE_SIZE - 1) / MU_SNAPSHOT_PAGE_SIZE;
}

static void particle_init(unsigned mem1_size)
{
    if (!particle_draw_count) {
        particle_draw_count = (mem1_size + sizeof(HSD_Particle) - 1) / sizeof(HSD_Particle);
        particle_draws = calloc(1, particle_bytes() + particle_pages());
    }
}

static void particle_forget(void)
{
    if (mu_fx_particle_picks) {
        memset(particle_draws, 0, particle_bytes());
        memset(particle_dirty_pages(), 1, particle_pages());
    }
    mu_fx_particle_picks = 0;
}

static void particle_enable(unsigned mem1_size)
{
    particle_init(mem1_size);
    mu_fx_particle_picks = particle_draws != NULL;
}

static u32 read32(const u8* p)
{
    return (u32) p[0] << 24 | (u32) p[1] << 16 | (u32) p[2] << 8 | p[3];
}

void mu_fx_reset(void)
{
    memset(draw_clocks, 0, sizeof(draw_clocks));
    memset(bindings, 0, sizeof(bindings));
    binding_count = retained = 0;
    spawn_owner = draw_owner = -1;
    trace = mu_test_getenv("MELEE_TEST_TRACE_EFFECT_PICKS") != NULL;
    particle_forget();
    particle_trace = 0;
}

void mu_fx_bind(const char* file, const HSD_Archive* archive, const void* root)
{
    u8 request[35], header[MUW_CALL_REPLY_CAPACITY];
    unsigned int got = 0;
    const size_t length = strlen(file);
    if (archive == NULL || archive->data == NULL || root == NULL ||
        length >= sizeof(bindings[0].file) || binding_count == MAX_BINDINGS) return;
    for (unsigned i = 0; i < binding_count; ++i) {
        if (bindings[i].base == archive->data && strcmp(bindings[i].file, file) == 0) return;
    }
    request[0] = MUW_MOD_BROWSER_OP_PLAYER_FX;
    request[1] = 0;
    request[2] = mu_online_rules_local_port() + 1;
    memcpy(request + 3, file, length);
    if (mu_online_abi_command(MU_CMD_MOD_BROWSER, request, 3 + length, header, sizeof(header), &got) != 0 ||
        got != MU_FX_HEADER) return;
    const unsigned size = read32(header);
    const unsigned capacity = size < MUW_CALL_REPLY_CAPACITY ? MUW_CALL_REPLY_CAPACITY : size;
    const bool shared = read32(header + 16) != 0;
    if (size <= MU_FX_HEADER || size & (MU_FX_ALIGN - 1) || capacity > MU_FX_LIMIT - retained ||
        read32(header + 8) != archive->header.file_size ||
        (uintptr_t) root - (uintptr_t) archive->data != read32(header + 4)) return;

    u8* bytes = draw_storage + retained;
    request[1] = 1;
    if (mu_online_abi_command(MU_CMD_MOD_BROWSER, request, 3 + length, bytes, capacity, &got) != 0 ||
        got != size || memcmp(bytes, header, MU_FX_HEADER) != 0) return;
    u8* end = bytes + size;
    const u8* at = bytes + MU_FX_HEADER;
    bool colors = false;
    for (unsigned i = 0; i < read32(header + 12); ++i) {
        if (end - at < MU_FX_RECORD) return;
        const unsigned offset = read32(at), count = read32(at + 4);
        if (offset >= archive->header.data_size || count == 0 ||
            count > (unsigned) (end - at - MU_FX_RECORD) || read32(at + 8) >= MU_FX_KINDS) return;
        const unsigned kind = read32(at + 8);
        if (kind == MU_FX_MESH ? !mu_mesh_valid(at + MU_FX_RECORD, count) :
            kind == MU_FX_SHINE ? count != MU_FX_SHINE_BYTES : count > archive->header.data_size - offset) return;
        const unsigned padded = (count + MU_FX_ALIGN - 1) & ~(MU_FX_ALIGN - 1);
        if (padded > (unsigned) (end - at - MU_FX_RECORD)) return;
        colors |= kind == MU_FX_PARTICLE_COLOR || kind == MU_FX_PARTICLE_HIDE;
        at += MU_FX_RECORD + padded;
    }
    if (at != end) return;

    Binding* binding = &bindings[binding_count++];
    binding->base = archive->data;
    binding->data_size = archive->header.data_size;
    binding->records = bytes + MU_FX_HEADER;
    binding->end = end;
    binding->shared = shared;
    memcpy(binding->file, file, length + 1);
    retained += size;
    if (colors) particle_enable(mu_mem1_size());
    if (trace) OSReport("[effect picks] %s retained %u bytes total=%u heap0=0\n", file, size, retained);
}

static int owner_of(const HSD_GObj* gobj)
{
    for (int depth = 0; gobj != NULL && gobj->user_data != NULL && depth < 5; ++depth) {
        switch (gobj->classifier) {
        case HSD_GOBJ_CLASS_FIGHTER: {
            const Fighter* fighter = gobj->user_data;
            return fighter->player_idx < PORTS ? fighter->player_idx + 1 : 0;
        }
        case HSD_GOBJ_CLASS_ITEM:
            gobj = ((const Item*) gobj->user_data)->owner;
            break;
        case HSD_GOBJ_CLASS_EFFECT:
            if (gobj->user_data_remove_func == efLib_remove_user_data)
                return ((const EF_Effect*) gobj->user_data)->x2A;
            return 0;
        default:
            return 0;
        }
    }
    return 0;
}

HSD_GObj* mu_fx_jobj_owner(HSD_JObj* joint)
{
    static const unsigned links[] = {
        HSD_GOBJ_PLINK_FIGHTER, HSD_GOBJ_PLINK_EFFECT_UNK0,
        HSD_GOBJ_PLINK_EFFECT_UNK1, HSD_GOBJ_PLINK_ITEM,
    };
    if (joint == NULL) return NULL;
    while (joint->parent != NULL) joint = joint->parent;
    if (!joint->mu_fx_gobj) return NULL;
    if (joint->mu_fx_gobj != HSD_JOBJ_SHARED_GOBJ) {
        HSD_GObj* gobj = (HSD_GObj*) MU_Z(joint->mu_fx_gobj);
        for (unsigned i = 0; i < sizeof(links) / sizeof(*links); ++i)
            if (gobj->p_link == links[i]) return gobj;
        return NULL;
    }
    for (unsigned i = 0; i < sizeof(links) / sizeof(*links); ++i) {
        for (HSD_GObj* g = HSD_GObjPLinkHead[links[i]]; g != NULL; g = g->next) {
            if (g->hsd_obj == joint) return g;
        }
    }
    return NULL;
}

int mu_fx_scope_begin(HSD_GObj* owner, int hint)
{
    const int saved = spawn_owner;
    if (hint >= 0) spawn_owner = hint;
    else if (owner != NULL) spawn_owner = owner_of(owner);
    else if (saved < 0) spawn_owner = owner_of(HSD_GObj_CurrentInvokedProcGObj);
    return saved;
}

void mu_fx_scope_end(int* saved)
{
    spawn_owner = *saved;
}

unsigned mu_fx_spawn_owner(void)
{
    return spawn_owner >= 0 ? spawn_owner : owner_of(HSD_GObj_CurrentInvokedProcGObj);
}

static Binding* binding_of(const void* source)
{
    const uintptr_t addr = (uintptr_t) source;
    for (unsigned i = binding_count; i != 0; --i) {
        Binding* binding = &bindings[i - 1];
        if (addr - (uintptr_t) binding->base < binding->data_size) return binding;
    }
    return NULL;
}

int mu_fx_has_draw_data(const void* source)
{
    return binding_of(source) != NULL;
}

static const u8* replacement(const void* source, unsigned kind, unsigned owner, unsigned track)
{
    Binding* binding = binding_of(source);
    if (!binding || owner > PORTS) return NULL;
    const unsigned offset = (uintptr_t) source - (uintptr_t) binding->base;
    const unsigned mask = binding->shared ? 1 : owner ? 1u << owner : 0;
    u8* matched = NULL;
    const u8* result = NULL;
    for (u8* at = binding->records; at < binding->end;) {
        const unsigned size = read32(at + 4);
        u8* data = at + MU_FX_RECORD;
        if (read32(at) == offset && read32(at + 8) == kind &&
            ((kind != MU_FX_TRACK && kind != MU_FX_KEYFRAME) || *data == track)) {
            matched = at;
            if (read32(at + 12) & mask) {
                result = data;
                break;
            }
        }
        at = data + ((size + MU_FX_ALIGN - 1) & ~(MU_FX_ALIGN - 1));
    }
    if (trace && matched != NULL && kind != MU_FX_PARTICLE_COLOR) {
        const unsigned bit = 1u << owner;
        const unsigned loads = mu_online_effect_trace_loads();
        u8* logged = matched + (loads ? 17 : 16);
        if (!(*logged & bit)) {
            *logged |= bit;
            OSReport("[effect draw] %s kind=%u port=%u %s offset=%x loads=%u\n",
                     binding->file, kind, owner, result ? "pick" : "Standard", offset, loads);
        }
    }
    return result;
}

const void* mu_fx_bytes(const void* source, unsigned kind, unsigned owner)
{
    const u8* selected = replacement(source, kind, owner, 0);
    return selected ? selected : source;
}

static ParticleDraw* particle_slot(u32 address)
{
    const unsigned slot = (address - 0x80000000u) / sizeof(HSD_Particle);
    return particle_draws && slot < particle_draw_count ? &particle_draws[slot] : NULL;
}

static ParticleDraw* particle_draw(const HSD_Particle* particle)
{
    ParticleDraw* draw = particle_slot(mu_addr32(particle));
    return draw && draw->lifetime && draw->lifetime == particle->mu_fx_lifetime ? draw : NULL;
}

static void particle_mark_dirty(const ParticleDraw* draw)
{
    const unsigned start = (const unsigned char*) draw - (const unsigned char*) particle_draws;
    unsigned char* dirty = particle_dirty_pages();
    dirty[start / MU_SNAPSHOT_PAGE_SIZE] = 1;
    dirty[(start + sizeof(*draw) - 1) / MU_SNAPSHOT_PAGE_SIZE] = 1;
}

void mu_fx_particle_remove(const HSD_Particle* particle)
{
    ParticleDraw* draw = particle_draw(particle);
    if (draw) {
        particle_mark_dirty(draw);
        memset(draw, 0, sizeof(*draw));
    }
}

int mu_fx_particle_recolored(const HSD_Particle* particle)
{
    return particle_draw(particle) != NULL ||
           (particle->cmdList && replacement(particle->cmdList, MU_FX_PARTICLE_HIDE, particle->mu_fx_owner, 0));
}

static GXColor particle_color(const HSD_Particle* particle, const ParticleDraw* draw, int env)
{
    const unsigned count = env ? particle->envColCount : particle->primColCount;
    const unsigned remain = env ? particle->envColRemain : particle->primColRemain;
    GXColor color = draw->to[env];
    if (count) {
        const int scale = 65536 * remain / count;
        u8* out = (u8*) &color;
        const u8* from = (const u8*) &draw->from[env];
        for (unsigned i = 0; i < 4; ++i)
            out[i] = ((out[i] << 16) + (from[i] - out[i]) * scale) >> 16;
    }
    return color;
}

void mu_fx_particle_command(const HSD_Particle* particle, const u8* timing, unsigned channels, int env)
{
    if (!particle->mu_fx_lifetime) return;
    const u8* operands = timing + 1 + ((*timing & 0x80) != 0);
    const u8* selected = replacement(operands, MU_FX_PARTICLE_COLOR, particle->mu_fx_owner, 0);
    ParticleDraw* draw = particle_draw(particle);
    if (!selected && (!draw || !(draw->channels & (1u << env)))) return;
    if (!draw) {
        draw = particle_slot(mu_addr32(particle));
        if (!draw) return;
        *draw = (ParticleDraw){.lifetime = particle->mu_fx_lifetime};
    }
    particle_mark_dirty(draw);

    if (!(draw->channels & (1u << env))) {
        draw->from[env] = env ? particle->envCol : particle->primCol;
        const unsigned count = env ? particle->envColCount : particle->primColCount;
        draw->to[env] = count ? (env ? particle->envColTarget : particle->primColTarget) : draw->from[env];
        draw->channels |= 1u << env;
    }
    draw->from[env] = draw->to[env] = particle_color(particle, draw, env);
    u8* to = (u8*) &draw->to[env];
    const u8* values = selected ? selected : operands;
    for (unsigned i = 0; i < 4; ++i)
        if (channels & (1u << i)) to[i] = *values++;
}

void mu_fx_particle_colors(const HSD_Particle* particle, GXColor* primary, GXColor* environment)
{
    if (particle->cmdList && replacement(particle->cmdList, MU_FX_PARTICLE_HIDE, particle->mu_fx_owner, 0)) {
        *primary = *environment = (GXColor){0};
        return;
    }
    const ParticleDraw* draw = particle_draw(particle);
    if (!draw) return;
    if (draw->channels & 1) *primary = particle_color(particle, draw, 0);
    if (draw->channels & 2) *environment = particle_color(particle, draw, 1);
    if (trace) {
        const unsigned loads = mu_online_effect_trace_loads();
        const unsigned bit = 1u << (particle->mu_fx_owner + (loads ? PORTS + 1 : 0));
        if (!(particle_trace & bit)) {
            particle_trace |= bit;
            OSReport("[particle color draw] port=%u primary=%02x%02x%02x%02x environment=%02x%02x%02x%02x loads=%u frame=%d\n",
                     particle->mu_fx_owner, primary->r, primary->g, primary->b, primary->a,
                     environment->r, environment->g, environment->b, environment->a, loads,
                     mu_replay_match_frame());
        }
    }
}

void mu_fx_particle_snapshot(MuSnapshotSidecar* sidecar)
{
    /* Lab and replay can keep using an engine opened before the first pick. */
    particle_init(mu_mem1_size());
    *sidecar = particle_draws ?
        (MuSnapshotSidecar){particle_draws, particle_bytes(), particle_dirty_pages()} :
        (MuSnapshotSidecar){0};
}

int mu_fx_draw_owner(const HSD_JObj* joint)
{
    HSD_GObj* current = HSD_GObj_804D7814;
    // A chain segment is its own draw object. Its anchor joint belongs to
    // the fighter, while the segment has no Item::owner.
    if (current && current->classifier == HSD_GOBJ_CLASS_ITEMLINK &&
        current->user_data && current->user_data_remove_func == it_802A2474)
        return owner_of(mu_fx_jobj_owner(((ItemLink*) current->user_data)->jobj));
    if (current != NULL && (current->classifier == HSD_GOBJ_CLASS_FIGHTER ||
                            current->classifier == HSD_GOBJ_CLASS_ITEM ||
                            current->classifier == HSD_GOBJ_CLASS_EFFECT))
        return owner_of(current);
    return owner_of(mu_fx_jobj_owner((HSD_JObj*) joint));
}

int mu_fx_model_scope(const HSD_JObj* joint)
{
    const int saved = draw_owner;
    draw_owner = binding_count && joint != NULL ? mu_fx_draw_owner(joint) : -1;
    return saved;
}

void mu_fx_model_unscope(int* saved)
{
    draw_owner = *saved;
}

const void* mu_fx_draw_bytes(const void* source, unsigned kind)
{
    return draw_owner >= 0 ? mu_fx_bytes(source, kind, draw_owner) : source;
}

static u32 draw_word(const void* word, unsigned owner, u32 live)
{
    const u8* replacement = mu_fx_bytes(word, MU_FX_COLOR, owner);
    const u32 selected = read32(replacement);
    const u32 changed = selected ^ read32(word);
    return (live & ~changed) | (selected & changed);
}

unsigned mu_fx_joint_flags(const HSD_JObj* joint)
{
    const HSD_Joint* desc = (const HSD_Joint*) joint->id;
    if (!binding_of(desc)) return joint->flags;
    return draw_word((const u8*) desc + 4, mu_fx_draw_owner(joint), joint->flags);
}

static u32 material_mode(const HSD_MObj* material, const HSD_DObjDesc* desc)
{
    if (desc == NULL) return material->rendermode;
    const HSD_MObjDesc* mdesc = DP(desc->mobjdesc);
    return draw_word((const u8*) mdesc + 4, draw_owner, material->rendermode);
}

unsigned mu_fx_dobj_flags(const HSD_DObj* dobj, const HSD_DObjDesc* desc)
{
    if (desc == NULL || dobj->mobj == NULL) return dobj->flags;
    const u32 original = dobj->mobj->rendermode & RENDER_BLENDING;
    const u32 selected = material_mode(dobj->mobj, desc) & RENDER_BLENDING;
    if (original == selected) return dobj->flags;
    return (dobj->flags & ~0xEu) | (selected == 0 ? 2 : selected == RENDER_XLU ? 8 : 4);
}

static void copy_changed(u8* live, const u8* retail, unsigned length)
{
    const u8* selected = mu_fx_draw_bytes(retail, MU_FX_COLOR);
    if (selected == retail) return;
    for (unsigned i = 0; i < length; ++i) {
        if (selected[i] != retail[i]) live[i] = selected[i];
    }
}

static void sample_color(void* out, enum_t type, HSD_ObjData* value)
{
    (void) type;
    *(float*) out = value->fv;
}

static float color_sample(const HSD_FObj* track, const u8* keys, float frame)
{
    HSD_FObj scratch = *track;
    scratch.next = NULL;
    scratch.ad_head = (u8*) keys;
    float value = -1;
    HSD_FObjReqAnimAll(&scratch, frame);
    HSD_FObjInterpretAnim(&scratch, &value, sample_color, 0);
    return value;
}

static u8 keyed_color(const HSD_AObj* anim, const HSD_FObj* track, const u8* keys, u8 live)
{
    if (keys == NULL || anim->flags & (AOBJ_FIRST_PLAY | AOBJ_NO_UPDATE)) return live;
    // Sampling a fresh, stack-only track must agree with retail's animation at
    // this frame. If the game's track has held an earlier sample, keep it.
    const float stock = color_sample(track, track->ad_head, anim->curr_frame);
    if (!(stock >= 0 && stock <= 1) || (u8) (255.0 * stock) != live) return live;
    const float picked = color_sample(track, keys + 1, anim->curr_frame);
    if (!(picked >= 0)) return live;
    return picked >= 1 ? 255 : (u8) (255.0 * picked);
}

/* Older image-only installs use the exporter's 16-unit quad. */
static void draw_shine(HSD_PObj* mesh, Mtx view, Mtx model, unsigned mode, const u8* pixels)
{
    GXTexObj tex;
    HSD_POBJ_METHOD(mesh)->setup_mtx(mesh, view, model, mode);
    GXInitTexObj(&tex, (void*) pixels, MU_FX_SHINE_SIDE, MU_FX_SHINE_SIDE, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&tex, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GXLoadTexObj(&tex, GX_TEXMAP0);
    GXSetNumChans(0);
    GXSetNumTexGens(1);
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GXSetNumTevStages(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
    GXSetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    GXSetCullMode(GX_CULL_NONE);
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    GXSetAlphaCompare(GX_GREATER, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32(-8, 8, 0); GXTexCoord2f32(0, 0);
    GXPosition3f32(8, 8, 0); GXTexCoord2f32(1, 0);
    GXPosition3f32(8, -8, 0); GXTexCoord2f32(1, 1);
    GXPosition3f32(-8, -8, 0); GXTexCoord2f32(0, 1);
    GXEnd();
    HSD_StateInvalidate(HSD_STATE_ALL);
}

static float mesh_coord(const u8* p, float unit)
{
    return (s16) ((p[0] << 8) | p[1]) * unit;
}

// The disc supplies the animated attachment matrix. No replacement pointers,
// display lists, state changes or callbacks are passed through to GX.
static unsigned mesh_tick(HSD_JObj* root, const u8* data)
{
    HSD_AObj* a = root->aobj;
    for (HSD_JObj* j = root->child; j && !a; j = j->next) a = j->aobj;
    int now = mu_replay_match_frame();
    unsigned phase = a && a->curr_frame >= 0 && a->curr_frame < 65536 ? (unsigned)a->curr_frame : 0;
    unsigned period = a && (a->flags & AOBJ_LOOP) && a->end_frame > 0 && a->end_frame < 65536 ?
                      (unsigned)a->end_frame : 0;
    DrawClock* clock = draw_clocks;
    for (unsigned i = 0; i < 64; ++i) {
        DrawClock* c = &draw_clocks[i];
        if (c->root == root && c->data == data) { clock = c; break; }
        if (!c->root || c->frame < clock->frame) clock = c;
    }
    unsigned elapsed = (unsigned)now - (unsigned)clock->frame;
    unsigned age = phase;
    if (clock->root == root && clock->data == data && now >= clock->frame && elapsed <= 8) {
        if (!a) age = clock->age + elapsed;
        else if (period) {
            unsigned delta = (phase + period - clock->phase) % period;
            if (delta <= elapsed) age = clock->age + delta;
        }
    }
    *clock = (DrawClock){root, data, now, phase, age};
    if (trace) OSReport("[effect pose] port=%d frame=%d phase=%u age=%u period=%u\n",
                        draw_owner, now, phase, age, period);
    return age;
}

static float pose_value(const u8* p)
{
    return (s32)read32(p) * (1.f / 65536);
}

static void draw_mesh(HSD_DObj* dobj, Mtx view, Mtx model, unsigned mode, const u8* data)
{
    HSD_PObj* mesh = dobj->pobj;
    const unsigned size = read32(data);
    if (size == 32) return; // The replacement has fewer draws.
    Mtx anchor;
    unsigned tick = 0;
    if (data[43] & 1) {
        HSD_JObj* root = HSD_JObjGetCurrent();
        if (!root) return;
        while (root->parent) root = root->parent;
        MTXConcat(view, root->mtx, anchor);
        tick = mesh_tick(root, data);
    }
    GXSetNumIndStages(0);
    GXSetTevDirect(GX_TEVSTAGE0);
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(1);
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GXSetNumTevStages(1);
    GXSetCullMode(GX_CULL_NONE);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    GXSetAlphaCompare(GX_GREATER, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GXSetZCompLoc(GX_FALSE);
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    for (unsigned at = 32; at < size;) {
        unsigned side = read32(data + at), length = read32(data + at + 4);
        unsigned matrices = 0;
        unsigned frames = data[at + 9], frame = 0;
        float sx = 1, sy = 1, tx = 0, ty = 0;
        HSD_TObj* base = dobj->mobj->tobj;
        bool lit = data[at+15] == 1, reflection = data[at+15] == 2;
        Mtx position;
        unsigned selector = data[at+14];
        bool overlay = selector >= 3;
        HSD_TObj* layer = base && selector != 1 ? base->next : base;
        const unsigned flags = data[at + 11], wrap = data[at + 12];
        const u8* pose = NULL;
        float uv[6];
        GXSetCullMode(data[at+13]);
        if (flags & 1) {
            unsigned count = data[at + 10] + 1;
            unsigned index = flags & 2 ? tick % count : tick < count ? tick : count - 1;
            // Sprite sheets include the initial empty tail, then a
            // repeating period with the previous burst still in flight.
            if ((flags & 16) && tick >= count) index = count/2 + tick % (count/2);
            unsigned extra = data[at+8], stride = mu_pose_stride(extra), blend = data[at+16];
            pose = data + at + 32 + index * stride;
            at += count * stride;
            if (!pose[77]) {
                at = (at + 32 + 4 * side * side * (frames ? frames : 1) + length + 31) & ~31u;
                continue;
            }
            frame = pose[76];
            Mtx local;
            for (unsigned k = 0; k < 12; ++k) local[k / 4][k % 4] = pose_value(pose + 4*k);
            for (unsigned k = 0; k < 6; ++k) uv[k] = pose_value(pose + 48 + 4*k);
            if (flags & 16) {
                // A sprite faces the camera at the live effect origin.
                MTXIdentity(position);
                for (unsigned k = 0; k < 3; ++k) position[k][3] = anchor[k][3];
            } else MTXConcat(anchor, local, position);
            if (!(flags & 16) && pose[80]) {
                for (unsigned k = 0; k < 3; ++k) {
                    float scale = 0;
                    for (unsigned j = 0; j < 3; ++j) scale += position[j][k] * position[j][k];
                    for (unsigned j = 0; j < 3; ++j)
                        position[j][k] = j == k ? __builtin_sqrtf(scale) : 0;
                }
            }
            GXSetCurrentMtx(GX_PNMTX0);
            GXLoadPosMtxImm(position, GX_PNMTX0);
            if (extra) {
                matrices = extra + 1;
                for (unsigned i = 0; i < extra; ++i) {
                    const u8* joint = pose + MU_POSE_BYTES + 48*i;
                    Mtx m;
                    for (unsigned k = 0; k < 12; ++k) local[k/4][k%4] = pose_value(joint + 4*k);
                    MTXConcat(anchor, local, m);
                    GXLoadPosMtxImm(m, 3*(i+1));
                }
            }
            GXSetZMode((flags & 16) || !pose[80], GX_LEQUAL, flags & 4 ? GX_FALSE : GX_TRUE);
            GXSetBlendMode(GX_BM_BLEND, blend ? (blend >> 3) & 7 : GX_BL_SRCALPHA,
                           blend ? blend & 7 : flags & 8 ? GX_BL_ONE : GX_BL_INVSRCALPHA, GX_LO_CLEAR);
            GXSetAlphaCompare(blend ? GX_ALWAYS : GX_GREATER, 0, GX_AOP_AND, GX_ALWAYS, 0);
        } else if (frames && layer && layer->imagetbl && frames == layer->mu_n_imagetbl) {
            DISC_PTR(struct HSD_ImageDesc)* images = (void*) layer->imagetbl;
            for (unsigned i = 0; i < frames; ++i)
                if (DP(images[i]) == layer->imagedesc) frame = i;
            if (selector && layer->aobj && layer->aobj->curr_frame >= 0 && layer->aobj->curr_frame < 16)
                frame = data[at + 16 + (unsigned)layer->aobj->curr_frame];
            if (layer->scale.x && layer->scale.y) {
                sx = layer->repeat_s / layer->scale.x;
                sy = layer->repeat_t / layer->scale.y;
                tx = layer->translate.x;
                ty = layer->translate.y;
            }
        }
        if (!pose && data[at + 8] && mesh && pobj_type(mesh) == POBJ_ENVELOPE) {
            for (HSD_SList* e = mesh->u.envelope_list; e && matrices < 10; e = e->next) ++matrices;
        }
        if (matrices && !pose) HSD_POBJ_METHOD(mesh)->setup_mtx(mesh, view, model, mode);
        else if (!pose) {
            GXSetCurrentMtx(GX_PNMTX0);
            GXLoadPosMtxImm(model, GX_PNMTX0);
        }
        GXSetVtxDesc(GX_VA_PNMTXIDX, matrices ? GX_DIRECT : GX_NONE);
        GXSetVtxDesc(GX_VA_NRM, lit ? GX_DIRECT : GX_NONE);
        if (lit) {
            HSD_LObj* ambient = HSD_LObjGetActiveByID(0x100);
            GXColor c = {0, 0, 0, 255};
            if (ambient && (ambient->flags & 4)) {
                c.r = ambient->color.r * data[at+16] / 255;
                c.g = ambient->color.g * data[at+17] / 255;
                c.b = ambient->color.b * data[at+18] / 255;
            }
            GXSetChanAmbColor(GX_COLOR0, c);
            GXSetChanCtrl(GX_COLOR0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX,
                          HSD_LObjGetLightMaskDiffuse(), GX_DF_CLAMP, GX_AF_NONE);
            GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
            GXLoadNrmMtxImm(model, GX_PNMTX0);
        } else GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
        const u8* diffuse = data + at + 20;
        if (mesh) mesh = mesh->next;
        at += 32;
        if (side) {
            GXTexObj tex;
            GXInitTexObj(&tex, (void*) (data + at + frame * 4 * side * side), side, side, GX_TF_RGBA8,
                         pose ? wrap & 3 : frames ? GX_CLAMP : GX_REPEAT,
                         pose ? wrap >> 2 : frames ? GX_CLAMP : GX_REPEAT, GX_FALSE);
            GXInitTexObjLOD(&tex, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
            GXLoadTexObj(&tex, GX_TEXMAP0);
            at += 4 * side * side * (frames ? frames : 1);
        }
        GXSetTevOrder(GX_TEVSTAGE0, side ? GX_TEXCOORD0 : GX_TEXCOORD_NULL,
                      side ? GX_TEXMAP0 : GX_TEXMAP_NULL, GX_COLOR0A0);
        GXSetTevOp(GX_TEVSTAGE0, side ? GX_MODULATE : GX_PASSCLR);
        bool ramp = pose && !(flags & 16) && side && pose[81];
        GXSetNumTevStages(ramp || overlay ? 2 : 1);
        GXSetNumTexGens(overlay ? 2 : 1);
        GXSetVtxDesc(GX_VA_TEX1, overlay ? GX_DIRECT : GX_NONE);
        if (reflection) GXSetTevOp(GX_TEVSTAGE0, GX_REPLACE);
        if (overlay) {
            GXTexObj ground;
            GXInitTexObj(&ground, (void*) (data+at), wrap, wrap, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
            GXInitTexObjLOD(&ground, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
            GXLoadTexObj(&ground, GX_TEXMAP1);
            at += 4 * wrap * wrap;
            GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX1, GX_TEX_ST, GX_F32, 0);
            GXSetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX1, GX_IDENTITY);
            GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
            GXSetTevOp(GX_TEVSTAGE0, GX_REPLACE);
            GXSetTevDirect(GX_TEVSTAGE1);
            GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
            GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
            GXSetTevOp(GX_TEVSTAGE1, GX_MODULATE);
            if (selector == 3) {
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_TEXC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
            }
        } else if (ramp) {
            GXColor light = {pose[82],pose[83],pose[84],pose[85]};
            GXColor dark = {pose[86],pose[87],pose[88],pose[89]};
            GXSetTevColor(GX_TEVREG1, light);
            GXSetTevColor(GX_TEVREG2, dark);
            GXSetTevOp(GX_TEVSTAGE0, GX_REPLACE);
            GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_C2, GX_CC_C1, GX_CC_TEXC, GX_CC_ZERO);
            GXSetTevDirect(GX_TEVSTAGE1);
            GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
            GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
            GXSetTevOp(GX_TEVSTAGE1, GX_PASSCLR);
            if (pose[79]) {
                GXColor weight = {pose[78],pose[78],pose[78],pose[78]};
                GXSetTevColor(GX_TEVREG0, weight);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_RASC, GX_CC_CPREV, GX_CC_C0, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_RASA, GX_CA_APREV, GX_CA_A0, GX_CA_ZERO);
            } else {
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_APREV, GX_CA_RASA, GX_CA_ZERO);
            }
        } else if (pose && side && pose[79]) {
            if (pose[78] == 255) GXSetTevOp(GX_TEVSTAGE0, GX_REPLACE);
            else {
                GXColor weight = {pose[78], pose[78], pose[78], pose[78]};
                GXSetTevColor(GX_TEVREG0, weight);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_RASC, GX_CC_TEXC, GX_CC_C0, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_RASA, GX_CA_TEXA, GX_CA_A0, GX_CA_ZERO);
            }
        }
        const unsigned end = at + length;
        while (at < end) {
            unsigned primitive = read32(data + at);
            unsigned n = primitive & 65535;
            at += 4;
            if (flags & 16) {
                at += 16 * read32(pose+80);
                n = read32(pose+84);
            }
            GXBegin(primitive >> 16, GX_VTXFMT0, n);
            for (; n; --n, at += 16) {
                const u8* v = data + at;
                if (matrices) GXMatrixIndex1u8(v[10] < 3 * matrices && !(v[10] % 3) ? v[10] : 0);
                GXPosition3f32(mesh_coord(v, 1.f/32), mesh_coord(v + 2, 1.f/32), mesh_coord(v + 4, 1.f/32));
                float s = mesh_coord(v + 6, 1.f/1024), t = mesh_coord(v + 8, 1.f/1024);
                if (reflection) {
                    float normal[3] = {0};
                    for (unsigned j = 0; j < 3; ++j) {
                        float length = 0;
                        for (unsigned k = 0; k < 3; ++k) length += position[k][j]*position[k][j];
                        if (length > .000001f)
                            for (unsigned k = 0; k < 3; ++k)
                                normal[k] += position[k][j] * (s8)v[6+j] / length;
                    }
                    float length = __builtin_sqrtf(normal[0]*normal[0] + normal[1]*normal[1] + normal[2]*normal[2]);
                    float half = length > 0 ? .5f / length : 0;
                    s = .5f + normal[0]*half;
                    t = .5f - normal[1]*half;
                }
                if (pose && !(flags & 16)) {
                    GXColor4u8(v[12]*pose[72]/255, v[13]*pose[73]/255, v[14]*pose[74]/255, v[15]*pose[75]/255);
                    GXTexCoord2f32(uv[0]*s + uv[1]*t + uv[2], uv[3]*s + uv[4]*t + uv[5]);
                } else {
                    if (lit) {
                        GXPosition3f32((s8)v[12]/127.f, (s8)v[13]/127.f, (s8)v[14]/127.f);
                        GXColor4u8(diffuse[0], diffuse[1], diffuse[2], diffuse[3]);
                    } else GXColor4u8(v[12], v[13], v[14], v[15]);
                    GXTexCoord2f32((s - tx) * sx, (t - ty) * sy);
                    if (overlay) GXTexCoord2f32(mesh_coord(v+12, 1.f/1024), mesh_coord(v+14, 1.f/1024));
                }
            }
            GXEnd();
            at = end;
        }
        at = (at + 31) & ~31u;
    }
    HSD_StateInvalidate(HSD_STATE_ALL);
}

void mu_fx_disp_dobj(HSD_DObj* dobj, const HSD_DObjDesc* desc, Mtx view, Mtx model, unsigned mode)
{
    HSD_MObj* mobj = dobj->mobj;
    if (desc == NULL || mobj == NULL || mode & RENDER_SHADOW) {
        HSD_DOBJ_METHOD(dobj)->disp(dobj, view, model, mode);
        return;
    }
    const HSD_MObjDesc* mdesc = DP(desc->mobjdesc);
    const u8* mesh = replacement(desc, MU_FX_MESH, draw_owner, 0);
    if (mesh) {
        draw_mesh(dobj, view, model, mode, mesh);
        return;
    }
    const u8* pixels = replacement(desc, MU_FX_SHINE, draw_owner, 0);
    if (pixels && dobj->pobj) {
        draw_shine(dobj->pobj, view, model, mode, pixels);
        return;
    }
    const u32 saved_mode = mobj->rendermode;
    HSD_Material saved_mat = *mobj->mat;
    HSD_PEDesc saved_pe;
    mobj->rendermode = material_mode(mobj, desc);
    copy_changed((u8*) mobj->mat, (const u8*) DP(mdesc->mat), 12);
    if (mobj->pe != NULL && DP(mdesc->pedesc) != NULL) {
        saved_pe = *mobj->pe;
        copy_changed((u8*) mobj->pe, (const u8*) DP(mdesc->pedesc), sizeof(saved_pe));
    }

    // TEV expressions hold pointers to these live colors. Restore them before
    // returning so the next animation sample and the next draw both start retail.
    struct {
        HSD_TObjTev* tev;
        u8 colors[12];
    } saved[32];
    unsigned count = 0;
    const HSD_TObjDesc* tdesc = DP(mdesc->texdesc);
    for (HSD_TObj* tobj = mobj->tobj; tobj && tdesc && count < 32;
         tobj = tobj->next, tdesc = DP(tdesc->next)) {
        const HSD_TObjTevDesc* desc_tev = DP(tdesc->tev);
        if (tobj->tev == NULL || desc_tev == NULL) continue;
        u8* live = (u8*) &tobj->tev->konst;
        const u8* retail = (const u8*) &desc_tev->konst;
        saved[count].tev = tobj->tev;
        memcpy(saved[count++].colors, live, 12);
        copy_changed(live, retail, 12);
        if (tobj->aobj == NULL) continue;
        const u8* colors = mu_fx_draw_bytes(retail, MU_FX_COLOR);
        for (const HSD_FObj* f = tobj->aobj->fobj; f != NULL; f = f->next) {
            if (f->obj_type < HSD_A_T_KONST_R || f->obj_type > HSD_A_T_TEV1_A) continue;
            const unsigned channel = f->obj_type - HSD_A_T_KONST_R;
            live[channel] = replacement(f->ad_head, MU_FX_TRACK, draw_owner, f->obj_type) ? colors[channel]
                : keyed_color(tobj->aobj, f, replacement(f->ad_head, MU_FX_KEYFRAME, draw_owner, f->obj_type),
                              saved[count - 1].colors[channel]);
        }
    }
    HSD_DOBJ_METHOD(dobj)->disp(dobj, view, model, mode);
    for (unsigned i = 0; i < count; ++i) memcpy(&saved[i].tev->konst, saved[i].colors, 12);
    if (mobj->pe != NULL && DP(mdesc->pedesc) != NULL) *mobj->pe = saved_pe;
    *mobj->mat = saved_mat;
    mobj->rendermode = saved_mode;
}
