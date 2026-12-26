// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>

namespace host {

struct Options {
  std::string iso;
  std::string state_digest;       // per-retrace gameplay state shared with the source build
  std::string log_file;           // console log copy (default melee_port.log in the working directory)
  uint32_t frames = 0;           // stop after N retraces (0 = run until exit)
  bool fast = false;             // no real-time pacing
  bool trace_calls = false;      // log HLE calls
  bool quiet = false;
  uint64_t time_base = 0;        // preset timebase (0 = derive from wall clock like Dolphin)
  uint32_t rng_seed = 0;         // --rng-seed: force HSD_RandSeedPtr when a VS match starts (0 = off, game picks its own)
  bool rng_seed_set = false;
  int volume = 0;                // audio output volume percent (0 = muted, the development default)
  double hang_watch = 0.0;       // seconds without a retrace before the guest is declared hung (0 = off)
  std::string sys_dir = "port/slippi_sys";   // Slippi Sys folder used for patched menus and replay code filtering
  std::string replay_dir = "replays";        // where .slp recordings are written
  bool replay_month_folders = false;         // --replay-month-folders: each into replay_dir\YYYY-MM (stock Slippi's monthly subfolders)
  // The launch default above, kept after a saved replay_month_folders replaces it: the settings
  // window's Month folders shows it while nothing is saved, and F1 passes it to that window.
  bool replay_month_folders_launch = false;
  std::string card_dir = "User/GC/CardA";    // memory card slot A as a folder of .gci files
  std::string audio_dump;        // optional WAV file receiving everything the AI DMA plays
  std::string input_log;         // --input-log: CSV of every PADRead (retrace, port, buttons, sticks, triggers)
  bool no_gc_adapter = false;    // hidden/headless runs: never open the GameCube adapter (WinUSB is exclusive; a test run would take it from the player)
  bool vanilla_game = false;     // --vanilla-game: the Source engine without Legacy's always-on code set (parity runs against the code-free recompilation)
  // --fighters-dir <absolute path>|none: the one folder this run takes installed fighters from (their
  // folders and their .mufighter plugins) and the mod browser installs fighters into. "none": no
  // installed fighters and no plugins. Unset: the fighters folder beside the game, with the plugins
  // from MELEE_FIGHTER_PLUGINS when that is set. A Vanilla launch (--vanilla-only or --vanilla-game)
  // has none whatever this says (source_host_roster.cpp installed_fighters_folder).
  std::string fighters_dir;
  bool fighters_dir_set = false;
};

extern Options options;

}  // namespace host
