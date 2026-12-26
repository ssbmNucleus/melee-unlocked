// Video controls that open folders, perform actions, or report running state.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_options.h"
#include "pc_settings_internal.h"
#include "settings_runtime.h"
#include "settings_interface.h"
#include <cstdlib>

namespace gx {
bool settings_video_action(const std::string& id, const char* label, SettingsPageContext&) {
  if (id == "vram_usage") {
    float used = 0, total = 0;
    if (vram_usage(&used, &total)) settings_hint("Video memory in use: %.1f / %.1f GB", used, total);
  } else if (id == "open_video_backgrounds") {
    if (ImGui::Button(label)) border_art::open_video_folder();
    settings_help("Add css.mp4 here, then enter character select.");
  } else if (id == "open_borders_folder") {
    if (ImGui::Button(label)) border_art::open_border_folder();
    settings_help("Add a picture or looping video to use in the bars beside the game.");
#if MU_TEXTURE_PACKS
  } else if (id == "open_texture_packs") {
    if (ImGui::Button("Open TexturePacks folder")) texture_replacements::open_source_folder();
    settings_help("Drop a folder of replacement PNGs here for the HUD, menus, or stages.");
  } else if (id == "texture_prefetch_progress") {
    if (texture_replacements::prefetching()) {
      uint64_t done = 0, total = 0;
      texture_replacements::prefetch_progress(&done, &total);
      ImGui::Text("Loading textures %llu / %llu", (unsigned long long)done, (unsigned long long)total);
    }
#endif
  } else if (id == "lag_test_status") {
    if (std::getenv("MELEE_LAG_TEST"))
      settings_hint("This launch is running the lag test. Restart the game to play normally.");
  } else return false;
  return true;
}
}  // namespace gx
