// Bounded Vulkan startup recipes. Each entry describes the exact GX pipeline to build.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "gx_texture.h"
#include "../../third_party/zstd/zstd.h"
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>

namespace gx::vk_recipes {

struct Recipe { uint64_t vs, ps, vs_spv, ps_spv; uint32_t state, pad; };
static_assert(sizeof(Recipe) == 40);
constexpr size_t kMax = 16384;
constexpr size_t kMaxSeedBytes = 4 * 1024 * 1024;
constexpr size_t kMaxDecodedSeedBytes = 24 * 1024 * 1024;
constexpr uint32_t kMagic = 0x564B5232u, kSeedMagic = 0x564B5331u, kPackedSeedMagic = 0x564B5332u;
struct Header { uint32_t magic, count; uint64_t identity, checksum; };
static_assert(sizeof(Header) == 24);

inline Header header(uint32_t magic, uint32_t count, uint64_t identity, const void* data, size_t bytes) {
  return {magic, count, identity, hash_bytes(data, bytes)};
}

inline std::vector<uint8_t> read_payload(const std::filesystem::path& path, Header& head,
                                         uint32_t magic, uint64_t identity, size_t limit,
                                         uint32_t packed_magic = 0) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) return {};
  const auto bytes = file.tellg() - static_cast<std::streamoff>(sizeof head);
  if (bytes <= 0 || static_cast<uint64_t>(bytes) > limit) return {};
  file.seekg(0);
  if (!file.read(reinterpret_cast<char*>(&head), sizeof head) ||
      (head.magic != magic && (!packed_magic || head.magic != packed_magic)) ||
      head.identity != identity || head.count > kMax) return {};
  std::vector<uint8_t> data(static_cast<size_t>(bytes));
  if (!file.read(reinterpret_cast<char*>(data.data()), bytes) || hash_bytes(data.data(), data.size()) != head.checksum) return {};
  return data;
}

inline std::vector<Recipe> read(const std::filesystem::path& path, uint64_t identity) {
  Header head{};
  const auto data = read_payload(path, head, kMagic, identity, kMax * sizeof(Recipe));
  if (data.empty() || data.size() != head.count * sizeof(Recipe)) return {};
  std::vector<Recipe> recipes(head.count);
  std::memcpy(recipes.data(), data.data(), data.size());
  return recipes;
}

// V1 releases could bundle recipes in the cache folder. Keep that separate from the versioned
// writable cache so an old writable cache cannot be mistaken for recipes from this build.
inline std::vector<Recipe> read_legacy_seed(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) return {};
  const auto bytes = file.tellg();
  file.seekg(0);
  uint32_t head[2]{};
  if (!file.read(reinterpret_cast<char*>(head), sizeof head) || head[0] != 0x564B5231u || head[1] > kMax ||
      bytes != static_cast<std::streamoff>(sizeof head + head[1] * sizeof(Recipe))) return {};
  std::vector<Recipe> recipes(head[1]);
  if (!recipes.empty() && !file.read(reinterpret_cast<char*>(recipes.data()), recipes.size() * sizeof(Recipe))) return {};
  return recipes;
}

struct Seed {
  std::vector<Recipe> recipes;
  std::unordered_map<uint64_t, std::vector<uint32_t>> shaders;
};

// The seed is a recipe array followed by length-prefixed SPIR-V modules. The whole file is
// validated before producing any driver inputs. Shader names include their stage in the hash.
inline Seed read_seed(const std::filesystem::path& path, uint64_t identity) {
  Header head{};
  auto data = read_payload(path, head, kSeedMagic, identity, kMaxSeedBytes, kPackedSeedMagic);
  if (data.empty() || !head.count) return {};
  if (head.magic == kPackedSeedMagic) {
    const auto size = ZSTD_getFrameContentSize(data.data(), data.size());
    if (size > kMaxDecodedSeedBytes || size < head.count * sizeof(Recipe)) return {};
    std::vector<uint8_t> decoded(static_cast<size_t>(size));
    if (ZSTD_findFrameCompressedSize(data.data(), data.size()) != data.size() ||
        ZSTD_decompress(decoded.data(), decoded.size(), data.data(), data.size()) != decoded.size()) return {};
    data = std::move(decoded);
  }
  if (data.size() < head.count * sizeof(Recipe)) return {};
  Seed seed;
  seed.recipes.resize(head.count);
  size_t at = seed.recipes.size() * sizeof(Recipe);
  std::memcpy(seed.recipes.data(), data.data(), at);
  while (at < data.size()) {
    uint64_t entry[2]{};  // hash, byte count
    if (data.size() - at < sizeof entry) return {};
    std::memcpy(entry, data.data() + at, sizeof entry);
    at += sizeof entry;
    if (entry[1] < 20 || entry[1] % 4 || entry[1] > data.size() - at) return {};
    auto [shader, added] = seed.shaders.try_emplace(entry[0], static_cast<size_t>(entry[1] / 4));
    if (!added) return {};
    std::memcpy(shader->second.data(), data.data() + at, static_cast<size_t>(entry[1]));
    if (shader->second[0] != 0x07230203u) return {};
    at += static_cast<size_t>(entry[1]);
  }
  for (const auto& r : seed.recipes)
    if (!seed.shaders.count(r.vs_spv) || !seed.shaders.count(r.ps_spv)) return {};
  return seed;
}

struct Key {
  uint64_t vs, ps; uint32_t state;
  bool operator==(const Key& o) const { return vs == o.vs && ps == o.ps && state == o.state; }
};
struct KeyHash { size_t operator()(const Key& k) const { return size_t(k.vs ^ (k.ps * 31) ^ (uint64_t(k.state) << 7)); } };

}  // namespace gx::vk_recipes
