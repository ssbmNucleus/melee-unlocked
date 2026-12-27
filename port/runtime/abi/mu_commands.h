/* Every command id of the game -> host command channel, in one place. Both sides include this file.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The channel: the game calls mu_online_abi_command / mu_slippi_command (sourceport/game/shim/
 * mu_online_abi.c, mu_entry.c) -> MuHostApi.slippi_command -> h_slippi_command (port/app/source_host.cpp)
 * -> slippi::online::native_command (port/runtime/hle/native_slippi_bridge.h) -> the lambda in h_slippi_command (the
 * private ids) -> slippi::online::handle (Slippi's ids). The game asks, the host answers; the host never
 * pushes. Results: 0 ok, -1 nobody answers the id, -2 bounds, -3 needs native rollback.
 *
 * Rules (each one has bitten):
 * - The reply buffer must hold MU_SLIPPI_RESPONSE_CAPACITY (4096, mu_host.h) bytes, or every call fails
 *   with -2 before any handler runs: `static unsigned char reply[4096]`.
 * - command_payload_valid (native_slippi_bridge.h) runs first and gives Slippi's ids fixed payload sizes.
 *   A private command on a Slippi number inherits that number's size rule (0xFA: 0 or 5 bytes only).
 * - Use these names on both sides. No local #define, enum or literal for a command id anywhere else.
 *   This file includes nothing (game files must not see the C library's types through it).
 * - A new id: one line in MU_COMMAND_LIST with a number of its own. Two entries with the same number do
 *   not compile (mu_command_id_listed below: a duplicate case label).
 * - A second command on a taken id (told apart by payload length or first byte) goes in
 *   MuCommandSharedId below as `= <the owner's name>`, and its branch in the host lambda must come
 *   before any branch that would take the same id and length.
 *
 * Free ids: 0xDC-0xDD, 0xE0, 0xE6, 0xEF, 0xFC, 0xFE, 0xFF.
 *
 * Netplay message ids are a different id space and are not here: the first byte of a packet between
 * two players (0xE0 MU_BUILD, 0xE4 pick preview, 0xE6 setup hash, 0xE7 reserved, 0xEA skins, ...). They
 * live in port/runtime/hle/slippi_net.h (enum NetMsg) and the wire headers beside this file
 * (mu_pick_preview.h, mu_setup_hash.h, port/runtime/hle/mu_skin_wire.h). A command and a message that
 * share a number do not clash. */
#ifndef MU_COMMANDS_H
#define MU_COMMANDS_H

