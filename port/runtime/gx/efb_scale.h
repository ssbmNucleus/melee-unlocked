// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cmath>

namespace gx {

// The smallest EFB multiple whose visible area covers the fitted output rectangle.
inline int auto_efb_scale(float width, float height, float aspect, int ssaa, int max_scale) {
  float vw = width, vh = width / aspect;
  if (vh > height) { vh = height; vw = height * aspect; }
  const int scale = std::max((int)std::ceil(vw / (480.0f * aspect)), (int)std::ceil(vh / 480.0f));
  return std::clamp(scale * ssaa, 1, max_scale);
}

}  // namespace gx
