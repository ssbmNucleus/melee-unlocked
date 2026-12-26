// Gameplay codes carried by a Slippi replay.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "slippi_playback.h"
#include "host_log.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unordered_map>

namespace slippi::playback {
namespace {

// Dolphin's denylist: injections that do not affect gameplay (from the Sys/Slippi/InjectionLists
// files, later-numbered files winning) plus a fixed backward-compatibility set.
std::unordered_map<uint32_t, bool> build_denylist_in(const std::string& sys_dir) {
  std::unordered_map<uint32_t, bool> deny = {
      {0x802fef88, true}, {0x8006c5d8, true}, {0x8016d30c, true}, {0x8016e9b4, true},
      {0x802f6690, true}, {0x802F71E0, true}, {0x80071960, true}, {0x800CC818, true}, {0x8008A478, true},
  };
  std::filesystem::path dir = std::filesystem::path(sys_dir) / "Slippi" / "InjectionLists";
  std::vector<std::pair<int, std::filesystem::path>> files;
  std::error_code ec;
  for (auto& e : std::filesystem::directory_iterator(dir, ec)) {
    if (!e.is_regular_file()) continue;
    std::string stem = e.path().stem().string();
    size_t us = stem.find_last_of('_');
    int num = 0;
    if (us != std::string::npos) num = std::atoi(stem.substr(us + 1).c_str());
    files.push_back({num, e.path()});
  }
  std::stable_sort(files.begin(), files.end(), [](auto& a, auto& b) { return a.first < b.first; });
  for (auto& [num, path] : files) {
    std::ifstream f(path);
    std::string contents((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto res = nlohmann::json::parse(contents, nullptr, false);
    if (res.is_discarded() || !res.is_object() || !res.count("Details") || !res["Details"].is_array()) { host::log("playback: injection list %s malformed", path.string().c_str()); continue; }
    for (auto& inj : res["Details"]) {
      if (!inj.is_object()) continue;
      std::string tags = inj.count("Tags") && inj["Tags"].is_string() ? inj["Tags"].get<std::string>() : "";
      std::string addr = inj.count("InjectionAddress") && inj["InjectionAddress"].is_string() ? inj["InjectionAddress"].get<std::string>() : "";
      if (addr.empty()) continue;
      deny[(uint32_t)std::strtoul(addr.c_str(), nullptr, 16)] = tags.find("[affects-gameplay]") == std::string::npos;
    }
  }
  deny[0x8038add0] = true;   // Online/Core/PreventFileAlarms/PreventMusicAlarm.asm (rollback display off)
  deny[0x80023FFC] = true;   // Online/Core/PreventFileAlarms/MuteMusic.asm
  // Older Melee Unlocked recordings exposed these PC-only, host-gated hooks in their Gecko list.
  // The playback executable already has its own gated translations; accepting the recorded C2s as
  // ordinary replay codes would make them unconditional. New recordings terminate before them.
  deny[0x802F9A3C] = true;   // Port: PAL Stock Icons
  deny[0x802F84C8] = true;   // Port: PAL Stock Icons, hide lost stocks
  deny[0x8002A104] = true;   // Port: No Screen Shake
  return deny;
}

}  // namespace

std::vector<KeptCode> gameplay_codes(const std::vector<uint8_t>& source, const std::string& sys_dir, size_t* dropped) {
  std::vector<KeptCode> kept;
  auto denylist = build_denylist_in(sys_dir);
  size_t idx = 0, n_dropped = 0;
  while (idx + 8 <= source.size()) {
    uint8_t type = source[idx] & 0xFE;
    uint32_t address = ((uint32_t)source[idx] << 24 | (uint32_t)source[idx + 1] << 16 | (uint32_t)source[idx + 2] << 8 | source[idx + 3]);
    address = (address & 0x01FFFFFF) | 0x80000000;
    size_t len = 8;
    uint32_t word = (uint32_t)source[idx + 4] << 24 | (uint32_t)source[idx + 5] << 16 | (uint32_t)source[idx + 6] << 8 | source[idx + 7];
    if (type == 0xC0 || type == 0xC2) len = 8 + (size_t)word * 8;
    else if (type == 0x08) len = 16;
    else if (type == 0x06) len = 8 + ((word + 7) & ~7u);
    if (idx + len > source.size()) break;
    auto it = denylist.find(address);
    if (it != denylist.end() && it->second) { ++n_dropped; idx += len; continue; }
    kept.push_back({address, type, std::vector<uint8_t>(source.begin() + idx, source.begin() + idx + len)});
    idx += len;
  }
  if (dropped) *dropped = n_dropped;
  return kept;
}

}  // namespace slippi::playback
