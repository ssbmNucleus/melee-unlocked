/* Agent test bootMatch: the --match VS game at startup or from the main menu.
 *
 * --match only forces the players where gmVsMelee_EnterVs finalises them (mu_match.c); the
 * character and stage screens still run. --boot-match makes GM_VS the first major with its own
 * VS and results state IDs, and fills the VS selection before the normal match entry finalizes it.
 * The existing main-menu command keeps the CPU bracket's singles rules (mu_tourney.h).
 * Both routes return to the main menu and restore the normal VS table.
 */
#include <string.h>
#include <melee/gm/gm_1601.h>
#include <melee/gm/gm_1A3F.h>
#include <melee/gm/gm_1B03.h>
#include <melee/gm/gmscdata.h>
#include <melee/gm/gmscene.h>
#include <melee/gm/gmvs.h>
#include <melee/gm/gmvsmelee.h>
#include <melee/gm/gmvsmode.h>
#include <melee/gm/types.h>
#include <melee/lb/lbaudio_ax.h>
#include <melee/lb/lbdvd.h>
#include <melee/lb/types.h>
#include <dolphin/vi.h>
#include <sysdolphin/baselib/controller.h>
#include "mu_match_content.h"
#include "mu_native.h"
#include "mu_test_env.h"
#include "mu_tourney.h"

int mu_match_request(int* stage, int* kind, int* cpu, int* level, int* costume, int count);
int mu_boot_match_requested(void);
void mu_boot_match_refused(void);
void mu_boot_match_mark_input_start(void);
void mu_replay_apply_game_info(StartMeleeData*, const unsigned char*);
int mu_match_block_problem(const unsigned char* info, char* why, unsigned int size);
struct gm_80479D58_t* mu_gm_engine_state(void);

static GameMode* boot_mode;
static GameModeState* original_states;
static VsModeData original_vs;
static unsigned char info[312];
static int boot_at_startup;
static int boot_input_pending;
static int build_info(StartMeleeData* selection);

/* Leaving GM_VS for any other mode puts its own table back. runGameMode calls this only after
 * the previous mode's scene exit and unload, never while the engine still walks our table. */
void mu_boot_match_enter_mode(int mode)
{
    if (boot_mode == NULL || mode == GM_VS) return;
    boot_mode->states = original_states;
    *gmVsMelee_GetVsData() = original_vs;
    boot_mode = NULL;
    original_states = NULL;
    boot_at_startup = 0;
    boot_input_pending = 0;
}

static void preload_selection(const StartMeleeData* start)
{
    PreloadedGameModeState* cache = lbDvd_GetPreloadCacheScene();
    u64 fighter_sounds = 0;
    int i;

    /* CSS queues fighters and costumes, and SSS queues the stage, in this cache.
     * Starting without those queues would load fighters out of the match's small fallback heap. */
    for (i = 0; i < Gm_Player_NumMax; ++i) {
        const struct PlayerInitData* player = &start->players[i];
        cache->game_cache.entries[i].char_id =
            player->slot_type == Gm_PKind_NA ? ChKind_None : player->ckind;
        cache->game_cache.entries[i].color = player->color;
    }
    cache->game_cache.stkind = start->rules.stkind;
    mu_match_content_begin(start->rules.stkind);
    lbDvd_80018254();
    lbDvd_80018C2C(199);
    lbDvd_80017700(4);
    for (i = 0; i < Gm_Player_NumMax; ++i) {
        if (start->players[i].slot_type != Gm_PKind_NA) {
            fighter_sounds |= lbAudioAx_80026E84(start->players[i].ckind);
        }
    }
    lbAudioAx_80026F2C(20);
    lbAudioAx_8002702C(4, fighter_sounds);
    lbAudioAx_80027168();
    lbAudioAx_80026F2C(24);
    lbAudioAx_8002702C(8, lbAudioAx_80026EBC(start->rules.stkind));
    lbAudioAx_80027168();
}

