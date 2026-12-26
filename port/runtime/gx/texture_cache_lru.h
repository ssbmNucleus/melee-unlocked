// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace gx {

// Keep this frame's textures; break equal-age ties by cache key. The backend
// releases each selected texture and adds its size to freed.
template<class Cache, class Drop>
void trim_texture_lru(Cache& textures, uint64_t frame, uint64_t cached, uint64_t budget, const uint64_t& freed, Drop drop) {
  std::vector<std::pair<uint64_t, uint64_t>> order;   // (last_used, key)
  order.reserve(textures.size());
  for (const auto& entry : textures)
    if (entry.second.last_used != frame) order.emplace_back(entry.second.last_used, entry.first);
  std::sort(order.begin(), order.end());
  const uint64_t target = budget - budget / 10;
  for (const auto& candidate : order) {
    if (cached - freed <= target) break;
    auto it = textures.find(candidate.second);
    if (it != textures.end()) drop(it);
  }
}

}  // namespace gx
