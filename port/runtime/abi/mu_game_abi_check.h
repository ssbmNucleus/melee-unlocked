// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "mu_host.h"
#include "mu_abi_hash.h"
#include <cstring>

constexpr char kMuGameAbiReinstall[] =
    "Close the game, then extract the whole release zip over the folder again";

template <typename FindSymbol>
MuGameEntry mu_compatible_game_entry(FindSymbol find_symbol) {
  using ReadHash = const char* (*)();
  const auto read_hash = reinterpret_cast<ReadHash>(find_symbol("mu_game_abi_hash"));
  const char* fingerprint = read_hash ? read_hash() : nullptr;
  if (!fingerprint || std::strcmp(fingerprint, MU_ABI_HASH) != 0) return nullptr;
  return reinterpret_cast<MuGameEntry>(find_symbol("mu_game_entry"));
}
