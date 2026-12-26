/* A trophy whose model is not on the disc (an m-ex stage's trophy id: SUPA DIDDY BROS.' Fichina drops
 * item kind 159) gets an empty root with the child and sibling the trophy code hides and shows, so the
 * per-frame code that turns those two has joints to work on (itcoin.c it_802F2094 and it_802F13B4,
 * from Hero88go/melee-unlocked c7ab30e5 and 2aec8132). The object slot is cleared before the root goes
 * in, as HSD_GObjObject_80390A70 asserts. A trophy with its model keeps that model. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MU_NATIVE 1
#define DP(p) (p)
#define true 1
#define false 0
typedef float f32;
typedef int s32;
typedef float Mtx[3][4];
typedef struct { f32 x, y, z; } Vec3;
typedef struct HSD_JObj {
    struct HSD_JObj* next;
    struct HSD_JObj* parent;
    struct HSD_JObj* child;
    unsigned flags;
    Vec3 scale;
    Mtx mtx;
    Vec3* scl;
} HSD_JObj;
#define HSD_GOBJ_OBJ_NONE 0xFF
typedef struct HSD_GObj {
    unsigned char obj_kind;
    void* hsd_obj;
    void* user_data;
} HSD_GObj;
typedef HSD_GObj Item_GObj;
static unsigned char HSD_GObj_JObjKind = 3;
#define GET_ITEM(gobj) ((Item*) (gobj)->user_data)
#define GET_JOBJ(gobj) ((HSD_JObj*) (gobj)->hsd_obj)
#define JOBJ_HIDDEN 0x10
enum { It_Kind_Coin = 0x2D };
typedef struct {
    f32 x0, x4, x8, xC, x10, x14, x18, x1C, x20, x24, x28, x2C, x30, x34, x38, x3C, x40, x44, x48;
} itCoinAttributes;
typedef struct { void* x0; itCoinAttributes* x4_specialAttributes; } ItemArticleData;
typedef struct {
    ItemArticleData* xC4_article_data;
    f32 scl;
    int xD5C;
    union {
        struct { int x0, x4; f32 x8, xC; HSD_GObj* x14; } coin;
    } xDD4_itemVar;
} Item;
typedef struct {
    int kind;
    Vec3 pos;
    f32 facing_dir;
    Vec3 vel;
    int x3C_damage;
    HSD_GObj* x0_parent_gobj;
    HSD_GObj* x4_parent_gobj2;
    struct { unsigned b0 : 1; } x44_flag;
    f32 x40;
} SpawnItem;

static itCoinAttributes attributes = {.x44 = 2.0f, .x48 = 10.0f};
static ItemArticleData article = {NULL, &attributes};
static Item item;
static HSD_GObj item_gobj;
static HSD_JObj pool[8], model;
static int allocated, reports, release_calls;
static void* trophy_model;   /* what tyDisplay_8031C5E4 finds: NULL when the disc has no such model */

