/* Slippi's Zelda/Sheik selector, shared by the online and offline select screens. */
#ifndef MU_CSS_SELECTOR_H
#define MU_CSS_SELECTOR_H
#include <sysdolphin/baselib/jobj.h>

HSD_JObj* mu_css_selector_create(void* slpcss, f32 x_shift);
void mu_css_selector_visible(HSD_JObj* selector, int visible);
void mu_css_selector_alphas(HSD_JObj* selector, int selected, int hovered);
/* Bit 0 Zelda, bit 1 Sheik; both at their shared edge (Sheik wins). */
int mu_css_selector_hit(f32 x, f32 y, f32 x_shift);
#endif
