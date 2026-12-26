/* Opponents' skins, the game's half: one port's fighter wears its own costume file.
 *
 * The game keeps one costume per (fighter, colour) and every port that picks it shares it
 * (ft/ftdata.c, CostumeListsForeachCharacter). Here a fighter can have a record of its own instead:
 * the archive, its joint and its material animation, read from bytes the host hands over for that
 * port (port/runtime/host/opponent_skins.h served_costume: an opponent's skin it fetched and checked,
 * the local player's own skin, or the retail file where this machine's own skin would otherwise
 * show on another port), or the installed skin the port's door picked on the select screen
 * (port/runtime/host/costume_slots.h, shim/mu_css_skins.c). Fighter_Create calls mu_port_costume_prepare after the slot's own costume is
 * loaded; Fighter_UnkUpdateCostumeJoint_800686E4 (ft/fighter.c) and ftAnim_80070308 (ft/ftanim.c) then
 * take this fighter's joint and material animation. Nothing else changes: fp->costume_id and
 * everything indexed by costume number stay the slot's, and Jigglypuff's hats stay the retail ones.
 *
 * What the simulation reads from a costume is its skeleton (rest poses feed hurtboxes, joint-bound
 * hitboxes and the ECB). The host only serves a file whose every skeleton joint is the slot's retail
 * one bit for bit (costume_served_form.h), so both machines simulate the same fighter whatever each
 * draws. The bytes pass the archive check every file passes when it is loaded (HSD_ArchiveParse:
 * HSD_ArchiveCheck and the relocation check); a file that fails, a symbol that is missing, too little
 * room in the heap or anything the host does not have ready means the default costume. Nothing waits:
 * the host answers at once with what it has.
 *
 * Memory: the file and its archive header come from the scene's HSD heap (heap 0), where the game
 * puts any archive it was not able to preload (lb/lbarchive.c loadArchive), and only while at least
 * kRoomAfter bytes stay free after it. The heap is made anew at the next scene (lbHeap_80015900), which
 * returns the memory; the record is forgotten when its fighter is (Fighter_Unload_8006DABC) or when
 * the fighter system starts over for the next scene (mu_port_costume_scene_reset), never freed by
 * hand while the fighter's models may still point into it.
 *
 * The online VS splash (gm/gm_1832.c, Slippi's use of the Classic intro) poses each player's model
 * before the match. Its fighters are demo fighters in the splash's own player slots, so they are
 * handed what the match port they stand for will wear (shim/mu_slippi_menu.c splash_prep keeps which
 * port each slot shows): the same question to the host as the match's fighter asks a scene later,
 * so the same served form or the same retail fallback. A splash record is marked and forgotten
 * before any later fighter is made (the splash's heap is gone by then), so the match and the results
 * find the records free exactly as they did before the splash asked.
 *
 * With the "opponentskins" setting off and no installed skin picked on the select screen, the host
 * answers "none" for every port and nothing here allocates or changes anything.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "mu_slippi_splash.h"
#include <string.h>
#include <dolphin/os.h>
#include <melee/ft/ftdata.h>
#include <melee/ft/types.h>
#include <melee/lb/lbheap.h>
#include <melee/lb/lblanguage.h>
#include <mu_host_aram.h>
#include <mu_css_skin_slots.h>
#include <sysdolphin/baselib/archive.h>

#include "mu_native.h"
#ifdef MU_NATIVE
#include <mu_costume_voice.h>
#endif
#include <mu_commands.h>
#include <mu_wire.gen.h>

int mu_online_abi_command(unsigned int command, const unsigned char* payload, unsigned int size,
                          unsigned char* response, unsigned int capacity, unsigned int* response_size);
extern Fighter_CostumeStrings* ftData_803C2360[];

#define SUB_PORT_COSTUME MUW_MOD_BROWSER_OP_PORT_COSTUME
enum { OP_INFO = 0, OP_BYTES = 1 };
enum { RECORDS = 8 };                          /* four ports, and Nana beside her port's Popo */
enum { REPLY_MIN = 4096 };                     /* the host's least reply buffer (MU_SLIPPI_RESPONSE_CAPACITY) */
#define kMaxBytes (16u << 20)                  /* far past any costume (the largest Vault skin is 3.9 MB) */
#define kRoomAfter (6u << 20)                  /* what the match keeps free in the HSD heap after a costume */

