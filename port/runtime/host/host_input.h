// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "pad_state.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace host::phob { struct Settings; struct HardwareInput; }

namespace host {

// ---- input ----
void input_poll(PadState out[4]);
// The controllers as they are right now, routed to the game's ports exactly as input_poll routes
// them, with none of input_poll's side effects (no overlay snapshot, no settings chord, no script):
// for the early-input sampler, which reads between the game's polls on its own thread.
void input_read_devices(PadState out[4]);
// Console sessions: same devices, with empty routes disconnected and keyboard fallback behind
// every connected controller (including an adapter plugged into physical port 2-4).
// Publishes live UI/chords from this one read, before console_hardware applies capture.
void input_read_console_devices(PadState out[4]);
// The key bound to a GameCube button (a PAD bit, 0x0010 for Z) when the game's `port` (0-3) was fed by
// the keyboard on the last read, for on-screen prompts: "Hold E to disconnect", not "Hold Z". Writes a
// short name and returns true; false for a controller, an unbound button or an unusual key, when the
// prompt keeps the GameCube name. The prompt only: what the keys do is unchanged.
bool input_keyboard_button_label(int port, uint16_t pad_button, char* out, size_t n);
// Scripted runs (--script): true while a script is driving the pads, and the pads the script will
// deliver at retrace `retrace` (no state is changed by asking).
bool input_script_active();
void input_script_peek(uint32_t retrace, PadState out[4]);
// Online: the game frame whose pad was just sent, for scripts that count game frames
// (MELEE_TEST_SCRIPT_PAD_FRAMES).
void input_note_pad_frame(int32_t frame);
// The state the game read on the last PADRead, for the on-screen controller overlay.
void input_last_pads(PadState out[4]);
// GameCube controller adapter (WUP-028 over WinUSB): fills plugged ports, returns their mask.
uint32_t gcadapter_poll(PadState out[4]);
// PhobGCC settings for an adapter port (phob.h): applied to every report while enabled.
void gcadapter_phob_set(int port, const phob::Settings& settings);
phob::Settings gcadapter_phob_get(int port);
// The controller on `port` as the adapter reports it right now, for calibration. False if none.
bool gcadapter_phob_raw(int port, phob::HardwareInput& in);
// One adapter report as read and as the Phob settings shaped it, for the scope menus. Stick values
// are relative to the neutral point.
struct GCScopeSample {
  uint32_t time_us;
  int8_t raw_ax, raw_ay, raw_cx, raw_cy, ax, ay, cx, cy;
  uint8_t raw_l, raw_r, l, r;
  uint16_t raw_buttons, buttons;
  uint8_t hw_ax, hw_ay, hw_cx, hw_cy;   // the stick bytes exactly as the adapter reported them (calibration reads these)
};
// The latest `max` reports for `port`, oldest first; returns how many were written.
int gcadapter_scope(int port, GCScopeSample* out, int max);
// Saved Phob settings (phob_store.cpp): load reads every port's file and applies it, save applies
// and writes one port. Setups are named copies a player can share.
// Test runs only (MELEE_TEST_ADAPTER_SCRIPT with the adapter off): plays a scripted controller on
// socket 1 through the adapter's report path. Started when the PhobGCC section first draws.
void gcadapter_test_script_start();
void phob_store_load(const std::string& settings_path);
bool phob_store_save(int port, const phob::Settings& s);
std::string phob_store_folder();   // the PhobGCC folder beside the settings file
std::vector<std::string> phob_setup_list();
bool phob_setup_delete(const std::string& name);
bool phob_setup_save(const std::string& name, const phob::Settings& s, bool with_calibration);
bool phob_setup_load(const std::string& name, phob::Settings& s);
// Measured incoming USB reports per second, shared by the four adapter sockets; zero if stale.
double gcadapter_poll_rate_hz();
// Why a plugged-in adapter cannot be read (another program has it, no driver), in words for the
// Controls tab; empty when there is nothing to say.
std::string gcadapter_problem();
// The same for a Switch Online GameCube controller on USB that cannot be started (Steam holds it,
// no driver on its command interface); empty once it streams.
std::string switch_pad_problem();
bool steam_running();   // steam.exe is running (it takes adapters and Switch controllers)
// Reconnect and recalibrate the adapter on its worker, without blocking game/render threads.
bool gcadapter_request_reset();
bool gcadapter_reset_pending();
void gcadapter_rumble(int port, bool on);
// Rumble for an IN-GAME port, delivered to whichever adapter socket the port assignment routes to
// that port (or nowhere, for a device without a motor). The game names ports, not sockets: a
// player plugged into socket 2 and playing as port 1 online used to feel the OPPONENT's rumble,
// because port 2's motor command went straight to socket 2.
// The player's own switch for controller rumble (Controls tab, "Rumble"), off by default (owner,
// 11-23: "make rumble default off"; settings key rumble2). Motor commands use the setting offline and online. The
// Lossless adapter's lag test uses rumble as its start signal. Melee's own Options > Rumble also
// applies offline and online (shim/mu_online_audio.c local_rumble_allowed).
extern std::atomic<bool> g_rumble_enabled;
// Background input (Game tab), on by default. On: controllers keep playing while another window has
// focus, as they always have, and the keyboard is read then too. Off: every port reads neutral
// until the game window has focus again, as in Dolphin with Background Input unticked.
extern bool g_background_input;

void input_rumble(int game_port, bool on);
// Immediately clear any motors that were active when the Controls switch is turned off.
void input_stop_all_rumble();
// Rumble for the local netplay player through the first assigned rumble-capable input source.
void input_rumble_local(bool on);
// Forget a port's stored neutral so the next report re-establishes it (-1 for every port). The game
// asks for this through PADRecalibrate.
void gcadapter_recalibrate(int port);
void gcadapter_shutdown();
// EXPERIMENTAL, untested against hardware. Nintendo Switch Pro Controller (also the Joy-Cons and
// the SNES Online pad) over USB or Bluetooth HID. Fills the slots that are sending input and returns
// their mask, plus the raw SWPRO_* button bits for the remappable binding table. See switch_pro.cpp
// for why this needs more than Raw Input.
uint32_t switchpro_poll(PadState out[4], uint16_t buttons[4]);
void switchpro_shutdown();

}  // namespace host
