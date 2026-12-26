/* Mushroom Kingdom II: Birdo can go before her part has its spawner (grinishie2.c grInishie2_801FD448,
 * from Hero88go/melee-unlocked c6f53f3a). The console then reads and writes near address 0; here it
 * is skipped, and the random draw and Ground_801C4A08 still run, in the same order and the same
 * number of times as with the spawner, so the random stream (and Slippi Dolphin's frames) stay the
 * same. With the spawner, nothing changed. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define MU_NATIVE 1
typedef int s32;
typedef short s16;
typedef struct HSD_GObj { void* user_data; } HSD_GObj;
typedef struct Ground {
    struct {
        struct { struct { unsigned b3 : 1; } xC4_flags; s16 xCA; } inishie2;   /* the spawner's view */
        struct { HSD_GObj* xC8; } inishie22;                                      /* Birdo's view */
    } u;
} Ground;
#define GET_GROUND(gobj) ((Ground*) (gobj)->user_data)
#define GR_PTR(T, word) ((T) (word))
struct grInishie2_YakumonoParam { s16 unk8, unkA; };
static struct grInishie2_YakumonoParam param = {60, 30};
static struct grInishie2_YakumonoParam* yakumono_param = &param;

static char calls[16][24];
static int count;
static void note(const char* what)
{
    assert(count < 16);
    strcpy(calls[count++], what);
}
static int HSD_Randi(int max) { assert(max == param.unkA); note("random"); return 7; }
static void Ground_801C4A08(HSD_GObj* gobj) { (void) gobj; note("Ground_801C4A08"); }

#include "test_random_body.h"
#include "grInishie2_801FD448_body.h"

static void run(HSD_GObj* birdo, int expect_random)
{
    count = 0;
    grInishie2_801FD448(birdo);
    if (expect_random) {
        assert(count == 2 && !strcmp(calls[0], "random") && !strcmp(calls[1], "Ground_801C4A08"));
    } else {
        assert(count == 1 && !strcmp(calls[0], "Ground_801C4A08"));
    }
}

int main(void)
{
    Ground spawner_ground, birdo_ground;
    HSD_GObj spawner = {&spawner_ground}, birdo = {&birdo_ground};
    memset(&spawner_ground, 0, sizeof spawner_ground);
    memset(&birdo_ground, 0, sizeof birdo_ground);

    /* Her part has its spawner: flagged, its timer set from the draw, as before. */
    birdo_ground.u.inishie22.xC8 = &spawner;
    run(&birdo, 1);
    assert(spawner_ground.u.inishie2.xC4_flags.b3 == 1 && spawner_ground.u.inishie2.xCA == 60 + 7);

    /* Not yet: the same draw and the same call after it, and nothing written anywhere. */
    birdo_ground.u.inishie22.xC8 = NULL;
    spawner_ground.u.inishie2.xC4_flags.b3 = 0;
    spawner_ground.u.inishie2.xCA = 0;
    run(&birdo, 1);
    assert(spawner_ground.u.inishie2.xC4_flags.b3 == 0 && spawner_ground.u.inishie2.xCA == 0);

    /* A stage parameter of 0 draws nothing on either path (test_random), as on the console. */
    param.unkA = 0;
    run(&birdo, 0);
    assert(spawner_ground.u.inishie2.xCA == 0);
    birdo_ground.u.inishie22.xC8 = &spawner;
    run(&birdo, 0);
    assert(spawner_ground.u.inishie2.xCA == param.unk8);
    printf("Mushroom Kingdom II Birdo: no spawner yet, the same draw and call in the same order\n");
    return 0;
}