typedef struct PortCostume {
    Fighter* fp;                               /* the fighter wearing it; NULL: a free record */
    HSD_Archive* archive;
    HSD_Joint* joint;
    HSD_MatAnimJoint* matanim;
    int splash;                                /* made for the online VS splash's model */
} PortCostume;

static PortCostume mu_port_costumes[RECORDS];
static struct {
    const Fighter* owner;
    int kind, costume;
    u32 handle;
} voice_bindings[RECORDS];
static struct {
    u8 hash[32];
    u32 handle;
} voices[MU_VOICE_SLOTS];
/* Use host-side memory, outside every game heap, even for a late-arriving fighter. */
static struct {
    u8 align_pad[3]; /* SSM bytes must start on a word boundary. */
    MuCostumeVoiceHeader header;
    u8 ssm[MU_VOICE_SAMPLE_BYTES + 16 * 1024];
} voice_transfer ATTRIBUTE_ALIGN(4);

static PortCostume* find(const Fighter* fp)
{
    int i;
    for (i = 0; i < RECORDS; i++) {
        if (mu_port_costumes[i].fp == fp && fp != NULL) {
            return &mu_port_costumes[i];
        }
    }
    return NULL;
}

/* {7, op, port, costume number, the slot's file name}; 0 when the name does not fit. */
static unsigned int ask(unsigned char* payload, int op, int port, int costume, const char* slot)
{
    const unsigned int n = (unsigned int) strlen(slot);
    muw_port_costume_header_writer writer = { payload, MUW_PORT_COSTUME_HEADER_MAX_BYTES, 0, 0 };
    if (n == 0 || n > 31) {
        return 0;
    }
    muw_port_costume_header_put_subcommand(&writer, SUB_PORT_COSTUME);
    muw_port_costume_header_put_operation(&writer, op);
    muw_port_costume_header_put_port(&writer, port);
    muw_port_costume_header_put_costume(&writer, costume);
    memcpy(payload + writer.at, slot, n);
    return writer.at + n;
}

static void prepare_voice(const Fighter* fp, int index, int port, const char* slot)
{
    unsigned char payload[MUW_PORT_COSTUME_HEADER_MAX_BYTES + 32];
    unsigned int got = 0, i;
    u32 handle = 0;
    const MuCostumeVoiceHeader* header = &voice_transfer.header;
    unsigned int op = lbLang_IsSavedLanguageUS() ? MU_COSTUME_VOICE_US : MU_COSTUME_VOICE_JP;
    unsigned int n = ask(payload, op, port, fp->costume_id, slot);

    if (mu_online_abi_command(MU_CMD_MOD_BROWSER, payload, n, (u8*)&voice_transfer + sizeof voice_transfer.align_pad,
                              sizeof *header + sizeof voice_transfer.ssm, &got) != 0 ||
        got < sizeof *header + 0x20)
    {
        return;
    }
    for (i = 0; i < MU_VOICE_SLOTS && voices[i].handle != 0; i++) {
        if (memcmp(voices[i].hash, header->sha256, 32) == 0) {
            handle = voices[i].handle;
            break;
        }
    }
    if (handle == 0 && i < MU_VOICE_SLOTS) {
        handle = mu_synth_voice_load(header->bank, voice_transfer.ssm, got - sizeof *header);
        if (handle != 0) {
            memcpy(voices[i].hash, header->sha256, 32);
            voices[i].handle = handle;
        }
    }
    if (handle == 0) {
        OSReport("skin voice: port %d %s could not load its bank; stock voice\n", port, slot);
        return;
    }
    voice_bindings[index].owner = fp;
    voice_bindings[index].kind = fp->kind;
    voice_bindings[index].costume = fp->costume_id;
    voice_bindings[index].handle = handle;
    OSReport("skin voice: port %d %s bank %u binding %u\n", port, slot, header->bank, handle);
}

u32 mu_port_costume_voice(const Fighter* fp)
{
    const PortCostume* record = find(fp);
    int index;
    if (record == NULL)
        return 0;
    index = record - mu_port_costumes;
    if (voice_bindings[index].owner != fp || voice_bindings[index].kind != fp->kind ||
        voice_bindings[index].costume != fp->costume_id)
    {
        return 0;
    }
    return voice_bindings[index].handle;
}