/* X(name, id): every id that owns its number. The comment: who sends it, what it does. */
#define MU_COMMAND_LIST(X)                                                                                     \
    /* ---- Slippi's online commands: Slippi's numbers and payload sizes, answered by                    */  \
    /* slippi::online::handle (port/runtime/hle/slippi_online.cpp) or by a --p2p-* session's handler.   */  \
    X(MU_CMD_ONLINE_INPUTS, 0xB0)          /* mu_online.c, each online frame: the local pad; reply the remote pads */ \
    X(MU_CMD_CAPTURE_SAVESTATE, 0xB1)      /* mu_online.c: keep a rollback snapshot of this frame */                  \
    X(MU_CMD_LOAD_SAVESTATE, 0xB2)         /* native reply: one byte, 1 if restored, 0 if missing */                  \
    X(MU_CMD_GET_MATCH_STATE, 0xB3)        /* mu_online.c, mu_slippi_menu.c: the match state block (MSRB) */          \
    X(MU_CMD_FIND_OPPONENT, 0xB4)          /* mu_slippi_menu.c: start a search (mode, connect code) */                \
    X(MU_CMD_SET_MATCH_SELECTIONS, 0xB5)   /* mu_slippi_menu.c: the online character and stage picks */              \
    X(MU_CMD_OPEN_LOGIN, 0xB6)             /* mu_slippi_menu.c: the Log in row */                                     \
    X(MU_CMD_LOGOUT, 0xB7)                 /* Slippi's; the Source Port game does not send it */                      \
    X(MU_CMD_UPDATE_APP, 0xB8)             /* mu_slippi_menu.c: the Update row */                                     \
    X(MU_CMD_GET_ONLINE_STATUS, 0xB9)      /* mu_slippi_menu.c: login state, name and connect code */                 \
    X(MU_CMD_CLEANUP_CONNECTION, 0xBA)     /* mu_slippi_menu.c, mu_slippi_css.c: leave the session (reason byte) */   \
    X(MU_CMD_SEND_CHAT_MESSAGE, 0xBB)      /* mu_slippi_menu.c: a chat message */       \
    X(MU_CMD_GET_NEW_SEED, 0xBC)           /* mu_slippi_menu.c: the match's random seed */                            \
    X(MU_CMD_REPORT_GAME, 0xBD)            /* mu_online.c: the finished game, for Slippi's report */                  \
    X(MU_CMD_FETCH_CODE_SUGGESTION, 0xBE)  /* mu_slippi_menu.c name entry: a connect code suggestion */               \
    X(MU_CMD_OVERWRITE_SELECTIONS, 0xBF)   /* mu_ranked_setup_online.c: a Ranked set's agreed picks */                \
    X(MU_CMD_GP_COMPLETE_STEP, 0xC0)       /* mu_ranked_setup_online.c: a game-prep step done (5 bytes) */            \
    X(MU_CMD_GP_FETCH_STEP, 0xC1)          /* mu_ranked_setup_online.c: the other side's game-prep step */            \
    X(MU_CMD_REPORT_SET_COMPLETE, 0xC2)    /* mu_ranked_setup_online.c, mu_slippi_menu.c: a set ended (mode) */       \
    X(MU_CMD_GET_PLAYER_SETTINGS, 0xC3)    /* mu_slippi_chat.c: the players' chat message lists */                    \
    X(MU_CMD_REPORT_MATCH_STATUS, 0xC4)    /* mu_online.c, mu_ranked_setup_online.c: a match status update */         \
    X(MU_CMD_GET_DELAY, 0xD5)              /* Slippi's; the Source Port game does not send it */                      \
    X(MU_CMD_MUSIC_PLAY, 0xD6)             /* mu_audio.c: start a song (disc offset, length) on the host jukebox */   \
    X(MU_CMD_MUSIC_STOP, 0xD7)             /* mu_audio.c: stop the jukebox */                                         \
    X(MU_CMD_MUSIC_VOLUME, 0xD8)           /* mu_audio.c: the game's music volume (1 byte) */                         \
    X(MU_CMD_GET_RANK, 0xE3)               /* mu_ranked_rank.c, mu_ranked_set.c: the local player's rank */           \
    X(MU_CMD_FETCH_RANK, 0xE4)             /* mu_ranked_rank.c: fetch the rank after a set */                         \
    X(MU_CMD_GET_RANK_VISIBILITY, 0xE5)    /* Ranked UI: show own rank (bit 0), opponent rank (bit 1) */             \
    X(MU_CMD_NATIVE_MENU_FLAGS, 0xFA)      /* mu_slippi_menu.c, no payload: which online rows the menu offers */      \
    /* ---- Reserved Slippi EXI command IDs. ---- */             \
    X(MU_CMD_EXI_LOG_MESSAGE, 0xD0)        /* reserved */                                                             \
    X(MU_CMD_EXI_FILE_LENGTH, 0xD1)        /* reserved */                                                             \
    X(MU_CMD_EXI_FILE_LOAD, 0xD2)          /* reserved */                                                             \
    X(MU_CMD_EXI_GCT_LENGTH, 0xD3)         /* reserved */                                                             \
    X(MU_CMD_EXI_GCT_LOAD, 0xD4)           /* reserved */                                                             \
    X(MU_CMD_EXI_PREMADE_TEXT_LENGTH, 0xE1) /* reserved */                                                            \
    X(MU_CMD_EXI_PREMADE_TEXT_LOAD, 0xE2)  /* reserved */                                                             \
    /* ---- This port's own commands, answered in the h_slippi_command lambda (source_host.cpp). ---- */             \
    X(MU_CMD_ONLINE_CONTENT, 0xC6)         /* mu_slippi_css.c, op byte first: custom fighters online (online_content_command) */ \
    X(MU_CMD_DISPLAY_SETTINGS, 0xC7)      /* Codes menu: local setting {id, value or 0xFF} */ \
    X(MU_CMD_MOD_BROWSER, 0xC5)            /* sub-command byte first: Mods menu, gallery, roster, plugins, port costume, CSS skins (mod_browser_command) */ \
    X(MU_CMD_LOBBY, 0xC9)                  /* mu_lobby_list.c, op byte first: doubles lobbies (lobby_command) */      \
    X(MU_CMD_ITEM_SWITCH, 0xCA)            /* mu_online_options.c: read or edit the lobby's item set */               \
    X(MU_CMD_CHAT_TICKET, 0xCB)            /* mu_slippi_chat.c, no payload: the match-ticket revision (u32 BE) */ \
    X(MU_CMD_TRAINING_QUEUE, 0xCC)        /* mu_training_queue.c: keep/start, poll, cancel or resume a search */ \
    X(MU_CMD_ONLINE_MATCH_BEGIN, 0xCD)    /* mu_online.c: reset local rollback checkpoints for the new scene */ \
    X(MU_CMD_STAGE_SELECT_EXTENSION, 0xCE) /* local optional stage-select UI */ \
    X(MU_CMD_ROTATION, 0xCF)               /* Private rotation room, outside the match connection */ \
    X(MU_CMD_NAMED_ARCHIVE_SCOPE, 0xD9)    /* local begin/end byte and 1-32 path bytes, no NUL (mu_content.c) */     \
    X(MU_CMD_CSS_FRAME, 0xDA)              /* mu_slippi_css.c, every CSS frame (0 or 52 bytes: camera) -> sound id; 5 bytes: a hand moved */ \
    X(MU_CMD_MATCH_CONTENT, 0xDB)      /* local match archive lifecycle */ \
    X(MU_CMD_ZELDA_AS_SHEIK, 0xDE)         /* mu_slippi_css.c: a human's Zelda starts as Sheik (setting, offline) */  \
    X(MU_CMD_BUTTON_LABEL, 0xDF)           /* mu_slippi_css.c: the key bound to a pad button (port, PAD bit BE16) */  \
    X(MU_CMD_CPU_AI, 0xE7)                 /* mu_cpu_ai.c, op byte first: the CPU AI picker's choices, offline */     \
    X(MU_CMD_FRAME_EVENT, 0xE8)            /* mu_framedata.c: a replay frame event for the coach */                   \
    X(MU_CMD_REPLAY_DEFENSE, 0xE9)         /* mu_replay_defend.c: a takeover's opponent settings (MuPcConfig) */      \
    X(MU_CMD_REPLAY_SAVE_NOTICE, 0xEA)     /* mu_slippi_menu.c: 1 saved to default once, 2 each failed save, 3 each kept as .part */     \
    X(MU_CMD_STAGE_SONGS, 0xEB)            /* gr/ground.c (decomp): a stage's main and alternate songs (16 bytes) */  \
    X(MU_SQUAD_COMMAND, 0xEC)              /* mu_squad*.c, op byte first: Squad Strike (mu_squad_wire.h) */           \
    X(MU_PICK_PREVIEW_COMMAND, 0xED)       /* mu_slippi_menu.c: live pick previews, send or read (mu_pick_preview.h) */ \
    X(MU_CMD_SELFTEST_KEEP, 0xF0)          /* mu_online.c, native self-test only: keep the state as a reference */    \
    X(MU_CMD_SELFTEST_COMPARE, 0xF1)       /* mu_online.c, native self-test only: compare with the reference */       \
    X(MU_CMD_LAB_SAVE, 0xF2)               /* mu_lab.c: Training Lab save state */                                    \
    X(MU_CMD_LAB_LOAD, 0xF3)               /* mu_lab.c: Training Lab load state */                                    \
    X(MU_CMD_LAB_ADVANTAGE, 0xF4)          /* mu_lab.c: frame advantage for the overlay (s32 BE, kind) */             \
    X(MU_CMD_PRACTICE_CPU, 0xF6)           /* mu_practice_cpu.c: no payload -> MuPcConfig; 2 or 3 bytes: its status */ \
    X(MU_CMD_SKIN_CYCLE, 0xF9)             /* mu_content.c: CSS L / R steps a costume through its installed skins */  \
    X(MU_CMD_STAGE_VARIANT, 0xFB)          /* stage select steps a local archive variant */

