// Optional file source for renderer texture replacements. SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gx {

// Dolphin PNG filename classification shared by both texture sources.
enum class DolphinTextureKind { Image, Dds, Legacy, Material, Other };
struct DolphinTextureName {
  DolphinTextureKind kind;
  std::string base{};
  unsigned level = 0;
};
DolphinTextureName parse_dolphin_texture_name(std::string stem, std::string extension);

enum class TextureFiles { Missing, Disabled, MissingBase, Ready };

struct TextureSourceStats {
  uint64_t lookups, matched, decoded, failed, mips_ignored;
};

struct TextureSource {
  // Catalog work runs on the host/render owner. Lookup also runs on decoder workers.
  void (*refresh)();
  void (*activate)();
  std::vector<std::string> (*names)();
  void (*set_disabled)(const std::vector<std::string>&);
  // A null output probes availability. A successful lookup copies the mip paths for the job.
  TextureFiles (*lookup)(const std::string&, std::vector<std::string>*);
  std::vector<std::string> (*keys)();
  void (*open_folder)();
  void (*report)(const TextureSourceStats&);
};

}  // namespace gx
