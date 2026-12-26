// Flag metadata is available before CRT initialization. See cli_options.inc.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace host::cli {

enum class ArgKind : uint8_t { Flag, Value, ValueBeforeSettings, OptionalValue };
enum class Availability : uint8_t { All, Win32, TexturePacks, Squad };

enum Trait : uint32_t {
  kNone              = 0,
  kTestOnly          = 1u << 0,  // hidden from --help and refused in NUCLEUS_PUBLIC_BUILD
  kNoDialogs         = 1u << 1,  // early_start.cpp means_no_dialogs()
  kPath              = 1u << 2,  // filesystem path checked by prepare_agent_launch()
  kPrewarmAccepts    = 1u << 3,  // accepted by --prewarm-only (either applied or ignored)
  kPluginCli         = 1u << 4,  // triggers plugin_gate::cli_requested()
  kPluginCliReads    = 1u << 5,  // read by plugin_gate::parse()
  kSettingsInterface = 1u << 6,  // accepted by settings_interface::run()
  kConflictsVanilla  = 1u << 7,  // refused when --vanilla-only is active
  kMacPath           = 1u << 8,  // resolved before the bundle launcher changes directory
};

struct FlagSpec {
  const char* name;
  ArgKind argument;
  uint32_t traits = kNone;
  Availability availability = Availability::All;
};

inline constexpr FlagSpec kFlags[] = {
#define MU_CLI(availability, name, kind, traits, ...) {name, ArgKind::kind, traits, Availability::availability},
#include "cli_options.inc"
#undef MU_CLI
};

constexpr const FlagSpec* find(std::string_view name) {
  for (const auto& flag : kFlags)
    if (name == flag.name) return &flag;
  return nullptr;
}

constexpr bool has_trait(const FlagSpec& spec, uint32_t trait) {
  return (spec.traits & trait) != 0;
}

constexpr bool has_trait(std::string_view name, uint32_t trait) {
  const FlagSpec* spec = find(name);
  return spec != nullptr && has_trait(*spec, trait);
}

// Pre-CRT safe (plain strcmp over constexpr POD table, no C++ runtime init).
inline bool has_trait_cstr(const char* name, uint32_t trait) {
  if (!name) return false;
  for (const auto& flag : kFlags)
    if (has_trait(flag, trait) && std::strcmp(name, flag.name) == 0) return true;
  return false;
}

constexpr bool takes_value(ArgKind kind) {
  return kind == ArgKind::Value || kind == ArgKind::ValueBeforeSettings;
}

constexpr bool takes_value(std::string_view name) {
  if (const FlagSpec* spec = find(name)) return takes_value(spec->argument);
  return name.size() >= 6 && name.substr(0, 6) == "--p2p-";
}

constexpr bool is_path(std::string_view name) {
  return has_trait(name, kPath);
}

}  // namespace host::cli
