/* The boundary between the game and the machine it runs on.
 *
 * The game is built from the decompiled sources into its own library with its own compiler, so it
 * cannot link against the host directly. Instead the host hands it one table of function pointers
 * (MuHostApi) and takes one back (MuGameApi), both plain C and both versioned. Everything the
 * console's hardware used to do for the game arrives through the first table; everything the host
 * needs to drive the game goes through the second.
 *
 * Shared verbatim by the MSVC host and the GCC game library. No C++, no host types.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_HOST_H
#define MU_HOST_H

#include <stdint.h>
#include "mu_native_pose.h"
#include "mu_lcancel_view.h"
#include "mu_commands.h"   /* every command id of slippi_command */
#include "mu_snapshot_sidecar.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bumped at the fingerprint transition so older hosts also reject a mixed install. */
#define MU_HOST_API_VERSION 44
#define MU_GAME_API_VERSION 13
#define MU_SLIPPI_RESPONSE_CAPACITY 4096u

/* Values are raw IEEE-754 bits so the two builds can be compared exactly. */
typedef struct MuFighterState {
    uint32_t present, stocks, action, anim_frame;
    uint32_t pos_x, pos_y, pos_z, vel_x, vel_y, vel_z;
    uint32_t percent, facing;
} MuFighterState;

/* scene is GameRouting::curr_state_id (the scene graph's local id, scoped to the current game
 * mode; the existing field). scene_major is GameRouting::curr_mode (::GameModeKind, e.g. GM_VS),
 * added so a script can wait for a specific game mode without also matching its scene ids against
 * a different mode's states. match_frame is VsSceneController::state.frame_count
 * (gm_GetFrameCount()): zero outside a VS-family match, counting from 1 once the match's fighters
 * start simulating, so it lines up native and vanilla traces regardless of how many retraces each
 * build spent booting or sitting in menus to get there. */
typedef struct MuStatePod {
    uint32_t rng, scene;
    MuFighterState player[6];
    uint32_t scene_major, match_frame;
    /* Canonical main/rules menu navigation, without pointers or padding. */
    uint32_t menu_kind, menu_previous, menu_selection, menu_entering;
    /* Version 8: console rollback diagnostics only. Explicit scalar words, never raw rules or
     * pointer-containing result memory. valid=0 keeps the legacy 80-word console digest. */
    uint32_t console_valid, console_result, console_pauser, console_seconds, console_timer_frames;
    uint32_t console_stage, console_teams, console_time_limit, console_timer_enabled;
    uint32_t console_timer_up, console_item_frequency;
    uint32_t console_stocks[6], console_damage[6];
} MuStatePod;

/* The console's 40.5 MHz timebase, which the host advances deterministically. */
#define MU_TB_HZ 40500000ull

/* Why the game stopped. */
enum { MU_STOP_EXIT = 0, MU_STOP_RESET = 1, MU_STOP_PANIC = 2 };
/* MU_STOP_EXIT's code when the game refused to start a replay's match (a fighter, stage or costume
 * the replay names is not in this game; the log says which): the host ends with its own exit code. */
#define MU_STOP_REPLAY_REFUSED 1
#define MU_STOP_BOOT_MATCH_REFUSED 2

/* One controller, laid out as the game's PADStatus is. */
typedef struct MuPadStatus {
    uint16_t button;
    int8_t stick_x, stick_y, sub_x, sub_y;
    uint8_t trigger_l, trigger_r, analog_a, analog_b;
    int8_t err;
} MuPadStatus;

typedef void (*MuDiscDone)(int32_t result, void* user);
typedef void (*MuCardDone)(int32_t result, void* user);

/* What a scripted run wants a VS match to be, so the sweep does not have to
 * drive the character and stage screens by cursor position for every
 * combination. The menus still run; only the result is forced. */
typedef struct MuMatchPlayer {
    int32_t kind;        /* CharacterKind, or negative for an empty slot */
    int32_t cpu;         /* 0 human, 1 CPU */
    int32_t cpu_level;   /* 1..9, ignored for a human */
    int32_t costume;
} MuMatchPlayer;

typedef struct MuMatchOverride {
    int32_t stage;       /* the rules' stage kind */
    MuMatchPlayer players[6];
    int32_t boot;        /* enter this offline VS match at startup */
} MuMatchOverride;

/* Version 9: Slippi replay playback (--replay). The host parses the .slp and answers what Slippi's
 * playback codes ask Dolphin for over EXI (game info, frame data, stock steal); the game applies it
 * at the sites those codes patch and hands back Slippi pre-frame and post-frame payloads, which the
 * host writes as a new .slp. */
typedef struct MuReplayStart {
    uint8_t game_info[0x138];   /* the Game Start event's game info block: big-endian, console layout */
    uint32_t random_seed;       /* the game's seed at match start */
    uint32_t codes;             /* MU_REPLAY_CODE_*: the gameplay codes in the replay's code list */
    uint8_t is_pal, preload_ps, frozen_ps, resync;
    uint8_t ps_frozen_toggle;   /* the data byte of the replay's IngameCheckIfFrozen code */
    uint8_t reserved[3];
    /* Version 34: the fighter each port had on the replay's first frame, as recorded (the internal
     * character id of its first post-frame event, the leader's), 0xFF when the replay has none. The
     * game info block names characters by external id, and past Ganondorf those depend on the
     * fighters the recording game had installed; this says which fighter the inputs were for. */
    uint8_t first_kind[4];
} MuReplayStart;

