// Custom actions in the registry. Ordinary controls are drawn directly from their metadata.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "pc_settings_internal.h"

namespace gx {
void settings_draw_action(const std::string& id, const char* label, SettingsPageContext& page) {
  if (settings_video_action(id, label, page) || settings_audio_action(id, label, page) ||
      settings_game_action(id, label, page) || settings_overlay_action(id, label, page)) return;
  if (id == "controller_devices") {
    settings_page_controls(page);
  } else if (id == "add_gecko_code") {
    ImGui::BeginDisabled(host::gameplay::vanilla_only());
    page.changed |= gecko_add_code_button(page.state);
    ImGui::EndDisabled();
  }
}
}  // namespace gx
