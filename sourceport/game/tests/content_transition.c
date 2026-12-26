/* Exercise the production content hook and the exact production runGameMode body with scene/disc
 * stubs. No game, archive, renderer or networking is involved. The generated runner avoids copying
 * the callback sequence into a test that would still pass if the real major boundary moved. */
#include <melee/gm/types.h>
#include <melee/lb/lbdvd.h>
#include <mu_archive_scope.h>
#include <mu_commands.h>
#include <mu_match_content.h>
#include <mu_stage_select_extension.h>
#include <mu_tmce_event.h>
#include <placeholder.h>
#include <stdio.h>
#include <string.h>

struct routingInfo {
    u8 curr_mode, pending_mode, prev_mode;
    u8 curr_state_id, prev_state_id, next_state_id;
};
struct stateMachine {
    struct routingInfo routing, backup_routing;
    u8 pending_mode_change;
    u8 (*get_override)(void);
};
static struct stateMachine state_machine;
struct gmMainLib_8046B0F0_t gmMainLib_8046B0F0;

static int failures;
static char callbacks[128];
static int callback_count;
static int match_commands, archive_reloads, archive_commands, variant_result, variant_sound;
static const char* stage_path = "GrNBa.dat";
int Stage_8022519C(int stage) { return stage; }
const char* mu_ground_stage_file(int stage) { (void)stage; return stage_path; }
size_t lbFileGetSize(const char* name) { (void)name; return 4096; }
int gm_801641CC(void) { return 31; }
void lbDvd_8001823C(void) { ++archive_reloads; }
void lbAudioAx_80024030(int sound) { variant_sound = sound; }

static void check(int ok, const char* what)
{
    if (!ok) { printf("FAIL: %s\n", what); ++failures; }
}
static void note(char event)
{
    callbacks[callback_count++] = event;
    callbacks[callback_count] = '\0';
}

int mu_online_abi_command(unsigned int command, const unsigned char* payload, unsigned int size,
                          unsigned char* response, unsigned int capacity, unsigned int* response_size)
{
    if (command == MU_CMD_NAMED_ARCHIVE_SCOPE) {
        static const char path[] = "Fixture.dat";
        check(capacity == 4096 && size == sizeof path &&
              payload[0] == (archive_commands ? MU_NAMED_ARCHIVE_END : MU_NAMED_ARCHIVE_BEGIN) &&
              memcmp(payload + 1, path, sizeof path - 1) == 0, "scope sends one op and path without a NUL");
        ++archive_commands;
        *response_size = 0;
        return 0;
    }
    if (command == MU_CMD_STAGE_VARIANT) {
        check(size == 10 && *payload == 1 && memcmp(payload + 1, "GrNBa.dat", 9) == 0,
              "stage select sends a direction and archive path");
        response[0] = (unsigned char) variant_result;
        *response_size = 1;
        return 0;
    }
    if (command == MU_CMD_MATCH_CONTENT) {
        if (payload[0] == MU_MATCH_CONTENT_QUERY) {
            note('Q');
            response[0] = response[1] = response[2] = 0;
            response[3] = 17;
            *response_size = 4;
        } else {
            if (payload[0] == MU_MATCH_CONTENT_BEGIN) {
                const char* path = *stage_path == '/' ? stage_path + 1 : stage_path;
                check(size == 3 + strlen(path) && payload[1] == 0 && payload[2] == 31 &&
                      memcmp(payload + 3, path, strlen(path)) == 0, "match request names the selected stage");
                ++match_commands;
            } else if (payload[0] == MU_MATCH_CONTENT_END) {
                note('E');
            }
            response[0] = payload[0] == MU_MATCH_CONTENT_BEGIN;
            *response_size = 1;
        }
        return 0;
    }
    check(0, "unexpected content command");
    return -1;
}
void OSReport(char* fmt, ...) { (void) fmt; }
void lbDvd_80018F58(bool preloaded) { (void) preloaded; }
void mu_practice_enter_mode(int mode) { (void)mode; }
void mu_training_queue_begin_major(int mode) { (void)mode; }
int mu_practice_resolve_pending_mode(int requested) { return requested; }
void mu_mex_boot(void) {}
void mu_audio_follow_view(void) { note('S'); }
void mu_tmce_boot(void) {}
int mu_tmce_active(void) { return 0; }
void mu_tmce_ev_scene_lists(int active) { (void) active; }

static void old_load(void) { note('A'); }
static void new_load(void) { note('B'); }
static void menu_load(void) { note('M'); }
static void major_unload(void) { note('U'); }
static GameMode old_mode = { .kind = GM_TRAINING, .on_load = old_load, .on_unload = major_unload };
static GameMode new_mode = { .kind = GM_HANYU_CSS, .on_load = new_load, .on_unload = major_unload };
static GameMode menu_mode = { .kind = GM_MENU, .on_load = menu_load, .on_unload = major_unload };
static GameMode* findMode(u8 kind)
{
    if (kind == GM_MENU) return &menu_mode;
    return kind == GM_TRAINING ? &old_mode : &new_mode;
}
static void gm_801A4014(GameMode* mode)
{
    state_machine.routing.pending_mode = mode->kind == GM_TRAINING ? GM_HANYU_CSS : GM_TRAINING;
    state_machine.pending_mode_change = true;
}

#include "content_major_runner.h"

void mu_preload_retire_entry(int entry)
{
    check(entry == 17, "the leased entry is retired before the lease ends");
    note('R');
}

int main(void)
{
    const u8 next = runGameMode(GM_TRAINING);
    check(next == GM_HANYU_CSS, "the training major requests the next mode");
    runGameMode(next);
    runGameMode(GM_MENU);
    check(strcmp(callbacks, "QRESAUQRESBUQRESMU") == 0,
          "after unload, retire and end the previous stage lease, refresh banks and load the new major");
    mu_match_content_begin(-1); mu_match_content_begin(0x148);
    check(match_commands==0 && archive_reloads==0,"invalid stages cannot request a reload");
    mu_match_content_begin(31);
    check(match_commands==1 && archive_reloads==1,"the new entry invalidates the DVD cache before preload");
    check(!mu_stage_select_cycle_variant(31, 1) && !variant_sound && archive_reloads == 1,
          "an absent provider leaves stage-select input alone");
    variant_result = MU_STAGE_VARIANT_UNCHANGED;
    check(mu_stage_select_cycle_variant(31, 1) && variant_sound == 3 && archive_reloads == 1,
          "a refused variant keeps the old archive and plays the error sound");
    variant_result = MU_STAGE_VARIANT_CHANGED;
    check(mu_stage_select_cycle_variant(31, 1) && variant_sound == 2 && archive_reloads == 2,
          "a new variant invalidates the cache before playing the success sound");
    stage_path = "/stage-archive-fixture/alternate/GrNBa.dat";
    mu_match_content_begin(31);
    check(match_commands == 2 && archive_reloads == 3, "long paths can still select a local appearance");
    mu_content_begin_archive(NULL);
    mu_content_begin_archive("");
    mu_content_begin_archive("a234567890123456789012345678901234");
    check(archive_commands == 0, "invalid path lengths send no scope command");
    mu_content_begin_archive("Fixture.dat");
    mu_content_end_archive("Fixture.dat");
    check(archive_commands == 2, "native helper brackets the archive load");
    return failures ? 1 : 0;
}
