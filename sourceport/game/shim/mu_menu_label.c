// SPDX-License-Identifier: GPL-2.0-or-later
#include <string.h>
#include <dolphin/os.h>
#include <mu_native.h>
#include <sysdolphin/baselib/sislib.h>
#include "mu_menu_label.h"

/* Use the proportional style of the Mods Stages row or a left-aligned block
 * under Event Match's high score. The input is either a catalog entry (with
 * an optional newline) or up to two separately encoded ASCII lines. */
static void draw_description(HSD_Text* text, const u8* first, const u8* second,
                             int left_aligned, int preserve_colors, int shortened)
{
    enum { NORMAL_SCALE = 179, GLYPH_HEIGHT = 32, LINE_GAP = 4, COLOR_BYTES_PER_LINE = 32 };
    /* Kerning, alignment, base color, equal glyph scales, no delay or X-only fit. */
    u8 stream[17 + 2 * (5 + 2 * MU_DESCRIPTION_MAX_CHARS + COLOR_BYTES_PER_LINE) + 2] = {
        0x16, 0x10, 0x0c, 0xaa, 0xaa, 0xaa,
        0x0e, 0x00, 0xb3, 0x00, 0xb3,
        0x06, 0x00, 0x00, 0x00, 0x00, 0x19
    };
    const u8* lines[] = {first, second};
    int origins[2];
    int line_count = second && *second ? 2 : 1;
    HSD_Text measure = {0};
    SisBuffer* alloc;
    float max_width = 0.0f, block_height;
    int n = 17, scale = NORMAL_SCALE, x, line;
    if (text->box_size_x <= 2.0f || text->box_size_x > 65534.0f) return;
    if (left_aligned) stream[1] = 0x12;
    if (preserve_colors) stream[3] = stream[4] = stream[5] = 0xff;
    measure.font_idx = text->font_idx;
    measure.kerning = 1;
    measure.x80.x = measure.x80.y = NORMAL_SCALE / 256.0f;
    for (line = 0; line < line_count; ++line) {
        const u8* src = lines[line];
        float width, height;
        int glyphs = 0, color_bytes = 0, cut;
        if (line > 0) stream[n++] = 0x03;
        origins[line] = n;
        stream[n] = 0x07;
        n += 5;
        cut = n;
        for (; *src != 0 && *src != 0x03;) {
            unsigned op = *src;
            int size = op >= 0x20 ? 2 : mu_menu_sis_command_size(op);
            if (op >= 0x20 || op == 0x1a) {
                if (++glyphs == MU_DESCRIPTION_MAX_CHARS + 1) {
                    /* The period glyph from SisLib's ASCII font table. */
                    static const u8 ellipsis[] = {0x20, 0xe7, 0x20, 0xe7, 0x20, 0xe7};
                    memcpy(stream + cut, ellipsis, sizeof ellipsis);
                    n = cut + sizeof ellipsis;
                    shortened = 1;
                } else if (glyphs <= MU_DESCRIPTION_MAX_CHARS) {
                    memcpy(stream + n, src, size);
                    n += size;
                    if (glyphs == MU_DESCRIPTION_MAX_CHARS - 3) cut = n;
                }
            } else if (preserve_colors && (op == 0x0c || op == 0x0d) &&
                       glyphs <= MU_DESCRIPTION_MAX_CHARS &&
                       color_bytes + size <= COLOR_BYTES_PER_LINE) {
                memcpy(stream + n, src, size);
                n += size;
                color_bytes += size;
            }
            src += size;
        }
        if (line == 0 && !second && *src == 0x03 && src[1]) {
            lines[1] = src + 1;
            line_count = 2;
        }
        stream[n] = 0;
        HSD_SisLib_803A8134(stream + origins[line] + 5, &measure, &width, &height);
        if (width > max_width) max_width = width;
    }
    if (shortened) {
        OSReport("[menu] warning: description line shortened to %d characters\n",
                 MU_DESCRIPTION_MAX_CHARS);
    }
    block_height = GLYPH_HEIGHT * line_count + LINE_GAP * (line_count - 1);
    /* Round the shared scale down and leave room for glyph bearings and rounded origins. */
    if (max_width > text->box_size_x - 2.0f) {
        scale = (int) (NORMAL_SCALE * (text->box_size_x - 2.0f) / max_width);
    }
    if (line_count > 1 && block_height * scale / 256.0f > text->box_size_y - 2.0f) {
        if (text->box_size_y <= 2.0f) return;
        scale = (int) ((text->box_size_y - 2.0f) * 256.0f / block_height);
    }
    if (scale < 1) return;
    x = left_aligned ? 0 : (int) (text->box_size_x * 0.5f);
    stream[8] = stream[10] = (unsigned char) scale;
    for (line = 0; line < line_count; ++line) {
        const int origin = origins[line];
        const float line_y = (GLYPH_HEIGHT + LINE_GAP) * line * (scale / 256.0f);
        /* Center the block on the original Stages line. Event Match starts at the top. */
        const float y = left_aligned ? line_y :
            line_y + (GLYPH_HEIGHT * NORMAL_SCALE - block_height * scale) / 512.0f;
        const unsigned short offset = (int) (y + (y < 0.0f ? -0.5f : 0.5f));
        stream[origin + 1] = (unsigned char) (x >> 8);
        stream[origin + 2] = (unsigned char) x;
        stream[origin + 3] = (unsigned char) (offset >> 8);
        stream[origin + 4] = (unsigned char) offset;
    }
    /* SisLib panics on exhaustion. The text destructor owns both allocations. */
    alloc = (SisBuffer*) HSD_SisLib_Alloc(sizeof *alloc);
    alloc->data = (u8*) HSD_SisLib_Alloc(n + 1);
    memcpy(alloc->data, stream, n + 1);
    alloc->end = alloc->data + n;
    alloc->size = n + 1;
    alloc->count = 0;
    if (text->alloc_data) {
        HSD_SisLib_Free(text->alloc_data->data);
        HSD_SisLib_Free(text->alloc_data);
    }
    text->alloc_data = alloc;
    text->sis_buffer = alloc->data;
    text->x3C.x = text->x3C.y = 0.0f;
    text->x60 = NULL;
}

