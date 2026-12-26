/* Exercise the production rollback loop with a host that has no snapshot for the requested frame. */
#include "mu_slippi_splash.h"
#include <stdio.h>
struct MuAkFighter;
#include "../shim/mu_online.c"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static struct gm_80479D58_t engine;
static VsSceneState scene;
static HSD_Text hud;
static const char* notice;
static int loads, end_requests, pauser, pause_flag, resim_calls, pad_renews, queue_reads, reports;
static int alarm_depth, load_frame, load_alarm_depth, winner;
static int load_status;
static unsigned int load_reply_size;
static u8 load_reply_byte;
static int read_pads_on_renew, captured, captured_frame, audio_exits, rule_clears;
static PADStatus renewed[4];
enum { LOOP_TRACE_LENGTH = 4, LOOP_REQUESTS = LOOP_TRACE_LENGTH + 1 };
static int room_polls, room_round, room_cancels;
static int loop_fixture, input_calls, disconnect_reply_size;
static int mismatched_depth;
static unsigned int match_state_reply_size;
static int skip_start_logs, early_wrong_logs, selftest_compares;
static u8 sent_pad[PAD_SIZE];
static CharacterKind fixture_characters[4];
static int input_frames[LOOP_REQUESTS];
static u8 input_replies[LOOP_REQUESTS];

struct gm_80479D58_t* mu_gm_engine_state(void) { return &engine; }
VsSceneState* gmVs_GetSceneState(void) { return &scene; }
void mu_gmvs_request_online_end(int port) { ++end_requests; pauser = port; scene.match_result = END_LRAS; }
void gm_SetDbPauseFlag(int bit) { pause_flag = bit; }
bool gm_GetDbPauseFlag(int bit) { return pause_flag == bit; }
void gm_ClearDbPauseFlag(int bit) { if (pause_flag == bit) pause_flag = 0; }
void mu_alarms_hold(void) { ++alarm_depth; }
void mu_alarms_release(void) { --alarm_depth; }
void mu_online_abi_resim_phase(int entering) { (void) entering; ++resim_calls; }
void fn_800195FC(void)
{
    ++pad_renews;
    if (loop_fixture) {
        if (!mu_online_pad_alarm_gate()) {
            if (mu_online_pad_renew(renewed) == 0) ++HSD_PadLibData.qcount;
            mu_online_after_pad_renew();
        }
        return;
    }
    if (read_pads_on_renew) mu_online_pad_renew(renewed);
}
u8 lb_80019894(void) { ++queue_reads; return HSD_PadLibData.qcount; }
PadLibData HSD_PadLibData;
u8 HSD_PadGetRawQueueCount(void) { return HSD_PadLibData.qcount; }
HSD_Text* mu_slippi_hud_text(void) { return &hud; }
int HSD_SisLib_803A6B98(HSD_Text* text, float x, float y, const char* fmt, ...)
{ (void) text; (void) x; (void) y; notice = fmt; return 0; }
void HSD_SisLib_803A7548(HSD_Text* text, int id, float x, float y)
{ (void) text; (void) id; (void) x; (void) y; }
void HSD_SisLib_803A74F0(HSD_Text* text, s32 id, GXColor* color)
{ (void) text; (void) id; (void) color; }

/* Link the full match hooks while keeping unrelated engine and SDK services inert. */
StaticPlayer player_slots[4];
FighterPartsTableSlot* ftPartsTable;
u8 HSD_GObj_JObjKind;
HSD_GObjLibInitDataType HSD_GObjLibInitData;
HSD_GObj** HSD_GObjPLinkHead;
u32* HSD_RandSeedPtr;
const char* mu_test_getenv(const char* name)
{
    return strcmp(name, "MELEE_EARLY_TRACE") == 0 || strcmp(name, "MELEE_EARLY_ROLLBACK") == 0 ? "1" : NULL;
}
void mu_online_abi_log(const char* text)
{
    skip_start_logs += strncmp(text, "online: skip starts", sizeof("online: skip starts") - 1) == 0;
    early_wrong_logs += strncmp(text, "early wrong:", sizeof("early wrong:") - 1) == 0;
}
unsigned int mu_online_abi_retrace_count(void) { return 0; }
unsigned long long mu_ticks_since_start(void) { return 0; }
u32 gm_801A4BA8(void) { return engine.unk_8; }
u32 pl_80040AF0(int slot) { (void) slot; return 0; }
s32 Player_GetStocks(int slot) { (void) slot; return 0; }
s32 Player_GetDamage(s32 slot) { (void) slot; return 0; }
CharacterKind Player_GetPlayerCharacter(int slot) { return fixture_characters[slot]; }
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
void mu_online_audio_match_exit(void) { ++audio_exits; }
void mu_online_rules_clear(void) { ++rule_clears; }
void mu_gmvs_online_end_time(int frames) { (void) frames; }
bool fn_8016EF98(int port) { (void) port; return false; }
HSD_GObj* Camera_80030A50(void) { return NULL; }
void Camera_8002A4AC(HSD_GObj* obj) { (void) obj; }
int mu_camera_quaking(void) { return 0; }
bool HSD_CObjSetCurrent(HSD_CObj* obj) { (void) obj; return false; }
bool ftLib_80086A8C(HSD_GObj* obj) { (void) obj; return false; }
void mu_refresh_part_matrices(Fighter* fighter) { (void) fighter; }
float mu_sqrtf(float x) { return __builtin_sqrtf(x); }

