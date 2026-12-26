// SPDX-License-Identifier: GPL-2.0-or-later
#include "test_env.h"
#include "practice_cpu.h"

#include "host_events.h"

#include <string>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

// Shared defaults and presets. The game updates the CPU each frame.
#include "../abi/mu_practice_cpu_impl.inl"

namespace practice_cpu {
namespace {
std::mutex g_mutex;
MuPcConfig g_config = [] {
  MuPcConfig c;
  mu_pc_defaults(&c);
  return c;
}();
// Read test overrides on first use. A saved setting takes precedence.
bool g_test_env_done = false;
void apply_test_env_locked() {
  if (g_test_env_done) return;
  g_test_env_done = true;
  // MELEE_TEST_PRACTICE_CPU=<preset> (tests only): on, with that preset, without a settings file.
  if (const char* v = host::test_env::getenv("MELEE_TEST_PRACTICE_CPU")) {
    mu_pc_preset(std::atoi(v), &g_config);
    g_config.enabled = 1;
  }
  // MELEE_TEST_PRACTICE_TOOLS=<MU_PC_TOOL_* bits, hex> (tests only): the Training tools, as the
  // Practice page's Tools rows set them.
  if (const char* v = host::test_env::getenv("MELEE_TEST_PRACTICE_TOOLS")) g_config.tools = (uint8_t)std::strtoul(v, nullptr, 16);
}
std::atomic<bool> g_driving{false};
std::atomic<int> g_plan{0};
std::atomic<uint32_t> g_status_frame{0};
}  // namespace

MuPcConfig config() { std::lock_guard<std::mutex> lk(g_mutex); apply_test_env_locked(); return g_config; }
void set_config(const MuPcConfig& c) {
  std::lock_guard<std::mutex> lk(g_mutex);
  g_test_env_done = true;
  if (std::memcmp(&g_config, &c, sizeof c) == 0) return;
  g_config = c;
  g_config.version = (uint8_t)MU_PC_CONFIG_VERSION;
}

std::string to_text(const MuPcConfig& c) {
  static const char* hex = "0123456789abcdef";
  const auto* p = reinterpret_cast<const uint8_t*>(&c);
  std::string s;
  s.reserve(sizeof c * 2);
  for (size_t i = 0; i < sizeof c; ++i) { s += hex[p[i] >> 4]; s += hex[p[i] & 15]; }
  return s;
}
bool from_text(const std::string& text, MuPcConfig& c) {
  // This version's settings, or a version 1 setting (its fields first, the newer ones at their defaults).
  if (text.empty() || text.size() % 2 || text.size() > sizeof(MuPcConfig) * 2) return false;
  uint8_t bytes[sizeof(MuPcConfig)];
  const size_t n = text.size() / 2;
  for (size_t i = 0; i < n; ++i) {
    auto nib = [](char h) -> int { return h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : -1; };
    const int hi = nib(text[i * 2]), lo = nib(text[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    bytes[i] = (uint8_t)(hi << 4 | lo);
  }
  MuPcConfig out;
  if (!mu_pc_load(bytes, (unsigned)n, &out)) return false;
  c = out;
  return true;
}

namespace {
std::atomic<int> g_kind{-1};
MuPcConfig g_slots[kSlots];
bool g_slot_valid[kSlots] = {};
}  // namespace

Status status() {
  Status s;
  // No time limit: the Practice panel pauses the match, and it should still say what the CPU was
  // doing. The game reports "not driving" itself whenever it stops.
  s.driving = g_driving.load();
  s.plan = g_plan.load();
  s.frame = g_status_frame.load();
  s.kind = g_kind.load();
  return s;
}
void note_status(bool driving, int plan, uint32_t frame, int kind) {
  g_driving = driving;
  if (plan != 0) g_plan = plan;   // between two actions it shows the last one, never "none"
  g_status_frame = host::retrace_count();
  if (kind >= 0) g_kind = kind;
  (void)frame;
}

bool slot(int index, MuPcConfig& out) {
  std::lock_guard<std::mutex> lk(g_mutex);
  if (index < 0 || index >= kSlots || !g_slot_valid[index]) return false;
  out = g_slots[index];
  return true;
}
void set_slot(int index, const MuPcConfig& c) {
  std::lock_guard<std::mutex> lk(g_mutex);
  if (index < 0 || index >= kSlots) return;
  g_slots[index] = c;
  g_slot_valid[index] = true;
}
void clear_slots() {
  std::lock_guard<std::mutex> lk(g_mutex);
  for (bool& valid : g_slot_valid) valid = false;
}

const char* special_name(int kind, int which) {
  // Neutral, side, up and down special per character (FighterKind order).
  static const char* const names[27][4] = {
      {"Fireball", "Cape", "Super Jump Punch", "Mario Tornado"},
      {"Blaster", "Fox Illusion", "Fire Fox", "Reflector (shine)"},
      {"Falcon Punch", "Raptor Boost", "Falcon Dive", "Falcon Kick"},
      {"Giant Punch", "Headbutt", "Spinning Kong", "Hand Slap"},
      {"Inhale", "Hammer", "Final Cutter", "Stone"},
      {"Fire Breath", "Koopa Klaw", "Whirling Fortress", "Bowser Bomb"},
      {"Bow", "Boomerang", "Spin Attack", "Bomb"},
      {"Needle Storm", "Chain", "Vanish", "Transform"},
      {"PK Flash", "PK Fire", "PK Thunder", "PSI Magnet"},
      {"Toad", "Peach Bomber", "Parasol", "Vegetable"},
      {"Ice Shot", "Squall Hammer", "Belay", "Blizzard"},
      {"Ice Shot", "Squall Hammer", "Belay", "Blizzard"},
      {"Thunder Jolt", "Skull Bash", "Quick Attack", "Thunder"},
      {"Charge Shot", "Missile", "Screw Attack", "Bomb"},
      {"Egg Lay", "Egg Roll", "Egg Throw", "Yoshi Bomb"},
      {"Rollout", "Pound", "Sing", "Rest"},
      {"Shadow Ball", "Confusion", "Teleport", "Disable"},
      {"Fireball", "Green Missile", "Super Jump Punch", "Luigi Cyclone"},
      {"Shield Breaker", "Dancing Blade", "Dolphin Slash", "Counter"},
      {"Nayru's Love", "Din's Fire", "Farore's Wind", "Transform"},
      {"Fire Bow", "Boomerang", "Spin Attack", "Bomb"},
      {"Megavitamin", "Super Sheet", "Super Jump Punch", "Dr. Tornado"},
      {"Blaster", "Falco Phantasm", "Fire Bird", "Reflector (shine)"},
      {"Thunder Jolt", "Skull Bash", "Agility", "Thunder"},
      {"Chef", "Judgment", "Fire", "Oil Panic"},
      {"Warlock Punch", "Gerudo Dragon", "Dark Dive", "Wizard's Foot"},
      {"Flare Blade", "Double-Edged Dance", "Blazer", "Counter"},
  };
  if (kind < 0 || kind >= 27 || which < 0 || which > 3) return nullptr;
  return names[kind][which];
}

}  // namespace practice_cpu
