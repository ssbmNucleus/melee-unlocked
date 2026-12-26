// GameCube texture decoding to RGBA8.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <ostream>
#include <vector>

namespace gx {

// Bytes occupied by one mip level of a texture in guest memory.
uint32_t texture_level_bytes(uint32_t width, uint32_t height, uint32_t format);
// Decodes one level into out (width*height*4 bytes). tlut points at the TMEM palette (big-endian u16s).
void decode_texture(const uint8_t* src, uint32_t width, uint32_t height, uint32_t format,
                    const uint8_t* tlut, uint32_t tlut_format, std::vector<uint8_t>& out);
uint64_t hash_bytes(const void* data, size_t len);

inline void write_ppm(std::ostream& out, uint32_t w, uint32_t h, const uint8_t* pixels, uint32_t pitch,
                      uint32_t step, bool bottom_up, bool raw_prefix, int r = 0, int g = 1, int b = 2) {
  out << "P6\n" << w << ' ' << h << "\n255\n";
  for (uint32_t i = 0; i < h; ++i) {
    const uint8_t* row = pixels + (bottom_up ? h - 1 - i : i) * pitch;
    if (raw_prefix && step == 3) { out.write(reinterpret_cast<const char*>(row), std::streamsize(w) * 3); continue; }
    for (uint32_t x = 0; x < w; ++x) if (raw_prefix) out.write(reinterpret_cast<const char*>(row + x * step), 3); else { const char px[3] = {char(row[x * step + r]), char(row[x * step + g]), char(row[x * step + b])}; out.write(px, 3); }
  }
}

}  // namespace gx