static void Item_InitSpawnPosition(SpawnItem* spawn, Vec3* pos, int air) { (void) air; spawn->pos = *pos; }
static Item_GObj* Item_80268B18(SpawnItem* spawn)
{
    assert(spawn->kind == It_Kind_Coin);
    memset(&item, 0, sizeof item);
    item.xC4_article_data = &article;
    item_gobj.user_data = &item;
    item_gobj.obj_kind = HSD_GObj_JObjKind;   /* the spawn made its own model, released below */
    item_gobj.hsd_obj = &pool[7];
    return &item_gobj;
}
static void it_802756E0(Item_GObj* gobj) { (void) gobj; }
static void it_8026B3A8(Item_GObj* gobj) { (void) gobj; }
static void Item_80267454(Item_GObj* gobj) { (void) gobj; }
static void it_802756D0(Item_GObj* gobj) { (void) gobj; }
static void it_8026B390(Item_GObj* gobj) { (void) gobj; }
static void it_8027163C(Item_GObj* gobj) { (void) gobj; }
static void it_8026EECC(Item_GObj* gobj, intptr_t arg) { (void) gobj; (void) arg; }
static void* tyDisplay_8031C5E4(int id) { (void) id; return trophy_model; }
static f32 Ground_801C0498(void) { return 1.5f; }
static int Ground_801C1D84(void) { return 1; }
static int gm_GetDbPauseFlag(int which) { (void) which; return 0; }
static int grFigureGet_80219C50(HSD_GObj* gobj) { (void) gobj; return 0; }
static f32 Camera_80031144(void) { return 100.0f; }
static void HSD_GObjObject_80390B0C(HSD_GObj* gobj)
{
    ++release_calls;
    gobj->obj_kind = HSD_GOBJ_OBJ_NONE;
    gobj->hsd_obj = NULL;
}
static void* HSD_GObjObject_80390ADC(HSD_GObj* gobj)
{
    void* obj = NULL;
    if (gobj->obj_kind != HSD_GOBJ_OBJ_NONE) {
        gobj->obj_kind = HSD_GOBJ_OBJ_NONE;
        obj = gobj->hsd_obj;
        gobj->hsd_obj = NULL;
    }
    return obj;
}
static void HSD_GObjObject_80390A70(HSD_GObj* gobj, unsigned char kind, void* obj)
{
    assert(gobj->obj_kind == HSD_GOBJ_OBJ_NONE);   /* HSD_ASSERT(42, ...) in gobjobject.c */
    gobj->obj_kind = kind;
    gobj->hsd_obj = obj;
}
static HSD_JObj* HSD_JObjAlloc(void)
{
    assert(allocated < 6);
    memset(&pool[allocated], 0, sizeof pool[allocated]);
    pool[allocated].scl = (Vec3*) &pool[allocated].scale;   /* not NULL until the stand-in says so */
    return &pool[allocated++];
}
static void PSMTXIdentity(Mtx m)
{
    memset(m, 0, sizeof(Mtx));
    m[0][0] = m[1][1] = m[2][2] = 1.0f;
}
static void HSD_JObjAddChild(HSD_JObj* jobj, HSD_JObj* child) { jobj->child = child; child->parent = jobj; }
static void HSD_JObjAddNext(HSD_JObj* jobj, HSD_JObj* next) { jobj->next = next; next->parent = jobj->parent; }
static void HSD_JObjSetScaleX(HSD_JObj* jobj, f32 x) { assert(jobj); jobj->scale.x = x; }
static void HSD_JObjSetScaleY(HSD_JObj* jobj, f32 y) { assert(jobj); jobj->scale.y = y; }
static void HSD_JObjSetScaleZ(HSD_JObj* jobj, f32 z) { assert(jobj); jobj->scale.z = z; }
static void HSD_JObjSetFlagsAll(HSD_JObj* jobj, unsigned flags) { assert(jobj); jobj->flags |= flags; }
static void HSD_JObjClearFlagsAll(HSD_JObj* jobj, unsigned flags) { assert(jobj); jobj->flags &= ~flags; }
static int OSReport(const char* format, ...) { (void) format; return ++reports; }

#include "it_802F2094_body.h"
#include "it_802F13B4_body.h"

int main(void)
{
    Vec3 pos = {1.0f, 2.0f, 0.0f};
    HSD_JObj* root;
    int n;
    for (n = 0; n < 2; ++n) {   /* a dropped trophy (arg3 0) and one from a stage's trophy stand (arg3 2) */
        allocated = 0;
        trophy_model = NULL;
        assert(it_802F2094(NULL, &pos, 159, n ? 2 : 0) == &item_gobj);
        root = GET_JOBJ(&item_gobj);
        assert(root != NULL && "a trophy with no model has a root joint");
        assert(item_gobj.obj_kind == HSD_GObj_JObjKind);
        assert(root->child != NULL && root->child->next != NULL && "the child and sibling the trophy code turns");
        assert(root->scl == NULL && root->child->scl == NULL && root->child->next->scl == NULL);
        assert(root->mtx[0][0] == 1.0f && root->mtx[1][1] == 1.0f && root->mtx[2][2] == 1.0f);
        assert(root->scale.x == 3.0f && root->scale.y == 3.0f && root->scale.z == 3.0f);   /* 1.5 * x44 */
        it_802F13B4(&item_gobj, 0);   /* each frame: one of the two hidden, the other shown */
        assert(!(root->child->flags & JOBJ_HIDDEN) && (root->child->next->flags & JOBJ_HIDDEN));
    }
    assert(reports == 1 && "said once per session");
    /* With its model, nothing changes: that model is the joint, scaled as before. */
    allocated = 0;
    trophy_model = &model;
    assert(it_802F2094(NULL, &pos, 12, 0) == &item_gobj);
    assert(GET_JOBJ(&item_gobj) == &model && allocated == 0 && reports == 1);
    assert(model.scale.x == 3.0f);
    printf("trophy stand-in: a trophy with no model plays with an empty root, child and sibling\n");
    return 0;
}
