// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slippi {

// Read Sys/GameFiles/GALE01/<name> or apply its .diff to the retail disc copy.
std::vector<uint8_t> system_game_file(const std::string& name);

// Latch render-thread widescreen requests on the simulation thread at retrace.
void request_widescreen(float aspect);
float widescreen_aspect();
void poll_options();
void shutdown();

}  // namespace slippi
