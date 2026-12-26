// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace host {

// ---- disc ----
struct DiscFile { uint32_t offset, size; };
bool disc_open(const std::string& path);
void disc_prefetch_wait();  // finish background file-cache warming before starting simulation/audio
bool disc_read(uint32_t offset, void* dst, uint32_t size);
// Bytes of the disc's main.dol by console address (data the game keeps in its executable, such as
// the text font). False when the address is not in the DOL's sections.
bool dol_data_read(uint32_t address, void* dst, uint32_t size);
// File-relative read used by DVDFileInfo calls. Cosmetic replacements are resolved by the file's
// original FST start plus this relative offset; absolute disc reads always use disc_read above.
bool disc_read_file(uint32_t vanilla_file_start, uint32_t file_offset, void* dst, uint32_t size);
uint32_t disc_fst_offset();
uint32_t disc_fst_size();
uint32_t disc_fst_max_size();
enum class DiscFileResult { Found, Missing, ReadFailed };
DiscFileResult disc_find_file(const std::string& name, uint32_t* offset, uint32_t* size);
// Visits the normalized file paths and offsets in the loaded disc's FST.
bool disc_visit_paths(int32_t (*visit)(void*, const char*, uint32_t), void* user);

constexpr uint32_t kVanillaDolSize = 0x4385E0u;
bool vanilla_dol_image(const std::vector<uint8_t>& image);
bool disc_has_vanilla_dol();     // the disc's main.dol is retail NTSC 1.02 (modded discs are not)

extern std::atomic<uint64_t> g_disc_reads, g_disc_bytes;

}  // namespace host
