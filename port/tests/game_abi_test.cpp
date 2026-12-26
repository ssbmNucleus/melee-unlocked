// SPDX-License-Identifier: GPL-2.0-or-later
#include "mu_game_abi_check.h"
#include <cstdio>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {
const char* correct_hash() { return MU_ABI_HASH; }
int32_t test_entry(const MuHostApi*, MuGameApi*) { return 0; }
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
#ifdef _WIN32
    auto library = LoadLibraryA(argv[1]);
    auto symbol = [&](const char* name) { return GetProcAddress(library, name); };
#else
    auto library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    auto symbol = [&](const char* name) { return dlsym(library, name); };
#endif
    if (!library || !symbol("mu_game_abi_hash") || !symbol("mu_game_entry")) {
        std::fputs("The wrong-hash fixture did not load.\n", stderr);
        return 1;
    }
    using Symbol = decltype(symbol("mu_game_entry"));
    bool reached_entry = false;
    const auto rejected = mu_compatible_game_entry([&](const char* name) {
        if (std::strcmp(name, "mu_game_entry") == 0) reached_entry = true;
        return symbol(name);
    });
    if (rejected || reached_entry) {
        std::fputs("An incompatible ABI reached the game entry point.\n", stderr);
        return 1;
    }
    const auto missing = mu_compatible_game_entry([](const char*) -> Symbol { return nullptr; });
    const auto accepted = mu_compatible_game_entry([](const char* name) -> Symbol {
        if (std::strcmp(name, "mu_game_abi_hash") == 0) return reinterpret_cast<Symbol>(correct_hash);
        if (std::strcmp(name, "mu_game_entry") == 0) return reinterpret_cast<Symbol>(test_entry);
        return nullptr;
    });
#ifdef _WIN32
    FreeLibrary(library);
#else
    dlclose(library);
#endif
    return missing || accepted != test_entry;
}
