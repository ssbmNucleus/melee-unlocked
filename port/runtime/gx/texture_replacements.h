// Decoded texture replacements shared by the renderer and cosmetic companions.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../abi/mu_texture_source.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace gx {
struct TextureRef;
struct TextureSnapshot;

namespace texture_replacements {

// One decoded replacement, ready to upload: RGBA8, level 0 first, mips tightly packed after it.
struct Replacement {
  uint32_t width = 0, height = 0, levels = 1;
  bool cosmetic = false;
  std::vector<uint8_t> pixels;
  std::vector<uint32_t> level_offset, level_width, level_height;
  uint64_t bytes() const { return pixels.size(); }
};

struct CosmeticCompanion {
  std::string kind;
  std::string target_path;
  std::string path;
};

// Installs the CSP/stock PNGs from the immutable cosmetic launch snapshot. These replacements are
// independent of the user's Dolphin texture-pack toggle and are removed by Restore Vanilla on the
// next launch. Unknown or ambiguous native identities are deliberately left vanilla.
void set_cosmetic_companions(std::vector<CosmeticCompanion> companions);
// The same while the game runs (a skin picked on the character select screen), from any thread: the
// set is kept until the renderer takes it. Does nothing when it equals the set in use.
void refresh_cosmetic_companions(std::vector<CosmeticCompanion> companions);
// Renderer, at the start of a frame: installs a waiting set and returns true, meaning the caller
// must drop the textures it already uploaded so they are rebuilt with the new pictures.
bool take_cosmetics_changed();

// Turns pack loading on or off. With `enabled` false this returns immediately and touches no files.
// Returns true when the state changed, meaning the caller must drop textures it already uploaded so
// they are rebuilt with (or without) their replacements.
bool configure(bool enabled);

// Background loading, so a replacement is never decoded on the render thread in the middle of a
// frame (a 100 ms freeze at match start when the stage's textures were not prefetched yet).
// has(): the pack has an enabled replacement under this name. ready(): it is decoded and waiting, so
// load() returns at once. request(): decode it on the loader thread; ready() turns true when done.
bool has(const std::string& base);
bool ready(const std::string& base);
void request(const std::string& base);
bool enabled();
// True when the launch snapshot contains at least one CSP or stock override. Backends use this to
// enter the replacement path even when the optional general-purpose texture-pack toggle is off.
bool cosmetics_enabled();

// Dolphin's base name for a texture, from HiresTextures.cpp GenBaseName:
//   tex1_<w>x<h>[_m]_<tex_hash>[_<tlut_hash>]_<format>
std::string base_name(const TextureRef& t, const TextureSnapshot& s);

// The replacement for `base`, or nullptr when the pack has none, the file is unreadable, or it
// would cost more than `budget_bytes` of texture memory. A decoded replacement stays decoded (within
// the cache budget): a texture the renderer drops and builds again gets it at once.
std::shared_ptr<const Replacement> load(const std::string& base, uint64_t budget_bytes);

// Bind once at startup, before loading settings or starting any renderer. The table and the
// provider's state live until process exit. An unbound source has no folders or replacements.
void bind_source(const TextureSource* source);
void refresh_source();
void open_source_folder();
std::vector<std::string> installed_names();

// Store disabled source names even when the optional source is absent.
std::vector<std::string> disabled_sources();
void set_disabled_sources(std::vector<std::string> names);

// Prefetch: decode every replacement up front instead of on the first draw that needs it, which is
// what Dolphin's "Prefetch Custom Textures" does. Without it a big pack pays for each texture the
// first time it appears, which is a stutter spread through the first minutes of play; with it the
// wait happens once, before the game starts, and the window title says so while it runs.
void prefetch_begin();
bool prefetching();
// Decoded so far and the total to decode, for the progress the title bar shows.
void prefetch_progress(uint64_t* done, uint64_t* total);

// Counters behind the "installed a pack and nothing changed" report.
void note_lookup(bool matched);
void report();


}  // namespace texture_replacements
}  // namespace gx