/* One character's record in a fetched frame (Dolphin's prepareCharacterFrameData). */
typedef struct MuReplayCharacter {
    uint32_t present;
    uint32_t random_seed;
    float joystick_x, joystick_y, cstick_x, cstick_y, trigger;
    uint32_t buttons;           /* processed buttons, as the game held them */
    float x, y, facing;
    uint32_t action_state;
    float percent;              /* NaN bits 0xFFFFFFFF when the replay has none */
    uint8_t joystick_x_raw, joystick_y_raw, cstick_x_raw, cstick_y_raw;
} MuReplayCharacter;

enum { MU_REPLAY_WAIT = 0, MU_REPLAY_CONTINUE = 1, MU_REPLAY_TERMINATE = 2 };

typedef struct MuReplayFrame {
    int32_t result;             /* MU_REPLAY_* */
    uint32_t seed_exists, seed; /* the frame's starting seed (Frame Start event) */
    MuReplayCharacter character[4][2];   /* [port][0 leader, 1 follower] */
    uint32_t live_ports;        /* bit per port the player controls (replay takeover): its recorded
                                   inputs are not applied, the controller's are */
} MuReplayFrame;

/* Gameplay codes a replay's list can carry (the Dolphin-denylisted list, by injection address). */
#define MU_REPLAY_CODE_UCF084            0x00000001u
#define MU_REPLAY_CODE_NEUTRAL_SPAWN     0x00000002u
#define MU_REPLAY_CODE_FREEZE_GLITCH     0x00000004u
#define MU_REPLAY_CODE_INIT_STAGE_DATA   0x00000008u
#define MU_REPLAY_CODE_INIT_PLAYER_DATA  0x00000010u
#define MU_REPLAY_CODE_OFFSCREEN_DAMAGE  0x00000020u
#define MU_REPLAY_CODE_DEAD_UP_FALL      0x00000040u
#define MU_REPLAY_CODE_FD_BG_SEED        0x00000080u
#define MU_REPLAY_CODE_PS_ZERO_BUFFER    0x00000100u
#define MU_REPLAY_CODE_PS_IS_VALID       0x00000200u
#define MU_REPLAY_CODE_PS_FROZEN_CHECK   0x00000400u
#define MU_REPLAY_CODE_PS_FILE_LOAD      0x00000800u
#define MU_REPLAY_CODE_WHISPY_FIX        0x00001000u
#define MU_REPLAY_CODE_NANA_DETERMINISM  0x00002000u
#define MU_REPLAY_CODE_PS_MONITOR        0x00004000u
#define MU_REPLAY_CODE_PREVENT_WOBBLING  0x00008000u
#define MU_REPLAY_CODE_UCF_OTHER         0x00010000u   /* a UCF version other than 0.84 or 0.8 */
#define MU_REPLAY_CODE_UCF08             0x00020000u   /* UCF 0.8: dashback, shield drop, tumble (Slippi before 0.84) */
#define MU_REPLAY_CODE_PS_PRELOAD        0x00040000u   /* 2023 Preload Stadium Transformations: the next one rolled early */
#define MU_REPLAY_CODE_CASTLE_WIND_RESET 0x00080000u   /* Slippi 3.7.0: Peach's Castle wind starts every game the same */
#define MU_REPLAY_CODE_KONGO_LOG_RESET   0x00100000u   /* Slippi 3.7.0: Kongo Jungle's log bridge starts every game the same */

/* Version 13, test harness only (--online-test): an online match the game enters without its
 * menus, the way replay playback does. */
typedef struct MuOnlineMatch {
    uint8_t game_info[0x138];   /* the Game Start event's game info block: big-endian, console layout */
    uint32_t random_seed;       /* the game's seed at match start */
    uint8_t local_port;         /* 0-3: the controller port the local player's pad is read from */
    uint8_t delay_frames;       /* local input delay */
    uint8_t mode;               /* Slippi mode id: 0 Ranked, 1 Unranked, 2 Direct, 3 Teams, 4 Party */
    uint8_t reserved;
} MuOnlineMatch;

/* Native-only HSD_PObj scope event used by the optional render-stream audit. */
typedef struct MuNativeRenderScopeEvent {
    uint32_t sequence;
    uint32_t scope_id;
    uint32_t phase; /* 1: begin PObj; 2: end PObj */
    uint32_t reserved;
} MuNativeRenderScopeEvent;

/* Console-only adapter, never transmitted. Remote order is ports ascending, skipping local.
 * latest is a match body key (including pause); absent ports are confirmed disconnected.
 * Version 26 adds VALIDATED: an exclusive boundary checked/replayed by the game predictor. */
enum { MU_CONSOLE_QUERY, MU_CONSOLE_MATCH_BEGIN, MU_CONSOLE_FORWARD,
       MU_CONSOLE_INPUTS, MU_CONSOLE_REPLAY, MU_CONSOLE_MATCH_END, MU_CONSOLE_FAIL,
       MU_CONSOLE_BOUNDARY, MU_CONSOLE_BODY_END, MU_CONSOLE_CONFIRM, MU_CONSOLE_COMMIT, MU_CONSOLE_SERVICE,
       MU_CONSOLE_VALIDATED };
typedef struct MuConsoleInputs {
    uint32_t epoch;
    int32_t local_port;
    int32_t latest[3];
    MuPadStatus local;
    MuPadStatus remote[3][7];
} MuConsoleInputs;

