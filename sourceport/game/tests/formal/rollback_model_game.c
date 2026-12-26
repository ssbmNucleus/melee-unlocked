/* Game half of the rollback model checker: wraps production shim/mu_online.c and extracted
 * rollback_scene.inc around a toy game with a 7-slot snapshot pool. See docs/formal-rollback.md. */
#include "mu_slippi_splash.h"
#include <stdio.h>
struct MuAkFighter;
#include "../../shim/mu_online.c"
#include "rollback_model_game.h"

typedef struct Mem {
    int frame;                /* gm_80479D58.unk_8 */
    u32 toy;
    int match_result;
    u8 qread, qwrite, qcount, unused;
    HSD_PadData q[RM_QUEUE];
} Mem;

enum { ONLINE_BYTES = __builtin_offsetof(MuOnlineState, match_state) };

typedef struct Peer {
    _Alignas(16) u8 online[ONLINE_BYTES];
    Mem mem;
    struct { int used, frame; Mem m; } slot[RM_SLOTS];
    /* Shadow history for the checker, by frame - base. */
    int base, players;
    u8 ran[RM_HISTORY];
    u8 applied[RM_HISTORY][4];
    u8 canon_set[RM_HISTORY + 1];
    u32 canon[RM_HISTORY + 1];   /* the game state before body f, as the last run of f-1 left it */
    int pause_flag;
    int last_input;           /* the controller state at the last retrace */
    int corrupted;            /* a fault was injected: the shadow history no longer applies */
} Peer;

_Static_assert(sizeof(Peer) <= RM_PEER_BYTES, "RM_PEER_BYTES too small");

/* ---- the live peer (globals the production code reads) ---- */
struct gm_80479D58_t gm_80479D58;
#define engine gm_80479D58
static VsSceneState scene;
static HSD_Text hud;
PadLibData HSD_PadLibData;
static Peer* live;
static u32 toy;
static HSD_PadData queue[RM_QUEUE];
static int cur_host, cur_input, late_alarm_pending;
static Fighter fighter;
static HSD_GObj fighter_object;
static int slots = RM_SLOTS;
static char violation_text[256];
static int violation_set;

static void violation(const char* fmt, int a, int b)
{
    if (!violation_set) {
        snprintf(violation_text, sizeof violation_text, fmt, a, b);
        violation_set = 1;
    }
}

const char* rm_take_violation(void)
{
    if (!violation_set) {
        return NULL;
    }
    violation_set = 0;
    return violation_text;
}

/* The checksum reads the fighter: its percent carries the toy state (steps of 4, so two different
 * states never fall inside the checksum's tolerance of 1). */
static void sync_fighter(void)
{
    fighter.dmg.x1830_percent = (float) ((toy & 0x3FF) * 4);
    fighter.motion_id = (int) (toy >> 10);
}

static void mem_pack(Mem* m)
{
    m->frame = (int) engine.unk_8;
    m->toy = toy;
    m->match_result = scene.match_result;
    m->qread = HSD_PadLibData.qread;
    m->qwrite = HSD_PadLibData.qwrite;
    m->qcount = HSD_PadLibData.qcount;
    m->unused = 0;
    memcpy(m->q, queue, sizeof queue);
}

static void mem_unpack(const Mem* m)
{
    engine.unk_8 = (u32) m->frame;
    toy = m->toy;
    scene.match_result = m->match_result;
    HSD_PadLibData.queue = queue;
    HSD_PadLibData.qnum = RM_QUEUE;
    HSD_PadLibData.qread = m->qread;
    HSD_PadLibData.qwrite = m->qwrite;
    HSD_PadLibData.qcount = m->qcount;
    memcpy(queue, m->q, sizeof queue);
    sync_fighter();
}

