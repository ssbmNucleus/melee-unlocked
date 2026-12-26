// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_replay_stream.h"
#include <algorithm>
#include <cstring>
#include <ctime>
#include <limits>
#include <string>

namespace slippi {
namespace {
void put32(std::vector<uint8_t>& out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(uint8_t(value >> shift));
}
std::string hex(const std::vector<uint8_t>& bytes) {
  static const char digits[] = "0123456789abcdef";
  std::string out;
  for (const uint8_t b : bytes) { out.push_back(digits[b >> 4]); out.push_back(digits[b & 15]); }
  return out;
}
// A UBJSON string with a one-byte length holds at most 255 bytes: cut longer UTF-8 text before the
// character that crosses the limit, never inside one. (Slippi names are 15 characters at most.)
std::string short_utf8(const std::string& text) {
  if (text.size() <= 255) return text;
  size_t end = 255;
  while (end > 0 && (uint8_t(text[end]) & 0xC0) == 0x80) --end;
  return text.substr(0, end);
}
int32_t frame_number(const uint8_t* payload) {
  const uint32_t bits = uint32_t(payload[0]) << 24 | uint32_t(payload[1]) << 16 |
                        uint32_t(payload[2]) << 8 | payload[3];
  int32_t result;
  std::memcpy(&result, &bits, sizeof result);
  return result;
}
}
std::string encode_replay_stage_metadata(const std::string& stage) {
  if (stage.empty()) return {};
  const std::string value = short_utf8(stage);
  std::string out = "U\x0C" "nucleusStageSU";
  out.push_back(uint8_t(value.size()));
  out += value;
  return out;
}
bool NativeReplayStream::fail(const char* reason) {
  error_ = reason;
  return false;
}
bool NativeReplayStream::begin(const std::vector<uint8_t>& start,
                             const std::vector<uint8_t>& codes) {
  std::string nucleus_stage = std::move(nucleus_stage_);
  EventSink sink = std::move(sink_);
  const uint32_t feature_options2 = feature_options2_,
                 feature_options3 = feature_options3_, cpu_ai = cpu_ai_;
  *this = NativeReplayStream{};
  nucleus_stage_ = std::move(nucleus_stage);
  sink_ = std::move(sink);
  feature_options2_ = feature_options2;
  feature_options3_ = feature_options3;
  cpu_ai_ = cpu_ai;
  if (start.size() < 0x140 || start.size() > UINT16_MAX)
    return fail("invalid Game Start payload length");
  active_ = true;
  if (!append(0x36, start.data(), uint32_t(start.size()))) return false;
  if (codes.size() <= UINT16_MAX)
    return append(0x3D, codes.data(), uint32_t(codes.size()));
  // Slippi's splitter avoids truncating the 16-bit event length of large lists.
  if (codes.size() > 16u * 1024u * 1024u) return fail("Gecko list exceeds 16 MiB");
  for (size_t offset = 0; offset < codes.size(); offset += 512) {
    uint8_t part[516]{};
    const size_t size = std::min<size_t>(512, codes.size() - offset);
    std::memcpy(part, codes.data() + offset, size);
    part[512] = uint8_t(size >> 8); part[513] = uint8_t(size);
    part[514] = 0x3D; part[515] = offset + size == codes.size();
    if (!append(0x10, part, sizeof part)) return false;
  }
  return true;
}
bool NativeReplayStream::begin_slippi(const std::vector<uint8_t>& start,
                                      const std::vector<uint8_t>& codes, int64_t start_time) {
  EventSink sink = std::move(sink_);
  const uint32_t feature_options2 = feature_options2_,
                 feature_options3 = feature_options3_, cpu_ai = cpu_ai_;
  std::map<uint8_t, std::string> nucleus_fighters = std::move(nucleus_fighters_);
  std::string nucleus_stage = std::move(nucleus_stage_);
  std::map<uint8_t, PlayerName> player_names = std::move(player_names_);
  *this = NativeReplayStream{};
  sink_ = std::move(sink);
  feature_options2_ = feature_options2;
  feature_options3_ = feature_options3;
  cpu_ai_ = cpu_ai;
  nucleus_fighters_ = std::move(nucleus_fighters);
  nucleus_stage_ = std::move(nucleus_stage);
  player_names_ = std::move(player_names);
  if (start.size() < 0x140 || start.size() > UINT16_MAX)
    return fail("invalid Game Start payload length");
  if (codes.size() > UINT16_MAX) return fail("Gecko list exceeds the declared 16-bit size");
  slippi_ = true;
  start_time_ = start_time;
  last_frame_ = -123;   // Dolphin's value until the first post-frame event
  // SendGameInfo's command table (Recording/SendGameInfo.asm), in the order it writes it.
  table_ = {{0x36, uint16_t(start.size())}, {0x37, 66}, {0x38, 92}, {0x39, 6}, {0x3A, 12},
            {0x3B, 44}, {0x3C, 8}, {0x3D, uint16_t(codes.size())}, {0x10, 516}, {0x3F, 9},
            {0x40, 5}, {0x41, 8}};
  for (const auto& entry : table_) sizes_[entry.first] = entry.second;
  active_ = true;
  if (sink_) {   // the command table event, as encode() writes it
    std::vector<uint8_t> table = {0x35, uint8_t(1 + table_.size() * 3)};
    for (const auto& entry : table_) {
      table.push_back(entry.first);
      table.push_back(uint8_t(entry.second >> 8)); table.push_back(uint8_t(entry.second));
    }
    sink_(table.data(), uint32_t(table.size()));
  }
  if (!append(0x36, start.data(), uint32_t(start.size()))) return false;
  // The list always goes through the message splitter, 512 bytes per part.
  for (size_t offset = 0; offset < codes.size() || offset == 0; offset += 512) {
    uint8_t part[516]{};
    const size_t size = std::min<size_t>(512, codes.size() - offset);
    if (size) std::memcpy(part, codes.data() + offset, size);
    part[512] = uint8_t(size >> 8); part[513] = uint8_t(size);
    part[514] = 0x3D; part[515] = offset + size == codes.size();
    if (!append(0x10, part, sizeof part)) return false;
    if (codes.empty()) break;
  }
  return true;
}
bool NativeReplayStream::append(uint8_t command, const uint8_t* payload, uint32_t size) {
  if (!active_ || ended_) return fail("event outside an active match");
  if (!error_.empty()) return false;
  if ((size && !payload) || size > UINT16_MAX || command == 0x35)
    return fail("invalid event payload");
  if (command == 0x36 && !events_.empty()) return fail("duplicate Game Start");
  const auto found = sizes_.find(command);
  if (found != sizes_.end() && found->second != size)
    return fail("event payload size changed within a match");
  if (slippi_ && found == sizes_.end()) return fail("event not in the declared command table");
  if (found == sizes_.end() && sizes_.size() >= 84)
    return fail("too many event types for a Slippi payload table");
  if (events_.size() + size + 1 > 256u * 1024u * 1024u)
    return fail("native recording exceeds 256 MiB");
  sizes_[command] = uint16_t(size);
  events_.push_back(command);
  if (size) events_.insert(events_.end(), payload, payload + size);
  if (command == 0x36 && !nucleus_stage_.empty()) {
    events_[1 + kReplayStageOffset] = uint8_t(kReplayNucleusStage >> 8);
    events_[2 + kReplayStageOffset] = uint8_t(kReplayNucleusStage);
  }
  if (sink_) sink_(events_.data() + events_.size() - size - 1, size + 1);
  if (slippi_) {
    // Dolphin's writer: the last frame and the character usage come from post-frame events.
    if (command == 0x38 && size >= 7) {
      last_frame_ = frame_number(payload);
      ++char_usage_[payload[4]][payload[6]];
    }
  } else if ((command == 0x38 || command == 0x3C) && size >= 4) {
    last_frame_ = frame_number(payload);
  }
  if (command == 0x39) ended_ = true;
  return true;
}
std::vector<uint8_t> NativeReplayStream::encode() const {
  if (!active_ || !error_.empty()) return {};
  std::vector<uint8_t> out = {'{', 'U', 3, 'r', 'a', 'w', '[', '$', 'U', '#', 'l'};
  std::vector<std::pair<uint8_t, uint16_t>> table = table_;
  if (!slippi_) table.assign(sizes_.begin(), sizes_.end());
  put32(out, uint32_t(2 + table.size() * 3 + events_.size()));
  out.push_back(0x35); out.push_back(uint8_t(1 + table.size() * 3));
  for (const auto& entry : table) {
    out.push_back(entry.first);
    out.push_back(uint8_t(entry.second >> 8)); out.push_back(uint8_t(entry.second));
  }
  out.insert(out.end(), events_.begin(), events_.end());
  const std::string stage_metadata = encode_replay_stage_metadata(nucleus_stage_);
  auto text = [&out](const std::string& t) {
    out.push_back('U'); out.push_back(uint8_t(t.size())); out.insert(out.end(), t.begin(), t.end());
  };
  auto plugin_metadata = [&] {
    if (fighter_plugins_.empty()) return;
    text("nucleusPlugins"); out.push_back('{');
    for (const auto& [port, plugin] : fighter_plugins_) {
      text(std::to_string(port)); out.push_back('{');
      text("name"); out.push_back('S'); text(short_utf8(plugin.name));
      text("file"); out.push_back('S'); text(short_utf8(plugin.file));
      text("sha256"); out.push_back('S'); text(plugin.sha256);
      out.push_back('}');
    }
    out.push_back('}');
  };
  if (slippi_) {
    // CEXISlippi::generateMetadata.
    char stamp[32] = {};
    const std::time_t when = std::time_t(start_time_);
    std::tm tm{};
    gmtime_s(&tm, &when);
    std::strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%SZ", &tm);
    text("metadata"); out.push_back('{');
    text("startAt"); out.push_back('S'); text(stamp);
    text("lastFrame"); out.push_back('l'); put32(out, uint32_t(last_frame_));
    text("players"); out.push_back('{');
    for (const auto& player : char_usage_) {
      text(std::to_string(player.first)); out.push_back('{');
      // names: {netplay: display name, code: connect code} online, {} offline, as Dolphin writes them.
      text("names"); out.push_back('{');
      const auto name = player_names_.find(player.first);
      if (name != player_names_.end()) {
        if (!name->second.netplay.empty()) { text("netplay"); out.push_back('S'); text(short_utf8(name->second.netplay)); }
        if (!name->second.code.empty()) { text("code"); out.push_back('S'); text(short_utf8(name->second.code)); }
      }
      out.push_back('}');
      text("characters"); out.push_back('{');
      for (const auto& usage : player.second) {
        text(std::to_string(usage.first)); out.push_back('l'); put32(out, usage.second);
      }
      out.push_back('}'); out.push_back('}');
    }
    out.push_back('}');
    text("playedOn"); out.push_back('S'); text("dolphin");
    if (feature_options2_) { text("muOptions2"); out.push_back('l'); put32(out, feature_options2_); }
    if (feature_options3_) { text("muOptions3"); out.push_back('l'); put32(out, feature_options3_); }
    if (cpu_ai_) { text("muCpuAi"); out.push_back('l'); put32(out, cpu_ai_); }
    if (!nucleus_fighters_.empty()) {
      text("nucleusFighters"); out.push_back('{');
      for (const auto& f : nucleus_fighters_) {
        text(std::to_string(f.first)); out.push_back('S'); text(f.second.substr(0, 255));
      }
      out.push_back('}');
    }
    plugin_metadata();
    out.insert(out.end(), stage_metadata.begin(), stage_metadata.end());
    if (!squad_setup_.empty() && squad_setup_.size() <= 127) { text("muSquad"); out.push_back('S'); text(hex(squad_setup_)); }
    out.push_back('}'); out.push_back('}');
    return out;
  }
  const char metadata[] = "U\x08metadata{U\x09lastFramel";
  out.insert(out.end(), metadata, metadata + sizeof metadata - 1);
  put32(out, uint32_t(last_frame_));
  if (feature_options2_) {
    const std::string key = "muOptions2";
    out.push_back('U'); out.push_back(uint8_t(key.size())); out.insert(out.end(), key.begin(), key.end());
    out.push_back('l'); put32(out, feature_options2_);
  }
  if (feature_options3_) {
    const std::string key = "muOptions3";
    out.push_back('U'); out.push_back(uint8_t(key.size())); out.insert(out.end(), key.begin(), key.end());
    out.push_back('l'); put32(out, feature_options3_);
  }
  if (cpu_ai_) {
    const std::string key = "muCpuAi";
    out.push_back('U'); out.push_back(uint8_t(key.size())); out.insert(out.end(), key.begin(), key.end());
    out.push_back('l'); put32(out, cpu_ai_);
  }
  plugin_metadata();
  out.insert(out.end(), stage_metadata.begin(), stage_metadata.end());
  if (!squad_setup_.empty() && squad_setup_.size() <= 127) {
    const std::string key = "muSquad", value = hex(squad_setup_);
    out.push_back('U'); out.push_back(uint8_t(key.size())); out.insert(out.end(), key.begin(), key.end());
    out.push_back('S'); out.push_back('U'); out.push_back(uint8_t(value.size()));
    out.insert(out.end(), value.begin(), value.end());
  }
  out.push_back('}'); out.push_back('}');
  return out;
}
} // namespace slippi