typedef struct MuHostApi {
    uint32_t version;   /* MU_HOST_API_VERSION */

    /* ---- diagnostics ---- */
    void (*log)(const char* text);
    void (*panic)(const char* file, int32_t line, const char* message);

    /* ---- time ----
     * ticks() is the console timebase: monotonic, 40.5 MHz, and under --time-base it is a pure
     * function of the frame count so two runs agree. boot_time() is the console epoch value the
     * game's calendar functions work from. */
    uint64_t (*ticks)(void);
    uint64_t (*boot_time)(void);

    /* ---- the point where the host gets to run ----
     * The game is single-threaded and spins waiting for things the hardware used to finish on its
     * own, so every one of those spins calls poll(): the host delivers disc completions, audio,
     * alarms and the retrace here, in the order the console's interrupts would have. */
    void (*poll)(void);

    /* ---- graphics ----
     * The game's own GX library builds the command stream, exactly as it did on the console; these
     * bytes are that stream. The host decodes them into draws (the same decoder the recompiled
     * build uses). */
    void (*gx_fifo)(const uint8_t* data, uint32_t size);
    /* The video interface: which framebuffer to show, and where in the field we are. */
    void (*vi_configure)(uint32_t width, uint32_t height, uint32_t interlaced);
    void (*vi_set_next_framebuffer)(void* xfb);
    void (*vi_flush)(void);
    uint32_t (*vi_retrace_count)(void);
    uint32_t (*vi_next_field)(void);
    void (*vi_set_black)(int32_t black);
    /* Blocks, running poll(), until the retrace count moves. */
    void (*vi_wait_retrace)(void);

    /* ---- input ---- */
    void (*pad_read)(MuPadStatus out[4]);
    void (*pad_rumble)(int32_t port, int32_t on);

    /* ---- disc ----
     * The host owns the image. Paths are resolved through the disc's own filesystem table, so the
     * game's entry numbers are the console's. */
    int32_t (*disc_entrynum)(const char* path);
    int32_t (*disc_file)(int32_t entrynum, uint32_t* start, uint32_t* length);   /* nonzero: found */
    /* Completion is delivered from poll(), after the same virtual delay the recompiled build uses,
     * so the game sees the timing it saw on the console. */
    void (*disc_read)(uint32_t offset, void* dst, uint32_t size, MuDiscDone done, void* user);
    int32_t (*disc_status)(void);
    uint32_t (*disc_id)(void* out, uint32_t size);

    /* ---- memory card ----
     * Slot A as a folder of .gci files, the way the shipped build already stores it. */
    int32_t (*card_probe)(int32_t chan, int32_t* memSize, int32_t* sectorSize);
    int32_t (*card_mount)(int32_t chan);
    int32_t (*card_unmount)(int32_t chan);
    int32_t (*card_open)(int32_t chan, const char* filename, int32_t* file_no, uint32_t* length);
    int32_t (*card_close)(int32_t chan, int32_t file_no);
    int32_t (*card_create)(int32_t chan, const char* filename, uint32_t size, int32_t* file_no);
    int32_t (*card_delete)(int32_t chan, const char* filename);
    int32_t (*card_rename)(int32_t chan, const char* old_name, const char* new_name);
    int32_t (*card_read)(int32_t chan, int32_t file_no, void* dst, uint32_t length, uint32_t offset);
    int32_t (*card_write)(int32_t chan, int32_t file_no, const void* src, uint32_t length, uint32_t offset);
    int32_t (*card_stat)(int32_t chan, int32_t file_no, void* stat, uint32_t stat_size);
    int32_t (*card_set_stat)(int32_t chan, int32_t file_no, const void* stat, uint32_t stat_size);
    int32_t (*card_free_blocks)(int32_t chan, int32_t* byte_not_used, int32_t* files_not_used);
    int32_t (*card_format)(int32_t chan);

    /* ---- audio ----
     * The game's AX library runs natively and builds its command list in memory; the host's mixer
     * reads it when the mail arrives, exactly as the DSP did. */
    void (*ai_init_dma)(void* buffer, uint32_t length);
    void (*ai_start_dma)(int32_t on);
    void (*ai_set_sample_rate)(uint32_t rate48khz);
    void (*ai_set_stream_volume)(int32_t left, int32_t right);
    void (*dsp_mail)(uint32_t mail);
    uint32_t (*dsp_mail_pending)(void);
    /* Audio RAM: the console's separate ARAM; native runs may expose a larger host backing. */
    void* (*aram_base)(void);
    uint32_t (*aram_size)(void);
    void (*aram_dma)(int32_t to_aram, void* mainmem, uint32_t aram_offset, uint32_t length);

    /* Native-only process storage for host-layout metadata that must not consume the game's
     * console-sized audio heap. NULL for hosts that do not run MU_NATIVE. */
    void* (*native_alloc)(uint32_t size);
    void (*native_free)(void* ptr);

    /* ---- machine ---- */
    uint32_t (*mem1_size)(void);
    int32_t (*sound_mode)(void);              /* 0 mono, 1 stereo */
    void (*set_sound_mode)(int32_t mode);
    int32_t (*progressive_mode)(void);
    void (*set_progressive_mode)(int32_t mode);
    int32_t (*reset_code)(void);
    int32_t (*reset_switch)(void);
    void (*stop)(int32_t reason, int32_t code);   /* MU_STOP_* */

    /* ---- scripted runs (version 2) ---- */
    /* The match a --match run asked for, or NULL for an ordinary run. */
    const MuMatchOverride* (*match_override)(void);

    /* ---- scripted runs (version 3) ----
     * The seed a --rng-seed run asked for. *has_value is set to 0 by the game before calling
     * (an older or non-conforming host that fills *seed without touching *has_value would
     * otherwise look like it asked for seed 0); the host sets it to 1 and fills *seed only when
     * --rng-seed was given. NULL for a host built before version 3, same as match_override for
     * version 2: the game must check for NULL before calling. */
    void (*rng_seed_override)(uint32_t* seed, int32_t* has_value);
    /* Marks "the match's rules and players are now finalised" as the instant an @match-relative
     * script section starts counting from (mirrors what an online match reaching frame 1 already
     * does for input_mark_match_start on the host side). The game calls this once, right where it
     * calls rng_seed_override, regardless of whether --rng-seed was given, so @match sections work
     * the same way for a scripted offline run as they already do online. NULL for a host built
     * before version 3. */
    void (*mark_match_start)(void);

    /* Version 5. Optional diagnostic sidecar from the native HSD_PObj submission path. */
    void (*native_render_scope_event)(const MuNativeRenderScopeEvent* event);

    /* Version 6. Native authored pose capture. Snapshot arrays are valid only during this call.
     * Version 7 appends the envelope (skinned) fields to MuNativePoseSnapshot. */
    int32_t (*native_pose_capture_enabled)(void);
    void (*native_pose_snapshot)(const MuNativePoseSnapshot* snapshot);

    /* Version 8. Game-side options the player can change at any time (settings panel): the native
     * equivalents of the Legacy build's port Gecko codes. Read when the game uses them. */
    uint32_t (*game_options)(void);
    /* Nonzero while the host wants each draw's owning player (the missed L-cancel indicator). The
     * game then marks its fighter draws with the private FIFO token 0xF1 <slot> ... 0xF1 0xFF. */
    int32_t (*native_owner_tracking)(void);
    /* The settings panel's Music level, 0-100 (100 leaves the game's own music volume unchanged). On
     * Legacy it drives the Slippi jukebox; the native game scales its music voice group by it. */
    uint32_t (*music_volume)(void);

    /* Version 9. Slippi replay playback. replay_start is NULL-returning when no --replay was given
     * (and the whole group may be NULL on an older host: the game checks). */
    const MuReplayStart* (*replay_start)(void);
    /* The replay's data for one frame index (-123 is the first). */
    void (*replay_frame)(int32_t frame, MuReplayFrame* out);
    /* Nonzero when the replay has player `port` on `frame` (a teams stock steal). */
    int32_t (*replay_stock_steal)(int32_t frame, int32_t port);
    /* One Slippi event (command byte and payload) for the recording of the played-back game. */
    void (*replay_event)(uint8_t command, const uint8_t* payload, uint32_t size);
    /* The match is over: the host writes the recording and exits. */
    void (*replay_finished)(void);

    /* Version 10. Nonzero while the host pairs draws between simulation frames (sub-frame
     * animation). HSD_PObjDisp then brackets every PObj with the private FIFO token 0xF0 and names
     * the joint it draws, so a draw keeps its identity when other draws come and go. */
    int32_t (*native_draw_identity)(void);

    /* Reserved version 11 slot. */
    uint32_t (*reserved_v11)(void);

    /* Version 12. The native game may use the existing Slippi matchmaking and pad transport.
     * Payloads are the same big-endian EXI command payloads used by regular Slippi clients.
     * Returns 0 on success, -1 for an unknown command, -2 for invalid bounds, and -3 for a
     * command that needs a native rollback implementation. In particular, B1/B2 (console-memory
     * savestates) MUST NOT be used by the native game. `response_size` is always initialized. */
    int32_t (*slippi_command)(uint8_t command, const uint8_t* payload, uint32_t payload_size,
                              uint8_t* response, uint32_t response_capacity,
                              uint32_t* response_size);

    /* Version 13. Native online play. The game calls resim_phase(1) right after a rollback load,
     * before it re-simulates frames, and resim_phase(0) when it returns to real time. In between
     * the host must not advance time, fire alarms, tick audio, retrace or present. */
    void (*resim_phase)(int32_t entering);
    /* Test harness only (--online-test): the online match to enter without menus. Returns 1 and
     * fills *out when one is pending, 0 otherwise. */
    int32_t (*online_test_match)(MuOnlineMatch* out);

    /* Version 14. The second offline option word (MU_GAME_OPTION2_*); during replay
     * playback, the word the replay was recorded with. */
    uint32_t (*game_options2)(void);

    /* Version 15. The HUD sizes from the settings panel, display only: stock icon percent in the
     * low byte, damage number percent in the next (75..175; 100 is the game's own size).
     * Bit 16 hides the damage numbers and emblems. */
    uint32_t (*hud_scales)(void);
    /* Version 15. Each drawn frame, per player slot 0..3: whether the slot is in the match, its
     * damage and stocks, and its player tag in the HUD's 640x480 space (the nickname anchor). */
    void (*hud_player)(int32_t slot, int32_t present, int32_t damage, int32_t stocks,
                       float tag_x, float tag_y, int32_t tag_visible);

    /* Version 16. The idle part of the wait for the next retrace, one audio period at a time.
     * VIWaitForRetrace calls it while it returns nonzero and delivers pending events after each
     * call: the host waits until the real time of the next audio (AI) deadline before that retrace,
     * advances the console clock to it and plays the block, so the game's DMA-done handler mixes the
     * next block then, as the console's AI interrupt did, instead of three blocks in a burst after
     * the retrace. Returns 0 when no deadline is left before the retrace, or when pacing is off. */
    int32_t (*vi_idle_step)(void);

    /* Version 17. The third option word: the 20XX Hack Pack training options for CPUs
     * (MU_GAME_OPTION3_CPU_*), plain offline options like "20XX CPUs". During replay playback, the
     * word the replay was recorded with ("muOptions3"). */
    uint32_t (*game_options3)(void);

    /* Version 18. Display-only options (MU_DISPLAY_OPTION_*), read live each draw. Never recorded
     * in a replay and never sent to an opponent: nothing the simulation reads follows them. */
    uint32_t (*display_options)(void);

    /* Version 19. Audio options (MU_AUDIO_OPTION_*), read live once per sound frame (and per fighter
     * voice). Never recorded in a replay; the host leaves EARLY_KEYON out during online matches and
     * replay playback, because early key-on lets the game see a sound finish one tick sooner (crowd
     * loops, a stage text box). MUTE_VOICES changes no timing and stays on everywhere. */
    uint32_t (*audio_options)(void);

    /* Version 20. Legacy renderer widening callback. Reserved for ABI compatibility. */
    float (*picture_widen)(void);

    /* Version 21. The Arcade look's combo counter, each game frame per player: the player its combo
     * link holds right after a hit (Fighter x2094, -1 none), its own percent, and whether it cannot act
     * (hitlag, or a damage, down, grabbed or thrown action). Display only: the host counts the hits. */
    void (*hud_combo)(int32_t slot, int32_t link_slot, float percent, int32_t stunned);

    /* Version 21. The shield (and KO blast) colour of in-game `slot` (VIDEO > Shield colours): 0 the
     * port's own, else 0x1000000 | RGB. Read as the effect spawns: picture only. */
    uint32_t (*shield_color)(int32_t slot);

    /* Version 21. The colour of the Arcade look's grid (MU_DISPLAY_OPTION_GRID), 0xRRGGBB. */
    uint32_t (*grid_color)(void);
    /* Version 22. Optional host answers to the card scene's create/created prompts.
     * The game still probes, creates and writes the save using its own disc assets. */
    int32_t (*card_boot_confirm)(uint32_t channel, uint32_t decision);
    /* Version 22. Session-gated diagnostic environment; NULL means unset. */
    const char* (*test_getenv)(const char* name);
    /* Version 23. Console session body boundary, before consuming the raw pad queue.
     * Nonzero replaces its next entry with the confirmed four pads. Inactive returns zero. */
    int32_t (*console_frame_begin)(void);
    /* Returns the agreed initial RNG seed only during a console boot. */
    int32_t (*console_seed)(uint32_t* seed);
    /* Version 24. Explicit console match lifecycle and input history; zero means failure/inactive.
     * FORWARD issues once and admits a body, REPLAY injects retained history without issuance.
     * B1/B2 remain the snapshot commands. QUERY is the console-only opt-in switch. */
    int32_t (*console_rollback)(int32_t operation, uint32_t body, MuConsoleInputs* inputs);
    /* Version 25. Non-advancing clock domains for console rollback alarm scheduling.
     * Zero preserves the ordinary SDK clock path (including console rollback OFF). */
    int32_t (*console_alarm_clock)(uint64_t* simulation, uint64_t* hardware);

    /* Version 27. Screen shake strength (VIDEO > Screen shake): the camera's quake offset is scaled
     * by this, 1 the game's own. Read live offline; network sessions keep the game's own scale.
     * "Disable screen shake" still zeroes the offset. */
    float (*screen_shake_scale)(void);
    /* Version 28. Frozen console boot choice: nonzero only when the agreed session
     * card contains the host's save. Empty-digest sessions keep fresh-card boot. */
    int32_t (*console_has_save)(void);
    /* Version 29. Same-process origin continuation/query. No network or native memory transfer.
     * 0 query canonical boot, 1/2/4 consume mode/scene/body resume flags, 8 skip drawing.
     * Version 30: 16 queries the Friends CSS lock (never active inside a fight),
     * 32 admits the canonical Friends boot save loader. */
    int32_t (*console_origin)(int32_t operation);
    /* Version 31 (upstream's version 24). Each drawn frame, per player slot 0..3, for the community
     * codes' overlays: Nana's damage (-1 when the player has no Nana in play) and the player's team
     * in a teams match (-1 otherwise). Display only. */
    void (*hud_extras)(int32_t slot, int32_t nana_damage, int32_t team);
    /* Version 32 (upstream's version 25). Nonzero while the host's ray-traced renderer wants render
     * semantics: the game then writes the private FIFO tokens 0xF3-0xF6 (mu_rtx_tokens.h) describing
     * its materials, textures, lights, cameras and particle passes. Display only; zero means not one
     * byte is written. */
    int32_t (*native_rtx_semantics)(void);
    /* Version 33 (upstream's version 26): was the named-player AI's tag robot, which is gone. The slot
     * stays so the table keeps its layout and version; the host leaves it NULL and the game never
     * calls it. */
    void (*hud_pro_tag)(int32_t slot, float dx, float width);
    /* Version 36. Reads through DVDFileInfo carry the entry so that an old handle cannot read
     * a different generation after the engine reuses a virtual archive offset. */
    void (*disc_read_file)(int32_t entry, uint32_t offset, void* dst, uint32_t size, MuDiscDone done, void* user);
    /* Version 40. Native display camera's target width/height, or zero for retail. */
    float (*widescreen_aspect)(void);
    /* Version 41. Local CSS preference: ports 0–3, online 4. UINT32_MAX reads; 0 sets
     * the game's normal color, 0x1000000 | RGB sets a tint. Returns the effective tint. */
    uint32_t (*css_shield_color)(int32_t profile, uint32_t color);
    /* Version 42. Local render preferences, three bits per condition. */
    uint64_t (*color_overlays)(void);
    /* Version 44. Local menu only. Pointer in picture fractions, bits 0..9 digits,
     * 10 backspace, 11 primary button. Pass null outputs when leaving. */
    uint32_t (*menu_input)(float* x, float* y);
} MuHostApi;

