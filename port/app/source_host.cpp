// The source port inside the full application: the same window, renderers (D3D12, D3D11),
// sub-frame presentation, input, settings panel and pacing as the recompiled build, with the game
// itself coming from melee_game.dll (the decompiled sources built natively, see sourceport/game)
// instead of the translated guest. main.cpp calls reserve_memory() first thing and run() where the
// recompiled build would enter __start.
//
// What still differs from the recompiled build is listed where it happens: no memory card yet
// (M10), Slippi's game side not present (M12).
//
// The host is split by topic: source_host_*.cpp, one file per family of commands and services, and
// source_host_internal.h, what they share. This file holds the host's state (every variable, in the
// order the one file had them) and h_slippi_command, the game's command channel: each command is
// one line here, the longer ones a function in their family's file.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_state_observers.h"
#include "source_host_internal.h"
#include "mu_content_service.h"
#include "settings_store.h"

namespace source_port {
namespace host_internal {

// ---- the game library, the machine, rollback re-simulation, --online-test (source_host_boot.cpp,
// source_host_console.cpp, source_host_savestates.cpp, source_host_online.cpp) ----
GameImageReservation g_game_image_reservation;

MuGameApi g_game{};
std::filesystem::path g_loaded_game_path;
#ifdef __APPLE__
mac_elf::Image g_mac_image;
std::jmp_buf g_mac_run_boundary;
bool g_mac_running = false;
std::string g_dll = (mac_host::resources() / "melee_game.so").string();
#else
#ifdef _WIN32
// The compatibility build (melee_source_compat.exe) loads its own SSE2 game library, as on Linux.
#ifndef MELEE_CPU_BASELINE_NAME
#define MELEE_CPU_BASELINE_NAME "AVX2" // standalone syntax/probe builds; CMake supplies the release value
#endif
std::string g_dll = std::strcmp(MELEE_CPU_BASELINE_NAME, "AVX2") == 0 ? "melee_game.dll" : "melee_game_compat.dll";
#elif defined(MELEE_GAME_LIBRARY_NAME)
std::string g_dll = MELEE_GAME_LIBRARY_NAME;   // the compatibility build loads its own game library
#else
std::string g_dll = "melee_game.so";
#endif
#endif
audio_core::State g_audio;
// Native online play (host API 13). While the game re-simulates after a rollback load, the
// machine stands still: no time, alarms, audio, retraces or presentation.
native_savestate::Engine g_savestates;

bool g_resim = false;
bool gl_costs_enabled() {
  // First use follows session-policy setup; global initialization precedes it.
  static const bool on = [] { const char* v = host::test_env::getenv("MELEE_GL_COSTS"); return v && *v == '1'; }();
  return on;
}
uint64_t g_resim_gx_bytes = 0;
uint64_t g_resim_phases = 0, g_resim_polls = 0, g_resim_vi_waits = 0;
// --online-test: a Slippi mode id (the harness enters the match without menus), or -1.
int g_online_test_mode = -1;
uint8_t g_online_test_character = 2, g_online_test_color = 0;
bool g_online_test_started = false;
// Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
MuSquadSide g_online_test_squad{};
bool g_online_test_squad_cancel = false;

// ---- the disc's filesystem table, for the game's entry numbers ----
std::vector<FstFile> g_fst;
uint32_t g_named_content_next = kNamedContentBase;
std::unordered_map<std::string, int32_t> g_paths;   // lower-case "/dir/name" -> entry number
std::vector<uint8_t> g_fst_raw;                      // the disc's table as read, for the cosmetic layer

// Installed cosmetics and the entries served for online play.
std::vector<CosmeticFile> g_cosmetic_files;
// Entry number -> a second entry for the same file, for online play: the disc's copy for an override
// that is not used online, or the online form of a costume served online in another form
// (host::cosmetics::has_online_form). While the online rule is active, opening the override gives the
// alias: a different entry number, so a copy the game already cached under the override's number is
// not reused online.
std::unordered_map<int32_t, int32_t> g_cosmetic_alias;
// Kept past startup for the character select's L / R skin cycling (republish_cosmetic_slot): the
// table with the lengths published so far, the next free address of the cosmetic range, the path of
// each entry of the disc's table, and the entry that serves each (disc entry, skin) pair, so a skin
// picked again reuses its entry and its range ("" is the disc's own file).
std::vector<uint8_t> g_cosmetic_fst;
uint64_t g_cosmetic_next = kCosmeticBase;
std::vector<std::string> g_raw_paths;
std::map<std::pair<uint32_t, std::string>, int32_t> g_cosmetic_live;

// ---- Slippi's system files and the online menus (source_host_disc.cpp, source_host_online.cpp) ----
bool g_resume_online = false;
bool g_slippi_menus_requested = true;   // --slippi-menus on|off
bool g_slippi_menus = false;            // requested and the layer loaded
std::vector<SystemFile> g_system_files;

// ---- installed fighters and their own sounds (source_host_roster.cpp) ----
std::vector<RosterFile> g_roster_files;
uint32_t g_roster_next = kRosterBase;
std::vector<RosterMemoryFile> g_roster_memory;
host::fighter_sound::Session g_sound_session;
std::vector<std::vector<uint8_t>> g_sound_tails;      // per installed fighter, after its record
uint32_t g_sound_serial = 0;                          // 0: the disc's own sounds are served
std::map<std::string, int32_t> g_sound_replaced;      // path -> the entry it had (-1: none)
std::map<std::pair<std::string, uint32_t>, int32_t> g_sound_entries;   // (path, contents) -> its entry
bool g_disc_sounds_read = false;
host::fighter_sound::DiscSounds g_disc_sounds;

// ---- Training Mode CE's data files (source_host_practice.cpp) ----
std::vector<TrainingFile> g_training_files;

// ---- stopping (source_host_boot.cpp; guarded is in source_host_internal.h) ----
int g_exit_code = 0;
void (*g_shutdown)(int) = nullptr;
// Replay playback: the options the replay was recorded with ("muOptions"), set by set_replay.
bool g_replaying = false;
uint32_t g_replay_feature_options2 = 0;
uint32_t g_replay_feature_options3 = 0;
// The CPU AI picker (shim/mu_cpu_ai.c, host command 0xE7): the word the replay was recorded with
// ("muCpuAi", four bits a port), and the word the match being played now runs with, for its recording.
uint32_t g_replay_cpu_ai = 0;
uint32_t g_cpu_ai_match = 0;

// ---- the MEM1 watch diagnostic (source_host_savestates.cpp) ----
Mem1Watch g_mem1_watch;
std::vector<DiscLoad> g_disc_loads;

// Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
// Match setup precedes 0x36. Keep this separate from the recording still being saved.
bool g_squad_replay_pending = false;
// Squad Strike in Direct: the agreed setup the next recording keeps ("muSquad"), so it plays back.
std::vector<uint8_t> g_squad_replay_setup_pending;

// ---- --replay: Slippi replay playback and the recording of every match (source_host_replays.cpp) ----
std::string g_replay_path;
std::unique_ptr<Slippi::SlippiGame> g_replay;
MuReplayStart g_replay_start{};
std::vector<uint8_t> g_replay_game_start;   // the original Game Start payload (command 0x36), reused
std::vector<uint8_t> g_replay_game_end;
slippi::NativeReplayStream g_replay_stream;
bool g_replay_written = false;
// Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
// Applies only to the recording begun by the last Game Start.
bool g_replay_squad = false;
// Replay playback: the Squad Strike in Direct setup the replay recorded ("muSquad"), empty for any other.
std::vector<uint8_t> g_replay_squad_setup;
std::map<int32_t, slippi::NativeReplayStream::Mark> g_replay_marks;   // per kept state: the recording then

}  // namespace host_internal

namespace host_internal {

// ---- big-endian helpers the files share ----
uint32_t read_be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
void append_be32(std::vector<uint8_t>& q, uint32_t v) { q.push_back((uint8_t)(v >> 24)); q.push_back((uint8_t)(v >> 16)); q.push_back((uint8_t)(v >> 8)); q.push_back((uint8_t)v); }

// ---- the game -> host command channel (MU_CMD_*, runtime/abi/mu_commands.h) ----
// The ids themselves, with who sends each: runtime/abi/mu_commands.h.
// The replay viewer's controls (shim/mu_replay.c mu_replay_frame_begin, host/replay_control.h):
// MU_CMD_REPLAY_GATE: payload s32 next replay frame (BE), u8 0 ask / 1 restore now. Defined with the
// replay host (source_host_replays.cpp).

int32_t h_slippi_command(uint8_t command, const uint8_t* payload, uint32_t payload_size,
                         uint8_t* response, uint32_t response_capacity, uint32_t* response_size) {
  if (command == MU_CMD_NAMED_ARCHIVE_SCOPE)
    return named_archive_scope_command(payload, payload_size, response_size);
  if (command == MU_CMD_MATCH_CONTENT)
    return match_content_command(payload, payload_size, response, response_capacity, response_size);
  if (command == MU_CMD_STAGE_VARIANT) {
    if (!payload || !payload_size || payload_size > 1 + MU_STAGE_PATH_MAX || !response || !response_capacity ||
        !response_size || payload[0] > 1 || std::memchr(payload + 1, 0, payload_size - 1)) return -2;
    const std::string path(reinterpret_cast<const char*>(payload + 1), payload_size - 1);
    response[0] = static_cast<uint8_t>(mu_content_cycle_stage_presentation(path.c_str(), payload[0] ? 1 : -1));
    *response_size = 1;
    return 0;
  }
  if (command == MU_CMD_STAGE_SELECT_EXTENSION) {
    if (response_capacity < MU_SLIPPI_RESPONSE_CAPACITY) return -2;
    return mu_content_stage_select(payload, payload_size, response, response_capacity, response_size) == MU_CONTENT_OK ? 0 : -2;
  }
  if (command == MU_CMD_DISPLAY_SETTINGS) {
    if (!payload || payload_size != 2 || !response || response_capacity < MU_SLIPPI_RESPONSE_CAPACITY)
      return -2;
    int32_t mode = slippi::online::session_mode();
    if (mode < 0 && payload[0] >= MU_DISPLAY_SETTING_AUTO_LCANCEL) {
      if (source_p2p::requested()) mode = slippi::Matchmaking::DIRECT;
      // Character select knows its mode before matchmaking starts. Fail closed on a missing mode.
      else if (native_online_mode() && g_game.practice(MU_PRACTICE_GET_ONLINE_MODE, &mode, 1))
        mode = slippi::Matchmaking::RANKED;
    }
    const int value = g_replaying && payload[0] == MU_DISPLAY_SETTING_HIDE_HUD ? 0
                      : gx::settings_store::display_menu_option(payload[0], g_replaying ? 0xFF : payload[1],
                                                                mode >= 0, mode == slippi::Matchmaking::RANKED);
    if (response_size) *response_size = value >= 0 ? 1 : 0;
    if (value >= 0) response[0] = (uint8_t)value;
    return 0;
  }
  // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
  // Handle locally, before online command validation.
  if (command == MU_SQUAD_COMMAND && payload && payload_size == 2 &&
      payload[0] == MU_SQUAD_OP_REPLAY_MATCH && payload[1] <= 2) {
    // 1: a squad match a replay cannot play back (not kept); 2: Squad Strike in Direct, kept with the
    // setup it was played with (the agreed one, or the one a replay being played recorded).
    g_squad_replay_pending = payload[1] == 1;
    g_squad_replay_setup_pending.clear();
    if (payload[1] == 2) g_squad_replay_setup_pending = g_replaying ? g_replay_squad_setup : slippi::online::squad_match_setup();
    if (payload[1] == 2 && g_squad_replay_setup_pending.empty()) g_squad_replay_pending = true;   // nothing to replay it with
    if (response_size) *response_size = 0;
    return 0;
  }
  // The squadLineup agent-test key, for the online squad CSS. Builds without the hook answer
  // nothing, so the CSS stays a player's.
  if (command == MU_SQUAD_COMMAND && payload && payload_size == 1 &&
      payload[0] == MU_SQUAD_OP_AGENT_LINEUP) {
    if (response_size) *response_size = 0;
    return 0;
  }
  // Squad Strike in Direct: the agreed setup of the match being set up (mu_squad_wire.h version 4),
  // nothing for a normal match. Host-local, never sent to a peer.
  if (command == MU_SQUAD_COMMAND && payload && payload_size == 1 &&
      payload[0] == MU_SQUAD_OP_MATCH_SETUP) {
    std::vector<uint8_t> setup;
    // A replay being played: the setup it recorded ("muSquad"); else this online match's.
    setup = g_replaying ? g_replay_squad_setup : slippi::online::squad_match_setup();
    if (!response || setup.size() > response_capacity) setup.clear();
    if (!setup.empty()) std::memcpy(response, setup.data(), setup.size());
    if (response_size) *response_size = (uint32_t)setup.size();
    return 0;
  }
  // ... and this player's lineup on the online select (MU_SQUAD_OP_DIRECT_LINEUP), for the peer.
  if (command == MU_SQUAD_COMMAND && payload && payload_size >= 2 && payload[0] == MU_SQUAD_OP_DIRECT_LINEUP &&
      payload[1] <= MU_SQUAD_LINEUP && payload_size == 2u + 2u * payload[1]) {
    MuSquadSide side{};
    side.count = payload[1];
    for (unsigned i = 0; i < side.count; ++i) side.members[i] = {payload[2 + 2 * i], payload[3 + 2 * i]};
    // An invalid lineup (such as a color the fighter lacks) clears the previous lineup.
    if (side.count == 0 || mu_squad_lineup_valid(&side)) slippi::online::set_squad_lineup(payload + 2, payload[1]);
    else slippi::online::set_squad_lineup(nullptr, 0);
    if (response_size) *response_size = 0;
    return 0;
  }
  // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
  // Read-only harness samples are consumed here, never validated/sent as Slippi commands.
  if (command == MU_SQUAD_COMMAND && payload && payload_size == 9 &&
      (payload[0] == MU_SQUAD_OP_DIGEST_FRAME || payload[0] == MU_SQUAD_OP_DIGEST_END)) {
    const bool direct_squad = !slippi::online::squad_match_setup().empty();
    if ((g_online_test_squad.count || direct_squad) && slippi::Matchmaking::local_peer.enabled)
      host::squad_digest_observe((int32_t)read_be32(payload + 1), (int32_t)read_be32(payload + 5),
                                 payload[0] == MU_SQUAD_OP_DIGEST_END);
    if (response_size) *response_size = 0;
    return 0;
  }
  return slippi::online::native_command(
      command, payload, payload_size, response, response_capacity, response_size,
      MU_SLIPPI_RESPONSE_CAPACITY,
      [](uint8_t c, const uint8_t* p, uint32_t n, std::vector<uint8_t>& reply) {
        // One case per command byte. Shared ids (0xDA online option / CSS frame, 0xFA replay gate /
        // menu flags) are one case, told apart by size, in the order the old chain used.
        switch (c) {
        // Music: the game hands song changes to the host jukebox
        // (StartSong D6, Stop D7, VolumeChange D8; shim/mu_audio.c).
        case MU_CMD_MUSIC_PLAY:
          if (n == 8) return music_play_command(p);
          break;
        case MU_CMD_MUSIC_STOP:
          slippi::jukebox::stop();
          return true;
        case MU_CMD_MUSIC_VOLUME:
          if (n == 1) { slippi::jukebox::set_melee_volume(p[0]); return true; }
          break;
        case MU_CMD_CAPTURE_SAVESTATE:
          native_capture((int32_t)read_be32(p));
          return true;
        case MU_CMD_LOAD_SAVESTATE:
          reply.push_back(native_load((int32_t)read_be32(p), p));
          return true;
        case MU_CMD_SELFTEST_KEEP:
          if (n == 4) { g_savestates.keep_reference((int32_t)read_be32(p)); return true; }
          break;
        case MU_CMD_LAB_SAVE:
          lab_save();
          return true;
        case MU_CMD_LAB_LOAD:
          lab_load();
          return true;
        case MU_CMD_REPLAY_DEFENSE:
          return replay_defense_command(reply);
        case MU_CMD_REPLAY_SAVE_NOTICE:
          if (n == 0) {
            if (const auto notice = take_replay_save_notice()) reply.push_back(notice);
            return true;
          }
          break;
        case MU_CMD_FRAME_EVENT:
          return frame_event_command(p, n);
        case MU_CMD_STAGE_SONGS:
          if (n == 16) {
            slippi::jukebox::note_stage_songs((int32_t)read_be32(p), (int32_t)read_be32(p + 4));
            slippi::jukebox::note_stage_songs((int32_t)read_be32(p + 8), (int32_t)read_be32(p + 12));
            return true;
          }
          break;
        case MU_CMD_LAB_ADVANTAGE:
          if (n == 5) { training_overlay::set_advantage((int32_t)read_be32(p), p[4]); return true; }
          break;
        case MU_CMD_TRAINING_QUEUE:
          if (!g_replaying) return slippi::online::training_queue_command(p, n, reply);
          break;
        case MU_CMD_ITEM_SWITCH:
          if (!g_replaying) return slippi::online::item_switch_command(p, n, reply);
          break;
        case MU_CMD_CHAT_TICKET:
          return chat_ticket_command(n, reply);
        case MU_CMD_ONLINE_CONTENT:
          return online_content_command(p, n, reply);
        case MU_CMD_CSS_FRAME:   // also MU_CMD_ONLINE_OPTION
          if (n == MUW_ONLINE_OPTION_TX_SIZE ||
              (n == MUW_ONLINE_OPTION_WITH_MODE_TX_SIZE &&
               muw_online_option_tx_option(p) == MUW_ONLINE_OPTION_OP_AUTO_LCANCEL))
            return online_option_command(p, n, reply);
          slippi::online::gecko_pump();   // Gecko codes for the match (gecko_session.h)
          // The character select frame answers no menu sound. A hand report is accepted and ignored.
          if (n == 0 || n == MUW_CSS_FRAME_CAMERA_TX_SIZE) { reply.push_back(0); return true; }
          if (n == MUW_CSS_FRAME_HAND_TX_SIZE) return true;
          break;
        case MU_CMD_ZELDA_AS_SHEIK:
          if (n == 0) return zelda_as_sheik_command(reply);
          break;
        case MU_CMD_BUTTON_LABEL:
          if (n == MUW_BUTTON_LABEL_TX_SIZE) {   // shim/mu_slippi_css.c: the key bound to a button, keyboard ports only
            char name[16];
            if (host::input_keyboard_button_label((int)muw_button_label_tx_port(p),
                                                  (uint16_t)muw_button_label_tx_mask(p), name, sizeof name))
              for (const char* q = name; *q; ++q) reply.push_back((uint8_t)*q);
            return true;
          }
          break;
        case MU_CMD_PRACTICE_CPU:
          return practice_cpu_command(p, n, reply);   // shim/mu_practice_cpu.c: the settings, or what it is doing
        case MU_CMD_CPU_AI:
          if (n >= 1) return cpu_ai_command(p, n, reply);
          break;
        case MU_CMD_MOD_BROWSER:
          if (n >= 1) { mod_browser_command(p, n, reply); return true; }
          break;
        case MU_CMD_LOBBY:
          if (n >= 1) { lobby_command(p, n, reply); return true; }
          break;
        case MU_CMD_SKIN_CYCLE:
          if (n == MUW_SKIN_CYCLE_TX_SIZE ||
              (n == MUW_SKIN_CYCLE_MASKED_TX_SIZE && muw_skin_cycle_masked_tx_allowed(p) != 0)) {
            (void)muw_skin_cycle_tx_port(p);
            cycle_costume_skin((int)muw_skin_cycle_tx_fighter(p), (int)muw_skin_cycle_tx_costume(p),
                               muw_skin_cycle_tx_next(p) ? 1 : -1, reply,
                               n == MUW_SKIN_CYCLE_MASKED_TX_SIZE ? muw_skin_cycle_masked_tx_allowed(p) : 0);
            return true;
          }
          break;
        case MU_CMD_NATIVE_MENU_FLAGS:   // also MU_CMD_REPLAY_GATE
          if (n == 5) { reply.push_back(replay_gate((int32_t)read_be32(p), p[4])); return true; }
          if (n == 0) {
            // An empty request reads the local test policy. Other 0xFA commands have a payload.
            return slippi::online::handle(c, p, n, reply);
          }
          break;
        case MU_CMD_SELFTEST_COMPARE:
          if (n == 4) { report_selftest((int32_t)read_be32(p), reply); return true; }
          break;
        case MU_CMD_ONLINE_MATCH_BEGIN:
          if (n == 0) { online_checkpoint_command(true); return true; }
          break;
        case MU_CMD_ONLINE_INPUTS:
          online_checkpoint_command(false);
          break;
        default:
          break;
        }
        // A peer-to-peer session (--p2p-*, source_p2p.cpp) installed its handler: it owns the
        // session commands for this run, and Slippi's session code is never entered. The handler is
        // only ever installed after such a session started, so every other run takes the line below.
        if (host::netplay::has_command_handler()) return host::netplay::handle(c, p, n, reply);
        return slippi::online::handle(c, p, n, reply);
      });
}

}  // namespace host_internal
}  // namespace source_port