static int encode_description_line(u8* encoded, const char* message, int event)
{
    u8 drawable[MU_DESCRIPTION_MAX_CHARS + 1];
    const char* newline = event ? strchr(message, '\n') : NULL;
    size_t length = newline ? (size_t) (newline - message) : strlen(message);
    int shortened = length > MU_DESCRIPTION_MAX_CHARS;
    size_t i;
    if (shortened) length = MU_DESCRIPTION_MAX_CHARS - 3;
    /* Unsupported bytes would be consumed as Shift-JIS pairs by the encoder. */
    for (i = 0; i < length; ++i) {
        unsigned char c = (unsigned char) message[i];
        drawable[i] = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') || strchr(" .,:'\"-", c) ||
                      (event && strchr("!/=+%><_^?|()", c)) ? c : ' ';
    }
    if (shortened) {
        memcpy(drawable + length, "...", 3);
        length += 3;
    }
    drawable[length] = 0;
    HSD_SisLib_803A67EC(encoded, drawable);
    return shortened;
}

static void draw_ascii_description(HSD_Text* text, const char* first, const char* second,
                                  int event)
{
    u8 encoded_first[8 * MU_DESCRIPTION_MAX_CHARS + 1];
    u8 encoded_second[sizeof encoded_first];
    int shortened;
    if (!text || !first) return;
    shortened = encode_description_line(encoded_first, first, event);
    if (second) shortened |= encode_description_line(encoded_second, second, event);
    draw_description(text, encoded_first, second ? encoded_second : NULL, event, 0, shortened);
}

void mu_menu_description_lines(HSD_Text* text, const char* first, const char* second)
{
    draw_ascii_description(text, first, second, 0);
}

void mu_menu_description_event(HSD_Text* text, const char* message)
{
    const char* newline = message ? strchr(message, '\n') : NULL;
    draw_ascii_description(text, message, newline ? newline + 1 : NULL, 1);
}

void mu_menu_description_catalog(HSD_Text* text, int preserve_colors)
{
    if (text && text->sis_buffer) {
        draw_description(text, text->sis_buffer, NULL, 0, preserve_colors, 0);
    }
}

void mu_slippi_menu_description(HSD_Text* text, const char* message)
{
    mu_menu_description_lines(text, message, NULL);
}
