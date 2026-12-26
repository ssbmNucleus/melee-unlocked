// A fighter sound bank (.ssm) fixture for the voice mod tests (docs/voice-mods.md).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

// A fighter sound bank as the disc keeps it: the header (size of the sound table, size of the
// sample data, number of sounds, id of the first), per sound its channel count and sample rate and
// 0x40 bytes per channel, padding to 32 bytes, then the samples. Every channel gets `channel_bytes`
// of samples filled with `fill`; the sounds listed in `stereo` have two channels.
inline std::vector<uint8_t> sound_bank(uint32_t count, uint32_t base, const std::vector<uint32_t>& stereo, uint8_t fill,
                                uint32_t channel_bytes = 32, uint16_t format = 0) {
  const auto be32 = [](std::vector<uint8_t>& bytes, size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i) bytes[at + i] = (uint8_t)(value >> (24 - 8 * i));
  };
  std::vector<uint8_t> table;
  uint32_t cursor = 0;
  auto word = [&](uint32_t value) { table.resize(table.size() + 4); be32(table, table.size() - 4, value); };
  for (uint32_t sound = 0; sound < count; ++sound) {
    const uint32_t channels = std::find(stereo.begin(), stereo.end(), sound) != stereo.end() ? 2 : 1;
    word(channels); word(16000);
    for (uint32_t channel = 0; channel < channels; ++channel) {
      const size_t voice = table.size();
      table.resize(voice + 0x40, 0);
      table[voice + 3] = (uint8_t)format;
      be32(table, voice + 4, cursor * 2 + 2);                       // loop address, in nibbles
      be32(table, voice + 8, (cursor + channel_bytes) * 2 - 1);     // end address
      be32(table, voice + 12, cursor * 2 + 2);                      // start address
      cursor += channel_bytes;
    }
  }
  std::vector<uint8_t> out(0x10, 0);
  be32(out, 0, (uint32_t)table.size()); be32(out, 4, cursor); be32(out, 8, count); be32(out, 12, base);
  out.insert(out.end(), table.begin(), table.end());
  out.resize((out.size() + 31) & ~(size_t)31, 0);
  out.resize(out.size() + cursor, fill);
  return out;
}
