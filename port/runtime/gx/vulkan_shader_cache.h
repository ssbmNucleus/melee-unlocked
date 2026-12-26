// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "gx_texture.h"
#include "pipeline_cache_store.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace gx::spirv_cache {

// A .spvc entry is a length and checksum followed by the raw SPIR-V words.
// Keep the filename distinct from the raw .spv files used by older releases.
struct Header {
  uint64_t bytes;
  uint64_t checksum;
};
constexpr size_t kMinSpirvBytes = 5 * sizeof(uint32_t);
constexpr uint32_t kSpirvMagic = 0x07230203u;

inline std::vector<uint32_t> read(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return {};
  const std::streamoff bytes = f.tellg() - static_cast<std::streamoff>(sizeof(Header));
  if (bytes < static_cast<std::streamoff>(kMinSpirvBytes) || bytes > (1 << 20) || bytes % sizeof(uint32_t)) return {};
  Header header{};
  f.seekg(0);
  if (!f.read(reinterpret_cast<char*>(&header), sizeof(header)) || header.bytes != static_cast<uint64_t>(bytes))
    return {};
  std::vector<uint32_t> words(static_cast<size_t>(bytes) / sizeof(uint32_t));
  if (!f.read(reinterpret_cast<char*>(words.data()), bytes) || words[0] != kSpirvMagic ||
      hash_bytes(words.data(), static_cast<size_t>(bytes)) != header.checksum)
    return {};
  return words;
}

inline bool write(const std::filesystem::path& path, const std::vector<uint32_t>& words) {
  const size_t bytes = words.size() * sizeof(uint32_t);
  if (bytes < kMinSpirvBytes || words[0] != kSpirvMagic) return false;
  const Header header{bytes, hash_bytes(words.data(), bytes)};
  std::vector<uint8_t> entry(sizeof(header) + bytes);
  std::memcpy(entry.data(), &header, sizeof(header));
  std::memcpy(entry.data() + sizeof(header), words.data(), bytes);
  return cache_store::write_file_atomic(path.string(), entry.data(), entry.size());
}

} // namespace gx::spirv_cache
