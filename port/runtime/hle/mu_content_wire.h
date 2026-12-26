// Custom content online: the wire message (NP_MSG_MU_CONTENT, 0xEC). Nucleus only, pure and
// header-only (port/tests/mu_content_wire_test.cpp runs it without the game). The design is
// docs/online-custom-content.md.
//
// Each machine tells every other player which added fighters it has installed, by content hash (the
// package as the match reads it, host/online_fighters.h), each with the id it calls that fighter by
// (26 + its place in that machine's roster, which differs per machine).
// A fighter is selectable online only while every player's list has its content hash; the 0x82 of a
// pick of one carries the picker's id, and the receiver maps it to its own fighter through the
// picker's list. Nothing is ever downloaded.
//
// Sent only to a peer whose build message (0xE0) set kCaps4CustomFighters in the fourth capability
// byte (after the product word and its version): a peer without it never receives this message, and
// never sees an added fighter's id (the picker cannot lock one in while such a peer is there).
// Sent when that peer's build message arrives, and again whenever this machine's installed set changes.
//
// Payload after the id byte:
//   'M' 'U' 'C' version(1) kind
//   kind 1 HAVE: sender_port count(0..32) then count x { id(u8, 26..57, increasing) content_sha256[32] }
//   kind 2 STAGES: sender_port count(0..44) then count x { base(u8) sha256[32] name_size(u8) name[] }
//   A stage pick sends one entry before its selection. Names are display-only printable ASCII.
//   kind 3 STAGE_REFRESH: requester_port request_id(u32), then a STAGES payload only in a reply.
//
// decode_have() refuses anything but exactly that: a short or long message, another magic, version or
// kind, a port past 3, more than 32 fighters, an id outside 26..57 or out of order, a zero hash.
// bound_to() adds the receiver's rule: the sender port is the ENet sender's.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../abi/mu_content_service.h"
#include "../abi/mu_roster_limits.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace slippi::content_wire {

constexpr uint8_t kMessageId = 0xEC;
constexpr uint8_t kCaps4CustomFighters = 0x02;   // MU_BUILD fourth capability byte: takes NP_MSG_MU_CONTENT
constexpr uint8_t kVersion = 1;
constexpr uint8_t kKindHave = 1;
constexpr uint8_t kKindStages = 2;
constexpr uint8_t kKindStageRefresh = 3;
constexpr size_t kMaxStages = 44, kStageNameBytes = 39;
constexpr uint16_t kStageTokenFirst = 0xFF00;
inline bool stage_token(uint16_t id) { return id >= kStageTokenFirst; }
constexpr uint8_t kFirstId = 26, kMaxFighters = MU_ADDED_FIGHTERS_MAX;
constexpr size_t kHaveHeaderBytes = 7;
constexpr size_t kHaveEntryBytes = 1 + 32;
constexpr size_t kMaxPayloadBytes = kHaveHeaderBytes + kHaveEntryBytes * kMaxFighters;

using Sha256 = std::array<uint8_t, 32>;

struct HaveEntry {
  uint8_t id = 0;            // the sender's id for this fighter, as its 0x82 would carry it
  Sha256 content{};
  bool operator==(const HaveEntry& o) const { return id == o.id && content == o.content; }
};
struct Have {
  uint8_t sender_port = 0;
  std::vector<HaveEntry> entries;
};

struct Stage {
  uint8_t base = 0;             // external retail stage kind
  Sha256 content{};
  std::string name;              // display only
  bool same_file(const Stage& other) const { return base == other.base && content == other.content; }
};

inline Stage to_wire_stage(const MuStageIdentity& stage) {
  Stage result{stage.base_kind, {}, stage.name};
  std::copy_n(stage.sha256, result.content.size(), result.content.begin());
  return result;
}

inline MuStageIdentity from_wire_stage(const Stage& stage) {
  MuStageIdentity result{};
  result.base_kind = stage.base;
  std::copy(stage.content.begin(), stage.content.end(), result.sha256);
  std::copy_n(stage.name.begin(), std::min(stage.name.size(), sizeof result.name - 1), result.name);
  return result;
}

