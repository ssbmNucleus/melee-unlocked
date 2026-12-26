// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "mu_content_service.h"

#include <filesystem>
#include <optional>
#include <string>

namespace host::music_packs {
inline constexpr const char* kDirectory = "MusicPacks";
using DataDirectory = std::optional<std::filesystem::path> (*)(bool allow_relative);

// Compose on the main thread, before settings actions or playback.
void configure(const MuContentServices* files, DataDirectory data_directory);
// On the boot thread, after the filesystem overlays have been mounted.
void mount();
bool resolve_track(uint32_t offset, std::filesystem::path* file);
bool resolve_path(const std::string& disc_path, std::filesystem::path* file);
void note_stage_songs(int main_song, int alternate_song);
void open_folder();
}  // namespace host::music_packs
