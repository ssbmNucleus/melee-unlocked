/* Exercise the production rewrite's input boundary, fitting and ownership.
 * The renderer supplies glyph metrics; use wide/narrow advances here so that
 * character count alone cannot satisfy the fit checks. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/mu_menu_label.h"

typedef unsigned char u8;
typedef unsigned short u16;
typedef struct { float x, y; } Vec2;
typedef struct SisBuffer { u8 *end, *data; unsigned size, count; } SisBuffer;
typedef struct HSD_Text {
    float box_size_x, box_size_y;
    unsigned char font_idx, kerning;
    Vec2 x80, x3C, font_size;
    SisBuffer* alloc_data;
    u8 *sis_buffer, *x60;
} HSD_Text;

static int live, warnings;
static void* HSD_SisLib_Alloc(size_t size)
{
    void* allocation;
    if (!size || !(allocation = malloc((size + 3) & ~(size_t) 3))) abort();
    ++live;
    return allocation;
}
static void HSD_SisLib_Free(void* p) { assert(p); --live; free(p); }

static void OSReport(const char* format, int limit)
{
    assert(strstr(format, "warning") && limit == MU_DESCRIPTION_MAX_CHARS);
    ++warnings;
}

static int HSD_SisLib_803A67EC(u8* out, u8* in)
{
    int n = 0;
    for (; *in; ++in) {
        assert((*in >= 'A' && *in <= 'Z') || (*in >= 'a' && *in <= 'z') ||
               (*in >= '0' && *in <= '9') || strchr(" .,:'\"-!/=+%><_^?|()", *in));
        /* Include the encoder's spacing controls; they must not survive. */
        out[n++] = 0x0a;
        out[n++] = 0; out[n++] = 0; out[n++] = 0; out[n++] = 0;
        out[n++] = 0x20; out[n++] = *in;
        out[n++] = 0x0b;
    }
    out[n] = 0;
    return n;
}
static void HSD_SisLib_803A8134(u8* cursor, HSD_Text* text, float* width, float* height)
{
    assert(text->kerning == 1);
    *width = 0;
    *height = 32 * text->x80.y;
    for (; *cursor != 0 && *cursor != 3;) {
        if (cursor[0] == 0x20) {
            *width += (cursor[1] == 'W' ? 32 : 10) * text->x80.x;
            cursor += 2;
        } else {
            assert(cursor[0] == 0x0c || cursor[0] == 0x0d);
            cursor += mu_menu_sis_command_size(cursor[0]);
        }
    }
}
#include "draw_description_body.h"
#include "encode_description_line_body.h"
#include "draw_ascii_description_body.h"
#include "mu_menu_description_lines_body.h"
#include "mu_menu_description_event_body.h"
#include "mu_menu_description_catalog_body.h"
#include "mu_slippi_menu_description_body.h"

