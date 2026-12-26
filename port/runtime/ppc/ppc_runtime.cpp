// Renderer memory change tracking.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "ppc.h"

namespace ppc {

std::atomic<uint8_t> g_ram_watched[RAM_WATCH_COUNT]{};
std::atomic<uint32_t> g_ram_versions[RAM_WATCH_COUNT]{};

}  // namespace ppc