int mu_online_abi_command(unsigned int cmd, const u8* payload, unsigned int size,
                          u8* response, unsigned int capacity, unsigned int* got)
{
    if (cmd == MU_CMD_ROTATION) {
        room_polls += muw_rotation_tx_op(payload) == MU_ROT_POLL;
        room_cancels += muw_rotation_tx_op(payload) == MU_ROT_CANCEL;
        memset(response, 0, MUW_ROTATION_RX_SIZE);
        muw_rotation_rx_set_round(response, room_round);
        *got = MUW_ROTATION_RX_SIZE;
        return 0;
    }
    if (cmd == MU_CMD_GET_MATCH_STATE && !size && capacity == RESPONSE_CAPACITY) {
        memset(response, 0xA5, match_state_reply_size);
        *got = match_state_reply_size;
        return 0;
    }
    if (loop_fixture && cmd == MU_CMD_ONLINE_INPUTS && size == 27) {
        int frame = (int) be32(payload);
        memcpy(sent_pad, payload + 13, sizeof sent_pad);
        u8 reply = RESP_DISCONNECTED;
        if (input_calls < LOOP_REQUESTS) {
            input_frames[input_calls] = frame;
            reply = input_replies[input_calls++];
        }
        memset(response, 0, MUW_ONLINE_INPUTS_RX_SIZE);
        response[MUW_ONLINE_INPUTS_RX_RESULT] = reply;
        response[MUW_ONLINE_INPUTS_RX_REMOTE_COUNT] = 1;
        for (int seat = 0; seat < REMOTES; ++seat) {
            put32(response + MUW_ONLINE_INPUTS_RX_LATEST_FRAME + seat * 4, frame);
        }
        put32(response + MUW_ONLINE_INPUTS_RX_SMALLEST_LATEST, frame);
        if (input_calls == 1 && mismatched_depth > 0) {
            response[MUW_ONLINE_INPUTS_RX_PADS + mismatched_depth * PAD_SIZE + 1] = 0x20;
        }
        *got = reply == RESP_DISCONNECTED ? (unsigned int) disconnect_reply_size : MUW_ONLINE_INPUTS_RX_SIZE;
        return 0;
    }
    if (cmd == MU_CMD_LOAD_SAVESTATE && size == 32 && capacity == RESPONSE_CAPACITY) {
        ++loads;
        load_frame = (int) be32(payload);
        load_alarm_depth = alarm_depth;
        response[0] = load_reply_byte;
        *got = load_reply_size;
        if (load_status == 0 && *got == 1 && response[0] == 1) {
            engine.unk_8 = load_frame;
            if (loop_fixture) scene.match_result = 0;
        }
        return load_status;
    }
    if (cmd == MU_CMD_SELFTEST_COMPARE) ++selftest_compares;
    if (cmd == MU_CMD_CAPTURE_SAVESTATE && size == 32) {
        ++captured;
        captured_frame = (int) be32(payload);
    }
    if (cmd == MU_CMD_REPORT_GAME && size == 368) {
        ++reports;
        winner = (s8) payload[13];
    }
    *got = 0;
    return 0;
}

static int failed_load_ends_match(void)
{
    PADStatus pads[4];
    int count = 0;
    memset(&mu_online, 0, sizeof mu_online);
    memset(&scene, 0, sizeof scene);
    notice = NULL;
    loads = end_requests = resim_calls = pad_renews = queue_reads = reports = 0;
    memset(pads, 0xFF, sizeof pads);
    engine.unk_8 = 100;
    mu_online.active = 1;
    mu_online.mode = ONLINE_MODE_DIRECT;
    mu_online.remote_index = 1;
    mu_online.frame = 101;
    mu_online.rollback_active = mu_online.rollback_should_load = 1;
    mu_online.rollback_end_frame = 100;
    mu_online.savestate_frame = 96;
    HSD_PadLibData.qnum = 8;
    HSD_PadLibData.qwrite = 4;
    HSD_PadLibData.qcount = 2;
    CHECK(mu_online_engine_gate(&count) && count == 1);
    mu_online_frame_begin();
    CHECK(loads == 1 && load_frame == 96 && load_alarm_depth == 1 && alarm_depth == 0);
    CHECK(end_requests == 1 && pauser == 1 && pause_flag == 4 && mu_online.desync_displayed);
    CHECK(notice && strcmp(notice, "DESYNC DETECTED") == 0);
    CHECK(engine.unk_8 == 100 && mu_online.frame == 101 && mu_online.loads == 0);
    CHECK(queue_reads == 0 && pad_renews == 0 && HSD_PadLibData.qwrite == 4 && HSD_PadLibData.qcount == 2);
    CHECK(resim_calls == 0 && !mu_online.resim && mu_online_frame_end() == ENGINE_CONTINUE);
    for (int i = 0; i <= ROLLBACK_MAX; ++i) {
        ++engine.unk_8;
        CHECK(mu_online_pad_renew(pads) == 0);
        CHECK(pads[0].button == 0 && pads[3].button == 0);
        mu_online_frame_begin();
        CHECK(mu_online_frame_end() == ENGINE_CONTINUE);
    }
    CHECK(loads == 1 && end_requests == 1 && resim_calls == 0);
    CHECK(reports == 1 && winner == -2);
    return 0;
}