#define MU_COMMAND_ENUM_(name, id) name = id,
enum MuCommandId { MU_COMMAND_LIST(MU_COMMAND_ENUM_) MU_COMMAND_LIST_END_ };
#undef MU_COMMAND_ENUM_

/* POLL and RESUME reply with the matchmaking state. KEEP, START and CANCEL reply with 1
 * on acceptance. An error reply is ERROR_ENCOUNTERED followed by the reason in Shift-JIS.
 * KEEP also works on a connected select screen before this player locks in. POLL then replies
 * OPPONENT_READY once every other player has. CHAT, while connected, replies with the next quick-chat
 * message from another player (0 for none) and that player's index, and hands each out once. */
enum MuTrainingQueueOp {
    MU_TRAINING_QUEUE_KEEP,
    MU_TRAINING_QUEUE_START,   /* followed by the ordinary Find Opponent payload */
    MU_TRAINING_QUEUE_POLL,
    MU_TRAINING_QUEUE_CANCEL,
    MU_TRAINING_QUEUE_RESUME,
    MU_TRAINING_QUEUE_CHAT,
};
enum { MU_TRAINING_QUEUE_OPPONENT_READY = 6 };   /* past Matchmaking::ERROR_ENCOUNTERED */

enum MuRotationOp {
    MU_ROT_POLL, MU_ROT_CREATE, MU_ROT_JOIN, MU_ROT_LEAVE, MU_ROT_READY, MU_ROT_WATCH,
    MU_ROT_LINE, MU_ROT_RULE, MU_ROT_LENGTH, MU_ROT_PICK, MU_ROT_SCORE, MU_ROT_RESULT, MU_ROT_CANCEL,
    MU_ROT_RENEW, MU_ROT_START
};
enum MuRotationPhase { MU_ROT_IDLE, MU_ROT_SELECT, MU_ROT_PLAY, MU_ROT_FINISH };

