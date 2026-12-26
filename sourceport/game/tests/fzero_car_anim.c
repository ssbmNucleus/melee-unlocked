/* The F-Zero cars' wheels and flames take their animation from the stage file's model table: row
 * `model` of 0x34-byte rows (gr/grfzerocar.c setup_car_child, run from the production function for
 * Mute City's model 0x1C and Big Blue's model 30). The row's place is the table's address plus a
 * byte count. The byte count once went through MU_Z(), which widens a 32-bit *address*: the arm64
 * Mac gives a word outside the game's window the stack's high half, so the row was read 4 GiB past
 * the table and both stages stopped at match start (issue 253). Here, as there, only a word inside
 * the window (or 0) is an address; widening anything else stops the test. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char u8;
typedef short s16;
typedef int s32;
typedef uint32_t u32;
typedef float f32;

enum { WINDOW = 0x80000000u, ARENA = 0x4000 };
static _Alignas(8) u8 arena[ARENA];
static void* address_from_word(u32 word)
{
    if (word == 0) return NULL;
    if (word < WINDOW || word - WINDOW >= ARENA) {
        printf("0x%X is not an address, and was widened as one\n", word);
        exit(1);
    }
    return arena + (word - WINDOW);
}
#define MU_Z(x) ((uintptr_t) address_from_word((u32) (x)))
#define SLOT(T) struct __attribute__((packed, aligned(4))) { u32 raw; T* type_[0]; }
#define DP(slot) ((__typeof__((slot).type_[0])) address_from_word((slot).raw))
#define DISC_NULL(slot) ((slot).raw == 0)

typedef struct HSD_JObj { struct HSD_JObj* parent; f32 scale_x, scale_y; } HSD_JObj;
typedef struct HSD_AnimJoint { int id; } HSD_AnimJoint;
typedef struct HSD_MatAnimJoint { int id; } HSD_MatAnimJoint;
typedef SLOT(HSD_AnimJoint) HSD_AnimJointSlot;
typedef SLOT(HSD_MatAnimJoint) HSD_MatAnimJointSlot;
typedef struct DynamicModelDesc {
    u32 joint;
    SLOT(HSD_AnimJointSlot) anims;
    SLOT(HSD_MatAnimJointSlot) matanims;
    u8 rest[0x34 - 12];
} DynamicModelDesc;
typedef struct { u8 fill[8]; SLOT(DynamicModelDesc) unk8; } UnkStageDat;
typedef struct { void* unk0; UnkStageDat* unk4; u32 unk8; } UnkArchiveStruct;

enum { JOBJ_TYPE, AOBJ_ARG_AF };
#define HSD_ASSERTMSG(line, cond, msg) assert(cond)
static char grFZeroCar_804D4598[8] = "archive";
static UnkStageDat stage_dat;
static UnkArchiveStruct stage_archive = {NULL, &stage_dat, 0};
static HSD_JObj model;
static HSD_AnimJoint* played_anim;
static HSD_MatAnimJoint* played_matanim;
static int requested, rated;
static UnkArchiveStruct* grDatFiles_801C6330(s32 model_id) { (void) model_id; return &stage_archive; }
static HSD_JObj* Ground_801C13D0(s32 model_id, s32 depth) { (void) model_id; (void) depth; return &model; }
static void grAnime_801C6C0C(HSD_JObj* jobj, HSD_AnimJoint* anim, HSD_MatAnimJoint* matanim, void* shape)
{
    assert(jobj == &model && shape == NULL);
    played_anim = anim, played_matanim = matanim;
}
static void HSD_JObjReqAnimAllByFlags(HSD_JObj* jobj, u32 flags, f32 frame) { (void) jobj; (void) flags; (void) frame; ++requested; }
static void HSD_AObjSetRate(void* aobj, f32 rate) { (void) aobj; (void) rate; }
static void HSD_ForeachAnim(HSD_JObj* jobj, ...) { (void) jobj; ++rated; }
static void HSD_JObjAddChild(HSD_JObj* parent, HSD_JObj* child) { child->parent = parent; }
static void HSD_JObjSetScaleX(HSD_JObj* jobj, f32 x) { jobj->scale_x = x; }
static void HSD_JObjSetScaleY(HSD_JObj* jobj, f32 y) { jobj->scale_y = y; }

#include "setup_car_child_body.h"

/* The stage file: the model table at 0x100, each row's animation lists and animations after it. */
enum { TABLE = 0x100, LISTS = 0x1000, ANIMS = 0x2000, ROWS = 31 };
static void put(u32 offset, u32 word) { memcpy(arena + offset, &word, 4); }
static void make_stage(int row_without_matanim)
{
    int row;
    memset(arena, 0, sizeof arena);
    stage_dat.unk8.raw = WINDOW + TABLE;
    for (row = 0; row < ROWS; row++) {
        put(TABLE + row * 0x34 + 4, WINDOW + LISTS + row * 8);
        if (row != row_without_matanim) put(TABLE + row * 0x34 + 8, WINDOW + LISTS + row * 8 + 4);
        put(LISTS + row * 8, WINDOW + ANIMS + row * 8);
        put(LISTS + row * 8 + 4, WINDOW + ANIMS + row * 8 + 4);
    }
}
static void run(s32 model_id, f32 scale, int animated)
{
    HSD_JObj parent = {0};
    memset(&model, 0, sizeof model);
    played_anim = NULL, played_matanim = NULL, requested = rated = 0;
    setup_car_child(&parent, (s16) model_id, (s16) model_id * 0x34, scale);
    assert(model.parent == &parent && parent.scale_x == scale && parent.scale_y == scale);
    assert(requested == animated && rated == animated);
    assert((u8*) played_anim == (animated ? arena + ANIMS + model_id * 8 : NULL));
    assert((u8*) played_matanim == (animated ? arena + ANIMS + model_id * 8 + 4 : NULL));
}

int main(void)
{
    make_stage(-1);
    run(0x1C, 1.1f, 1);   /* Mute City's cars */
    run(30, 0.9f, 1);     /* Big Blue's cars */
    make_stage(30);       /* a row with no material animation: the part is attached, not animated */
    run(30, 1.0f, 0);
    run(0x1C, 1.0f, 1);
    printf("F-Zero car parts: each takes the animation of its own row of the stage's model table\n");
    return 0;
}
