/* Hue follows the six RGB edges, saturation and brightness run from 0 to 1. */
#ifndef MU_SHIELD_COLOR_H
#define MU_SHIELD_COLOR_H

typedef struct { float hue, saturation, value; } MuShieldHSV;

static inline float shield_limit(float x, float max)
{
    return x < 0 ? 0 : x > max ? max : x;
}

static inline unsigned shield_rgb(MuShieldHSV c)
{
    float h = c.hue == 6 ? 0 : c.hue;
    int edge = (int) h;
    float f = h - edge;
    unsigned high = (unsigned) (255 * c.value + .5f);
    unsigned low = (unsigned) (255 * c.value * (1 - c.saturation) + .5f);
    unsigned mid = (unsigned) (255 * c.value * (1 - c.saturation * (edge & 1 ? f : 1 - f)) + .5f);
    const unsigned rgb[] = {
        high << 16 | mid << 8 | low, mid << 16 | high << 8 | low,
        low << 16 | high << 8 | mid, low << 16 | mid << 8 | high,
        mid << 16 | low << 8 | high, high << 16 | low << 8 | mid,
    };
    return 0x1000000u | rgb[edge];
}

static inline MuShieldHSV shield_hsv(unsigned rgb, float previous_hue)
{
    int r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
    int hi = r > g ? r : g, lo = r < g ? r : g;
    if (b > hi) hi = b;
    if (b < lo) lo = b;
    float d = hi - lo;
    float h = previous_hue;
    if (d) {
        h = hi == r ? (g - b) / d : hi == g ? 2 + (b - r) / d : 4 + (r - g) / d;
        if (h < 0) h += 6;
    }
    return (MuShieldHSV){h, hi ? d / hi : 0, hi / 255.f};
}

static inline unsigned shield_channel(unsigned rgb, int channel, int value)
{
    int shift = (2 - channel) * 8;
    unsigned byte = value < 0 ? 0 : value > 255 ? 255 : value;
    return 0x1000000u | (rgb & ~(255u << shift)) | (byte << shift);
}
#endif