static void enter(void* blob)
{
    live = blob;
    memset(&engine, 0, sizeof engine);
    memset(&scene, 0, sizeof scene);
    memset(&HSD_PadLibData, 0, sizeof HSD_PadLibData);
    memcpy(&mu_online, live->online, ONLINE_BYTES);
    memset(mu_online.match_state, 0, sizeof mu_online.match_state);
    mem_unpack(&live->mem);
    player_slots[0].player_entity[0] = &fighter_object;
    fighter_object.user_data = &fighter;
}

static void leave(void)
{
    if (mu_online.resim_input_mismatches != 0) {
        violation("a re-simulated frame that was confirmed got other pads (frame %d)", mu_online.frame, 0);
    }
    if (mu_online.max_depth > ROLLBACK_MAX) {
        violation("a rollback went back %d frames, more than the %d the game keeps", (int) mu_online.max_depth,
                  ROLLBACK_MAX);
    }
    if (mu_online.rollback_load_failed) {
        violation("a rollback asked for a frame with no snapshot (engine frame %d)", (int) engine.unk_8, 0);
    }
    mem_pack(&live->mem);
    memcpy(live->online, &mu_online, ONLINE_BYTES);
    live = NULL;
}

/* ---- what the production file calls ---- */
struct gm_80479D58_t* mu_gm_engine_state(void) { return &engine; }
VsSceneState* gmVs_GetSceneState(void) { return &scene; }
void mu_gmvs_request_online_end(int port)
{
    (void) port;
    scene.match_result = END_LRAS;
}
void gm_SetDbPauseFlag(int bit) { live->pause_flag = bit; }
bool gm_GetDbPauseFlag(int bit) { return live->pause_flag == bit; }
void gm_ClearDbPauseFlag(int bit) { if (live->pause_flag == bit) live->pause_flag = 0; }
void mu_alarms_hold(void) {}
void mu_alarms_release(void) {}
void mu_online_abi_resim_phase(int entering) { (void) entering; }
u8 lb_80019894(void) { return HSD_PadLibData.qcount; }
u8 HSD_PadGetRawQueueCount(void) { return HSD_PadLibData.qcount; }
HSD_Text* mu_slippi_hud_text(void) { return &hud; }
int HSD_SisLib_803A6B98(HSD_Text* text, float x, float y, const char* fmt, ...)
{ (void) text; (void) x; (void) y; (void) fmt; return 0; }
void HSD_SisLib_803A7548(HSD_Text* text, int id, float x, float y)
{ (void) text; (void) id; (void) x; (void) y; }
void HSD_SisLib_803A74F0(HSD_Text* text, s32 id, GXColor* color)
{ (void) text; (void) id; (void) color; }
StaticPlayer player_slots[4];
FighterPartsTableSlot* ftPartsTable;
u8 HSD_GObj_JObjKind;
HSD_GObjLibInitDataType HSD_GObjLibInitData;
HSD_GObj** HSD_GObjPLinkHead;
u32* HSD_RandSeedPtr;
const char* mu_test_getenv(const char* name) { (void) name; return NULL; }
void mu_online_abi_log(const char* text) { rm_host_log(cur_host, text); }
unsigned int mu_online_abi_retrace_count(void) { return 0; }
unsigned long long mu_ticks_since_start(void) { return 0; }
u32 gm_801A4BA8(void) { return engine.unk_8; }
u32 pl_80040AF0(int slot) { (void) slot; return 0; }
s32 Player_GetStocks(int slot) { (void) slot; return 0; }
s32 Player_GetDamage(s32 slot) { (void) slot; return 0; }
CharacterKind Player_GetPlayerCharacter(int slot) { (void) slot; return 0; }
void mu_replay_game_info_block(u8* out, const StartMeleeData* data) { (void) out; (void) data; }
static const MuRankedSet ranked_set;
const MuRankedSet* mu_ranked_set(void) { return &ranked_set; }
void mu_ranked_setup_game_result(int result, unsigned mode, int disconnected)
{ (void) result; (void) mode; (void) disconnected; }
bool gmSquad_Live(void) { return false; }
bool gmSquad_OnlineChosen(void) { return false; }
bool gmSquad_DirectLive(void) { return false; }
const struct MuAkFighter* mu_ak_fighter(int kind) { (void) kind; return NULL; }
unsigned int mexft_plugin_digest(const void* descriptor) { (void) descriptor; return 0; }
void mu_boot_match_start_input(int* count) { (void) count; }
void mu_online_audio_frame_begin(void) {}
void mu_online_audio_frame_end(void) {}
void mu_online_audio_rollback_end(void) {}
void mu_online_audio_match_exit(void) {}
void mu_online_rules_clear(void) {}
void mu_gmvs_online_end_time(int frames) { (void) frames; }
bool fn_8016EF98(int port) { (void) port; return false; }
HSD_GObj* Camera_80030A50(void) { return NULL; }
void Camera_8002A4AC(HSD_GObj* obj) { (void) obj; }
int mu_camera_quaking(void) { return 0; }
bool HSD_CObjSetCurrent(HSD_CObj* obj) { (void) obj; return false; }
bool ftLib_80086A8C(HSD_GObj* obj) { (void) obj; return false; }
void mu_refresh_part_matrices(Fighter* fp) { (void) fp; }
float mu_sqrtf(float x) { return __builtin_sqrtf(x); }

