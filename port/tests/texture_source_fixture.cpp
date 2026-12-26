// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_core.h"
#include "texture_snapshot.h"
#include "texture_replacements.h"
#if MU_TEXTURE_PACKS
#include "../mods/texture_packs.h"
#endif

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <stdexcept>

namespace host {
void log(const char* format, ...) {
  va_list args;
  va_start(args, format);
  std::vprintf(format, args);
  va_end(args);
  std::puts("");
}
}

static void check(bool result, const char* message) {
  if (!result) throw std::runtime_error(message);
}

static int test_texture_source() {
  namespace textures = gx::texture_replacements;
#if MU_TEXTURE_PACKS
  static const auto source = host::texture_packs::source(host::log);
  textures::bind_source(&source);
#endif
  gx::TextureRef sample{};
  sample.width = sample.height = 4;
  sample.format = 6;
  gx::TextureSnapshot pixels;
  pixels.image.resize(64);
  std::fill_n(pixels.image.begin(), 32, 255);
  const auto identity = textures::base_name(sample, pixels);
  check(identity == "tex1_4x4_bc5f813b4fab17b8_6", "Dolphin identity changed");
#if MU_TEXTURE_PACKS
  check(textures::installed_names() == std::vector<std::string>{"A test pack"},
        "installed texture folder is reported while replacements are off");
  check(!textures::has(identity), "replacement is off by default");
  check(textures::configure(true), "enabling replacements invalidates uploaded textures");
  check(textures::has(identity), "matching pack file is indexed");
  check(!textures::load(identity, 3), "a full pack texture must fit the upload budget");
  auto image = textures::load(identity, 8);
  const std::vector<uint8_t> expected{0, 0, 255, 255, 255, 0, 0, 255};
  check(image && image->width == 1 && image->height == 1 && image->levels == 2 &&
        image->pixels == expected && image->level_offset == std::vector<uint32_t>{0, 4},
        "the local folder wins and its mip follows the base level");
  std::printf("texture %s %ux%u levels %u RGBA", identity.c_str(), image->width, image->height, image->levels);
  for (auto byte : image->pixels) std::printf(" %u", unsigned(byte));
  std::puts("");
  textures::set_disabled_sources({"A test pack"});
  check(!textures::has(identity) && !textures::load(identity, ~0ull),
        "disabling the pack also suppresses a decoded replacement");
  textures::set_disabled_sources({});
  check(textures::ready(identity) && textures::load(identity, ~0ull) == image,
        "enabling the pack reuses the decoded replacement");
#else
  check(textures::installed_names().empty(), "the build does not discover installed packs");
  check(!textures::configure(true) && !textures::enabled(),
        "saved replacement and dump settings cannot activate an absent source");
  check(!textures::has(identity) && !textures::load(identity, ~0ull),
        "the installed pack cannot provide a replacement");
#endif
  const std::string companion = "tex1_108x20_c68e0bb8472069de_14";
  textures::set_cosmetic_companions({{"pause_text", "GmPause.usd", "companion.png"}});
  auto badge = textures::load(companion, 0);
  check(badge && badge->pixels == std::vector<uint8_t>{255, 0, 0, 255},
        "cosmetic companion wins over the pack file and ignores the pack budget");
  std::printf("companion %u %u %u %u\n", badge->pixels[0], badge->pixels[1], badge->pixels[2], badge->pixels[3]);
  textures::set_cosmetic_companions({});
#if MU_TEXTURE_PACKS
  auto regular = textures::load(companion, ~0ull);
  check(regular && regular->pixels == std::vector<uint8_t>{0, 0, 255, 255},
        "removing the companion restores the pack texture");
  check(textures::configure(false) && !textures::has(identity),
        "turning replacements off restores the game texture");
  check(image->pixels == expected, "decoded bytes remain valid after invalidation");
#else
  check(!textures::has(companion), "removing the companion restores the game texture");
#endif
  return 0;
}

int main() {
  try { return test_texture_source(); }
  catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
