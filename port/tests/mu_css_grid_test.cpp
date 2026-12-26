// SPDX-License-Identifier: GPL-2.0-or-later
#include "mu_css_grid.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

// From the app's menu_grid.py, using generate_css_grid_expected.py. Each entry
// hashes the eight values of every cell, rounded to 0.0001 world units.
static constexpr uint32_t expected[] = {
    0x869D9AB5u,  // 26 cells
    0xFEBE7842u,  // 27 cells
    0xF8093AD2u,  // 28 cells
    0x6C580C83u,  // 29 cells
    0x071B0267u,  // 30 cells
    0xE3F60731u,  // 31 cells
    0x5EAF4E83u,  // 32 cells
    0xED09DC9Cu,  // 33 cells
    0xA236D1D6u,  // 34 cells
    0x011FFFA6u,  // 35 cells
    0xF6B726A3u,  // 36 cells
    0xBA1EDED3u,  // 37 cells
    0x8B6DBA2Cu,  // 38 cells
    0x4D4CF990u,  // 39 cells
    0x0880FF19u,  // 40 cells
    0x0312662Cu,  // 41 cells
    0x5F91BE80u,  // 42 cells
    0xEBA08F83u,  // 43 cells
    0x85D00F81u,  // 44 cells
    0x1CC6BD1Du,  // 45 cells
    0xF20A30E8u,  // 46 cells
    0x9E565375u,  // 47 cells
    0xA6E26A95u,  // 48 cells
    0xD458022Bu,  // 49 cells
    0x09AF48A2u,  // 50 cells
    0x6871746Cu,  // 51 cells
    0x13CD3431u,  // 52 cells
    0xDB425963u,  // 53 cells
    0x19DA2AA2u,  // 54 cells
    0xA61A758Cu,  // 55 cells
    0x5E91194Du,  // 56 cells
    0xF689798Cu,  // 57 cells
    0xCEF50C4Bu,  // 58 cells
};

int main() {
  for (int count = 26; count <= 58; ++count) {
    std::array<MuCssCell, 58> cells{};
    mu_css_grid_layout(count, cells.data());
    uint32_t hash = 2166136261u;
    for (int i = 0; i < count; ++i) {
      const auto& c = cells[i];
      for (double v : {c.x, c.y, c.scale_x, c.scale_y, c.left, c.right, c.top, c.bottom}) {
        const uint32_t quantized = static_cast<uint32_t>(static_cast<int32_t>(std::floor(v * 10000 + 0.500001)));
        for (int shift = 0; shift < 32; shift += 8) {
          hash = (hash ^ ((quantized >> shift) & 0xFFu)) * 16777619u;
        }
      }
    }
    if (hash != expected[count - 26]) {
      std::fprintf(stderr, "%d CSS cells: got %08X, expected %08X from the Nucleus app\n",
                   count, (unsigned)hash, (unsigned)expected[count - 26]);
      return 1;
    }
  }
  std::puts("CSS centers, scales, and bounds match the app for 26 through 58 cells");
}
