// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "texture_snapshot.h"

namespace gx {

inline std::shared_ptr<const TextureSnapshot> capture_padded_texture(
    TextureSnapshotCache& cache, const uint8_t* texels, size_t readable, size_t total,
    const uint8_t* palette, size_t palette_bytes, uint64_t palette_version) {
  static thread_local std::vector<uint8_t> padded;
  padded.assign(total, 0);
  std::memcpy(padded.data(), texels, readable);
  // Different RAM sources reuse this address even within one FIFO batch. Compare bytes.
  return cache.capture(padded.data(), total, palette, palette_bytes, 0, palette_version);
}

}  // namespace gx
