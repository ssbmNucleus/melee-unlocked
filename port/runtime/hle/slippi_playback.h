// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slippi::playback {
// The replay's code list as Dolphin serves it (injections not tagged [affects-gameplay] in
// <sys_dir>/Slippi/InjectionLists removed): the Source engine's native playback reads which
// gameplay codes a replay carries from this.
struct KeptCode { uint32_t address; uint8_t type; std::vector<uint8_t> bytes; };
std::vector<KeptCode> gameplay_codes(const std::vector<uint8_t>& list, const std::string& sys_dir, size_t* dropped);
}  // namespace slippi::playback