/* Start each new sound in the sound frame being mixed now instead of the next one (5 ms sooner):
 * the game's sound callback owed at the end of a frame runs at the top of the next one, before
 * the voices are synced (axnative/AXOut.c). Offline only. */
#define MU_AUDIO_OPTION_EARLY_KEYON 0x00000001u
/* Audio > Mute character voices: the fighters' voices play at volume 0 (Game & Watch and Samus,
 * whose "voices" are sound effects, excepted). Allowed online and in replays: the sound still runs
 * its length, so nothing the game reads changes. */
#define MU_AUDIO_OPTION_MUTE_VOICES 0x00000002u

/* The published character select archive includes a custom background part. */
#define MU_DISPLAY_OPTION_CUSTOM_CSS_BACKGROUND 0x1u
#define MU_DISPLAY_OPTION_PLAYER_TAGS 0x2u   /* the P1 / P2 markers over the fighters stay up all match */
/* "Fountain of Dreams reflections": offline, the native game leaves out Lagless FoD (the stage's
 * reflection, water animation and platform jets), read when the stage loads. Online keeps Lagless FoD,
 * as Slippi does. */
#define MU_DISPLAY_OPTION_FOD_REFLECTIONS 0x4u
/* The character select background plays through instead of going back to its first frame. */
#define MU_DISPLAY_OPTION_CSS_BACKGROUND_FREE 0x8u
/* "Freeze Final Destination": the background stays on its first form. */
#define MU_DISPLAY_OPTION_FREEZE_FD 0x10u
/* Arcade look: attack hitboxes on every fighter (no hurtboxes), item hitboxes, and the hitbox
 * capsules drawn behind the fighter. Only Codes can request attack capsules online, outside Ranked. */