int main(void)
{
    u8 retail_a[] = {0x12, 0x0e, 0, 179, 0, 128, 0x40, 0, 0};
    u8 retail_b[] = {0x16, 0x10, 0x40, 0, 0};
    const u8 original_a[] = {0x12, 0x0e, 0, 179, 0, 128, 0x40, 0, 0};
    HSD_Text a = {.box_size_x = 364.68332f, .box_size_y = 38.38772f, .sis_buffer = retail_a};
    HSD_Text b = {.box_size_x = 364.68332f, .sis_buffer = retail_b};
    char long_line[102];
    float width, height;
    int scale;
    mu_slippi_menu_description(&a, "Stage skins you installed.");
    mu_slippi_menu_description(&b, "Stage skins you installed.");
    assert(a.alloc_data->size == b.alloc_data->size);
    assert(!memcmp(a.sis_buffer, b.sis_buffer, a.alloc_data->size));
    assert(!memcmp(retail_a, original_a, sizeof retail_a));
    assert(a.sis_buffer[8] == 179 && a.sis_buffer[10] == 179);
    assert(a.sis_buffer[18] * 256 + a.sis_buffer[19] == 182);
    assert(a.sis_buffer[21] == 0 && live == 4);
    memset(long_line, 'W', 100); long_line[100] = 0;
    mu_slippi_menu_description(&a, long_line);
    scale = a.sis_buffer[8];
    assert(scale < 179 && a.sis_buffer[10] == scale);
    a.kerning = 1; a.x80.x = a.x80.y = scale / 256.0f;
    HSD_SisLib_803A8134(a.sis_buffer + 22, &a, &width, &height);
    assert(width <= a.box_size_x - 2 && a.sis_buffer[21] > 0);
    assert(a.alloc_data->size == 223 && live == 4 && warnings == 0);
    /* The fitted glyph box retains the normal line's center within SIS's
     * integer baseline precision. */
    assert(abs((int) (a.sis_buffer[21] * 256 + height * 128 - 16 * 179)) <= 128);

    /* Fit both lines together, center them separately, and preserve punctuation. */
    mu_menu_description_lines(&a, "W:", "ii");
    assert(a.sis_buffer[8] == 136 && a.sis_buffer[10] == 136);
    assert(a.sis_buffer[25] == ':' && a.sis_buffer[26] == 3 && a.sis_buffer[27] == 7);
    assert(a.sis_buffer[18] == a.sis_buffer[28] && a.sis_buffer[19] == a.sis_buffer[29]);
    assert(a.sis_buffer[20] == 255 && a.sis_buffer[21] == 249);
    assert(a.sis_buffer[30] == 0 && a.sis_buffer[31] == 12);
    mu_menu_description_lines(&a, "Short", long_line);
    assert(a.sis_buffer[8] == scale && a.sis_buffer[10] == scale && live == 4);

    long_line[100] = 'W'; long_line[101] = 0;
    mu_slippi_menu_description(&a, long_line);
    assert(warnings == 1 && live == 4 && a.alloc_data->size == 223);
    assert(a.sis_buffer[215] == 'W' && a.sis_buffer[217] == '.' &&
           a.sis_buffer[219] == '.' && a.sis_buffer[221] == '.' && a.sis_buffer[222] == 0);
    mu_menu_description_lines(&a, long_line, long_line);
    assert(warnings == 2 && live == 4 && a.alloc_data->size == 429);
    assert(a.sis_buffer[221] == '.' && a.sis_buffer[222] == 3 &&
           a.sis_buffer[427] == '.' && a.sis_buffer[428] == 0);
    mu_slippi_menu_description(NULL, "safe");
    mu_slippi_menu_description(&a, NULL);
    mu_slippi_menu_description(&a, "unsafe:/\n\xff");
    assert(live == 4 && a.sis_buffer[8] == 179);
    mu_slippi_menu_description(&a, "");
    assert(a.alloc_data->size == 23 && a.sis_buffer[22] == 0);

    mu_menu_description_event(&a, "W!\nW/W\n");
    assert(a.sis_buffer[1] == 0x12 && a.sis_buffer[8] == 136 && a.sis_buffer[10] == 136);
    assert(a.sis_buffer[19] == 0 && a.sis_buffer[21] == 0 && a.sis_buffer[25] == '!');
    assert(a.sis_buffer[26] == 3 && a.sis_buffer[29] == 0 && a.sis_buffer[31] == 19);
    assert(a.sis_buffer[35] == '/');

    {
        u8 keyboard[] = {0x12, 0x18, 0x20, 'i', 0x0c, 0xff, 0xcb, 0x00, 0x20, 'W',
                         0x0d, 0x03, 0x20, 'W', 0};
        const u8 original[] = {0x12, 0x18, 0x20, 'i', 0x0c, 0xff, 0xcb, 0x00, 0x20, 'W',
                               0x0d, 0x03, 0x20, 'W', 0};
        a.sis_buffer = keyboard;
        mu_menu_description_catalog(&a, 1);
        assert(!memcmp(keyboard, original, sizeof keyboard));
        assert(a.sis_buffer[1] == 0x10 && a.sis_buffer[3] == 0xff);
        assert(a.sis_buffer[8] == 136 && a.sis_buffer[10] == 136);
        assert(!memcmp(a.sis_buffer + 22, keyboard + 2, 10));
        assert(a.sis_buffer[31] == 0x03 && a.sis_buffer[32] == 0x07);
    }
    {
        u8 catalog[2 * (MU_DESCRIPTION_MAX_CHARS + 1) + 1] = {0};
        int i;
        for (i = 0; i < MU_DESCRIPTION_MAX_CHARS + 1; ++i) {
            catalog[2 * i] = 0x20;
            catalog[2 * i + 1] = 'W';
        }
        a.sis_buffer = catalog;
        mu_menu_description_catalog(&a, 0);
        assert(warnings == 3 && live == 4 && a.alloc_data->size == 223);
        assert(a.sis_buffer[215] == 'W' && a.sis_buffer[217] == 0xe7 &&
               a.sis_buffer[219] == 0xe7 && a.sis_buffer[221] == 0xe7 &&
               a.sis_buffer[222] == 0);
    }
    HSD_SisLib_Free(a.alloc_data->data); HSD_SisLib_Free(a.alloc_data);
    HSD_SisLib_Free(b.alloc_data->data); HSD_SisLib_Free(b.alloc_data);
    assert(live == 0);
    puts("menu descriptions: common style, uniform fit, safe input, and ownership passed");
    return 0;
}
