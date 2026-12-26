"""Check the native widescreen anchors and the retail magnifier edge used by Bonus Melee."""

from pathlib import Path
import re
import subprocess

import fixture_compiler

ROOT = Path(__file__).resolve().parents[2]
GAME = ROOT / "sourceport/extern/melee/src/melee"
INCLUDE = ROOT / "sourceport/game/include"


def check():
    magnify = (GAME / "if/ifmagnify.c").read_text()
    bonuslib = (GAME / "pl/plbonuslib.c").read_text()
    bonus = (GAME / "pl/plbonus.c").read_text()
    score = (GAME / "gm/gm_16F1.static.h").read_text()
    constants = "\n".join(re.findall(r"^#define IFMAGNIFY_(?:EDGE_Y|CORNER|SCALE_Y) .*", magnify, re.M))
    edge = magnify[magnify.index("static s32 ifMagnify_Edge"):
                   magnify.index("void ifMagnify_802FB8C0")]
    update = re.search(r"switch \(temp_r3_3\) \{.*?\n    \}", bonuslib, re.S)[0]
    award = re.search(r"if \(temp_r31->xDD0\.bit3 &&.*?setFlag\(player, 0x5E\);\n    \}", bonus, re.S)[0]
    table = re.search(r"lbl_803D5648\[\] = \{(.*?)\n\};", score, re.S)[1]
    index, mask = re.search(r"\{\s*0x5E,\s*(0x[0-9A-F]+),\s*(0x[0-9A-F]+),\s*0,\s*0\s*\}", score).groups()
    assert int(mask, 16) & 2
    points = re.findall(r"0x[0-9A-F]+", table)[int(index, 16) - 2]

    source = f"#define AWARD_POINTS {points}\n" + r"""
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <mu_widescreen.h>
typedef float f32;
typedef int s32;
typedef struct { f32 x, y; } Vec2;
typedef struct { struct { int edge; } state; } ifMagnifyPlayer;
#define MU_NATIVE
""" + constants + "\n" + edge + r"""
typedef struct { struct { bool bit3, bit4, bit5, bit6; } xDD0; } Bonus;
static int flag;
static void setFlag(int player, int id) { (void) player; flag = id; }
static void update_bonus(Bonus* temp_r31, int temp_r3_3) {
""" + update + r"""
}
static void decide_bonus(Bonus* temp_r31, int player) {
""" + award + r"""
}

int main(void) {
    const float camera = 1.2173333f;
    assert(mu_wide_projection(camera, 0.0f) == camera);
    assert(mu_wide_projection(camera, MU_WIDE_16_9) == camera * 320.0f / 219.0f);
    const struct { float retail, wide; bool inverse; } constants[] = {
        {162.7f, 230.0f, false}, {0.6438464f, 0.9f, false},
        {0.1f, 0.071f, true}, {0.125f, 0.2f, false},
        {10.0f, 6.89f, true}, {0.4f, 0.26952344f, true},
        {1.3333333f, 0.34375f, true},
    };
    for (unsigned i = 0; i < sizeof(constants) / sizeof(*constants); ++i) {
        const float retail = constants[i].retail, wide = constants[i].wide;
        float (*formula)(float, float, float) =
            constants[i].inverse ? mu_wide_inverse_scale : mu_wide_distance;
        assert(formula(0.0f, retail, wide) == retail);
        assert(formula(MU_WIDE_RETAIL, retail, wide) == retail);
        assert(formula(MU_WIDE_16_9, retail, wide) == wide);
        assert(formula(21.0f / 9.0f, retail, wide) > 0.0f);
    }
    const struct { Vec2 pos; int edge, points; } cases[] = {
        {{320, -200}, 4, 0},   /* Same world point used to award 3000 in 16:9. */
        {{-320, -200}, 2, 0},
        {{80, 250}, 1, 0},
        {{-80, -250}, 3, 3000},
        {{0, 250}, 1, 0},
        {{0, -250}, 3, 3000},
    };
    const float modes[] = {0.0f, MU_WIDE_16_9, 16.0f / 10.0f, 21.0f / 9.0f};
    for (unsigned mode = 0; mode < sizeof(modes) / sizeof(*modes); ++mode) {
        for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
            Vec2 retail = cases[i].pos, draw = retail, out;
            draw.x = (int)(retail.x * camera / mu_wide_projection(camera, modes[mode]));
            ifMagnifyPlayer player = {0};
            const int draw_edge = ifMagnify_Place(&player, &retail, &draw, &out, modes[mode]);
            Bonus bonus = {.xDD0 = {.bit3 = true, .bit4 = true, .bit5 = true}};
            flag = 0;
            update_bonus(&bonus, player.state.edge);
            decide_bonus(&bonus, 0);
            const int points = flag == 0x5E ? AWARD_POINTS : 0;
            printf("aspect %.6f (%g,%g): retail %d, draw %d, bonus %d\n",
                   modes[mode], retail.x, retail.y, player.state.edge, draw_edge, points);
            assert(player.state.edge == cases[i].edge && points == cases[i].points);
            if (i == 0 && mode == 1) {
                assert(draw_edge == 3 && out.y == -230.0f);
            }
        }
    }
    return 0;
}
"""
    args = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(INCLUDE)]
    with fixture_compiler.executable("widescreen", source, fixture_compiler.require_cc(), args, suffix=".c") as exe:
        if exe is not None:
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    check()