enum MuDisplaySetting {
    MU_DISPLAY_SETTING_NO_SHAKE,
    MU_DISPLAY_SETTING_LCANCEL_FLASH,  /* Off, Missed, Success, Both */
    MU_DISPLAY_SETTING_HIDE_HUD,
    MU_DISPLAY_SETTING_AUTO_LCANCEL,
    MU_DISPLAY_SETTING_HUD_FADE,
    MU_DISPLAY_SETTING_NANA_PERCENT,
    MU_DISPLAY_SETTING_ALLY_INDICATORS,
    MU_DISPLAY_SETTING_ANGEL_STOCK_COLORS,
    MU_DISPLAY_SETTING_NO_GO_TEXT,
    MU_DISPLAY_SETTING_NO_FIGHTER_SHADOWS,
    MU_DISPLAY_SETTING_CENTER_2P_HUD,
    MU_DISPLAY_SETTING_HITBOX_ID_COLORS,
    MU_DISPLAY_SETTING_HITBOX_ID_ORDER,
    MU_DISPLAY_SETTING_HITBOX_ANGLES,
    MU_DISPLAY_SETTING_HQ_FOD_REFLECTIONS,
    MU_DISPLAY_SETTING_VCANCEL_SOUND,
    MU_DISPLAY_SETTING_INSTANT_MELEE,
    MU_DISPLAY_SETTING_FREE_PAUSE_CAMERA,
    MU_DISPLAY_SETTING_BOOT_TO_CSS,
    MU_DISPLAY_SETTING_SHOW_HITBOXES,
    MU_DISPLAY_SETTING_COUNT
};

