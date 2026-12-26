// Read-only archive validation for installed cosmetic assets.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace host::cosmetics::disc_metadata {

class Archive {
  const std::vector<uint8_t>& bytes;
  uint32_t length = 0;
  std::set<uint32_t> pointers;
  std::map<std::string, uint32_t> symbols;
public:
  explicit Archive(const std::vector<uint8_t>& source) : bytes(source) {}
  bool bounds(uint64_t at, uint64_t count) const { return at <= length && count <= length - at; }
  uint32_t word(uint64_t at) const {
    const uint8_t* p = bytes.data() + 32 + at;
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
  }
  uint8_t byte(uint64_t at) const { return bytes[32 + at]; }
  bool pointer(uint64_t field, uint32_t* target) const {
    if (!bounds(field, 4) || !pointers.count(uint32_t(field))) return false;
    *target = word(field);
    return bounds(*target, 1);
  }
  bool root(const char* name, uint32_t* target) const {
    const auto it = symbols.find(name);
    if (it == symbols.end()) return false;
    *target = it->second;
    return true;
  }
  // The root whose name ends with `suffix` ("_Share_joint", "DataTable"), the first in name order.
  bool root_ending(const std::string& suffix, uint32_t* target) const {
    for (const auto& [name, at] : symbols)
      if (name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
        *target = at;
        return true;
      }
    return false;
  }
  bool string(uint32_t at, std::string* out) const {
    out->clear();
    while (bounds(at, 1) && out->size() <= 255) {
      const uint8_t c = byte(at++);
      if (!c) return !out->empty();
      if (c < 32 || c > 126) return false;
      out->push_back(char(c));
    }
    return false;
  }
  bool parse() {
    if (bytes.size() < 32 || bytes.size() > 64ull * 1024 * 1024) return false;
    auto raw = [&](uint64_t at) {
      const uint8_t* p = bytes.data() + at;
      return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    };
    if (raw(0) != bytes.size()) return false;
    length = raw(4);
    const uint64_t relocations = raw(8), roots = raw(12), references = raw(16);
    const uint64_t table = 32ull + length + relocations * 4;
    const uint64_t names = table + (roots + references) * 8;
    if (relocations > length / 4 || roots > 1024 || references > 1024 || names > bytes.size()) return false;
    for (uint64_t i = 0; i < relocations; ++i) {
      const uint32_t field = raw(32ull + length + i * 4);
      if ((field & 3) || !bounds(field, 4) || !bounds(word(field), 1) || !pointers.insert(field).second) return false;
    }
    for (uint64_t i = 0; i < roots; ++i) {
      const uint32_t target = raw(table + i * 8);
      const uint64_t at = names + raw(table + i * 8 + 4);
      if (!bounds(target, 1) || at >= bytes.size()) return false;
      const char* name = reinterpret_cast<const char*>(bytes.data() + at);
      const size_t n = strnlen(name, bytes.size() - size_t(at));
      if (!n || n > 255 || n == bytes.size() - at || !symbols.emplace(std::string(name, n), target).second) return false;
    }
    return true;
  }
};

}  // namespace host::cosmetics::disc_metadata