static int confirmed_history_keeps_the_seat(void)
{
    const int frame = START_SYNC_FRAME + 10;
    for (int local = 0; local < 4; ++local) {
        for (int depth = 0; depth <= ROLLBACK_MAX + 1; ++depth) {
            for (int extended = 0; extended <= 1; ++extended) {
                PADStatus pads[4] = {0};
                unsigned int predicted;
                const int oldest = RXB_EARLY + REMOTES + EARLY_ENTRY;
                int expected = depth < RXB_INPUTS_COUNT ||
                               (depth == RXB_INPUTS_COUNT && extended);
                memset(&mu_online, 0, sizeof mu_online);
                mu_online.local_index = local;
                mu_online.rxb[MUW_ONLINE_INPUTS_RX_REMOTE_COUNT] = REMOTES;
                mu_online.rxb_size = extended ? oldest + RXB_OLDEST_BYTES : MUW_ONLINE_INPUTS_RX_SIZE;
                mu_online.rxb[RXB_EARLY] = 1;   // the oldest pads follow variable-length early data
                mu_online.rxb[oldest] = (1u << REMOTES) - 1;
                for (int seat = 0; seat < REMOTES; ++seat) {
                    put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_LATEST_FRAME + seat * 4, frame + depth);
                    for (int i = 0; i < RXB_INPUTS_COUNT; ++i) {
                        mu_online.rxb[MUW_ONLINE_INPUTS_RX_PADS +
                                      (seat * RXB_INPUTS_COUNT + i) * PAD_SIZE + 1] =
                            (u8) (1 + seat * 16 + i);
                    }
                    mu_online.rxb[oldest + 1 + seat * PAD_SIZE + 1] =
                        (u8) (1 + seat * 16 + RXB_INPUTS_COUNT);
                }
                CHECK(load_opponent_inputs(pads, frame, 0, &predicted) == expected);
                CHECK(!predicted && mu_online.finalized == (expected ? frame : 0));
                for (int seat = 0; seat < REMOTES; ++seat) {
                    int port = seat + (seat >= local);
                    CHECK(pads[port].button == (expected ? 1 + seat * 16 + depth : 0));
                    mu_online.player_predicting[seat] = 1;
                    mu_online.player_savestate_frame[seat] = frame;
                    mu_online.predicted_write[seat] = 1;
                    mu_online.predicted[seat][0][1] = (u8) (1 + seat * 16 + depth);
                }
                mu_online.savestate_predicting = 1;
                CHECK(!check_predictions(frame + depth));
                CHECK(mu_online.predictions == (expected ? REMOTES : 0));
            }
        }
    }
    return 0;
}

static int successful_load_uses_tagged_pads(int another_seat_predicted)
{
    int depth;
    const int frame = START_SYNC_FRAME + 20;
    load_status = 0;
    load_reply_size = load_reply_byte = 1;
    read_pads_on_renew = 1;
    for (depth = 1; depth <= ROLLBACK_MAX; ++depth) {
        int count = 0;
        memset(&mu_online, 0, sizeof mu_online);
        memset(&engine, 0, sizeof engine);
        loads = resim_calls = captured = 0;
        mu_online.active = 1;
        mu_online.mode = ONLINE_MODE_DIRECT;
        mu_online.delay = 1;
        mu_online.local_index = 0;
        mu_online.remote_index = 1;
        mu_online.frame = frame + depth + 1;
        mu_online.rollback_active = mu_online.rollback_should_load = 1;
        mu_online.rollback_end_frame = frame + depth;
        mu_online.savestate_frame = frame;
        engine.unk_8 = frame + depth;
        mu_online.rxb[MUW_ONLINE_INPUTS_RX_REMOTE_COUNT] = another_seat_predicted ? 2 : 1;
        put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_LATEST_FRAME, frame);
        put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_LATEST_FRAME + 4, another_seat_predicted ? frame - 1 : frame + 1);
        put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_LATEST_FRAME + 8, frame + 1);
        mu_online.rxb[MUW_ONLINE_INPUTS_RX_PADS + 1] = 0x20;
        mu_online.local_inputs[LOCAL_INPUTS_COUNT - depth - 1][1] = 0x10;
        mu_online.local_inputs[LOCAL_INPUTS_COUNT - depth][1] = 0x40;
        CHECK(mu_online_engine_gate(&count));
        mu_online_frame_begin();
        // The loaded body uses its own saved local pad and its confirmed remote pad.
        CHECK(loads == 1 && load_frame == frame && engine.unk_8 == frame && resim_calls == 1);
        CHECK(renewed[0].button == 0x10 && renewed[1].button == 0x20 && mu_online.frame == frame + 1);
        if (another_seat_predicted) {
            // If another seat is still predicted in the loaded body, protect that body again.
            CHECK(captured == 1 && captured_frame == frame);
        } else {
            CHECK(captured == 0);
        }
        ++engine.unk_8;
        CHECK(mu_online_frame_end() == ENGINE_RESIM);
        mu_online_frame_begin();
        // A prediction in the first body after the confirmed load captures the loaded tag plus one.
        CHECK(renewed[0].button == 0x40 && captured == 1 + another_seat_predicted && captured_frame == frame + 1);
    }
    return 0;
}

