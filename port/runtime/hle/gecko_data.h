// Host options for built-in native Gecko equivalents.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <atomic>

namespace gecko {
// Native options read through the host API.
extern float option_widescreen_aspect;
extern bool option_lagless_fod;                // true when FoD particles/reflections are disabled
extern bool option_pal_stock_icons;            // PAL-sized stock icons
extern int option_screen_shake_percent;      // Source Port camera shake strength, 0..200 (settings_file.cpp)
extern std::atomic<bool> option_no_screen_shake;  // local camera shake off, shared with settings
}  // namespace gecko
