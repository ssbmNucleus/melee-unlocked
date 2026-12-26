/* Engine named-file service. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_CONTENT_SERVICE_H
#define MU_CONTENT_SERVICE_H

#include <stdint.h>
#include "mu_content_path.h"

#ifdef __cplusplus
extern "C" {
#endif

enum MuContentResult {
    MU_CONTENT_OK = 1, MU_CONTENT_MISSING = 0, MU_CONTENT_IO_ERROR = -1,
    MU_CONTENT_BUFFER_TOO_SMALL = -2, MU_CONTENT_NO_SPACE = -3,
    MU_CONTENT_INVALID = -4
};
enum MuContentEvent { MU_CONTENT_BOOT, MU_CONTENT_CHANGE_READY, MU_CONTENT_BEFORE_OPEN };
enum MuContentFlags {
    MU_CONTENT_VANILLA_ONLY = 1u << 0, MU_CONTENT_VANILLA_GAME = 1u << 1,
    MU_CONTENT_REPLAY = 1u << 2, MU_CONTENT_ONLINE_TEST = 1u << 3,
    MU_CONTENT_ONLINE_ACTIVE = 1u << 4, MU_CONTENT_P2P = 1u << 5
};

enum MuFilePathView { MU_FILE_PATH_RAW, MU_FILE_PATH_MOUNTED };
typedef int32_t (*MuFilePathVisitor)(void *user, const char *path, uint32_t offset);

typedef struct MuContentServices {
    void *ctx;
    /* Raw retail disc. Null dst and zero capacity probe size.
     * A short buffer receives the required size. Installer workers may call this after mount. */
    int32_t (*read_mounted)(void *ctx, const char *basename, uint8_t *dst,
                            uint32_t capacity, uint32_t *size);
    /* Boot or simulation thread. Checks whether the underlying active FST still uses the disc. */
    int32_t (*mounted_owns)(void *ctx, const char *path);
    /* Boot or simulation thread. Copies bytes for future scoped loads. Null data with zero size
     * withdraws the alias. Exhaustion refuses new opens of the path until a publish or withdrawal.
     * Previously pinned loads survive both. */
    int32_t (*set_override)(void *ctx, const char *path, const uint8_t *data, uint32_t size);
    void (*log_line)(void *ctx, const char *line);
    /* Paths are borrowed for the callback. Return zero from the visitor to stop successfully.
     * The raw view is readable on workers. The mounted view includes each available retail
     * alias, and is only callable at a boot or simulation safe point. */
    int32_t (*visit_file_paths)(void *ctx, uint32_t view, MuFilePathVisitor visit, void *user);
    /* Boot or simulation thread. Read the active system/retail file beneath any alias. */
    int32_t (*read_presentation_base)(void *ctx, const char *path, uint8_t *dst,
                                      uint32_t capacity, uint32_t *size);
    /* A presentation alias is also visible to synchronous menu loaders without a scope.
     * Only publish at their scene boundaries or while the Mods gallery owns the scene. */
    int32_t (*set_presentation)(void *ctx, const char *path, const uint8_t *data, uint32_t size);
} MuContentServices;

typedef struct MuContentProvider {
    void *ctx;
    /* Called synchronously at simulation safe points or boot. Only BEFORE_OPEN supplies a path.
     * A borrowed path lasts through the call. Read and audio workers never call the provider. */
    void (*refresh)(void *ctx, uint32_t event, uint32_t flags, const char *path);
} MuContentProvider;

const MuContentServices *mu_content_services(void);
/* Copies the provider table for the session. Bind null at a drained boundary to withdraw aliases.
 * The caller owns its context and must keep it alive while its workers are using it. */
void mu_content_bind(const MuContentProvider *provider);

/* Local presentation, at stage select or immediately before match preload. Callbacks
 * run on the simulation thread and report whether archive lookup changed. */
