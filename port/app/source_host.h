// The source port inside the full application (see source_host.cpp).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <string>
#include <vector>
#include <cstdint>

namespace gx { struct RenderOptions; }

namespace source_port {
// Maps the game's memory where the console had it. Call first in main, before other allocations.
bool reserve_memory();
// Simulation thread only, before run() enters game startup. Opt in to checkpoint memory and
// native-allocation tracking; phase 1 calls this only for the offline agent proof.
void css_origin_arm();
// Simulation thread only. Queues a same-process reset; disc/callback busy retries next body.
bool request_css_origin_reset(const std::vector<uint8_t>& card_bytes);
// Loads melee_game.dll and runs the game. `shutdown` runs the application's exit sequence when the
// game ends from inside (it cannot unwind through the game's frames), then the process exits.
int run(void (*shutdown)(int code));

// --match <stage>:<p1>[:<p2>...], each player <kind>[/c<level>][/x<costume>]. The sweep uses this
// so it does not have to drive the character and stage screens by cursor position for every
// combination. The menus still run; only the resulting match is forced. Returns false on a
// malformed spec, which main reports and treats as a usage error.
bool set_match(const char* spec);
bool enable_boot_match();
// Apply saved replay choices over the launcher arguments, keeping the original destination for fallback.
// A replay being played back (`playback`) keeps the launch destination: the saved folder is for the
// games the player plays (a match, a replay taken over).
void configure_replay_output(const gx::RenderOptions& options, bool playback);
// Every folder the replay writer saves into or falls back to (the saved, launch and data Replays
// folders), for the start's cleanup of unfinished replays.
std::vector<std::string> replay_output_folders();
// --replay <file.slp>: plays a Slippi replay natively (boots straight into the match, applies the
// recorded game start data and inputs where Slippi's playback codes do) and writes the played-back
// game as a new .slp to --replay-dir. Returns false when the file cannot be read.
bool set_replay(const char* path);
// --online-test mode[:character[:color]]: automated tests only. The game boots straight into an
// online match using the configured peer. Ranked plays the whole best-of-three set,
// locking the same character in for each game.
// Returns false for a malformed spec.
bool set_online_test(const char* spec);
// Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
bool check_squad_test(bool local_peer, bool invalid_lineup, bool net_delay = false);
// --slippi-menus on|off (default on): Slippi's online menus in the native game. The host serves the
// patched menu files and sets MU_GAME_OPT_SLIPPI_MENUS; forced off with --replay, --online-test,
// --vanilla-game or when the system files cannot be built.
void set_slippi_menus(bool on);
void set_resume_online(); // reuse Slippi boot_oneshot; no mode selection or search
// Runs an isolated native card round-trip without booting an ISO. Intended for the M10 acceptance
// test; the caller must provide a new scratch directory.
bool card_self_test(const char* directory);
}