#define MU_DISPLAY_OPTION_HITBOXES 0x20u
#define MU_DISPLAY_OPTION_PROJECTILE_HITBOXES 0x40u
#define MU_DISPLAY_OPTION_HITBOXES_BEHIND 0x80u
/* Arcade look background "Grid": the game draws a grid behind the stage, every 5 units over the
 * stage's camera bounds, in MuHostApi.grid_color (the host hides the scenery as for "Plain colour"). */
#define MU_DISPLAY_OPTION_GRID 0x100u
/* Arcade look "2D camera", offline: the game runs the 2D-style build's own camera code (flat
 * projection, eye straight in front of the action, its tracking and zoom) as with that build's disc.
 * The host sends it only offline; online the renderer's flat projection stands in for it. */
#define MU_DISPLAY_OPTION_ARCADE_CAMERA 0x200u
/* "Hide KO explosions": the blast-zone explosion is spawned far below anything a camera shows, so
 * it still runs in full (its particles draw random numbers, some only as its model is drawn) and
 * the match is the same; it is only out of sight. Online and in replays too. */
#define MU_DISPLAY_OPTION_NO_KO_EXPLOSIONS 0x400u
/* "Hide emblems behind percents": the character emblem behind each damage percent is not drawn. */
#define MU_DISPLAY_OPTION_NO_HUD_EMBLEMS 0x800u
/* Community codes (HUD tab), the native versions of the players' favourite Gecko codes. All are
 * picture or sound only: never in a replay, never sent to an opponent. */