/* The host's snapshot pool and the commands the host process answers itself. */
int mu_online_abi_command(unsigned int cmd, const u8* payload, unsigned int size, u8* response,
                          unsigned int capacity, unsigned int* got)
{
    unsigned int ignored;
    int i;
    if (got == NULL) {
        got = &ignored;
    }
    *got = 0;
    if (cmd == MU_CMD_ONLINE_INPUTS) {
        return rm_host_inputs(cur_host, payload, size, response, capacity, got);
    }
    if (cmd == MU_CMD_CAPTURE_SAVESTATE && size == 32) {
        int frame = (int) be32(payload), at = -1, lowest = -1;
        if (frame != (int) engine.unk_8) {
            violation("a snapshot was kept under frame %d while the game was at frame %d", frame, (int) engine.unk_8);
        }
        for (i = 0; i < slots; i++) {
            if (live->slot[i].used && live->slot[i].frame == frame) {
                at = i;
            }
        }
        for (i = 0; i < slots && at < 0; i++) {
            if (!live->slot[i].used) {
                at = i;
            }
        }
        if (at < 0) {
            for (i = 0; i < slots; i++) {
                if (lowest < 0 || live->slot[i].frame < live->slot[lowest].frame) {
                    lowest = i;
                }
            }
            at = lowest;
        }
        live->slot[at].used = 1;
        live->slot[at].frame = frame;
        mem_pack(&live->slot[at].m);
        return 0;
    }
    if (cmd == MU_CMD_LOAD_SAVESTATE && size == 32) {
        int frame = (int) be32(payload);
        response[0] = 0;
        *got = 1;
        for (i = 0; i < slots; i++) {
            if (live->slot[i].used && live->slot[i].frame == frame) {
                mem_unpack(&live->slot[i].m);
                memset(live->slot, 0, sizeof live->slot);
                response[0] = 1;
                break;
            }
        }
        return 0;
    }
    return 0;
}

static u32 mix(u32 h, u32 v)
{
    h ^= v;
    h *= 16777619u;
    return h ^ (h >> 13);
}

/* A pad as one byte for the shadow history: the A button, or 0xFF for anything else. */
static u8 pad_code(const u8* wire)
{
    int i;
    for (i = 1; i < PAD_SIZE; i++) {
        if (wire[i] != 0) {
            return 0xFF;
        }
    }
    return wire[0] <= 1 ? wire[0] : 0xFF;
}

/* ---- the game thread: production text (rollback_scene.inc) around the toy game ----
 * Everything fn_800195FC, HSD_PadRenewRawStatus and gm_801A4D34 call that is not the rollback code
 * is named below: most of it does nothing here, five names carry the model. */
