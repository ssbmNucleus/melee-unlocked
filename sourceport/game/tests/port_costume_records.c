/* Opponents' skins' records (shim/mu_port_costume.c) against the scene's lifetime. A scene's
 * fighters are never unloaded one by one: their memory is started over with the next scene, so a
 * record kept from one names the address a later fighter gets. That fighter was drawn through the
 * old scene's costume file, and the records filled up after a few matches. Each scene now starts
 * with no records (Fighter_800679B0 -> mu_port_costume_scene_reset), and a demo fighter made at a
 * recorded address keeps its own costume. After Hero88go/melee-unlocked 0b4e1cac (1.0.41).
 * The production file runs against a stub host and heap; no disc is read. */
#include "mu_slippi_splash.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dolphin/os.h>
#include <melee/ft/ftdata.h>
#include <melee/ft/types.h>
#include <sysdolphin/baselib/archive.h>

#include "mu_native.h"
#include <mu_costume_voice.h>
#include <mu_host_aram.h>
#include <mu_wire.gen.h>

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/* One costume: Mario's first colour. */
static Fighter_CostumeStrings mario_costumes[1] = { { "PlMrNr.dat", "PlyMario5K_Share_joint", NULL } };
Fighter_CostumeStrings* ftData_803C2360[FT_KIND_TABLE_MAX] = { mario_costumes };

static HSD_Joint* skin_joint = (HSD_Joint*) &mario_costumes[0];   /* a marker: the skin's joint */
static HSD_Joint* slot_joint = (HSD_Joint*) &ftData_803C2360[1];  /* a marker: the slot's own */
enum { SKIN_SIZE = 0x400 };
static int allocations;
/* The scene's HSD heap: a pool, as the stub host's files and archives need little. */
enum { BLOCK = 4096 };   /* the least reply buffer mu_port_costume.c asks for */
static unsigned char heap_pool[32][BLOCK] __attribute__((aligned(32)));
static int heap_used;
static Fighter fighters[9];
static int fighters_made;
static u8 voice_ids[4];
static u32 voice_loads;

bool lbLang_IsSavedLanguageUS(void) { return true; }
void mu_synth_voice_reset(void) { voice_loads = 0; }
u32 mu_synth_voice_load(int bank, const u8* data, u32 size)
{
    ++voice_loads;
    CHECK(bank == 18 && size == 32);
    return voice_loads <= MU_VOICE_SLOTS ? data[0] : 0;
}

/* The host: every port has a skin of SKIN_SIZE bytes. */
int mu_online_abi_command(unsigned int command, const unsigned char* payload, unsigned int size,
                          unsigned char* response, unsigned int capacity, unsigned int* response_size)
{
    (void) command;
    CHECK(size == MUW_PORT_COSTUME_HEADER_MAX_BYTES + strlen("PlMrNr.dat") && payload[3] == 0);
    if (payload[1] == 0) {   /* OP_INFO: {1, size} */
        response[0] = 1;
        response[1] = 0;
        response[2] = 0;
        response[3] = SKIN_SIZE >> 8;
        response[4] = SKIN_SIZE & 0xFF;
        *response_size = 5;
        return 0;
    }
    if (payload[1] == 2) {
        u8 id = voice_ids[payload[2]];
        CHECK(capacity >= 65);
        *response_size = 1;
        if (id) {
            memset(response, id, 65);
            response[0] = 18;
            *response_size = 65;
        }
        return 0;
    }
    if (capacity < SKIN_SIZE) {
        return 1;
    }
    memset(response, 0x5A, SKIN_SIZE);
    *response_size = SKIN_SIZE;
    return 0;
}

#ifdef __linux__
int lbHeap_HsdFreeBytes(int heap_id)
#else
long lbHeap_HsdFreeBytes(int heap_id)
#endif
{
    (void) heap_id;
    return 64 << 20;
}
void* lbHeap_80015BD0(int heap_id, size_t size)
{
    (void) heap_id;
    if (size > BLOCK || heap_used == 32) {
        return NULL;
    }
    ++allocations;
    return heap_pool[heap_used++];
}
void lbHeap_80015CA8(int heap_id, void* data)
{
    (void) heap_id;
    (void) data;
    --allocations;
}
s32 HSD_ArchiveParse(HSD_Archive* archive, u8* data, size_t file_size)
{
    (void) archive;
    (void) data;
    return file_size == SKIN_SIZE ? 0 : -1;
}
void* HSD_ArchiveGetPublicAddress(HSD_Archive* archive, const char* symbol)
{
    (void) archive;
    return strcmp(symbol, "PlyMario5K_Share_joint") == 0 ? skin_joint : NULL;
}
void mu_css_skins_port_created(int port)
{
    (void) port;
}
int mu_slippi_splash_active(void)
{
    return 0;
}
int mu_slippi_splash_slot_port(int slot)
{
    (void) slot;
    return -1;
}
void OSReport(char* format, ...)
{
    (void) format;
}

