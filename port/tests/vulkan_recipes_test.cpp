// Exercise the same bounded reader used before Vulkan sees a cached shader or pipeline.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "vulkan_recipes.h"
#include <cstdio>
#include <random>
#include <string>

namespace fs = std::filesystem;
using namespace gx::vk_recipes;

static int failures = 0;
static void check(bool ok, const char* what) {
  if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

static void save(const fs::path& path, const std::vector<uint8_t>& bytes, size_t size) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(reinterpret_cast<const char*>(bytes.data()), size);
}

template<class T> static void append(std::vector<uint8_t>& bytes, const T& data) {
  const auto* p = reinterpret_cast<const uint8_t*>(&data);
  bytes.insert(bytes.end(), p, p + sizeof data);
}

template<class Read> static void fuzz(const fs::path& path, const std::vector<uint8_t>& valid, Read rejected) {
  for (size_t size = 0; size < valid.size(); ++size) {
    save(path, valid, size);
    check(rejected(), "every truncated prefix rejected");
  }
  for (size_t byte = 0; byte < valid.size(); ++byte) {
    auto corrupt = valid;
    corrupt[byte] ^= 0x81;
    save(path, corrupt, corrupt.size());
    check(rejected(), "every corrupt byte rejected");
  }
  std::mt19937 random(249);
  for (int round = 0; round < 1024; ++round) {
    auto corrupt = valid;
    for (unsigned n = 1 + random() % 8; n; --n) corrupt[random() % corrupt.size()] ^= 1u << (random() % 8);
    if (corrupt == valid) corrupt.back() ^= 1;
    save(path, corrupt, corrupt.size());
    check(rejected(), "random corruption rejected");
  }
}

int main() {
  const auto dir = fs::temp_directory_path() / ("mu-vk-recipes-" + std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  const auto path = dir / "recipes.bin";
  constexpr uint64_t identity = 42;
  const Recipe recipe{1, 2, 11, 12, 0x80000u, 0};
  std::vector<uint8_t> bytes;
  append(bytes, header(kMagic, 1, identity, &recipe, sizeof recipe));
  append(bytes, recipe);
  save(path, bytes, bytes.size());
  const auto own = read(path, identity);
  check(own.size() == 1 && !std::memcmp(own.data(), &recipe, sizeof recipe), "exact pipeline survives the cache");
  check(read(path, identity + 1).empty(), "another game/cache identity is cold");
  fuzz(path, bytes, [&] { return read(path, identity).empty(); });
  save(path, bytes, bytes.size());
  std::error_code ec;
  fs::resize_file(path, sizeof(Header) + kMax * sizeof(Recipe) + 1, ec);
  check(!ec && read(path, identity).empty(), "oversized file rejected");

  std::vector<uint8_t> data;
  append(data, recipe);
  const uint32_t code[] = {0x07230203u, 0x00010600u, 1, 1, 0};
  for (uint64_t id : {recipe.vs_spv, recipe.ps_spv}) {
    const uint64_t entry[] = {id, sizeof code};
    append(data, entry);
    append(data, code);
  }
  bytes.clear();
  append(bytes, header(kSeedMagic, 1, identity, data.data(), data.size()));
  bytes.insert(bytes.end(), data.begin(), data.end());
  save(path, bytes, bytes.size());
  const auto seed = read_seed(path, identity);
  check(seed.recipes.size() == 1 && seed.shaders.size() == 2, "seed resolves both shader modules");
  fuzz(path, bytes, [&] { return read_seed(path, identity).recipes.empty(); });
  std::vector<uint8_t> packed(ZSTD_compressBound(data.size()));
  const size_t packed_size = ZSTD_compress(packed.data(), packed.size(), data.data(), data.size(), 10);
  if (ZSTD_isError(packed_size)) return 1;
  packed.resize(packed_size);
  bytes.clear();
  append(bytes, header(kPackedSeedMagic, 1, identity, packed.data(), packed.size()));
  bytes.insert(bytes.end(), packed.begin(), packed.end());
  save(path, bytes, bytes.size());
  check(read_seed(path, identity).shaders == seed.shaders, "packed seed resolves the same modules");
  fuzz(path, bytes, [&] { return read_seed(path, identity).recipes.empty(); });
  packed.push_back(0);
  bytes.clear();
  append(bytes, header(kPackedSeedMagic, 1, identity, packed.data(), packed.size()));
  bytes.insert(bytes.end(), packed.begin(), packed.end());
  save(path, bytes, bytes.size());
  check(read_seed(path, identity).recipes.empty(), "packed seed rejects checksummed trailing bytes");
  data[sizeof recipe + 8] = 0xff;
  bytes.clear();
  append(bytes, header(kSeedMagic, 1, identity, data.data(), data.size()));
  bytes.insert(bytes.end(), data.begin(), data.end());
  save(path, bytes, bytes.size());
  check(read_seed(path, identity).recipes.empty(), "even a checksummed shader cannot overrun the seed");
  fs::remove_all(dir);
  if (!failures) std::puts("Vulkan recipes: valid entries, size and identity checks, truncation and 3072 randomized corruptions passed");
  return failures != 0;
}
