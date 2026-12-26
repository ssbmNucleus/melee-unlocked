// Practice CPU settings, presets, and progress reported by the game.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../abi/mu_practice_cpu.h"

#include <cstdint>
#include <string>

namespace practice_cpu {
MuPcConfig config();                       // a copy of the current settings
void set_config(const MuPcConfig& c);
// Settings file form: one hex string of the whole struct (version first). False when it does not fit.
std::string to_text(const MuPcConfig& c);
bool from_text(const std::string& text, MuPcConfig& c);
// What the CPU is doing, for the Practice page.
struct Status { bool driving = false; int plan = 0; uint32_t frame = 0; int kind = -1; };
Status status();
void note_status(bool driving, int plan, uint32_t frame, int kind = -1);
// The player's own setups (Presets page): three slots saved with the settings.
constexpr int kSlots = 3;
bool slot(int index, MuPcConfig& out);
void set_slot(int index, const MuPcConfig& c);
void clear_slots();   // a settings file without the slot lines
// The special moves' names for a character (FighterKind), for the attack rows; nullptr if unknown.
const char* special_name(int kind, int which);   // which: 0 neutral, 1 side, 2 up, 3 down
}  // namespace practice_cpu
