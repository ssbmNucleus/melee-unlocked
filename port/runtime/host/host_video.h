// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>

namespace host {

// ---- GX FIFO sink ----
void gx_write(uint32_t value, int bytes);  // write-gather pipe data
void gx_frame_present(uint32_t xfb_addr);
void gx_stats(uint64_t* commands, uint64_t* draws, uint64_t* vertices, uint32_t* efb_copies);

extern bool g_has_window;

}  // namespace host
