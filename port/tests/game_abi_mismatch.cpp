// SPDX-License-Identifier: GPL-2.0-or-later
#include "mu_host.h"
#ifdef _WIN32
#define MU_FIXTURE_EXPORT __declspec(dllexport)
#else
#define MU_FIXTURE_EXPORT __attribute__((visibility("default")))
#endif

extern "C" MU_FIXTURE_EXPORT const char* mu_game_abi_hash() {
    return "e0b3d05ae01bcfd5ae87b6cf11e8bb845970028e01010f18d7b4d72c849e0e00";
}

extern "C" MU_FIXTURE_EXPORT int32_t mu_game_entry(const MuHostApi*, MuGameApi*) {
    return 42;
}