#define MU_DISPLAY_OPTION_HUD_FADE           0x00001000u   /* HUD Transparency: a player's HUD fades while a fighter is behind it */
#define MU_DISPLAY_OPTION_ANGEL_STOCK_COLORS 0x00002000u   /* the respawn platform's colour by the stocks left */
#define MU_DISPLAY_OPTION_NANA_PERCENT       0x00004000u   /* Nana's damage shown under Popo's */
#define MU_DISPLAY_OPTION_ALLY_INDICATORS    0x00008000u   /* online: YOU over your fighter; teams: a heart over your teammate */
#define MU_DISPLAY_OPTION_NO_GO_TEXT         0x00010000u   /* no GO! graphic at the start of a match (its sound stays) */
#define MU_DISPLAY_OPTION_HITBOX_ID_COLORS   0x00020000u   /* shown hitboxes coloured by id: 0 red, 1 green, 2 cyan, 3 purple */
#define MU_DISPLAY_OPTION_HITBOX_ID_ORDER    0x00040000u   /* shown hitboxes drawn 3 to 0, so id 0 (the highest priority) is on top */
#define MU_DISPLAY_OPTION_HITBOX_ANGLES      0x00080000u   /* shown hitboxes carry a line along their knockback angle */
#define MU_DISPLAY_OPTION_HQ_FOD_REFLECTIONS 0x00100000u   /* Fountain of Dreams reflections at full resolution with full models */
#define MU_DISPLAY_OPTION_VCANCEL_SOUND      0x00200000u   /* the menu's confirm sound on a successful V-cancel */
#define MU_DISPLAY_OPTION_NO_FIGHTER_SHADOWS 0x01000000u   /* No Character Shadows: fighters cast no shadow on the stage */
#define MU_DISPLAY_OPTION_CENTER_2P_HUD      0x04000000u   /* Center Align 2P HUD: players 1 and 2 only, the HUD laid out for two */
#define MU_DISPLAY_OPTION_NO_TRAINING_HUD    0x08000000u   /* Training's speed, enemy and damage panels are not drawn while its menu is closed */
/* Online 1v1 port colours (bits 28-31: player 1's colour index, then player 2's; 0 for none): the tag and
 * damage display of each player in that port colour (0 red, 1 blue, 2 yellow, 3 green). Display only. */
#define MU_DISPLAY_OPTION_PORT_COLOURS       0xF0000000u
#define MU_DISPLAY_OPTION_CODES_ALL 0x053FF000u
/* Offline community codes: they change menu timing and the pause, so the host sends them only
 * outside network play (source_host_options.cpp h_display_options). Saved with the codes above. */
