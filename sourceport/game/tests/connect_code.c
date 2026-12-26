#include <sysdolphin/baselib/controller.h>
#include "select_code_glyph_body.h"

int main(void)
{
    unsigned char glyph[2];
    int index = 0;
    /* Check both vertical directions on every letter, # and digit, including wraparound. */
    for (int i = 0; i < 37; ++i) {
        const int expected = i < 26 ? 0x8260 + i : i == 26 ? 0x8194 : 0x824F + (i - 27);
        if (select_code_glyph(index, HSD_PAD_DPADUP, glyph) != index || (glyph[0] << 8 | glyph[1]) != expected) return 1;
        if (select_code_glyph(index, HSD_PAD_DPADDOWN, glyph) != index || (glyph[0] << 8 | glyph[1]) != expected) return 2;
        index = select_code_glyph(index, HSD_PAD_DPADRIGHT, glyph);
    }
    if (index != 0 || select_code_glyph(index, HSD_PAD_DPADLEFT, glyph) != 36) return 3;
    return 0;
}