static Fighter* fighter(int port)
{
    Fighter* fp = &fighters[fighters_made++];
    fp->kind = 0;
    fp->costume_id = 0;
    fp->player_idx = (u8) port;
    return fp;
}

int main(void)
{
    for (int packs = 2; packs <= 4; packs++) {
        Fighter players[4] = {0};
        int port;
        mu_port_costume_scene_reset();
        heap_used = 0;
        for (port = 0; port < 4; port++) {
            voice_ids[port] = port < packs ? port + 1 : 0;
            players[port].player_idx = port;
            mu_port_costume_prepare(&players[port]);
        }
        for (port = 3; port >= 0; port--) {
            CHECK(mu_port_costume_voice(&players[port]) == (port < packs ? port + 1 : 0));
        }
        CHECK(voice_loads == packs);
        mu_port_costume_scene_reset();
        CHECK(mu_port_costume_voice(&players[0]) == 0);
    }
    heap_used = 0;
    Fighter entrant = {0};
    for (u8 id = 1; id <= MU_VOICE_SLOTS; id++) {
        voice_ids[0] = id;
        mu_port_costume_prepare(&entrant);
        CHECK(mu_port_costume_voice(&entrant) == id);
        mu_port_costume_release(&entrant);
    }
    voice_ids[0] = MU_VOICE_SLOTS + 1;
    mu_port_costume_prepare(&entrant);
    CHECK(mu_port_costume_voice(&entrant) == 0);
    CHECK(voice_loads == MU_VOICE_SLOTS);  /* The ninth bank never reaches the synth. */
    voice_ids[0] = 1;
    mu_port_costume_prepare(&entrant);
    CHECK(mu_port_costume_voice(&entrant) == 1 && voice_loads == MU_VOICE_SLOTS);
    entrant.kind = 1;
    CHECK(mu_port_costume_voice(&entrant) == 0);
    entrant.kind = 0;
    entrant.costume_id = 1;
    CHECK(mu_port_costume_voice(&entrant) == 0);
    entrant.costume_id = 0;
    CHECK(mu_port_costume_voice(&entrant) == 1);
    mu_port_costume_release(&entrant);
    CHECK(mu_port_costume_voice(&entrant) == 0);
    memset(voice_ids, 0, sizeof voice_ids);
    mu_port_costume_scene_reset();
    heap_used = 0;
    allocations = 0;

    Fighter* fps[9];
    int i;

    /* A match fighter wears its port's skin. */
    fps[0] = fighter(0);
    mu_port_costume_prepare(fps[0]);
    CHECK(mu_port_costume_joint(fps[0], slot_joint) == skin_joint);

    /* The scene ends without unloading it; a demo fighter (an intro, a trophy, a movie) made at
     * the same address in a later scene keeps its slot's own costume. */
    mu_port_costume_prepare_demo(fps[0]);
    CHECK(mu_port_costume_joint(fps[0], slot_joint) == slot_joint);

    /* Eight match fighters over a few scenes, none unloaded: each scene starts with no records,
     * so a later fighter still gets one, and none of the old ones is found at its address. */
    for (i = 0; i < 8; ++i) {
        if (i % 2 == 0) {
            mu_port_costume_scene_reset();
        }
        fps[i + 1] = fighter(i % 2);
        mu_port_costume_prepare(fps[i + 1]);
        CHECK(mu_port_costume_joint(fps[i + 1], slot_joint) == skin_joint);
    }
    for (i = 1; i < 7; ++i) {
        CHECK(mu_port_costume_joint(fps[i], slot_joint) == slot_joint);
    }
    mu_port_costume_scene_reset();
    for (i = 0; i < 9; ++i) {
        CHECK(mu_port_costume_joint(fps[i], slot_joint) == slot_joint);
        CHECK(mu_port_costume_matanim(fps[i], NULL) == NULL);
    }
    /* Nothing is freed by hand: the scene's heap goes with it. */
    CHECK(allocations == 2 * 9);
    if (failures) {
        return 1;
    }
    printf("port costume records: forgotten at each scene, never found by a later fighter at the address\n");
    return 0;
}
