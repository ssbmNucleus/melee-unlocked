// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace host {

// w x h RGBA made width x height, each new pixel the average of the ones it covers.
inline std::vector<uint8_t> box_resize(const uint8_t* px, int w, int h, int width, int height) {
  std::vector<uint8_t> out((size_t)width * height * 4);
  for (int y = 0; y < height; ++y) {
    const int y0 = y * h / height, y1 = std::max(y0 + 1, (y + 1) * h / height);
    for (int x = 0; x < width; ++x) {
      const int x0 = x * w / width, x1 = std::max(x0 + 1, (x + 1) * w / width);
      uint32_t sum[4] = {0, 0, 0, 0}, count = 0;
      for (int sy = y0; sy < y1 && sy < h; ++sy)
        for (int sx = x0; sx < x1 && sx < w; ++sx, ++count)
          for (int c = 0; c < 4; ++c) sum[c] += px[((size_t)sy * w + sx) * 4 + c];
      for (int c = 0; c < 4; ++c) out[((size_t)y * width + x) * 4 + c] = (uint8_t)(count ? sum[c] / count : 0);
    }
  }
  return out;
}

// RGBA pixels as the console's RGBA8 texture: 4x4 blocks, each its 16 alpha and red bytes, then its
// 16 green and blue bytes. The width and height are multiples of 4.
inline std::vector<uint8_t> gx_rgba8(const std::vector<uint8_t>& px, int width, int height) {
  std::vector<uint8_t> out;
  out.reserve(px.size());
  for (int by = 0; by < height; by += 4)
    for (int bx = 0; bx < width; bx += 4) {
      for (int i = 0; i < 16; ++i) {
        const uint8_t* p = &px[((size_t)(by + i / 4) * width + bx + i % 4) * 4];
        out.push_back(p[3]); out.push_back(p[0]);
      }
      for (int i = 0; i < 16; ++i) {
        const uint8_t* p = &px[((size_t)(by + i / 4) * width + bx + i % 4) * 4];
        out.push_back(p[1]); out.push_back(p[2]);
      }
    }
  return out;
}

}  // namespace host