typedef struct MuStagePresentationProvider {
    int32_t (*prepare)(const char *stage_path);
    int32_t (*cycle)(const char *stage_path, int32_t direction);
    void (*refresh)(const char *stage_path);
} MuStagePresentationProvider;

void mu_content_bind_stage_presentation(const MuStagePresentationProvider *provider);
int32_t mu_content_prepare_stage_presentation(const char *stage_path);
int32_t mu_content_cycle_stage_presentation(const char *stage_path, int32_t direction);
void mu_content_refresh_stage_presentation(const char *stage_path);

enum MuMatchContentSource { MU_MATCH_LOCAL, MU_MATCH_PEER, MU_MATCH_REPLAY };
typedef struct MuStageIdentity {
    uint8_t base_kind;
    uint8_t sha256[32];
    char name[40];
} MuStageIdentity;
typedef struct MuStageBase {
    uint8_t kind;
    char path[MU_NAMED_ARCHIVE_PATH_MAX + 1];
} MuStageBase;
typedef struct MuStageChoice {
    MuStageIdentity stage;
    uint8_t status;
} MuStageChoice;
typedef struct MuStageSelectOnline {
    void *ctx;
    uint32_t (*refresh_choices)(void *ctx, MuStageChoice *out, uint32_t capacity);
    uint8_t (*status)(void *ctx, const MuStageIdentity *stage);
    uint8_t (*pick)(void *ctx, const MuStageIdentity *stage, uint16_t *token);
} MuStageSelectOnline;
typedef struct MuMatchContentRequest {
    uint32_t source, flags;
    int32_t online_mode;
    uint16_t base_kind;
    MuStageIdentity required_stage;
} MuMatchContentRequest;
typedef struct MuMatchStage {
    MuStageIdentity identity;
    MuStageBase base;
    const uint8_t *bytes;
    uint32_t size;
    void *lease;
    void (*release)(void *lease);
} MuMatchStage;
typedef struct MuMatchContentProvider {
    void *ctx;
    int32_t (*enabled)(void *ctx, uint32_t source, uint32_t flags, int32_t online_mode);
    uint32_t (*list_stages)(void *ctx, MuStageIdentity *out, uint32_t capacity);
    int32_t (*stage_base)(void *ctx, const char *path, uint8_t kind, MuStageBase *out);
    int32_t (*prepare)(void *ctx, const MuMatchContentRequest *request, MuMatchStage *out);
    void (*clear_selection)(void *ctx);
    int32_t (*stage_select)(void *ctx, const uint8_t *in, uint32_t in_size,
                           uint8_t *out, uint32_t capacity, uint32_t *out_size);
} MuMatchContentProvider;

/* Bind on startup and unbind after stopping provider workers. List and enabled may run on a
 * network worker. The simulation thread owns epochs and all other operations. */
void mu_content_bind_match(const MuMatchContentProvider *provider);
int32_t mu_content_match_enabled(uint32_t source, uint32_t flags, int32_t online_mode);
uint32_t mu_content_list_stages(MuStageIdentity *out, uint32_t capacity);
int32_t mu_content_stage_base(const char *path, uint8_t kind, MuStageBase *out);
void mu_content_clear_stage_selection(void);
int32_t mu_content_stage_select(const uint8_t *in, uint32_t in_size,
                               uint8_t *out, uint32_t capacity, uint32_t *out_size);
int32_t mu_content_prepare_match(uint64_t epoch, const MuMatchContentRequest *request);
int32_t mu_content_begin_match(uint64_t epoch, uint16_t base_kind,
                               const char *base_path, uint32_t *lookup_changed);
/* End withdraws the alias and cancels an uncommitted reservation. Drain releases a retired
 * generation after the game has evicted its preload entries and completed its queued work. */
uint32_t mu_content_end_match(uint64_t epoch);
void mu_content_drain_match(uint64_t epoch);
int32_t mu_content_match_stage(MuStageIdentity *out, MuStageBase *base);

#ifdef __cplusplus
}
#endif
#endif
