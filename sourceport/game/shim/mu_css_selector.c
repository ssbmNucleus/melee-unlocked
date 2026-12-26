/* Slippi's Scenes/CSS/SheikSelector.c graphic and tap targets. */
#include <mu_css_selector.h>
#include <mu_slippi_css_data.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/gobjobject.h>
#include <sysdolphin/baselib/gobjplink.h>

/* JOBJ_SetAllAlpha: every material of the joint, its children and later siblings. */
static void set_all_alpha(HSD_JObj* jobj, f32 alpha)
{
    for (; jobj != NULL; jobj = jobj->next) {
        HSD_DObj* dobj;
        for (dobj = jobj->u.dobj; dobj != NULL; dobj = dobj->next) {
            if (dobj->mobj != NULL && dobj->mobj->mat != NULL)
                dobj->mobj->mat->alpha = alpha;
        }
        set_all_alpha(jobj->child, alpha);
    }
}

HSD_JObj* mu_css_selector_create(void* slpcss, f32 x_shift)
{
    SlpCss* css = (SlpCss*) slpcss;
    HSD_GObj* gobj;
    HSD_JObj* selector;
    if (css == NULL || DISC_NULL(css->sheik_selector)) return NULL;
    selector = HSD_JObjLoadJoint(DP(css->sheik_selector));
    if (selector == NULL) return NULL;
    if (selector->child == NULL || selector->child->next == NULL) {
        HSD_JObjRemoveAll(selector);
        return NULL;
    }
    gobj = GObj_Create(4, 5, 0x80);
    if (gobj == NULL) { HSD_JObjRemoveAll(selector); return NULL; }
    selector->translate.x = -8.0f + x_shift;
    selector->translate.y = -22.5f;
    HSD_JObjSetMtxDirtySub(selector);
    HSD_GObjObject_80390A70(gobj, 4, selector);
    GObj_SetupGXLink(gobj, HSD_GObj_JObjCallback, 1, 0x81);
    return selector;
}

void mu_css_selector_visible(HSD_JObj* selector, int visible)
{
    set_all_alpha(selector, visible ? 1.0f : 0.0f);
}

void mu_css_selector_alphas(HSD_JObj* selector, int selected, int hovered)
{
    HSD_JObj* zelda = selector->child;
    HSD_JObj* sheik = zelda->next;
    f32 zelda_alpha = hovered == 1 ? 0.75f : 0.4f;
    f32 sheik_alpha = hovered == 2 ? 0.75f : 0.4f;
    if (selected == 0x12) zelda_alpha = 1.0f;
    if (selected == 0x13) sheik_alpha = 1.0f;
    set_all_alpha(zelda, zelda_alpha);
    set_all_alpha(sheik, sheik_alpha);
}

int mu_css_selector_hit(f32 x, f32 y, f32 x_shift)
{
    int hit = 0;
    x -= x_shift;
    if (y > -19.75f || y < -22.75f) return 0;
    if (x >= -16.5f && x <= -13.0f) hit |= 1;
    if (x >= -13.0f && x <= -9.5f) hit |= 2;
    return hit;
}