static int match_exit_releases_game_rules(void)
{
    for (int seat = 0; seat < 2; ++seat) {
        memset(&mu_online, 0, sizeof mu_online);
        memset(&scene, 0, sizeof scene);
        mu_online.active = 1;
        mu_online.local_index = seat;
        mu_rotation_round = room_round = 7;
        room_polls = room_cancels = end_requests = 0;
        for (int i = 0; i < 24000; ++i) {
            engine.unk_8 = i;
            mu_online_frame_begin();
        }
        CHECK(room_polls == 24000 && !end_requests);
        pause_flag = 1;
        ++room_round;
        mu_online_frame_begin();
        CHECK(!pause_flag && end_requests == 1 && !strcmp(notice, "NO CONTEST"));
        mu_online.disconnected = 1;  // peer returns to the menu first
        mu_online_frame_begin();
        CHECK(end_requests == 1 && !strcmp(notice, "NO CONTEST"));
        mu_online_match_exit();
        CHECK(room_cancels == 1);
        mu_online.active = 1;
        mu_online.room_expired = 0;
        scene.match_result = 0;
        mu_rotation_round = room_round;
        mu_online_frame_begin();
        mu_online_match_exit();
        CHECK(room_cancels == 2);  // Direct dropped after both started, no quit to score
        mu_rotation_round = 0;
    }
    for (int resim = 0; resim <= 1; ++resim) {
        for (int scene_first = 0; scene_first <= 1; ++scene_first) {
            memset(&mu_online, 0, sizeof mu_online);
            mu_online.active = 1;
            mu_online.resim = resim;
            resim_calls = audio_exits = rule_clears = 0;
            if (scene_first) mu_online_scene_loop_exit();
            mu_online_match_exit();
            mu_online_match_exit();
            // Exit clears rules and audio once and releases any ongoing host resimulation once.
            CHECK(!mu_online.active && !mu_online.resim);
            CHECK(rule_clears == 1 && audio_exits == 1 && resim_calls == resim);
        }
    }
    return 0;
}

static int pad_loop_obeys_host_result(void)
{
    const u8 playable[] = {RESP_NORMAL, RESP_SKIP, RESP_ADVANCE};
    const int terminal_sizes[] = {0, 1, MUW_ONLINE_INPUTS_RX_SIZE};
    const int start = UNFREEZE_FRAME + 20;
    loop_fixture = 1;
    // Four replies allow a repeated stall and a burst of advance requests before any of the
    // three disconnect reply forms. The game must still queue one sample to reach teardown.
    for (int terminal = 0; terminal < 3; ++terminal) {
        for (int trace = 0; trace < 3 * 3 * 3 * 3; ++trace) {
            int encoded = trace;
            int expected_frame = start, advances = 0, skips = 0, retraces = 0;
            memset(&mu_online, 0, sizeof mu_online);
            memset(&scene, 0, sizeof scene);
            memset(&engine, 0, sizeof engine);
            memset(&HSD_PadLibData, 0, sizeof HSD_PadLibData);
            HSD_PadLibData.qnum = 8;
            mu_online.mode = ONLINE_MODE_DIRECT;
            mu_online.active = mu_online.engine_started = 1;
            mu_online.delay = 2;
            mu_online.remote_index = 1;
            engine.unk_8 = mu_online.frame = start;
            input_calls = end_requests = reports = loads = resim_calls = 0;
            notice = NULL;
            disconnect_reply_size = terminal_sizes[terminal];
            for (int i = 0; i < LOOP_TRACE_LENGTH; ++i, encoded /= 3) {
                input_replies[i] = playable[encoded % 3];
                advances += input_replies[i] == RESP_ADVANCE;
                skips += input_replies[i] == RESP_SKIP;
            }
            input_replies[LOOP_TRACE_LENGTH] = RESP_DISCONNECTED;
            for (int tick = 0; tick < LOOP_REQUESTS + ROLLBACK_MAX + 1; ++tick) {
                int count;
                if (input_calls < LOOP_REQUESTS) ++retraces;
                fn_800195FC();
                count = HSD_PadLibData.qcount;
                const int ready = count > 0;
                CHECK(mu_online_engine_gate(&count) == ready);
                while (count-- > 0) {
                    mu_online_frame_begin();
                    --HSD_PadLibData.qcount;
                    ++engine.unk_8;
                    CHECK(mu_online_frame_end() == ENGINE_CONTINUE);
                }
                CHECK(HSD_PadLibData.qcount == 0 && mu_online.frame == (int) engine.unk_8);
                CHECK(!loads && !resim_calls);
            }
            CHECK(input_calls == LOOP_REQUESTS && retraces == LOOP_REQUESTS - advances);
            for (int i = 0; i < LOOP_REQUESTS; ++i) {
                CHECK(input_frames[i] == expected_frame);
                if (input_replies[i] != RESP_SKIP) ++expected_frame;
            }
            CHECK(mu_online.skips == skips && mu_online.advances == advances);
            CHECK(end_requests == 1 && pauser == 1 && notice && strcmp(notice, "DISCONNECTED") == 0);
            CHECK(mu_online.game_over && reports == 1 && winner == -3);
        }
    }
    return 0;
}

