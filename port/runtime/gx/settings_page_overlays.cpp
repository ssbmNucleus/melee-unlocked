// Placement of the controller overlay.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "pc_settings_internal.h"

namespace gx {
bool settings_overlay_action(const std::string& id, const char* label, SettingsPageContext& page) {
  if (id != "position_controller_overlay") return false;
  ImGui::BeginDisabled(!page.options.input_overlay);
  if (ImGui::Button(label)) page.state.place_overlay = true;
  settings_help(page.options.input_overlay ? "Drag the controller displays and their edges to set placement and size in the game."
                                          : "Turn on the controller overlay first.");
  ImGui::EndDisabled();
  return true;
}
}  // namespace gx