/* Commands that share a number with an entry of the list, told apart by payload length or first byte.
 * Each one names the entry whose number it takes, never a number of its own. */
enum MuCommandSharedId {
    /* 0xDA with 2 bytes: an online select option {option, value or 0xFF}. Auto L-cancel appends the CSS mode. */
    MU_CMD_ONLINE_OPTION = MU_CMD_CSS_FRAME,
    /* 0xFA with 5 bytes: mu_replay.c, the replay viewer's gate (s32 BE frame, 0 ask / 1 restore). */
    MU_CMD_REPLAY_GATE = MU_CMD_NATIVE_MENU_FLAGS
};

enum MuReplayGateReply {
    MU_REPLAY_GATE_RUN,
    MU_REPLAY_GATE_GO_BACK,
    MU_REPLAY_GATE_RESTORED,
    MU_REPLAY_GATE_RESTORED_PAUSED
};

/* The collision check: every number in MU_COMMAND_LIST is a case label here, so two entries with the
 * same number stop the build on both sides ("duplicate case value"). */
#define MU_COMMAND_CASE_(name, id) case id:
static inline int mu_command_id_listed(unsigned int id)
{
    switch (id) {
    MU_COMMAND_LIST(MU_COMMAND_CASE_)
        return 1;
    default:
        return 0;
    }
}
#undef MU_COMMAND_CASE_

#include "mu_content_path.h"
enum MuNamedArchiveScope { MU_NAMED_ARCHIVE_BEGIN, MU_NAMED_ARCHIVE_END };
/* A stage-select extension can consume an input without changing the archive. */
enum MuStageVariantResult {
    MU_STAGE_VARIANT_UNHANDLED, MU_STAGE_VARIANT_NO_FILE, MU_STAGE_VARIANT_UNCHANGED, MU_STAGE_VARIANT_CHANGED
};

/* Local variants accept the original stage archive path, including a subdirectory. */
enum { MU_STAGE_PATH_MAX = 63 };
enum MuMatchContentOp { MU_MATCH_CONTENT_BEGIN, MU_MATCH_CONTENT_END, MU_MATCH_CONTENT_QUERY };

/* MU_CMD_MOD_BROWSER subcommands, including the portrait picker and the roster plugin, are
 * MUW_MOD_BROWSER_OP_* in mu_wire.gen.h. */
enum MuRosterPluginOp { MU_ROSTER_PLUGIN_CLEAR, MU_ROSTER_PLUGIN_BIND, MU_ROSTER_PLUGIN_CHECK_REPLAY };
enum MuPortraitOp { MU_PORTRAIT_STATUS, MU_PORTRAIT_OPEN, MU_PORTRAIT_PICK, MU_PORTRAIT_LIST, MU_PORTRAIT_CANCEL };
enum MuPortraitState {
    MU_PORTRAIT_HIDDEN, MU_PORTRAIT_OFFLINE, MU_PORTRAIT_CHECKING, MU_PORTRAIT_READY,
    MU_PORTRAIT_RENDERING, MU_PORTRAIT_SAVED, MU_PORTRAIT_FAILED
};
enum { MU_PORTRAIT_ROWS = 5, MU_PORTRAIT_NAME = 40, MU_PORTRAIT_KEY = 513 };

#endif