#define MU_DISPLAY_OPTION_INSTANT_MELEE      0x00400000u   /* Instant Melee: faster stage, stage select and character select loads; pause during the countdown */
#define MU_DISPLAY_OPTION_FREE_PAUSE_CAMERA  0x00800000u   /* Unrestricted pause camera */
#define MU_DISPLAY_OPTION_BOOT_TO_CSS        0x02000000u   /* Boot to CSS: the game starts at the character select */
#define MU_DISPLAY_OPTION_OFFLINE_CODES 0x02C00000u
#define MU_DISPLAY_OPTION_CODES_OFFLINE_ONLY \
    (MU_DISPLAY_OPTION_OFFLINE_CODES | MU_DISPLAY_OPTION_HQ_FOD_REFLECTIONS | MU_DISPLAY_OPTION_VCANCEL_SOUND)
#define MU_DISPLAY_OPTION_HITBOX_CODES \
    (MU_DISPLAY_OPTION_HITBOXES | MU_DISPLAY_OPTION_HITBOX_ID_COLORS | MU_DISPLAY_OPTION_HITBOX_ID_ORDER | \
     MU_DISPLAY_OPTION_HITBOX_ANGLES)
#define MU_DISPLAY_OPTION_BLOCKED_CODES(ranked) \
    (MU_DISPLAY_OPTION_CODES_OFFLINE_ONLY | ((ranked) ? MU_DISPLAY_OPTION_HITBOX_CODES : 0u))

#define MU_GAME_OPTION_NO_SCREEN_SHAKE 0x1u   /* camera quake removed from the drawn view */
#define MU_GAME_OPTION_PAL_STOCK_ICONS 0x2u   /* stock row at PAL size and height; lost stocks hide */
/* The retail game without Legacy's always-on code set (Slippi's "General Codes" and "Lagless FoD",
 * built into the native game): for parity runs against the code-free recompilation. Read once at
 * boot, as Legacy applies those codes once. */
#define MU_GAME_OPTION_VANILLA 0x4u
#define MU_GAME_OPT_SLIPPI_MENUS 0x8u
/* Training Lab (M3), Training mode only, offline only: savestates on D-pad Right / Left, and the
 * game's collision bubbles over the model or alone. */
#define MU_GAME_OPTION_LAB                 0x00008000u
#define MU_GAME_OPTION_LAB_BUBBLES         0x00010000u
#define MU_GAME_OPTION_LAB_BUBBLES_ONLY    0x00020000u
#define MU_GAME_OPTION_LAB_OVERLAY         0x00040000u   /* host only: inputs and frame data */
#define MU_GAME_OPTION_LAB_DI_MASK         0x00180000u   /* dummy DI: 0 none, 1 in, 2 out, 3 random */
#define MU_GAME_OPTION_LAB_DI_SHIFT        19
#define MU_GAME_OPTION_LAB_REACT_MASK      0x00600000u   /* after hitstun: 0 none, 1 jump, 2 shield, 3 spot dodge */
#define MU_GAME_OPTION_LAB_REACT_SHIFT     21
#define MU_GAME_OPTION_LAB_TECH_MASK       0x03800000u   /* tech: 0 own, 1 in place, 2 toward, 3 away, 4 random */
#define MU_GAME_OPTION_LAB_TECH_SHIFT      23
#define MU_GAME_OPTION_LAB_LOOP            0x04000000u   /* playback returns to the kept moment and repeats */
/* Training Mode CE's packaged assets are available. */
#define MU_GAME_OPTION_TMCE                0x08000000u
/* Reserved game option bit from the legacy renderer widening mode. */
#define MU_GAME_OPTION_TRUE_WIDESCREEN     0x20000000u
/* The language the player chose in the PC settings: 0 the game's own choice (its save), 1 Japanese,
 * 2 English. The game answers with it wherever it reads its saved language (lblanguage.c). */
#define MU_GAME_OPTION_LANGUAGE_MASK       0xC0000000u
#define MU_GAME_OPTION_LANGUAGE_SHIFT      30

/* 0x00080000 to 0x00400000: the L-cancel flash choices (mu_lcancel_flash.h). */
#define MU_GAME_OPTION2_20XX_CPUS        0x00800000u   /* CPUs play with the 20XX Hack Pack's AI */
#define MU_GAME_OPTION2_STADIUM_FROZEN      0x01000000u   /* Pokemon Stadium never transforms (offline, a plain option) */

/* Third option word (host API 17, game_options3): 20XX Hack Pack training options for CPUs, native
 * (sourceport/game/shim/mu_20xx_cpu.c). Plain options from the Game tab: no pack or save needed,
 * offline only, never in a TM-CE event; recorded in a replay as "muOptions3". */
#define MU_GAME_OPTION3_CPU_TECH_MASK    0x00000007u   /* 0 off, 1 in place, 2 roll forward, 3 roll back, 4 miss, 5 random */
#define MU_GAME_OPTION3_CPU_TECH_SHIFT   0
#define MU_GAME_OPTION3_CPU_GETUP_MASK   0x00000038u   /* 0 off, 1 stand, 2 roll forward, 3 roll back, 4 attack, 5 random */
#define MU_GAME_OPTION3_CPU_GETUP_SHIFT  3
#define MU_GAME_OPTION3_CPU_DI_MASK      0x000000C0u   /* 0 off, 1 none, 2 random, 3 survival */
#define MU_GAME_OPTION3_CPU_DI_SHIFT     6
#define MU_GAME_OPTION3_CPU_SDI_MASK     0x00000700u   /* 0 off, 1 none, 2 random, 3 with the hit, 4 against it, 5 up, 6 down */
#define MU_GAME_OPTION3_CPU_SDI_SHIFT    8
#define MU_GAME_OPTION3_CPU_NO_TAUNT     0x00000800u   /* CPUs never taunt */
#define MU_GAME_OPTION3_CPU_LCANCEL      0x00001000u   /* CPUs L-cancel every aerial landing */
#define MU_GAME_OPTION3_CPU_NO_RAPID_JAB 0x00002000u   /* CPU Captain Falcon never starts his rapid jab */
#define MU_GAME_OPTION3_CPU_NO_TRANSFORM 0x00004000u   /* CPU Zelda and Sheik never use their down special */
#define MU_GAME_OPTION3_CPU_ALL          0x00007FFFu
/* "Unlock everything" switched off (Game tab): the save file decides what is unlocked. A plain
 * option; the game ignores it in a network session (shim/mu_gecko.c mu_unlock_all). */
