// Typed effect values, carried separately from website references on the selection channel.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace slippi::effect_patch {

constexpr uint8_t kMessageId = 0xEF;
constexpr uint8_t kVersion = 2;
// Keep the schema and small messages byte-identical. V3 adds a high
// count byte after the schema for negotiated whole-move palettes.
constexpr uint8_t kWideVersion = 3;
constexpr size_t kLegacyEntries = 32, kMaxEntries = 512;
constexpr size_t kMaxParts = 8;
constexpr uint8_t kFirstArticle = 53;  // The original 53 Ef slots keep their numbers.
constexpr size_t kHeaderBytes = 7;
constexpr size_t kEntryBytes = 7;
constexpr size_t kMaxBytes = kHeaderBytes + 1 + kMaxEntries * kEntryBytes;
constexpr unsigned kPerSecond = 32, kPerMatch = 64;
// One reliable announcement per lock or rematch, possibly a stage refresh,
// a held custom pick released, and one Gecko agreement resend per connection.
// Service up to 16 cosmetic announcements (128 parts) per seat per second.
constexpr unsigned kSelectionsPerSecond = 16;
constexpr unsigned kOffersPerSecond = kSelectionsPerSecond * kMaxParts;

class SelectionRate {
 public:
  bool allow(uint64_t now_ms) {
    if (!count_ || now_ms - window_ms_ >= 1000) {
      window_ms_ = now_ms;
      count_ = 0;
    }
    if (count_ == kSelectionsPerSecond) return false;
    ++count_;
    return true;
  }

 private:
  uint64_t window_ms_ = 0;
  unsigned count_ = 0;
};

enum class Kind : uint8_t { Rgba, JointPass, MaterialBlend, TevTrack, TevValue, ParticleColor, TextureTint };
constexpr uint32_t kJointPassMask = 0x701C0000;
constexpr uint32_t kMaterialBlendMask = 0x60000000;

struct Entry {
  uint16_t slot;
  Kind kind;
  uint32_t value;
};
struct Patch {
  uint8_t part = 0;
  uint16_t count = 0;
  std::array<Entry, kMaxEntries> entries{};
  uint32_t schema = 0;
};
struct Batch {
  uint8_t count = 0;
  std::array<Patch, kMaxParts> parts{};
};
struct Encoded {
  size_t size = 0;
  std::array<uint8_t, kMaxBytes> bytes{};
};

inline bool valid_value(Kind kind, uint32_t value) {
  switch (kind) {
    case Kind::Rgba: case Kind::ParticleColor: return true;
    case Kind::JointPass: return (value & ~kJointPassMask) == 0;
    case Kind::MaterialBlend: return value == 0 || value == 0x40000000 || value == kMaterialBlendMask;
    case Kind::TextureTint: return value >= 1 && value <= 5;
    case Kind::TevTrack: return value <= 1;
    case Kind::TevValue: return value <= UINT16_MAX;
  }
  return false;
}

inline bool needs_wide(const Patch& patch) {
  if (patch.count > kLegacyEntries) return true;
  for (unsigned i = 0; i < patch.count; ++i)
    if (patch.entries[i].kind == Kind::TextureTint) return true;
  return false;
}

inline Encoded encode(const Patch& patch) {
  Encoded out;
  if (patch.count == 0 || patch.count > kMaxEntries) return out;
  const bool wide = needs_wide(patch);
  out.bytes[0] = wide ? kWideVersion : kVersion;
  if (wide) out.bytes[kHeaderBytes] = uint8_t(patch.count >> 8);
  out.bytes[1] = patch.part;
  out.bytes[2] = uint8_t(patch.count);
  for (unsigned b = 0; b < 4; ++b) out.bytes[3 + b] = uint8_t(patch.schema >> (24 - b * 8));
  for (unsigned i = 0; i < patch.count; ++i) {
    const Entry& e = patch.entries[i];
    auto* p = out.bytes.data() + kHeaderBytes + wide + i * kEntryBytes;
    p[0] = uint8_t(e.slot >> 8);
    p[1] = uint8_t(e.slot);
    p[2] = uint8_t(e.kind);
    for (unsigned b = 0; b < 4; ++b) p[3 + b] = uint8_t(e.value >> (24 - b * 8));
  }
  out.size = kHeaderBytes + wide + patch.count * kEntryBytes;
  return out;
}