/* The splash's records end with its scene, whose fighters are never unloaded one by one. */
static void forget_splash(void)
{
    int i;
    for (i = 0; i < RECORDS; i++) {
        if (mu_port_costumes[i].splash) {
            memset(&mu_port_costumes[i], 0, sizeof mu_port_costumes[i]);
        }
    }
}

void mu_port_costume_splash_begin(void)
{
    forget_splash();
}

/* The fighter system starts over for a scene (ft/fighter.c Fighter_800679B0, which also starts the
 * fighters' allocators over): every fighter of the scene before is gone. The game does not unload
 * them one by one when a scene ends, it starts their memory over, so Fighter_Unload_8006DABC
 * (mu_port_costume_release) never ran for them, and the heap their costume files were in is made
 * anew. Their records are forgotten here, nothing freed. Kept, a record would still name the address
 * the next scene's fighter gets, which would then be drawn through a file that is gone, and after a
 * few matches every record would be taken. After Hero88go/melee-unlocked 0b4e1cac (1.0.41), which
 * does the same for its skins' records. */
void mu_port_costume_scene_reset(void)
{
    memset(mu_port_costumes, 0, sizeof mu_port_costumes);
    memset(voice_bindings, 0, sizeof voice_bindings);
    memset(voices, 0, sizeof voices);
    mu_synth_voice_reset();
}

/* `port`: whose costume the host is asked for (the fighter's own player slot everywhere but on the
 * splash). */
static void prepare(Fighter* fp, int port, int splash)
{
    static unsigned char info[REPLY_MIN];
    unsigned char payload[MUW_PORT_COSTUME_HEADER_MAX_BYTES + 32];
    unsigned int n, got = 0, size, capacity;
    const Fighter_CostumeStrings* names;
    PortCostume* record;
    u8* data;
    HSD_Archive* archive;
    HSD_Joint* joint;
    HSD_MatAnimJoint* matanim = NULL;
    long room;
    int i;

    if (!splash) {
        forget_splash();
    }
    mu_css_skins_port_created(port);   /* the HUD asks again what this port wears */
    /* A record left by a fighter at this address that was never released is not this one's. */
    if ((record = find(fp)) != NULL) {
        memset(record, 0, sizeof *record);
    }
    names = &ftData_803C2360[fp->kind][fp->costume_id];
    if (names->dat_filename == NULL || names->joint_name == NULL ||
        (n = ask(payload, OP_INFO, port, fp->costume_id, names->dat_filename)) == 0)
    {
        return;
    }
    for (i = 0; i < RECORDS && mu_port_costumes[i].fp != NULL; i++) {
    }
    if (i == RECORDS) {
        return;
    }
    record = &mu_port_costumes[i];
    voice_bindings[i].owner = NULL;
    if (mu_online_abi_command(MU_CMD_MOD_BROWSER, payload, n, info, sizeof info, &got) != 0 || got < 5 ||
        info[0] != 1)
    {
        /* The costume already loaded by the game may be a disc-slot skin. */
        prepare_voice(fp, i, port, names->dat_filename);
        if (voice_bindings[i].owner != NULL) {
            record->fp = fp;
            record->splash = splash;
        }
        return;
    }
    size = (u32) info[1] << 24 | (u32) info[2] << 16 | (u32) info[3] << 8 | info[4];
    if (size < 0x20 || size > kMaxBytes) {
        OSReport("opponent skins: port %d: %s of %u bytes refused; the default costume\n", port,
                 names->dat_filename, size);
        return;
    }
    capacity = OSRoundUp32B(size);
    if (capacity < REPLY_MIN) {
        capacity = REPLY_MIN;
    }
    room = lbHeap_HsdFreeBytes(0);
    if (room < 0 || (unsigned long) room < (unsigned long) capacity + sizeof(HSD_Archive) + kRoomAfter) {
        OSReport("opponent skins: port %d: no room for %s (%u bytes, %ld free); the default costume\n",
                 port, names->dat_filename, size, room);
        return;
    }
    data = lbHeap_80015BD0(0, capacity);
    archive = lbHeap_80015BD0(0, sizeof(HSD_Archive));
    if (data == NULL || archive == NULL) {
        if (data != NULL) {
            lbHeap_80015CA8(0, data);
        }
        if (archive != NULL) {
            lbHeap_80015CA8(0, archive);
        }
        OSReport("opponent skins: port %d: %s could not be allocated; the default costume\n", port,
                 names->dat_filename);
        return;
    }
    n = ask(payload, OP_BYTES, port, fp->costume_id, names->dat_filename);
    got = 0;
    /* The same archive check every file the game loads passes (HSD_ArchiveParse); then the slot's own
     * symbols, which the host renamed the skin to. */
    if (mu_online_abi_command(MU_CMD_MOD_BROWSER, payload, n, data, capacity, &got) != 0 || got != size ||
        HSD_ArchiveParse(archive, data, size) != 0 ||
        (joint = HSD_ArchiveGetPublicAddress(archive, names->joint_name)) == NULL ||
        (names->matanim_joint_name != NULL &&
         (matanim = HSD_ArchiveGetPublicAddress(archive, names->matanim_joint_name)) == NULL))
    {
        OSReport("opponent skins: port %d: %s (%u bytes, %u received) did not load; the default costume\n",
                 port, names->dat_filename, size, got);
        lbHeap_80015CA8(0, archive);
        lbHeap_80015CA8(0, data);
        return;
    }
    record->fp = fp;
    record->archive = archive;
    record->joint = joint;
    record->matanim = matanim;
    record->splash = splash;
    prepare_voice(fp, i, port, names->dat_filename);
    if (splash) {
        OSReport("opponent skins: the VS splash shows port %d in its own %s (%u bytes; %ld bytes free in the heap before)\n",
                 port, names->dat_filename, size, room);
        return;
    }
    OSReport("opponent skins: port %d wears its own %s (%u bytes; %ld bytes free in the heap before)\n",
             port, names->dat_filename, size, room);
}

