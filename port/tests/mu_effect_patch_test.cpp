// SPDX-License-Identifier: GPL-2.0-or-later
#include "mu_effect_patch.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace fx = slippi::effect_patch;

namespace {
unsigned checks = 0;
void check(bool ok, const char* what) {
  ++checks;
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}

constexpr uint32_t schema = 0x12345678;
bool stock_slot(uint8_t part, uint32_t hash, const fx::Entry& entry) {
  constexpr fx::Kind slots[] = {fx::Kind::Rgba, fx::Kind::JointPass, fx::Kind::MaterialBlend,
                                fx::Kind::TevTrack, fx::Kind::TevValue, fx::Kind::ParticleColor};
  return part < 16 && hash == schema && entry.slot < fx::kMaxEntries &&
         entry.kind == (entry.slot < 6 ? slots[entry.slot] : fx::Kind::Rgba);
}

void refused(const std::vector<uint8_t>& bad, const fx::Encoded& good, const char* what) {
  fx::Inbox inbox;
  check(inbox.receive(good.bytes.data(), good.size, 1, stock_slot) == fx::Inbox::Result::Accepted, "stock schema accepts a valid patch");
  check(inbox.receive(bad.data(), bad.size(), 1, stock_slot) == fx::Inbox::Result::Rejected, what);
  check(inbox.take().count == 0, "a rejected batch has no drawable replacements");
}
}  // namespace

