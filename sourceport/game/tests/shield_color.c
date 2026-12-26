#include <assert.h>
#include <mu_shield_color.h>

int main(void)
{
    const unsigned edges[] = {0xff0000, 0xffff00, 0x00ff00, 0x00ffff, 0x0000ff, 0xff00ff, 0xff0000};
    for (int i = 0; i <= 6; ++i)
        assert(shield_rgb((MuShieldHSV){i, 1, 1}) == (0x1000000 | edges[i]));
    assert(shield_rgb((MuShieldHSV){.5f, .5f, .8f}) == 0x1cc9966);
    assert(shield_rgb((MuShieldHSV){5, 0, 1}) == 0x1ffffff);
    assert(shield_rgb((MuShieldHSV){6, 1, 0}) == 0x1000000);
    assert(shield_hsv(0x808080, 3).hue == 3);
    assert(shield_hsv(0xff0080, 0).hue > 5.49f);
    for (unsigned rgb = 0; rgb <= 0xffffff; rgb += 31)
        assert(shield_rgb(shield_hsv(rgb, 0)) == (0x1000000 | rgb));
    assert(shield_channel(0x123456, 1, -1) == 0x1120056);
    assert(shield_channel(0, 0, 999) == 0x1ff0000);
    assert(shield_channel(0, 2, 1) == 0x1000001);
    return 0;
}