static void predict_before_reply(u8 result, int depth, int frame)
{
    memset(&mu_online, 0, sizeof mu_online);
    memset(&scene, 0, sizeof scene);
    memset(&engine, 0, sizeof engine);
    memset(&HSD_PadLibData, 0, sizeof HSD_PadLibData);
    HSD_PadLibData.qnum = 8;
    mu_online.mode = ONLINE_MODE_DIRECT;
    mu_online.active = mu_online.engine_started = 1;
    mu_online.delay = 2;
    mu_online.remote_index = 1;
    engine.unk_8 = mu_online.frame = frame;
    mu_online.stable_finalized = frame - depth - 1;
    mu_online.savestate_frame = mu_online.player_savestate_frame[0] = frame - depth;
    mu_online.savestate_predicting = mu_online.player_predicting[0] = 1;
    mu_online.predicted_write[0] = 1;
    loop_fixture = 1;
    input_calls = loads = end_requests = resim_calls = reports = 0;
    disconnect_reply_size = MUW_ONLINE_INPUTS_RX_SIZE;
    mismatched_depth = depth;
    memset(input_replies, RESP_NORMAL, sizeof input_replies);
    input_replies[0] = result;
}

static int advance_waits_for_rollback(void)
{
    const int frame = UNFREEZE_FRAME + 20;
    for (int depth = 1; depth < RXB_INPUTS_COUNT; ++depth) {
        predict_before_reply(RESP_ADVANCE, depth, frame);
        fn_800195FC();
        CHECK(mu_online.rollback_active && mu_online.rollback_should_load);
        CHECK(input_calls == 1 && input_frames[0] == frame);
        CHECK(mu_online.rollback_end_frame == frame && mu_online.frame == frame + 1);
        CHECK(mu_online.local_inputs_idx == 1 && HSD_PadLibData.qcount == 0);
    }
    return 0;
}

static int disconnect_survives_rollback(void)
{
    const int frame = UNFREEZE_FRAME + 20;
    for (int depth = 1; depth < RXB_INPUTS_COUNT; ++depth) {
        int count = 0;
        predict_before_reply(RESP_DISCONNECTED, depth, frame);
        load_status = 0;
        load_reply_size = load_reply_byte = 1;
        memset(input_replies, RESP_DISCONNECTED, sizeof input_replies);
        fn_800195FC();
        CHECK(mu_online.disconnected && mu_online.rollback_should_load);
        CHECK(mu_online_engine_gate(&count) && count == 1);
        for (int body = frame - depth; body <= frame; ++body) {
            mu_online_frame_begin();
            CHECK(loads == 1 && (int) engine.unk_8 == body);
            CHECK(HSD_PadLibData.qcount == 1 && !end_requests && !mu_online.disconnect_displayed);
            --HSD_PadLibData.qcount;
            ++engine.unk_8;
            CHECK(mu_online_frame_end() == (body == frame ? ENGINE_ROLLBACK_DONE : ENGINE_RESIM));
        }
        CHECK(input_calls == 1 && resim_calls == 2);
        mu_online.selftest_every = mu_online.selftest_depth = 1;
        for (int body = 0; body <= ROLLBACK_MAX + 1; ++body) {
            fn_800195FC();
            count = HSD_PadLibData.qcount;
            CHECK(count == 1 && mu_online_engine_gate(&count));
            mu_online_frame_begin();
            --HSD_PadLibData.qcount;
            ++engine.unk_8;
            CHECK(mu_online_frame_end() == ENGINE_CONTINUE);
        }
        CHECK(loads == 1 && end_requests == 1 && mu_online.disconnect_displayed);
        CHECK(mu_online.game_over && reports == 1 && winner == -3);
    }
    return 0;
}

