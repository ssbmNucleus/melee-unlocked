// The GX decoder is shared with the Windows host; only these machine services
// are needed for native rendering. No translated PPC execution is linked here.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_state_observers.h"
#include "gx_host_compat.h"
#include "gx_core.h"
#include "host_services.h"
#include "host.h"
#include "replay_control.h"
#include "slippi_online.h"
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace host {
uint8_t* ram = reinterpret_cast<uint8_t*>(linux_host::mem1_base);
uint32_t ram_size = linux_host::mem1_bytes;
uint8_t* game_image = reinterpret_cast<uint8_t*>(linux_host::game_image_base);
uint32_t game_image_size = 0;
const double tsc_seconds = 0;
float (*native_draw_aspect)() = nullptr;
uint8_t* try_ptr(uint32_t address, uint32_t size) { return linux_host::memory_pointer(address, size); }
uint8_t* ptr(uint32_t address, uint32_t size) {
  uint8_t* memory = try_ptr(address, size);
  if (!memory) die("Linux GX address outside game memory: %08X+%X", address, size);
  return memory;
}
uint8_t rd8(uint32_t address) { return *ptr(address, 1); }
uint16_t rd16(uint32_t address) { const auto* p = ptr(address, 2); return (uint16_t(p[0]) << 8) | p[1]; }
uint32_t rd32(uint32_t address) { const auto* p = ptr(address, 4); return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
void wr8(uint32_t address, uint8_t value) { *ptr(address, 1) = value; }
void wr16(uint32_t address, uint16_t value) { auto* p = ptr(address, 2); p[0] = value >> 8; p[1] = value; }
void wr32(uint32_t address, uint32_t value) { auto* p = ptr(address, 4); p[0] = value >> 24; p[1] = value >> 16; p[2] = value >> 8; p[3] = value; }
[[noreturn]] void die(const char* format, ...) {
  char message[2048]; va_list args; va_start(args, format); vsnprintf(message, sizeof message, format, args); va_end(args);
  throw std::runtime_error(message);
}
double now_seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
TickTiming& tick_timing() { static TickTiming timing; return timing; }
void sim_cost_add(int, double) {}
void request_exit(int code) { linux_host::request_stop(code); }
// mu_gx.c delivers PE interrupts after draining a FIFO batch. Repeating them here
// would deliver the same native game's DrawDone/DrawSync completion twice.
void current_scene(uint32_t* major, uint32_t* minor, uint32_t* match_frame) {
  MuStatePod state{};
  if (linux_host::state_snapshot(&state)) { *major = state.scene_major; *minor = state.scene; *match_frame = state.match_frame; }
  else { *major = 0; *minor = 0; *match_frame = 0; }
}
uint32_t retrace_count() { return linux_host::counters().retraces; }
void input_last_pads(PadState out[4]) { std::memset(out, 0, sizeof(PadState) * 4); }
// The lag test ledger (MELEE_LAGTEST_FLASH) is a Windows adapter test (host.cpp): never on here.
int lagtest_flash_mode() { return 0; }
} // namespace host

namespace ppc {
std::atomic<uint8_t> g_ram_watched[RAM_WATCH_COUNT]{};
std::atomic<uint32_t> g_ram_versions[RAM_WATCH_COUNT]{};
} // namespace ppc

namespace replay_control { // No replay player in the lightweight Linux host.
bool skip_render() { return false; }
bool active() { return false; }
double presentation_period() { return 0.0; }
double frame_release_time() { return 0.0; }
bool synchronous_launch() { return false; }
bool before_launch_start(int32_t) { return false; }
bool launch_end_frame(int32_t) { return false; }
int32_t input_frame() { return kNoFrame; }
void note_drawn_frame(int32_t) {}
} // namespace replay_control

namespace slippi::online {
std::shared_ptr<const std::array<std::string, 4>> player_names_for_overlay() { return {}; }
bool is_online_match() { return false; }
int local_player_slot() { return 0; }
uint32_t remote_shield_color(int) { return 0; }
}

namespace linux_renderer {
void connect_host() {
  host::game_image_size = linux_host::game_image_size();
  host::native_draw_aspect = linux_host::game_api().draw_aspect;
  gx::reset_native_render_owners();
}
} // namespace linux_renderer
