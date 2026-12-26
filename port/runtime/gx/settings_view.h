// Presentation of the full settings registry in the standalone window.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "settings_interface.h"
#include <vector>

namespace gx::settings_view {
struct Placement {
  const nlohmann::ordered_json* entry;
  bool action, basic;
  std::string tab, group;
  int order;
  const char* codes_path;

  bool shown(bool advanced) const { return !codes_path && (advanced || basic); }
  bool matches(const std::string& query) const;
};

// The description owns the entries referenced by these rows.
std::vector<Placement> placements(const nlohmann::ordered_json& description);
bool load_advanced(const std::string& settings_path);
bool save_advanced(const std::string& settings_path, bool advanced);
}  // namespace gx::settings_view
