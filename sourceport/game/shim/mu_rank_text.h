/* Ranked UI needs editable SIS storage and CSS font/camera context 0.
 * A static text from 803A5ACC has alloc_data == NULL and cannot take subtexts. */
#ifndef MU_RANK_TEXT_H
#define MU_RANK_TEXT_H
#include <mu_ranked_wire.h>
#include <sysdolphin/baselib/sislib.h>
#include <sysdolphin/baselib/gobj.h>
#include <stdio.h>
#include <string.h>

/* The SIS encoder has no ASCII '+' (it reads it as half of a two-byte character and drops it);
 * the font has the full-width plus. It has no arrow or middle dot either. */
#define MU_RANK_PLUS "\x81\x7B"

static HSD_Text* mu_rank_text_create(void)
{
    sislib_UnkAlloc3* camera = HSD_SisLib_804D797C;
    HSD_Text* text;
    if (!HSD_SisLib_804D1124[0]) return NULL;
    while (camera && camera->xA != 0) camera = camera->x0;
    if (!camera) return NULL;
    text = HSD_SisLib_803A6754(0, 0);
    if (!text) return NULL;
    if (!text->alloc_data || !text->alloc_data->data ||
        !text->alloc_data->end || !text->sis_buffer || !text->entity ||
        !text->entity->user_data_remove_func) {
        HSD_SisLib_803A5CC4(text);
        return NULL;
    }
    return text;
}
#endif