int main() {
  const fx::Patch valid{1, 6, {{{0, fx::Kind::Rgba, 0xFF00FE01}, {1, fx::Kind::JointPass, 0x10040000},
                                      {2, fx::Kind::MaterialBlend, 0x60000000}, {3, fx::Kind::TevTrack, 0},
                                      {4, fx::Kind::TevValue, 0x4000}, {5, fx::Kind::ParticleColor, 0x49aaf7ff}}}, schema};
  const auto good = fx::encode(valid);
  const std::vector<uint8_t> bytes(good.bytes.begin(), good.bytes.begin() + good.size);
  fx::Patch decoded;
  check(fx::decode(bytes.data(), bytes.size(), stock_slot, decoded), "round-trip the six types");
  check(decoded.part == 1 && decoded.schema == schema && decoded.count == 6 && decoded.entries[0].value == 0xFF00FE01 &&
        decoded.entries[1].value == 0x10040000 && decoded.entries[2].value == 0x60000000 &&
        decoded.entries[3].value == 0 && decoded.entries[4].value == 0x4000 &&
        decoded.entries[5].value == 0x49aaf7ff, "fixed big-endian wire values");
  auto edit = [&](size_t at, uint8_t value, const char* why) {
    auto bad = bytes;
    bad[at] = value;
    refused(bad, good, why);
  };
  edit(0, 0, "unknown version");
  edit(1, 255, "unknown part");
  edit(2, 0, "zero count");
  edit(3, 255, "wrong file schema");
  constexpr size_t first = fx::kHeaderBytes, step = fx::kEntryBytes;
  edit(first, 255, "slot past stock count");
  edit(first + 2, 255, "unknown kind");
  edit(first + 2, uint8_t(fx::Kind::TevTrack), "known kind on the wrong slot");
  edit(first + step + 1, 0, "duplicate slot");
  edit(first + step + 3, 0x11, "joint flag outside allow-list");
  edit(first + 2 * step + 3, 0x20, "invalid material blend combination");
  edit(first + 3 * step + 6, 2, "Boolean value greater than one");
  edit(first + 4 * step + 4, 1, "keyframe value outside unsigned 16-bit range");
  auto descending = bytes;
  std::swap_ranges(descending.begin() + first, descending.begin() + first + step,
                   descending.begin() + first + step);
  refused(descending, good, "valid slots in descending order");
  for (size_t length = 0; length < bytes.size(); ++length)
    refused({bytes.begin(), bytes.begin() + length}, good, "truncated message");
  auto trailing = bytes;
  trailing.push_back(0);
  refused(trailing, good, "trailing byte");
  auto tint = valid;
  tint.entries[0] = {0, fx::Kind::TextureTint, 1};
  const auto small = fx::encode(tint);
  const auto accepts = [](uint8_t, uint32_t, fx::Entry) { return true; };
  check(small.bytes[0] == 3 && fx::decode(small.bytes.data(), small.size, accepts, decoded),
        "a tint always requires the new reader");
  for (unsigned pick : {0, 6}) {
    tint.entries[0].value = pick;
    const auto bad = fx::encode(tint);
    check(!fx::decode(bad.bytes.data(), bad.size, accepts, decoded), "unknown tint rejected");
  }
  auto full = valid;
  full.count = fx::kMaxEntries;
  for (unsigned i = valid.count; i < full.count; ++i) full.entries[i] = {uint16_t(i), fx::Kind::Rgba, i};
  for (unsigned n : {32, 33, 255, 256, 293, 512}) {
    full.count = uint16_t(n);
    const auto payload = fx::encode(full);
    check(payload.bytes[0] == (n <= 32 ? 2 : 3) &&
          fx::decode(payload.bytes.data(), payload.size, stock_slot, decoded) &&
          decoded.count == n && decoded.entries[n - 1].value == n - 1, "whole move crosses both count boundaries");
  }
  full.count = fx::kMaxEntries;
  const auto ceiling = fx::encode(full);
  auto invalid = ceiling;
  invalid.bytes[fx::kHeaderBytes] = 3;
  check(!fx::decode(invalid.bytes.data(), invalid.size, stock_slot, decoded), "high byte beyond limit");
  invalid = ceiling;
  invalid.bytes[invalid.size - fx::kEntryBytes] = 0;
  check(!fx::decode(invalid.bytes.data(), invalid.size, stock_slot, decoded), "descending final wide entry");
  check(ceiling.size == fx::kMaxBytes && fx::decode(ceiling.bytes.data(), ceiling.size, stock_slot, decoded),
        "exact entry and byte caps accepted");
  trailing.assign(ceiling.bytes.begin(), ceiling.bytes.end());
  trailing.push_back(0);
  refused(trailing, good, "one byte beyond the wire size cap");
  full.count++;
  check(!fx::encode(full).size, "encoder refuses count beyond the cap");
  trailing.resize(fx::kMaxBytes + fx::kEntryBytes);
  trailing[2] = uint8_t(full.count);
  refused(trailing, good, "count past cap with an exact claimed length");

  fx::Inbox batch;
  for (uint8_t i = 0; i <= fx::kMaxParts; ++i) {
    auto next = valid;
    next.part = i;
    const auto payload = fx::encode(next);
    const auto result = batch.receive(payload.bytes.data(), payload.size, 1, stock_slot);
    check(result == (i < fx::kMaxParts ? fx::Inbox::Result::Accepted : fx::Inbox::Result::Rejected),
          "batch count is independent of message size and rate");
  }
  check(batch.take().count == 0, "ninth part clears the batch");

  auto changed = valid;
  changed.entries[0].value++;
  const auto conflict = fx::encode(changed);
  refused({conflict.bytes.begin(), conflict.bytes.begin() + conflict.size}, good, "conflicting part in one selection");

  fx::Inbox resends;
  fx::SelectionRate selections, other_seat;
  std::array<fx::Encoded, fx::kMaxParts> parts;
  unsigned lookups = 0;
  const auto lookup = [&](uint8_t part, uint32_t hash, const fx::Entry& entry) {
    ++lookups;
    return stock_slot(part, hash, entry);
  };
  for (uint8_t i = 0; i < parts.size(); ++i) {
    auto next = valid;
    next.part = i;
    parts[i] = fx::encode(next);
  }
  for (unsigned pick = 0; pick < fx::kSelectionsPerSecond; ++pick) {
    check(selections.allow(1), "admit the full selection burst");
    for (const auto& part : parts)
      check(resends.receive(part.bytes.data(), part.size, 1, lookup) == fx::Inbox::Result::Accepted,
            "every part in a full eight-part announcement is accepted");
    check(resends.take().count == parts.size(), "resends keep the whole batch drawable");
  }
  check(!selections.allow(1000) && other_seat.allow(1000), "selection floods are bounded per seat");
  const unsigned before = lookups;
  for (int i = 0; i < 1000; ++i) {
    check(resends.receive(parts[0].bytes.data(), parts[0].size, 1000, lookup) == fx::Inbox::Result::Ignored &&
          resends.take().count == 0, "resend plus selection flood silently drops exhausted offers");
  }
  check(lookups == before, "over-budget resends never reach the decoder");
  check(selections.allow(1001) &&
        resends.receive(parts[0].bytes.data(), parts[0].size, 1001, lookup) == fx::Inbox::Result::Accepted &&
        resends.take().count == 1, "next second can announce the same selection");

  fx::Inbox burst;
  const auto offer = [&](unsigned version, uint64_t now) {
    auto next = valid;
    next.entries[0].value = version;
    const auto payload = fx::encode(next);
    return burst.receive(payload.bytes.data(), payload.size, now, stock_slot);
  };
  check(offer(0, 1) == fx::Inbox::Result::Accepted, "first part is accepted");
  check(offer(0, 1) == fx::Inbox::Result::Ignored, "exact duplicate within a selection");
  check(burst.take().count == 1, "duplicate leaves the original part drawable");
  for (unsigned i = 1; i < fx::kPerSecond; ++i) {
    check(offer(i, 1) == fx::Inbox::Result::Accepted, "within burst budget");
    check(burst.take().count == 1, "one drawable part");
  }
  check(offer(fx::kPerSecond, 1) == fx::Inbox::Result::Rejected, "burst limited");
  for (int i = 0; i < 1000; ++i)
    check(burst.receive(bytes.data(), bytes.size(), 1, stock_slot) == fx::Inbox::Result::Ignored, "flood dropped without logging again");
  check(burst.take().count == 0, "flood falls back to stock");
  for (unsigned i = fx::kPerSecond; i < fx::kPerMatch - 1; ++i) {
    check(offer(i, 1001) == fx::Inbox::Result::Accepted, "next burst window");
    burst.take();
  }
  check(offer(fx::kPerMatch - 1, 2001) == fx::Inbox::Result::Accepted,
        "last new part accepted after the burst window");
  burst.take();
  check(offer(fx::kPerMatch, 2001) == fx::Inbox::Result::Ignored && !burst.take().count,
        "match limit still applies after the burst window");
  burst = {};
  check(burst.receive(bytes.data(), bytes.size(), 2001, stock_slot) == fx::Inbox::Result::Accepted,
        "new match restores budget");
  std::printf("typed effect receiver: %u checks passed\n", checks);
}
