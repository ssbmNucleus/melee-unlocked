/* Archive scopes and match preloading for installed content. */
#include <dolphin/os.h>
#include <melee/lb/lbaudio_ax.h>
#include <melee/lb/lbdvd.h>

#include "mu_native.h"
#include "mu_archive_scope.h"
#include <mu_commands.h>
#include <mu_wire_calls.h>
#include "mu_match_content.h"
#include "mu_stage_select_extension.h"

static void archive_scope(unsigned char operation, const char* path)
{
    static unsigned char response[4096];
    unsigned char payload[1 + MU_NAMED_ARCHIVE_PATH_MAX];
    unsigned int length = 0, got = 0;
    if (path == NULL) return;
    while (length < MU_NAMED_ARCHIVE_PATH_MAX && path[length] != '\0') {
        payload[1 + length] = (unsigned char) path[length];
        ++length;
    }
    if (length == 0 || path[length] != '\0') return;
    payload[0] = operation;
    mu_online_abi_command(MU_CMD_NAMED_ARCHIVE_SCOPE, payload, length + 1, response, sizeof response, &got);
}

void mu_content_begin_archive(const char* path)
{
    archive_scope(MU_NAMED_ARCHIVE_BEGIN, path);
}

void mu_content_end_archive(const char* path)
{
    archive_scope(MU_NAMED_ARCHIVE_END, path);
}

void mu_content_begin_major(void)
{
    mu_match_content_end();
    mu_audio_follow_view();
}

/* The title demo preloads four fighters and a stage into a heap of a fixed size (heap 4, 0x64B400
 * bytes), sized for the original files: the largest original set leaves about 113 KB. A stage skin
 * a megabyte or more larger than the file it replaces no longer fits with most fighter draws, and
 * the game stops with lbmemory.c:233. gm_801BF684 (gm/gmopeningmode.c) passes the stage it drew
 * through here: when that stage's file cannot fit beside the largest original fighter set,
 * another stage of the game's own demo list that does fit is returned in its place. With original
 * files every stage fits and nothing changes. Installed fighter skins are not counted: the host
 * query for their growth (0xFC) never answered (its reply buffer was 64 bytes, the channel needs
 * 4096) and was removed with the command registry. */
int mu_title_demo_stage(int stkind)
{
    extern const char* mu_ground_stage_file(int grkind);
    extern int Stage_8022519C(int stkind);
    extern int gm_801641CC(unsigned char index);
    extern unsigned int lbFileGetSize(const char* basename);
    const unsigned int budget = 0x64B400u - 4170176u;
    const char* file;
    unsigned int size;
    int i;
    if (stkind < 0 || stkind >= 0x11E) {
        return stkind;
    }
    file = mu_ground_stage_file(Stage_8022519C(stkind));
    if (file == NULL) {
        return stkind;
    }
    size = lbFileGetSize(file);
    if (((size + 31u) & ~31u) + 0x60u <= budget) {
        return stkind;
    }
    for (i = 0; i < 0x1D; i++) {
        const int other = gm_801641CC((unsigned char) i);
        const char* name;
        if (other == stkind || other < 0 || other >= 0x11E) {
            continue;
        }
        name = mu_ground_stage_file(Stage_8022519C(other));
        if (name == NULL) {
            continue;
        }
        size = lbFileGetSize(name);
        if (size != 0 && ((size + 31u) & ~31u) + 0x60u <= budget) {
            OSReport("[mods] the title demo drew a stage whose skin does not fit its memory; stage %d plays instead of %d\n",
                     other, stkind);
            return other;
        }
    }
    return stkind;
}

/* Match content owns a stage for the gameplay preload and Sudden Death. The earlier SSS and
 * online splash preloads keep their retail entry. */
int mu_match_content_begin(int stkind)
{
    extern int Stage_8022519C(int stkind);
    extern const char* mu_ground_stage_file(int grkind);
    static unsigned char response[4096];
    unsigned char payload[3 + MU_STAGE_PATH_MAX];
    unsigned int got = 0, n = 0;
    const char* path;
    if (stkind < 0 || stkind >= 0x148) return 1;
    path = mu_ground_stage_file(Stage_8022519C(stkind));
    if (path == NULL) return 1;
    const unsigned int limit = MU_STAGE_PATH_MAX - (*path == '/');
    if (*path == '/') ++path;
    while (n < limit && path[n] != '\0') {
        payload[3 + n] = (unsigned char)path[n];
        ++n;
    }
    if (!n || path[n] != '\0') return 1;
    payload[0] = MU_MATCH_CONTENT_BEGIN;
    payload[1] = (unsigned char)(stkind >> 8);
    payload[2] = (unsigned char)stkind;
    if (mu_online_abi_command(MU_CMD_MATCH_CONTENT, payload, 3 + n, response, sizeof response, &got) != 0 ||
        got != 1) return 0;
    if (response[0]) lbDvd_8001823C();
    return 1;
}

