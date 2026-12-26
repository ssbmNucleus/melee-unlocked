// Stored ZIP fixture for cosmetic import tests.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace zip_fixture {
inline void le16(std::vector<uint8_t>& out, uint16_t value) {
  out.push_back((uint8_t)value); out.push_back((uint8_t)(value >> 8));
}
inline void le32(std::vector<uint8_t>& out, uint32_t value) {
  out.push_back((uint8_t)value); out.push_back((uint8_t)(value >> 8));
  out.push_back((uint8_t)(value >> 16)); out.push_back((uint8_t)(value >> 24));
}
inline uint32_t crc32(const std::vector<uint8_t>& bytes) {
  uint32_t crc = 0xffffffffu;
  for (uint8_t byte : bytes) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}
inline std::vector<uint8_t> stored_zip(
    const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files) {
  struct Central { std::string name; uint32_t crc, size, offset; };
  std::vector<uint8_t> zip; std::vector<Central> central;
  for (const auto& file : files) {
    Central record{file.first, crc32(file.second), (uint32_t)file.second.size(), (uint32_t)zip.size()};
    le32(zip, 0x04034b50); le16(zip, 20); le16(zip, 0); le16(zip, 0); le16(zip, 0); le16(zip, 0);
    le32(zip, record.crc); le32(zip, record.size); le32(zip, record.size);
    le16(zip, (uint16_t)record.name.size()); le16(zip, 0);
    zip.insert(zip.end(), record.name.begin(), record.name.end());
    zip.insert(zip.end(), file.second.begin(), file.second.end()); central.push_back(record);
  }
  uint32_t central_offset = (uint32_t)zip.size();
  for (const auto& record : central) {
    le32(zip, 0x02014b50); le16(zip, 20); le16(zip, 20); le16(zip, 0); le16(zip, 0);
    le16(zip, 0); le16(zip, 0); le32(zip, record.crc); le32(zip, record.size); le32(zip, record.size);
    le16(zip, (uint16_t)record.name.size()); le16(zip, 0); le16(zip, 0); le16(zip, 0); le16(zip, 0);
    le32(zip, 0); le32(zip, record.offset); zip.insert(zip.end(), record.name.begin(), record.name.end());
  }
  uint32_t central_size = (uint32_t)zip.size() - central_offset;
  le32(zip, 0x06054b50); le16(zip, 0); le16(zip, 0); le16(zip, (uint16_t)central.size());
  le16(zip, (uint16_t)central.size()); le32(zip, central_size); le32(zip, central_offset); le16(zip, 0);
  return zip;
}
}  // namespace zip_fixture