void mu_port_costume_prepare(Fighter* fp)
{
    if (fp != NULL) {
        prepare(fp, fp->player_idx, 0);
    }
}

/* The results screen's fighters (gm/gm_1798.c fn_8017A67C) are made by ftDemo_CreateFighter, each in
 * its match port's player slot: while one is made, it is handed what that port's fighter wore in the
 * match, which also makes the results' pictures of it (rendered from that model) show the skin. Every
 * other demo fighter (intros, movies, trophies) keeps its slot's own costume, but for the online VS
 * splash's (above), which stand for the match port mu_slippi_splash_slot_port names. */
static int demo_is_port;

void mu_port_costume_demo(int on)
{
    demo_is_port = on;
}

void mu_port_costume_prepare_demo(Fighter* fp)
{
    int port;
    if (fp == NULL) {
        return;
    }
    /* A record still naming this address belongs to a fighter that is gone (one freed without
     * Fighter_Unload_8006DABC): forgotten before this fighter, which keeps its slot's own costume
     * below unless it stands for a port, or the lookup by address would find the old one. */
    mu_port_costume_release(fp);
    if (demo_is_port) {
        mu_port_costume_prepare(fp);
    } else if (mu_slippi_splash_active()) {
        if ((port = mu_slippi_splash_slot_port(fp->player_idx)) >= 0) {
            prepare(fp, port, 1);
        }
    } else {
        forget_splash();
    }
}

HSD_Joint* mu_port_costume_joint(Fighter* fp, HSD_Joint* standard)
{
    const PortCostume* record = find(fp);
    return record != NULL && record->joint != NULL ? record->joint : standard;
}

HSD_MatAnimJoint* mu_port_costume_matanim(Fighter* fp, HSD_MatAnimJoint* standard)
{
    const PortCostume* record = find(fp);
    return record != NULL && record->joint != NULL ? record->matanim : standard;
}

void mu_port_costume_release(Fighter* fp)
{
    PortCostume* record = find(fp);
    if (record != NULL) {
        memset(record, 0, sizeof *record);
    }
}

MU_EXCLUSIONS(port_costume_voices, MU_EXCLUDE(voice_bindings), MU_EXCLUDE(voices),
              MU_EXCLUDE(voice_transfer))