static void* scene_wait[5];   /* __builtin_setjmp, as the game's own setjmp is */
static int wait_spins, body_has_pads;
static u32 resume_frame;
static PADStatus body_pads[4];
static struct { bool xC, resetting; } main_lib;
static u64 debug_mask[1];
static const u32 pad_bits[4];
static void HSD_PadRawQueueShift(u8 qnum, u8* qptr);
void fn_800195FC(void);

/* PADRead: A held or not on the local player's controller. */
static void pad_read(PADStatus* now)
{
    memset(now, 0, 4 * sizeof *now);
    now[mu_online.input_source].button = cur_input ? 0x0100 : 0;
}

/* The scene loop's pad wait, reached when the engine gate said no: with no sample queued and no
 * rollback pending nothing more happens until the pad timer fires again, so the retrace ends. */
static __attribute__((noinline)) void scene_idle(void)
{
    if (HSD_PadLibData.qcount == 0 && !mu_online.rollback_active) {
        __builtin_longjmp(scene_wait, 1);
    }
    if (++wait_spins > 64) {
        violation("the scene loop never got back to its pad wait (online frame %d)", mu_online.frame, 0);
        __builtin_longjmp(scene_wait, 1);
    }
}

/* HSD_PadRenewMasterStatus: the body takes the oldest raw sample. */
static void pad_renew_master(void)
{
    PadLibData* p = &HSD_PadLibData;
    body_has_pads = p->qcount != 0;
    memset(body_pads, 0, sizeof body_pads);
    if (body_has_pads) {
        memcpy(body_pads, p->queue[p->qread].stat, sizeof body_pads);
        HSD_PadRawQueueShift(p->qnum, &p->qread);
        p->qcount--;
    }
}

/* A rare timing: the pad timer fires once more in the middle of a re-simulation. */
static void late_alarm(void)
{
    if (late_alarm_pending && mu_online.resim) {
        late_alarm_pending = 0;
        fn_800195FC();
    }
}

/* The toy game: one number that mixes in the frame and every port's pad. */
static void toy_frame(void)
{
    int frame = (int) engine.unk_8, at = frame - live->base, p;
    u8 wire[4][PAD_SIZE];
    if (!body_has_pads) {
        violation("engine body %d ran without a pad sample", frame, 0);
    }
    for (p = 0; p < 4; p++) {
        pad_to_wire(wire[p], &body_pads[p]);
        if (p >= live->players && pad_code(wire[p]) != 0) {
            violation("port %d got a pad in a match without that player (online frame %d)", p, mu_online.frame);
        }
    }
    if (at >= 0 && at < RM_HISTORY) {
        if (live->canon_set[at] && live->canon[at] != toy && !live->corrupted) {
            violation("body %d started from a state the frames before it did not produce (stale snapshot)", frame, 0);
        }
        live->ran[at] = 1;
        for (p = 0; p < 4; p++) {
            live->applied[at][p] = pad_code(wire[p]);
        }
    }
    toy = mix(toy, (u32) frame);
    for (p = 0; p < 4; p++) {
        toy = mix(toy, wire[p][0] | (u32) wire[p][2] << 8);
    }
    if (at >= 0 && at < RM_HISTORY) {
        live->canon_set[at + 1] = 1;
        live->canon[at + 1] = toy;
    }
    sync_fighter();
}