inline bool parse_sha256(const std::string& text, Sha256* out) {
  if (text.size() != out->size() * 2) return false;
  const auto digit = [](char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < out->size(); ++i) {
    const int hi = digit(text[2 * i]), lo = digit(text[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    (*out)[i] = static_cast<uint8_t>(hi * 16 + lo);
  }
  return true;
}

struct StageList {
  uint8_t sender_port = 0;
  std::vector<Stage> entries;
};

struct StageChoice {
  Stage stage;
  enum Status : uint8_t { Available, Checking, CopyNeeded, Unsupported, SeatLeft, FileUnavailable } status = Checking;
};

inline std::string hex(const Sha256& h) {
  static const char digits[] = "0123456789abcdef";
  std::string out;
  for (const uint8_t b : h) { out += digits[b >> 4]; out += digits[b & 15]; }
  return out;
}

namespace detail {
inline bool zero(const Sha256& h) {
  for (const uint8_t b : h) if (b) return false;
  return true;
}
inline const char* have_problem(const Have& h) {
  if (h.sender_port > 3) return "sender port past 3";
  if (h.entries.size() > kMaxFighters) return "more than 32 fighters";
  int last = -1;
  for (const HaveEntry& e : h.entries) {
    if (e.id < kFirstId || e.id >= kFirstId + kMaxFighters) return "id outside 26..57";
    if ((int)e.id <= last) return "ids out of order";
    if (zero(e.content)) return "zero hash";
    last = e.id;
  }
  return nullptr;
}
}  // namespace detail

// The payload after the id byte; empty when the list breaks a rule decode_have() enforces.
inline std::vector<uint8_t> encode_have(const Have& h) {
  std::vector<uint8_t> out;
  if (detail::have_problem(h)) return out;
  out = {'M', 'U', 'C', kVersion, kKindHave, h.sender_port, (uint8_t)h.entries.size()};
  for (const HaveEntry& e : h.entries) {
    out.push_back(e.id);
    out.insert(out.end(), e.content.begin(), e.content.end());
  }
  return out;
}

// The kind of a payload whose header is sound (0 when it is not one this build reads).
inline uint8_t kind_of(const uint8_t* data, size_t size) {
  if (!data || size < 5 || data[0] != 'M' || data[1] != 'U' || data[2] != 'C' || data[3] != kVersion) return 0;
  return data[4] >= kKindHave && data[4] <= kKindStageRefresh ? data[4] : 0;
}

inline bool decode_have(const uint8_t* data, size_t size, Have* out, std::string* why) {
  const auto fail = [why](const char* w) { if (why) *why = w; return false; };
  if (!data || size < kHaveHeaderBytes) return fail("shorter than its header");
  if (data[0] != 'M' || data[1] != 'U' || data[2] != 'C') return fail("not an MUC message");
  if (data[3] != kVersion) return fail("unknown version");
  if (data[4] != kKindHave) return fail("not a fighter list");
  const size_t count = data[6];
  if (count > kMaxFighters) return fail("more than 32 fighters");
  if (size != kHaveHeaderBytes + kHaveEntryBytes * count) return fail("length does not match its count");
  Have h;
  h.sender_port = data[5];
  for (size_t i = 0; i < count; ++i) {
    const uint8_t* p = data + kHaveHeaderBytes + kHaveEntryBytes * i;
    HaveEntry e;
    e.id = p[0];
    std::copy(p + 1, p + 33, e.content.begin());
    h.entries.push_back(e);
  }
  if (const char* problem = detail::have_problem(h)) return fail(problem);
  *out = std::move(h);
  return true;
}

// The receiver's rule: a machine speaks only for its own port.
inline bool bound_to(const Have& h, int sender_port, std::string* why) {
  if (h.sender_port != sender_port) { if (why) *why = "names a port that is not the sender's"; return false; }
  return true;
}

inline bool stage_valid(const Stage& stage) {
  return stage.base >= 2 && stage.base <= 0x3A && !detail::zero(stage.content) &&
         !stage.name.empty() && stage.name.size() <= kStageNameBytes &&
         std::all_of(stage.name.begin(), stage.name.end(), [](unsigned char c) { return c >= 32 && c <= 126; });
}

inline std::vector<uint8_t> encode_stages(const StageList& list) {
  if (list.sender_port > 3 || list.entries.size() > kMaxStages) return {};
  std::vector<uint8_t> out = {'M', 'U', 'C', kVersion, kKindStages, list.sender_port,
                              (uint8_t)list.entries.size()};
  for (const Stage& stage : list.entries) {
    if (!stage_valid(stage)) return {};
    out.push_back(stage.base);
    out.insert(out.end(), stage.content.begin(), stage.content.end());
    out.push_back((uint8_t)stage.name.size());
    out.insert(out.end(), stage.name.begin(), stage.name.end());
  }
  return out;
}

inline bool decode_stages(const uint8_t* data, size_t size, int sender, StageList* out) {
  if (kind_of(data, size) != kKindStages || size < kHaveHeaderBytes ||
      sender < 0 || sender > 3 || data[5] != sender || data[6] > kMaxStages) return false;
  StageList list;
  list.sender_port = data[5];
  size_t at = kHaveHeaderBytes;
  for (size_t i = 0; i < data[6]; ++i) {
    if (size - at < 34) return false;
    Stage stage;
    stage.base = data[at++];
    std::copy_n(data + at, stage.content.size(), stage.content.begin());
    at += stage.content.size();
    const size_t name_size = data[at++];
    if (name_size > size - at || name_size > kStageNameBytes) return false;
    stage.name.assign(reinterpret_cast<const char*>(data + at), name_size);
    at += name_size;
    if (!stage_valid(stage)) return false;
    list.entries.push_back(std::move(stage));
  }
  if (at != size) return false;
  *out = std::move(list);
  return true;
}

}  // namespace slippi::content_wire
