// The room outlives each Direct connection. All operations run on the emulation thread.
#pragma once
#include "slippi_net.h"

namespace slippi::rotation {
bool enabled();
bool hosted();
bool active();
bool synchronized(unsigned round);
void shutdown();
bool keep(const std::string& lineup);
bool take(Matchmaking::MatchSearchSettings& search);
void close();
void command(const uint8_t* request, std::vector<uint8_t>& reply, bool released);
Matchmaking::RotationPair pair();
}  // namespace slippi::rotation
