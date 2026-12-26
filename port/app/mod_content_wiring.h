// Optional content modules composed with the game host.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <string>
#include <vector>

void configure_mod_content(const std::string& settings_path);
bool mod_css_background_active();
void configure_mod_audio();
void configure_optional_texture_source();
void mount_mod_audio();
std::vector<const char*> mod_data_directories();
