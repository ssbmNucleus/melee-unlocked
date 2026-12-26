// Native Slippi event stream, independent of the console EXI device.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace slippi {
// Slippi Game Start payload begins with four version bytes followed by the game info block.
// This reserved stage ID makes older clients refuse a replay that needs a Nucleus stage DAT.
constexpr size_t kReplayStageOffset = 0x12;
constexpr uint16_t kReplayNucleusStage = 0xFFFF;
std::string encode_replay_stage_metadata(const std::string& stage);

class NativeReplayStream {
 public:
  // Starts a fresh match. Payloads exclude the command byte. The Gecko list is
  // required even when empty: modern Slippi readers wait for this event.
  bool begin(const std::vector<uint8_t>& game_start,
             const std::vector<uint8_t>& gecko_codes);
  // A recording laid out as Slippi's recording codes and Dolphin's writer make it: the command
  // table SendGameInfo declares (every event it can send, in its order), the Gecko list always
  // through the message splitter, and Dolphin's metadata (start time, last frame, per port the
  // frames played by each character, playedOn). start_time is the UTC second the game started.
  bool begin_slippi(const std::vector<uint8_t>& game_start,
                    const std::vector<uint8_t>& gecko_codes, int64_t start_time);
  bool append(uint8_t command, const uint8_t* payload, uint32_t size);
  // Live copy of the recording (the Slippi spectator server): begin_slippi sends the command
  // table event (0x35) as the file holds it, then every event as it is recorded, command byte
  // first, the bytes the .slp gets. Kept across matches until set again; empty sends nothing.
  using EventSink = std::function<void(const uint8_t* data, uint32_t size)>;
  void set_event_sink(EventSink sink) { sink_ = std::move(sink); }
  std::vector<uint8_t> encode() const;
  const std::string& error() const { return error_; }
  bool active() const { return active_; }
  bool ended() const { return ended_; }
  bool has_players() const { return !char_usage_.empty(); }
  int64_t start_time() const { return start_time_; }   // begin_slippi only, else 0   // the Game End event arrived: the file is complete
  int32_t last_frame() const { return last_frame_; }
  void set_feature_options2(uint32_t options) { feature_options2_ = options; }   // "muOptions2"
  void set_feature_options3(uint32_t options) { feature_options3_ = options; }   // "muOptions3"
  // The CPU AI picker's choice for each port (four bits a port, 0 Default; metadata key "muCpuAi"):
  // playback re-applies it so the CPUs' own code runs as it did. 0 writes no key.
  void set_cpu_ai(uint32_t word) { cpu_ai_ = word; }
  // Added fighters online (docs/online-custom-content.md): per port (0-based), "<content SHA-256 hex>
  // <name>" (metadata key "nucleusFighters", an object of port -> string; recordings that start with
  // begin_slippi; set before it, like the others). Game Start holds the recording machine's own id
  // for the fighter; this names it anywhere. Empty writes no key.
  void set_nucleus_fighters(std::map<uint8_t, std::string> fighters) { nucleus_fighters_ = std::move(fighters); }
  // The plugin actually bound to a port's installed fighter (metadata key "nucleusPlugins").
  // Set after begin or begin_slippi, which reset the previous match's requirements.
  struct FighterPlugin { std::string name, file, sha256; };
  using FighterPlugins = std::map<uint8_t, FighterPlugin>;
  void set_fighter_plugins(FighterPlugins plugins) { fighter_plugins_ = std::move(plugins); }
  void set_nucleus_stage(std::string stage) { nucleus_stage_ = std::move(stage); }
  // Online: each player's Slippi display name and connect code ("ABC#123"), both UTF-8, by port
  // (0-based), which Dolphin's generateMetadata writes as players.<port>.names {netplay, code};
  // replay trackers tell the players apart by them. Set before begin_slippi, like the others. A port
  // with no entry, or an empty map (offline: Dolphin writes no names there either), keeps names {}.
  struct PlayerName { std::string netplay, code; };
  void set_player_names(std::map<uint8_t, PlayerName> names) { player_names_ = std::move(names); }
  // Squad Strike in Direct: the match setup both games agreed on (mu_squad_wire.h, version 4 bytes;
  // metadata key "muSquad", lowercase hex): playback plays the same squads with it. Set after begin*,
  // which drop it; empty writes no key.
  void set_squad_setup(std::vector<uint8_t> bytes) { squad_setup_ = std::move(bytes); }
  const std::vector<uint8_t>& squad_setup() const { return squad_setup_; }
  // A replay viewer's jump back: the stream as it stood at an earlier point of the same match, so
  // the frames played again are recorded once.
  struct Mark {
    size_t events = 0;
    int32_t last_frame = -124;
    bool ended = false;
    std::map<uint8_t, std::map<uint8_t, uint32_t>> char_usage;
  };
  Mark mark() const { return Mark{events_.size(), last_frame_, ended_, char_usage_}; }
  void rewind(const Mark& to) {
    if (!active_ || to.events > events_.size()) return;
    events_.resize(to.events);
    last_frame_ = to.last_frame;
    ended_ = to.ended;
    char_usage_ = to.char_usage;
  }
 private:
  EventSink sink_;
  uint32_t feature_options2_ = 0;
  uint32_t feature_options3_ = 0;
  uint32_t cpu_ai_ = 0;
  std::map<uint8_t, std::string> nucleus_fighters_;
  FighterPlugins fighter_plugins_;
  std::string nucleus_stage_;
  std::map<uint8_t, PlayerName> player_names_;
  std::vector<uint8_t> squad_setup_;
  bool fail(const char* reason);
  std::map<uint8_t, uint16_t> sizes_;
  std::vector<std::pair<uint8_t, uint16_t>> table_;   // Slippi's declared command table, in order
  std::map<uint8_t, std::map<uint8_t, uint32_t>> char_usage_;   // port -> character -> frames
  int64_t start_time_ = 0;
  bool slippi_ = false;
  std::vector<uint8_t> events_;
  std::string error_;
  int32_t last_frame_ = -124;
  bool active_ = false, ended_ = false;
};
} // namespace slippi