static void vs_prep(GameModeState* state)
{
    VsModeData* vs = gmVsMelee_GetVsData();
    if (boot_at_startup) {
        /* Fill the VS selection after the first major has loaded its fighter and stage tables.
         * EnterVs derives the rules and finalizes the players just as it does after CSS and SSS. */
        if (!build_info(&vs->start)) {
            mu_boot_match_refused();
            return;
        }
        preload_selection(&vs->start);
        gmVsMelee_EnterVs(state, vs, NULL, NULL);
        if (mu_test_getenv("MELEE_TEST_RECIPE_ITEMS")) {
            StartMeleeData* match = gm_GetGameModeStateEnterData(state);
            match->rules.item_freq = 1;
            match->rules.x20 = (1ULL << 35) - 1;
        }
        if (mu_test_getenv("MELEE_TEST_RECIPE_BLAST_ZONES") || mu_test_getenv("MELEE_TEST_RECIPE_COMBAT")) {
            StartMeleeData* match = gm_GetGameModeStateEnterData(state);
            match->rules.match_kind = MatchKind_Time;
            match->rules.is_stock = false;
            match->rules.time_limit = 120;
            match->rules.item_freq = -1;
        }
        /* Short clock for testing the authored results layouts of timed modes. */
        const char* timed = mu_test_getenv("MELEE_TEST_BOOT_TIMED_KIND");
        if (timed && (timed[0] == '0' || timed[0] == '2' || timed[0] == '3') && !timed[1]) {
            StartMeleeData* match = gm_GetGameModeStateEnterData(state);
            match->rules.match_kind = timed[0] - '0';
            match->rules.is_stock = false;
            match->rules.time_limit = 8;
        }
        return;
    }
    mu_replay_apply_game_info(&vs->start, info);
    gmVsMelee_EnterVs(state, vs, NULL, NULL);
    mu_replay_apply_game_info(gm_GetGameModeStateEnterData(state), info);
}

static void vs_decide(GameModeState* state)
{
    const MatchOutcome outcome = gmVsMelee_VsExitInfo.match_end.outcome;
    gmVsMelee_ExitVs(state, 2, 2);
    /* No sudden-death scene or repeat game: a decided match shows its results, anything else
     * (a no contest) goes straight back to the menu. */
    if (outcome != OUTCOME_TIMEOUT && outcome != OUTCOME_ELIMINATION &&
        outcome != OUTCOME_TEAM_ELIMINATION) {
        gm_ChangeGameModeAfterCurrentScene(GM_MENU);
        return;
    }
    gm_SetNextGameModeStateId(boot_at_startup ? gmVsMode_State_Results : 1);
}

static void results_prep(GameModeState* state) { gmVsMelee_EnterResults(state); }
static void results_decide(GameModeState* state)
{
    (void) state;
    gm_ChangeGameModeAfterCurrentScene(GM_MENU);
}

static GameModeState states[] = {
    { 0, lbDvdPreload_3, 0, vs_prep, vs_decide,
      { GS_VS, &gmVsMelee_StartData, &gmVsMelee_VsExitInfo } },
    { 1, lbDvdPreload_3, 0, results_prep, results_decide,
      { GS_RESULTS, &gmVsMelee_ResultsEnterData, NULL } },
    { GM_GAMEMODESTATE_TERMINATE },
};