static void predictor_fixture(int local)
{
    memset(&mu_online, 0, sizeof mu_online);
    mu_online.local_index = local;
    mu_online.rxb_size = RXB_EARLY + REMOTES;
    mu_online.rxb[MUW_ONLINE_INPUTS_RX_REMOTE_COUNT] = 1;
}

static int prediction_input_boundaries(void)
{
    const int frame = UNFREEZE_FRAME + 20;
    PADStatus pads[4] = {0};
    unsigned int predicted;
    predictor_fixture(0);
    // A pad at the cutoff is inside the trigger dead zone; one unit later it is a press.
    u8 a[PAD_SIZE] = {0}, b[PAD_SIZE] = {0};
    a[6] = 42;
    b[6] = 41;
    CHECK(!pads_differ(a, b));
    b[6] = 43;
    CHECK(pads_differ(a, b));
    a[0] = b[0] = 0;
    a[6] = b[6] = 43;
    a[3] = (u8) -53;
    b[3] = (u8) -52;
    CHECK(pads_contradict_zone(a, b));
    b[3] = (u8) -53;
    CHECK(!pads_contradict_zone(a, b));

    // Eight frames ahead, use this seat's confirmed pad, past its seven predicted pads.
    muw_online_inputs_rx_set_remote_count(mu_online.rxb, 2);
    muw_online_inputs_rx_set_latest_frame(mu_online.rxb, 0, frame - 8);
    muw_online_inputs_rx_set_latest_frame(mu_online.rxb, 1, frame - 1);
    muw_online_inputs_rx_pads_mut(mu_online.rxb, 0, 0)[1] = 0x40;
    muw_online_inputs_rx_predicted_pads_mut(mu_online.rxb, 1, 0)[1] = 0x20;
    load_opponent_inputs(pads, frame, 1, &predicted);
    CHECK(pads[1].button == 0x40);

    // Select the early pad rather than the ordinary prediction and roll back when
    // a newer early pad contradicts it before confirmed input arrives.
    predictor_fixture(0);
    put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_LATEST_FRAME, frame - 1);
    mu_online.rxb[RXB_EARLY] = 1;
    mu_online.rxb_size += EARLY_ENTRY;
    put32(mu_online.rxb + RXB_EARLY + 1, frame);
    u8* early = mu_online.rxb + RXB_EARLY + 5;
    early[1] = 0x40;
    mu_online.rxb[MUW_ONLINE_INPUTS_RX_PREDICTED_PADS + 1] = 0x20;
    CHECK(!load_opponent_inputs(pads, frame, 1, &predicted) && predicted == 1);
    CHECK(pads[1].button == 0x40 && mu_online.early_used == 1 && mu_online.predicted_early[0][0]);

    // A different early pad for the next frame cannot invalidate the older guess.
    mu_online.rxb[RXB_EARLY] = 2;
    mu_online.rxb_size += EARLY_ENTRY;
    put32(mu_online.rxb + RXB_EARLY + 1 + EARLY_ENTRY, frame + 1);
    early[EARLY_ENTRY] = 1;
    CHECK(!check_predictions(frame));

    early[0] = 1;   // a fresh A press contradicts the prediction
    CHECK(check_predictions(frame) && mu_online.early_rollbacks == 1);

    // A prediction to be verified at offset zero uses the same dead-zone rule.
    predictor_fixture(0);
    put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_LATEST_FRAME, frame);
    mu_online.savestate_predicting = mu_online.player_predicting[0] = 1;
    mu_online.player_savestate_frame[0] = frame;
    mu_online.predicted_write[0] = 1;
    mu_online.predicted[0][0][6] = 41;
    mu_online.rxb[MUW_ONLINE_INPUTS_RX_PADS + 6] = 42;
    CHECK(!check_predictions(frame) && mu_online.predictions == 1);
    CHECK(mu_online.predicted_read[0] == 1 && mu_online.mispredictions == 0);

    // Score the 24th early guess with a majority already wrong. The next early pad
    // is distinct from the ordinary prediction and should no longer reach the game.
    predictor_fixture(0);
    put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_LATEST_FRAME, frame);
    mu_online.savestate_predicting = mu_online.player_predicting[0] = 1;
    mu_online.player_savestate_frame[0] = frame;
    mu_online.predicted_write[0] = mu_online.predicted_early[0][0] = 1;
    mu_online.early_scored[0] = 23;
    mu_online.early_missed[0] = 13;
    mu_online.rxb[RXB_EARLY] = 1;
    mu_online.rxb_size += EARLY_ENTRY;
    put32(mu_online.rxb + RXB_EARLY + 1, frame + 1);
    early[1] = 0x40;
    check_predictions(frame);
    load_opponent_inputs(pads, frame + 1, 1, &predicted);
    CHECK(pads[1].button == 0);

    // Log the 300th wrong early prediction. Later diagnostics are capped.
    for (int samples = 299; samples <= 300; ++samples) {
        predictor_fixture(0);
        early_wrong_logs = 0;
        put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_LATEST_FRAME, frame);
        mu_online.savestate_predicting = mu_online.player_predicting[0] = 1;
        mu_online.player_savestate_frame[0] = frame;
        mu_online.predicted_write[0] = mu_online.predicted_early[0][0] = 1;
        mu_online.early_wrong = samples;
        mu_online.rxb[MUW_ONLINE_INPUTS_RX_PADS + 6] = 43;
        CHECK(check_predictions(frame) && mu_online.early_wrong == samples + 1);
        CHECK(early_wrong_logs == (samples == 299));
    }

    // A side-B exactly at the stick cutoff consumes the other player's bits
    // and flags the first (index zero) saved prediction for re-simulation.
    predictor_fixture(0);
    PADStatus rng_pads[4] = {0};
    fixture_characters[0] = CKind_Luigi;
    rng_pads[0].button = 0x200;
    rng_pads[0].stickX = SIDE_B_MIN_STICK_X;
    rng_pads[0].analogA = 0x20;
    rng_pads[1].analogA = 0x13;
    mu_online.predicted_write[0] = 1;
    prepare_rng_bits(rng_pads, frame, 1);
    CHECK(mu_online.rng_seed_bits_history[(unsigned int) frame & (RNG_HISTORY_COUNT - 1)] == 0x13);
    CHECK(mu_online.predicted[0][0][PAD_RNG_ROLLBACK_MARKER] == 1 && rng_pads[1].analogA == 0);

    // The two sticks and each axis have distinct values in the wire report.
    const u8 raw[PAD_SIZE] = {0x01, 0x40, 27, 159, 35, 142, 68, 74, 0x55};
    wire_to_pad(&pads[0], raw);
    CHECK(pads[0].button == 0x0140 && pads[0].stickX == 27 && pads[0].stickY == (s8) 159);
    CHECK(pads[0].substickX == 35 && pads[0].substickY == (s8) 142);

    return 0;
}

