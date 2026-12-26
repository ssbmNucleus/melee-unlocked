#ifndef MU_WIDESCREEN_H
#define MU_WIDESCREEN_H

#define MU_WIDE_RETAIL (4.0f / 3.0f)
#define MU_WIDE_16_9 (16.0f / 9.0f)
#define MU_WIDE_MAX (64.0f / 27.0f)

/* The retail draw uses the disc camera's aspect (presented at 73:60 in Auto).
 * Keep the Gecko multiplication/division order at 16:9. At other wide
 * aspects, change horizontal field of view in proportion to picture width. */
static inline float mu_wide_projection(float authored, float aspect)
{
    if (aspect <= 0.0f) {
        return authored;
    }
    const float wide = (authored * 320.0f) / 219.0f;
    return aspect == MU_WIDE_16_9 ? wide : wide * (aspect / MU_WIDE_16_9);
}

/* The Gecko constants are authored at two widths. Interpolate a distance in
 * screen units by width, or interpolate its reciprocal for a scale that
 * counteracts widening. Keep both anchors exact and scales positive. */
static inline float mu_wide_distance(float aspect, float retail, float wide)
{
    if (aspect <= MU_WIDE_RETAIL) {
        return retail;
    }
    if (aspect == MU_WIDE_16_9) {
        return wide;
    }
    const float t = (aspect - MU_WIDE_RETAIL) / (MU_WIDE_16_9 - MU_WIDE_RETAIL);
    return retail + t * (wide - retail);
}

static inline float mu_wide_inverse_scale(float aspect, float retail, float wide)
{
    if (aspect <= MU_WIDE_RETAIL) {
        return retail;
    }
    if (aspect == MU_WIDE_16_9) {
        return wide;
    }
    return 1.0f / mu_wide_distance(aspect, 1.0f / retail, 1.0f / wide);
}

#endif
