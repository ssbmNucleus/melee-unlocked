/* Display-only extracts from menu archives. SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace host::menu_mods {

enum class PartKind : uint8_t { Doors = 1, Icons, Background, StageBackground, MainMenu };

struct Part {
  PartKind kind;
  std::vector<uint8_t> bytes;
};

const char* part_name(PartKind kind);
const char* part_key(PartKind kind);
const char* part_target(PartKind kind);
PartKind part_kind(const std::string& key);
std::vector<Part> extract_parts(const std::string& target, std::vector<uint8_t> source,
                                const std::vector<uint8_t>& retail, std::string* error);
bool apply_part(const Part& part, std::vector<uint8_t>* archive, std::string* error = nullptr);

}  // namespace host::menu_mods