/* The game info for the --match players: kind, human or CPU and its level, costume, stage. */
static int build_info(StartMeleeData* selection)
{
    int stage = -1, kind[6], cpu[6], level[6], costume[6], i, players = 0;
    const char* test_teams = selection != NULL ? mu_test_getenv("MELEE_TEST_BOOT_MATCH_TEAMS") : NULL;
    if (!mu_match_request(&stage, kind, cpu, level, costume, 6) || stage < 0) return 0;
    if (selection != NULL && stage > 0xffff) {
        OSReport("bootMatch: --match stage %d is out of range\n", stage);
        return 0;
    }
    mu_tourney_game_info(info, stage, 33, 0, 0x78, 33, 1);
    if (selection != NULL) {
        selection->rules.stkind = stage;
        if (test_teams) selection->rules.is_teams = 1;
    }
    for (i = 0; i < 6; ++i) {
        unsigned char* p = info + 96 + i * 36;
        if (kind[i] < 0) {
            p[0] = 33;   /* no fighter */
            p[1] = 3;    /* slot off */
            if (selection != NULL) selection->players[i].slot_type = Gm_PKind_NA;
            continue;
        }
        if (selection != NULL && (kind[i] > 127 || costume[i] > 255 ||
                                  (cpu[i] && (level[i] < 1 || level[i] > 9)))) {
            OSReport("bootMatch: --match player %d selection is out of range\n", i + 1);
            return 0;
        }
        p[0] = (unsigned char) kind[i];
        p[1] = (unsigned char) (cpu[i] ? 1 : 0);
        p[3] = (unsigned char) costume[i];
        p[15] = (unsigned char) (cpu[i] ? level[i] : 1);
        if (selection != NULL) {
            struct PlayerInitData* player = &selection->players[i];
            player->ckind = kind[i];
            player->slot_type = cpu[i] ? Gm_PKind_Cpu : Gm_PKind_Human;
            player->color = costume[i];
            player->cpu_level = level[i];
            player->cpu_kind = 4;
            if (test_teams) player->team = i == 3 && test_teams[0] == '3' ? 2 : i / 2;
#ifdef MU_FIGHTER_PLUGINS
            if (MU_AK_CKIND(kind[i])) {
                const int ext = mu_ak_mex_external(kind[i]);
                p[0] = ext >= 0 ? ext : ChKind_None;
            }
#endif
        }
        ++players;
    }
    /* A fighter, costume, stage or CPU level the game has no table for is not booted. */
    {
        char why[96];
        if (players >= 1 && mu_match_block_problem(info, why, sizeof why)) {
            OSReport("bootMatch: --match %s; not started\n", why);
            return 0;
        }
    }
    return players >= 1;
}

/* While the boot is pending, the main menu still runs its own exit, and its decide picks the title
 * screen (the leave flag reads as "no menu choice"): without this the request landed on the title and
 * its attract demo (Linux test PC, 11-09). Hold VS as the destination until GM_VS is entered, the way a practice
 * handoff holds its own (mu_practice_resolve_pending_mode, which calls this). */
int mu_boot_match_resolve(int requested)
{
    return boot_mode != NULL && gm_GetCurrentGameMode() == GM_MENU ? GM_VS : requested;
}

static int install_vs_states(int startup)
{
    GameMode* mode;
    for (mode = gm_GetAllGameModes(); mode->kind != GM_COUNT; ++mode) {
        if (mode->kind == GM_VS) {
            boot_mode = mode;
            original_states = mode->states;
            original_vs = *gmVsMelee_GetVsData();
            boot_at_startup = startup;
            states[0].id = startup ? gmVsMode_State_Vs : 0;
            states[1].id = startup ? gmVsMode_State_Results : 1;
            mode->states = states;
            return 1;
        }
    }
    return 0;
}

/* Called while the game chooses its first major, after initialising the mode table. */
void mu_boot_match_startup(unsigned char* mode)
{
    if (mu_boot_match_requested() && install_vs_states(1)) {
        *mode = GM_VS;
        boot_input_pending = 1;
    }
}

/* The scene loop already has a pad sample when it is about to run its first frame.
 * Replace that queued setup sample through the usual pad reader before it is consumed.
 * The existing VS frame callback runs after the game has consumed the sample. */
void mu_boot_match_start_input(int* count)
{
    if (!boot_input_pending || *count == 0) return;
    boot_input_pending = 0;
    mu_boot_match_mark_input_start();
    HSD_PadRenewRawStatus(false);
    HSD_PadFlushQueue(HSD_PAD_FLUSH_QUEUE_LEAVE1);
    *count = 1;
    OSReport("bootMatch: first VS input at retrace %u\n", VIGetRetraceCount());
}

/* The host's bootMatch (MU_BOOT_MATCH_OP): only from the main menu, only with --match. Swaps
 * GM_VS's table and leaves the menu for it, the way MU_PRACTICE_REQUEST_MAJOR leaves a scene.
 * Returns the stage on success so the host can log it, -1 when refused. */
int mu_boot_match_boot(void)
{
    if (boot_mode != NULL || gm_GetCurrentGameMode() != GM_MENU || !build_info(NULL) ||
        !install_vs_states(0)) return -1;
    gm_ChangeGameModeAfterCurrentScene(GM_VS);
    mu_gm_engine_state()->unk_C = 1;
    return (info[14] << 8) | info[15];
}