#define MU_GAME_OPTION3_LOCKED_CONTENT       0x80000000u
/* "Show results screen" switched off (Game tab): an offline match goes back to character select
 * (shim/mu_gecko.c mu_skip_results). */
#define MU_GAME_OPTION3_SKIP_RESULTS         0x40000000u

/* One writable region of game-owned state. Regions do not include the live native stack, host
 * timing, ARAM, or process allocations; callers must capture those separately for rollback. */
typedef struct MuStateRegion {
    void* address;
    uint32_t size;
} MuStateRegion;

/* Game API version 4: the game publishes its state regions for native snapshot work.
 * Version 5: and the ranges inside them that snapshots must skip. */

typedef struct MuGameApi {
    uint32_t version;   /* MU_GAME_API_VERSION */

    /* Runs the game. Returns when it stops. */
    int32_t (*run)(void);
    /* One 60 Hz tick: the host calls this from its own frame loop, inside the game's poll(). */
    void (*retrace)(void);
    /* Alarms the game registered; the host calls this with the current timebase. */
    void (*fire_alarms)(uint64_t now);
    /* The audio buffer the game handed to AI has been played. */
    void (*ai_dma_done)(void);
    /* Snapshot at a retrace boundary, before the next game update. */
    void (*state_snapshot)(MuStatePod* out);
    /* Version 3. L-cancel helper state, read when the host reads the pads. */
    void (*lcancel_view)(MuLcancelView* out);
    /* Version 4. Returns the required region count; fills up to `capacity` entries. */
    uint32_t (*state_regions)(MuStateRegion* out, uint32_t capacity);
    /* Version 5. Ranges inside the state regions that a rollback snapshot must neither save nor
     * restore: audio driver state, host-coupled shim state and the online bookkeeping itself.
     * Same calling convention as state_regions. */
    uint32_t (*state_exclusions)(MuStateRegion* out, uint32_t capacity);
    /* Version 13. Snapshot ranges, plus the draw-only sidecar if requested. The range count
     * covers gameplay only and follows the same calling convention as state_regions. */
    uint32_t (*snapshot_ranges)(MuStateRegion* out, uint32_t capacity, MuSnapshotSidecar* sidecar);
    /* Version 6. The practice bridge: the host's Training tools (native_practice.cpp) read and
     * change the few pieces of scene state they need through these operations (MU_PRACTICE_*).
     * `args` carries inputs and receives outputs; returns 0 on success, -1 for an unknown op. */
    int32_t (*practice)(int32_t op, int32_t* args, int32_t count);
    /* Version 10: exact MU_CSS_SIZE bytes; returns zero on success, before any body input. */
    int32_t (*css_state)(int32_t operation, void* bytes, uint32_t size);
    /* Version 12: the active scene's draw aspect, or zero for its authored camera. */
    float (*draw_aspect)(void);
} MuGameApi;

/* Ops marked retired served the practice search (removed): the game no longer answers them (-1).
 * Their numbers stay taken; never renumber an op. */
enum {
    MU_PRACTICE_SCENE = 0,          /* out: [0] major, [1] minor state id */
    MU_PRACTICE_REQUEST_MAJOR = 6,  /* in [0] major: leave the current scene for it */
    MU_PRACTICE_GET_ONLINE_MODE = 8,    /* out [0] */
    MU_PRACTICE_CPU_MOVE = 11,          /* a[0], a[1]: move the CPU by x, y hundredths of a unit */
    MU_PRACTICE_TRAINING_STAGE = 13,    /* retired */
    MU_PRACTICE_TRAINING_PICK = 12,     /* retired */
    MU_PRACTICE_FRAME_PAUSE = 10,       /* a[0] pause (1), run (0) or ask (-1); a[1] step one frame; a[0] out: paused */
    MU_PRACTICE_UNLOCKED = 14,          /* out a[0]: bit per character kind the memory card has unlocked */
    MU_PRACTICE_CSS_PICK = 16,          /* retired (YouGame) */
    MU_PRACTICE_FRIENDS_RETURN = 17,    /* retired (YouGame) */
    MU_PRACTICE_PAGE_PAUSE = 15,    /* in [0] -1 query, 0 resume, 1 pause; out [0] flag,
                                      [1] live match, [2] scene frame counter; with n >= 5 also
                                      [3] Start's pause, [4] a match scene (game state) */
    MU_PRACTICE_BOOT_MATCH = 35,    /* agent test: the --match VS game from the main menu, no
                                      character or stage screens; returns its stage, -1 refused
                                      (shim/mu_boot_match.c). 32-34 are the CPU bracket's ops. */
};

/* The library's one export. The host fills `host`, the game fills `game`. */
typedef int32_t (*MuGameEntry)(const MuHostApi* host, MuGameApi* game);

#ifdef __cplusplus
}
#endif
#endif
