// Renderer texture invalidation must observe guest writes without taxing unrelated RAM stores.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "ppc.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace ppc {
std::atomic<uint8_t> g_ram_watched[RAM_WATCH_COUNT]{};
std::atomic<uint32_t> g_ram_versions[RAM_WATCH_COUNT]{};
}  // namespace ppc

static void check(bool ok, const char* message) {
  if (!ok) {
    std::fprintf(stderr, "ram watch test failed: %s\n", message);
    std::exit(1);
  }
}

int main() {

  constexpr uint32_t texture = 0x80120000;
  const uint64_t initial = ppc::watch_ram_range(texture - ppc::RAM_BASE, 0x18000);
  ppc::mark_ram_write(texture + 16, 4);
  const uint64_t changed = ppc::watch_ram_range(texture - ppc::RAM_BASE, 0x18000);
  check(initial != changed, "watched texture write did not change its token");

  ppc::mark_ram_write(0x80010000, 4);
  check(changed == ppc::watch_ram_range(texture - ppc::RAM_BASE, 0x18000),
        "unrelated RAM write changed the texture token");

  constexpr uint32_t boundary = 0x8012fffc;
  const uint64_t before_boundary = ppc::watch_ram_range(boundary - ppc::RAM_BASE, 8);
  ppc::mark_ram_write(boundary, 8);
  check(before_boundary != ppc::watch_ram_range(boundary - ppc::RAM_BASE, 8),
        "cross-block write did not invalidate the watched range");

  std::puts("ram watch tests passed");
  return 0;
}