static int rollback_correction_boundaries(void)
{
    static Fighter fighter;
    HSD_GObj object = {0};
    object.user_data = &fighter;
    player_slots[0].player_entity[0] = &object;
    memset(&mu_online, 0, sizeof mu_online);
    fighter.cur_pos.x = 10;
    correction_capture();
    fighter.cur_pos.x = 14;
    correction_measure();
    CHECK(mu_online.corr_n == 1 && mu_online.corr_max == 4 && mu_online.corr_over4 == 0);
    CHECK(mu_online.corr_over1 == 1);
    correction_capture();
    fighter.cur_pos.x = 19;
    correction_measure();
    CHECK(mu_online.corr_n == 2 && mu_online.corr_sum == 9 && mu_online.corr_over4 == 1);
    player_slots[0].player_entity[0] = NULL;
    return 0;
}

static int online_frame_boundaries(void)
{
    int frame = UNFREEZE_FRAME + 12;
    PADStatus pads[4] = {0};

    // Keep the first playable pad and count the start of a continuous stall once.
    predict_before_reply(RESP_NORMAL, 0, START_SYNC_FRAME - 2);
    mu_online.savestate_predicting = mu_online.player_predicting[0] = 0;
    pads[0].button = 0x0100;
    CHECK(mu_online_pad_renew(pads) == 0 && sent_pad[0] == 1);
    predict_before_reply(RESP_SKIP, 0, frame);
    input_replies[1] = input_replies[2] = RESP_SKIP;
    mu_online.savestate_predicting = mu_online.player_predicting[0] = 0;
    skip_start_logs = 0;
    CHECK(mu_online_pad_renew(pads) == 1 && mu_online_pad_renew(pads) == 1 && mu_online_pad_renew(pads) == 1);
    CHECK(skip_start_logs == 1 && mu_online.skips == 3);

    // Resume the self-test at its reference frame, never on the step before.
    predict_before_reply(RESP_NORMAL, 0, frame);
    mu_online.rollback_active = mu_online.selftest_rollback = 1;
    mu_online.rollback_end_frame = frame + 1;
    mu_online.selftest_ref_frame = frame + 1;
    mu_online.used_frame[used_slot(frame)] = frame;
    mu_online.used_frame[used_slot(frame + 1)] = frame + 1;
    selftest_compares = 0;
    CHECK(mu_online_pad_renew(pads) == 0 && selftest_compares == 0);
    CHECK(mu_online_pad_renew(pads) == 0 && selftest_compares == 1);

    // If the engine has not advanced beyond the checkpoint, rewind queued
    // pads but avoid loading the state the engine already holds.
    predict_before_reply(RESP_NORMAL, 0, frame);
    mu_online.stable_rollback_active = mu_online.stable_should_load = 1;
    mu_online.rollback_active = mu_online.rollback_should_load = 1;
    mu_online.rollback_end_frame = frame + 1;
    mu_online.stable_savestate_frame = mu_online.savestate_frame = frame;
    loop_fixture = 0;
    HSD_PadLibData.qnum = 8;
    HSD_PadLibData.qwrite = 4;
    HSD_PadLibData.qcount = 2;
    mu_online_frame_begin();
    CHECK(loads == 0 && HSD_PadLibData.qwrite == 2 && HSD_PadLibData.qcount == 0);
    CHECK(!mu_online.stable_should_load && !mu_online.rollback_should_load);

    // A finalized frame advances the checksum ring but needs no new capture,
    // even if a later body remains predicted.
    predict_before_reply(RESP_NORMAL, 0, frame);
    mu_online.finalized = mu_online.stable_finalized = frame;
    mu_online.desync_last_frame = frame - 1;
    mu_online.desync_write_idx = 1;
    mu_online.desync_local[0].frame = frame - 1;
    mu_online.desync_local[0].checksum = 0xA0120009;
    mu_online.rxb[MUW_ONLINE_INPUTS_RX_REMOTE_COUNT] = 1;
    put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_CHECKSUMS, frame - 1);
    put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_CHECKSUMS + 4, 0xA0120009);
    captured = 0;
    mu_online_frame_begin();
    CHECK(mu_online.desync_write_idx == 2 && mu_online.desync_last_frame == frame);
    CHECK(mu_online.desync_local[1].frame == frame && captured == 0 && !mu_online.desync_displayed);
    put32(mu_online.rxb + MUW_ONLINE_INPUTS_RX_CHECKSUMS + 4, 0xA0120020);
    mu_online_frame_begin();
    CHECK(mu_online.desync_displayed);
    return 0;
}