void mu_training_queue_begin_scene(void) {}
void mu_training_queue_frame(void) {}
void mu_training_queue_restore_pad(void) {}
#define NOP(...) ((void) 0)
#define ZERO(...) 0
#define lbCardGame_InitScene() ((void) (engine.unk_8 = resume_frame))   /* the loop is entered again every retrace */
#define mu_audio_idle scene_idle
#define lb_800198E0 pad_renew_master
#define HSD_PerfSetCPUTime late_alarm
#define PADRead pad_read
#define HSD_PadRawMerge(a, b, c) violation("the raw pad queue overflowed at online frame %d", mu_online.frame, 0)
#define gm_GetDbPauseFlag(i) (live->pause_flag != 0)
#define lb_80019A30(i) 1
#define gmMainLib_8046B0F0 main_lib
#define gm_803DA8C8 debug_mask
#define pad_bit pad_bits
#define DbLevel 0
#define DbLKind_DebugRom 1
#define HSD_PadGetResetSwitch ZERO
#define mu_tmce_active ZERO
#define gm_801A46B8 ZERO
#define maybe_gm_801A48A4 ZERO
#define OSGetResetSwitchState ZERO
#define gm_801677C0 NOP
#define HSD_PadFlushQueue NOP
#define hsd_80392E80 NOP
#define lb_800195D0 NOP
#define HSD_PerfSetStartTime NOP
#define mu_lab_frame_begin NOP
#define mu_replay_frame_begin NOP
#define gm_801A4970 NOP
#define lb_80019900 NOP
#define gm_EvaluateAllControllerInputs NOP
#define db_CheckScreenshot NOP
#define lbAudioAx_80027DF8 NOP
#define HSD_GObj_RunProcs NOP
#define OSCheckActiveThreads NOP
#define GXInvalidateVtxCache NOP
#define GXInvalidateTexAll NOP
#define HSD_StartRender NOP
#define HSD_GObj_80390FC0 NOP
#define HSD_Init_803755A8 NOP
#define HSD_PerfSetDrawTime NOP
#define HSD_VICopyXFBAsync NOP
#define mu_hud_report NOP
#define db_TakeScreenshotIfPending NOP
#define HSD_PerfSetTotalTime NOP
#define HSD_PerfInitStat NOP
#define HSD_VIWaitXFBFlush NOP
#define HSD_PadRumbleInterpret NOP
#define PADReset NOP
#define lb_8001C600 NOP
#define lbSnap_8001D2BC NOP
#include "rollback_scene.inc"

void rm_retrace(void* blob, int host, int input, int options)
{
    enter(blob);
    cur_host = host;
    cur_input = input;
    live->last_input = input;
    fn_800195FC();
    if (options & RM_OPT_DOUBLE_ALARM) {
        fn_800195FC();
    }
    late_alarm_pending = (options & RM_OPT_LATE_ALARM) != 0;
    resume_frame = engine.unk_8;
    wait_spins = 0;
    if (__builtin_setjmp(scene_wait) == 0) {
        gm_801A4D34(toy_frame, NULL);
    }
    late_alarm_pending = 0;
    leave();
}

unsigned rm_peer_size(void) { return (unsigned) sizeof(Peer); }
void rm_set_slots(int count) { slots = count; }

void rm_peer_init(void* blob, int local_index, int players, int delay, int base_frame)
{
    Peer* p = blob;
    memset(p, 0, sizeof *p);
    memset(&mu_online, 0, sizeof mu_online);
    mu_online.active = 1;
    mu_online.mode = ONLINE_MODE_DIRECT;
    mu_online.local_index = (u8) local_index;
    mu_online.remote_index = (u8) (local_index == 0);
    mu_online.input_source = (u8) local_index;
    mu_online.delay = (u8) delay;
    mu_online.frame = 1;
    mu_online.selftest_ref_frame = -1;
    memcpy(p->online, &mu_online, ONLINE_BYTES);
    p->mem.toy = 2166136261u;
    p->base = base_frame;
    p->players = players;
}