void mu_match_content_end(void)
{
    extern void mu_preload_retire_entry(int entry);
    static unsigned char response[4096];
    unsigned char operation = MU_MATCH_CONTENT_QUERY;
    unsigned int got = 0;
    if (mu_online_abi_command(MU_CMD_MATCH_CONTENT, &operation, 1, response, sizeof response, &got) == 0 &&
        got == 4 && response[0] < 0x80) {
        const int entry = (response[0] << 24) | (response[1] << 16) | (response[2] << 8) | response[3];
        mu_preload_retire_entry(entry);
    }
    operation = MU_MATCH_CONTENT_END;
    if (mu_online_abi_command(MU_CMD_MATCH_CONTENT, &operation, 1, response, sizeof response, &got) == 0 &&
        got == 1 && response[0]) lbDvd_8001823C();
}

int mu_stage_request_variant(const char* file, int next)
{
    static unsigned char response[4096];
    unsigned char payload[1 + MU_STAGE_PATH_MAX];
    unsigned int got = 0, n = 0;
    payload[0] = next ? 1 : 0;
    while (file != NULL && n < MU_STAGE_PATH_MAX && file[n] != '\0') {
        payload[1 + n] = (unsigned char) file[n];
        ++n;
    }
    if (mu_online_abi_command(MU_CMD_STAGE_VARIANT, payload, n + 1, response, sizeof response, &got) != 0 ||
        got != 1) return MU_STAGE_VARIANT_UNHANDLED;
    return response[0];
}

/* Keep the screen's existing preload and sound feedback for a handled request. */
int mu_stage_select_cycle_variant(int stkind, int next)
{
    extern int Stage_8022519C(int stkind);
    extern const char* mu_ground_stage_file(int grkind);
    const char* file = mu_ground_stage_file(Stage_8022519C(stkind));
    const int result = mu_stage_request_variant(file, next);
    if (result == MU_STAGE_VARIANT_UNHANDLED) return 0;
    if (result == MU_STAGE_VARIANT_CHANGED) {
        lbDvd_8001823C();
        lbAudioAx_80024030(2);
    } else if (result == MU_STAGE_VARIANT_UNCHANGED) {
        lbAudioAx_80024030(3);
    }
    return 1;
}

/* Character select, L / R on a highlighted costume (mn/mncharsel.c): the host steps that costume
 * slot through its installed skins (the standard costume, then each skin in the catalog's order),
 * saves the pick like a Mods tab choice and serves the slot's file from the new skin under a new
 * entry number. Returns 1 when the skin changed; name gets the choice's label ("Standard", the
 * skin's or its pack's name), NUL-terminated. An older host, a replay, an online match that is
 * queued or running, or a skin that is not allowed online: 0, nothing changed.
 * MU_CMD_SKIN_CYCLE (mu_commands.h): payload: port, fighter (character select number), costume,
 * 1 next / 0 previous. */
int mu_skin_cycle(int port, int char_kind, int* costume, int next, unsigned allowed_colors, char* name, int capacity)
{
    static unsigned char response[4096];
    unsigned char payload[5];
    unsigned int got = 0;
    unsigned int i;
    if (name != NULL && capacity > 0) {
        name[0] = '\0';
    }
    muw_skin_cycle_tx_set_port(payload, (unsigned) port);
    muw_skin_cycle_tx_set_fighter(payload, (unsigned) char_kind);
    muw_skin_cycle_tx_set_costume(payload, (unsigned) *costume);
    muw_skin_cycle_tx_set_next(payload, next ? 1u : 0u);
    if (allowed_colors) muw_skin_cycle_masked_tx_set_allowed(payload, (unsigned) allowed_colors);
    /* The original four-byte request remains the online per-color path. */
    if (mu_online_abi_command(MU_CMD_SKIN_CYCLE, payload,
                              allowed_colors ? MUW_SKIN_CYCLE_MASKED_TX_SIZE : MUW_SKIN_CYCLE_TX_SIZE,
                              response, sizeof response, &got) != 0 ||
        got < (allowed_colors ? (unsigned) MUW_SKIN_CYCLE_MASKED_RX_SIZE : (unsigned) MUW_SKIN_CYCLE_RX_SIZE) ||
        muw_skin_cycle_rx_changed(response) == 0)
    {
        return 0;
    }
    if (allowed_colors) {
        const unsigned costume_now = muw_skin_cycle_masked_rx_costume(response);
        if (costume_now >= 8 || !(allowed_colors & (1u << costume_now))) return 0;
        *costume = (int) costume_now;
    }
    if (name != NULL && capacity > 0) {
        const unsigned start = allowed_colors ? MUW_SKIN_CYCLE_MASKED_RX_SIZE : MUW_SKIN_CYCLE_RX_SIZE;
        for (i = 0; i + start < got && (int) i + 1 < capacity; i++) {
            name[i] = (char) response[i + start];
        }
        name[i] = '\0';
    }
    OSReport("[content] skin for fighter %d costume %d: %s\n", char_kind, *costume,
             name != NULL && capacity > 0 ? name : "");
    return 1;
}