/* A short lobby reply must clear the previous match's rank data without exposing call scratch. */
static int match_state_reply_boundaries(void)
{
    u8 state[1030];
    match_state_reply_size = 1030;
    if (muw_call_match_state(state) != 0 || state[1029] != 0xA5) return 1;
    match_state_reply_size = 962;
    if (muw_call_match_state(state) != 0 || state[961] != 0xA5 || state[962] != 0 || state[1029] != 0) return 1;
    match_state_reply_size = 961;
    if (muw_call_match_state(state) == 0 || state[960] != 0xA5 || state[961] != 0) return 1;

    /* A different command must leave the negotiated block intact. */
    mu_online.match_state[0] = 4;
    mu_online.match_state[598] = 23;
    muw_call_capture_savestate(17);
    if (mu_online.match_state[0] != 4 || mu_online.match_state[598] != 23) return 1;
    match_state_reply_size = 0;
    return 0;
}

int main(int argc, char** argv)
{
    if (argc == 2 && strcmp(argv[1], "frame-boundaries") == 0) {
        return online_frame_boundaries();
    }
    if (argc == 2 && strcmp(argv[1], "predictor-boundaries") == 0) {
        return prediction_input_boundaries();
    }
    if (argc == 2 && strcmp(argv[1], "correction-boundaries") == 0) {
        return rollback_correction_boundaries();
    }
    if (argc == 2 && strcmp(argv[1], "history-seat") == 0) {
        return confirmed_history_keeps_the_seat();
    }
    if (argc == 2 && strcmp(argv[1], "load-tags") == 0) {
        return successful_load_uses_tagged_pads(0);
    }
    if (argc == 2 && strcmp(argv[1], "recapture-loaded") == 0) {
        return successful_load_uses_tagged_pads(1);
    }
    if (argc == 2 && strcmp(argv[1], "match-exit") == 0) {
        return match_exit_releases_game_rules();
    }
    if (argc == 2 && strcmp(argv[1], "pad-loop") == 0) {
        return pad_loop_obeys_host_result();
    }
    if (argc == 2 && strcmp(argv[1], "advance-rollback") == 0) {
        return advance_waits_for_rollback();
    }
    if (argc == 2 && strcmp(argv[1], "disconnect-rollback") == 0) {
        return disconnect_survives_rollback();
    }
    if (match_state_reply_boundaries()) {
        printf("match-state reply leaked its tail or was overwritten by another command\n");
        return 1;
    }
    const int statuses[] = {0, -1, 1};
    const unsigned int reply_sizes[] = {0, 1, 2, RESPONSE_CAPACITY};
    // Any failed load ends the match once before changing game time or the raw pad queue.
    for (unsigned int i = 0; i < sizeof statuses / sizeof statuses[0]; ++i) {
        load_status = statuses[i];
        for (unsigned int j = 0; j < sizeof reply_sizes / sizeof reply_sizes[0]; ++j) {
            load_reply_size = reply_sizes[j];
            for (unsigned int byte = 0; byte <= 255; ++byte) {
                if (load_status == 0 && load_reply_size == 1 && byte == 1) continue;
                load_reply_byte = (u8) byte;
                if (failed_load_ends_match()) {
                    printf("load status %d, reply size %u, reply byte %u\n", load_status, load_reply_size, byte);
                    return 1;
                }
            }
        }
    }
    printf("3071 failed load responses take the same controlled exit\n");
    return 0;
}