// lookup(part, schema, entry) checks the slot and value against the local stock schema.
template <class Lookup>
bool decode(const uint8_t* data, size_t size, Lookup lookup, Patch& out) {
  if (!data || size < kHeaderBytes || size > kMaxBytes) return false;
  const bool wide = data[0] == kWideVersion;
  if (wide ? size <= kHeaderBytes : data[0] != kVersion) return false;
  Patch patch;
  patch.part = data[1];
  patch.count = data[2] | (wide ? data[kHeaderBytes] << 8 : 0);
  if (!wide && patch.count > kLegacyEntries) return false;
  for (unsigned b = 0; b < 4; ++b) patch.schema = patch.schema << 8 | data[3 + b];
  if (patch.count == 0 || patch.count > kMaxEntries || size != kHeaderBytes + wide + patch.count * kEntryBytes)
    return false;
  for (unsigned i = 0; i < patch.count; ++i) {
    const auto* p = data + kHeaderBytes + wide + i * kEntryBytes;
    const Entry e{uint16_t(p[0] << 8 | p[1]), Kind(p[2]),
                  uint32_t(p[3]) << 24 | uint32_t(p[4]) << 16 | uint32_t(p[5]) << 8 | p[6]};
    if ((i && e.slot <= patch.entries[i - 1].slot) || !valid_value(e.kind, e.value) ||
        !lookup(patch.part, patch.schema, e)) return false;
    patch.entries[i] = e;
  }
  if (wide != needs_wide(patch)) return false;
  out = patch;
  return true;
}

// One inbox per remote seat, reset at the same boundary as the selection. A
// rejected message invalidates the pending batch. Floods are bounded before parsing.
class Inbox {
 public:
  enum class Result { Accepted, Rejected, Ignored };

  template <class Lookup>
  Result receive(const uint8_t* data, size_t size, uint64_t now_ms, Lookup lookup) {
    if (bad_) return Result::Ignored;
    if (!offers_ || now_ms - window_ms_ >= 1000) {
      window_ms_ = now_ms;
      offers_ = window_count_ = 0;
    }
    // Charge every packet that can reach the known-payload search. Once the
    // ceiling is reached, discard the partial announcement without logging.
    if (offers_ == kOffersPerSecond) {
      pending_.count = 0;
      bad_ = true;
      return Result::Ignored;
    }
    ++offers_;
    if (!data || size < kHeaderBytes || size > kMaxBytes) return reject();
    const auto same = [&](const Encoded& previous) {
      return size == previous.size && std::memcmp(data, previous.bytes.data(), size) == 0;
    };
    for (unsigned i = 0; i < pending_.count; ++i) {
      if (pending_.parts[i].part != data[1]) continue;
      return same(encode(pending_.parts[i])) ? Result::Ignored : reject();
    }
    if (pending_.count == kMaxParts) return reject();
    // Reannouncements reuse the per-match allowance for distinct payloads.
    unsigned i = 0;
    while (i < known_.size() && !same(known_[i])) ++i;
    Patch patch;
    const bool novel = i == known_.size();
    if (novel) {
      if (seen_ >= kPerMatch || window_count_ >= kPerSecond) return reject();
      ++seen_;
      ++window_count_;
    }
    if (!decode(data, size, lookup, patch)) return reject();
    if (novel) known_.push_back(encode(patch));
    pending_.parts[pending_.count++] = patch;
    return Result::Accepted;
  }

  Batch take() {
    bad_ = false;
    return std::exchange(pending_, {});
  }

  void discard() {
    bad_ = false;
    pending_.count = 0;
  }

  bool first_refusal() { return !std::exchange(logged_, true); }

 private:
  Result reject() {
    pending_.count = 0;
    bad_ = true;
    return first_refusal() ? Result::Rejected : Result::Ignored;
  }

  Batch pending_;
  std::vector<Encoded> known_;
  uint64_t window_ms_ = 0;
  unsigned seen_ = 0, window_count_ = 0, offers_ = 0;
  bool bad_ = false, logged_ = false;
};

}  // namespace slippi::effect_patch
