/* The game half of the rollback model check: one peer's real mu_online.c state plus a toy game.
 * rollback_model_game.c implements it in C (it includes the production file); rollback_model.cpp
 * drives it together with the host half. See docs/formal-rollback.md. */
#ifndef MU_ROLLBACK_MODEL_GAME_H
#define MU_ROLLBACK_MODEL_GAME_H
#ifdef __cplusplus
extern "C" {
#endif

enum {
    RM_HISTORY = 48,          /* frames after the base frame the shadow history covers */
    RM_QUEUE = 8,             /* raw pad queue entries */
    RM_SLOTS = 7,             /* snapshot slots: the host's begin_native_savestates default */
    RM_PEER_BYTES = 16384     /* upper bound of one peer's state blob (checked at start) */
};

/* Retrace options (rare real timings, explored as separate choices). */
enum {
    RM_OPT_DOUBLE_ALARM = 1,  /* the pad timer fires twice before the engine loop runs */
    RM_OPT_LATE_ALARM = 2     /* the pad timer fires once more in the middle of a re-simulation */
};

/* What the checker reads back after every step. */
typedef struct RmView {
    int frame;                /* mu_online.frame: next online pad frame to fetch */
    int engine_frame;         /* frames the toy game has run */
    int stable_finalized;
    int rollback_active, savestate_predicting, savestate_frame;
    int rollback_load_failed, desync_displayed, desync_risk_displayed;
    int disconnected, disconnect_displayed, game_over;
    unsigned max_depth, rollbacks, skips, advances;
    int predicted_pending[3]; /* per remote: predictions not yet compared */
    unsigned toy;             /* the toy game's state */
    int last_input;           /* the controller state the last pad sample read */
} RmView;

/* The game state before body `frame` as the last run of the frame before it left it; 0 if unknown. */
int rm_state_before(const void* blob, int frame, unsigned* state);

unsigned rm_peer_size(void);
/* Snapshot slots of the pool, for every peer (RM_SLOTS; fewer is a planted fault). */
void rm_set_slots(int count);
/* A fresh peer at match start (what mu_online_start_melee leaves), blob zeroed first: the player
 * on port `local_index` of `players`. */
void rm_peer_init(void* blob, int local_index, int players, int delay, int base_frame);
/* One retrace: the pad timer fires with the controller holding `input`, then the scene loop runs
 * until it waits for the next pad. `host` is handed back to rm_host_inputs and rm_host_log. */
void rm_retrace(void* blob, int host, int input, int options);
void rm_view(const void* blob, RmView* view);
/* Clears counters that only feed logs, so states that behave the same compare equal. */
void rm_canonicalize(void* blob);
/* Fault injection: flips the toy game's state, as a determinism bug would. */
void rm_corrupt(void* blob);
/* Shadow history: the pads the last run of body `frame` used (by port; 0xFF when garbage), and
 * whether that body has run. Frames are absolute. Returns 0 outside the kept window. */
int rm_applied(const void* blob, int frame, unsigned char pads[4]);
/* The first violation the game half saw since the last call, or NULL. */
const char* rm_take_violation(void);

/* Implemented by the host half. */
int rm_host_inputs(int host, const unsigned char* payload, unsigned size, unsigned char* response,
                   unsigned capacity, unsigned* got);
void rm_host_log(int host, const char* text);

#ifdef __cplusplus
}
#endif
#endif
