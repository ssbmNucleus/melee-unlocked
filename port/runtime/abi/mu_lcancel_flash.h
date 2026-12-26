/* L-cancel display choices shared by settings and the native game. No game state changes.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MU_LCANCEL_FLASH_H
#define MU_LCANCEL_FLASH_H

enum MuLcancelFlashMode {
    MU_LCFLASH_OFF = 0,
    MU_LCFLASH_MU_MISSED = 1,
    /* Keep these values stable in saved settings. */
    MU_LCFLASH_MU_SUCCESS = 5,
    MU_LCFLASH_MU_BOTH = 6
};
#if defined(__cplusplus)
#define MU_LCFLASH_INLINE constexpr
#else
#define MU_LCFLASH_INLINE static inline
#endif

MU_LCFLASH_INLINE int mu_lcancel_renderer_mode(int mode)
{
    return mode == MU_LCFLASH_MU_MISSED || mode == MU_LCFLASH_MU_SUCCESS || mode == MU_LCFLASH_MU_BOTH;
}
MU_LCFLASH_INLINE int mu_lcancel_renderer_reports(int mode, int success)
{
    return success ? mode == MU_LCFLASH_MU_SUCCESS || mode == MU_LCFLASH_MU_BOTH
                   : mode == MU_LCFLASH_MU_MISSED || mode == MU_LCFLASH_MU_BOTH;
}
#undef MU_LCFLASH_INLINE
#endif