void rm_view(const void* blob, RmView* v)
{
    const Peer* p = blob;
    const MuOnlineState* o = (const MuOnlineState*) p->online;
    int r;
    memset(v, 0, sizeof *v);
    v->frame = o->frame;
    v->engine_frame = p->mem.frame;
    v->stable_finalized = o->stable_finalized;
    v->rollback_active = o->rollback_active;
    v->savestate_predicting = o->savestate_predicting;
    v->savestate_frame = o->savestate_frame;
    v->rollback_load_failed = o->rollback_load_failed;
    v->desync_displayed = o->desync_displayed;
    v->desync_risk_displayed = o->desync_risk_displayed;
    v->disconnected = o->disconnected;
    v->disconnect_displayed = o->disconnect_displayed;
    v->game_over = o->game_over;
    v->max_depth = o->max_depth;
    v->rollbacks = o->rollbacks;
    v->skips = o->skips;
    v->advances = o->advances;
    for (r = 0; r < REMOTES; r++) {
        v->predicted_pending[r] = o->player_predicting[r]
            ? (o->predicted_write[r] + PREDICTED_INPUTS_COUNT - o->predicted_read[r]) % PREDICTED_INPUTS_COUNT
            : 0;
    }
    v->toy = p->mem.toy;
    v->last_input = p->last_input;
}

/* Raw pad samples already taken are never read again. */
static void mem_canonicalize(Mem* m)
{
    int i;
    for (i = 0; i < RM_QUEUE; i++) {
        if ((i - m->qread + RM_QUEUE) % RM_QUEUE >= m->qcount) {
            memset(&m->q[i], 0, sizeof m->q[i]);
        }
    }
}

void rm_canonicalize(void* blob)
{
    Peer* p = blob;
    MuOnlineState* o = (MuOnlineState*) p->online;
    int r, i;
    mem_canonicalize(&p->mem);
    for (i = 0; i < RM_SLOTS; i++) {
        mem_canonicalize(&p->slot[i].m);
    }
    /* Counters and timings that only feed log lines and the end-of-match summary. */
    o->rollbacks = o->resim_frames = o->max_depth = o->loads = o->captures = 0;
    o->skips = o->advances = 0;
    o->skip_run = o->skip_run != 0;   /* only whether a wait is running (its log line) */
    o->predictions = o->mispredictions = 0;
    o->early_used = o->early_right = o->early_wrong = o->early_rollbacks = 0;
    o->rng_bit_frames = o->rng_rollbacks = o->despawns = 0;
    o->forced_renews = o->gated_alarms = 0;
    o->corr_pending = 0;
    o->corr_sum = 0;
    o->corr_max = 0;
    o->corr_n = o->corr_over1 = o->corr_over4 = 0;
    memset(o->corr_pos, 0, sizeof o->corr_pos);
    memset(o->corr_valid, 0, sizeof o->corr_valid);
    o->rollback_start_ticks = 0;
    o->rollback_us_max = o->rollback_over_8ms = o->rollback_over_frame = 0;
    o->rollback_us_total = 0;
    /* Kept predictions outside the window still to be compared are never read again. */
    for (r = 0; r < REMOTES; r++) {
        for (i = 0; i < PREDICTED_INPUTS_COUNT; i++) {
            int pending = o->player_predicting[r] &&
                          (i + PREDICTED_INPUTS_COUNT - o->predicted_read[r]) % PREDICTED_INPUTS_COUNT <
                          (o->predicted_write[r] + PREDICTED_INPUTS_COUNT - o->predicted_read[r]) % PREDICTED_INPUTS_COUNT;
            if (!pending) {
                memset(o->predicted[r][i], 0, PAD_SIZE);
                o->predicted_early[r][i] = 0;
            }
        }
    }
}

int rm_state_before(const void* blob, int frame, unsigned* state)
{
    const Peer* p = blob;
    int at = frame - p->base;
    if (at < 0 || at > RM_HISTORY || !p->canon_set[at]) {
        return 0;
    }
    *state = p->canon[at];
    return 1;
}

void rm_corrupt(void* blob)
{
    Peer* p = blob;
    p->mem.toy ^= 0x00000155u;
    p->corrupted = 1;
}

int rm_applied(const void* blob, int frame, unsigned char pads[4])
{
    const Peer* p = blob;
    int at = frame - p->base;
    if (at < 0 || at >= RM_HISTORY || !p->ran[at]) {
        return 0;
    }
    memcpy(pads, p->applied[at], 4);
    return 1;
}
