// The served form's own rename before 2026-11-30 (costume_served_form.cpp rename_roots at 34cab308),
// kept word for word for the tests and the corpus tool: cosmetic_mods.h rename_costume_colour, which
// replaced it, must rebuild the same bytes for every retail rename. Its callers passed the colors
// literally ("" the Default): {"Ply<F>5K<from>_", "Ply<F>5K<to>_"} and {"Ply<F><from>Hat_", "Ply<F><to>Hat_"}.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace old_rename {

inline uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
inline void put_be32(uint8_t* p, uint32_t x) {
  p[0] = (uint8_t)(x >> 24); p[1] = (uint8_t)(x >> 16); p[2] = (uint8_t)(x >> 8); p[3] = (uint8_t)x;
}
inline bool starts_with(const std::string& s, const std::string& prefix) { return s.compare(0, prefix.size(), prefix) == 0; }

inline bool rename_roots(const std::vector<uint8_t>& bytes, const std::vector<std::pair<std::string, std::string>>& prefixes,
                         std::vector<uint8_t>* out, std::string* error) {
  const uint64_t dsize = be32(bytes.data() + 4), relocations = be32(bytes.data() + 8), roots = be32(bytes.data() + 12),
                 references = be32(bytes.data() + 16);
  const uint64_t table = 0x20ull + dsize + relocations * 4, names = table + (roots + references) * 8;
  if (names > bytes.size()) { *error = "DAT tables point outside the file."; return false; }
  std::vector<uint8_t> rewritten(bytes.begin(), bytes.begin() + (size_t)names);
  for (uint64_t i = 0; i < roots + references; ++i) {
    const uint64_t at = names + be32(bytes.data() + table + i * 8 + 4);
    if (at >= bytes.size()) { *error = "DAT symbol points outside the file."; return false; }
    const char* text = (const char*)bytes.data() + at;
    const size_t length = strnlen(text, bytes.size() - (size_t)at);
    if (!length || length > 255 || length == bytes.size() - at) { *error = "DAT symbol is not bounded."; return false; }
    std::string symbol(text, length);
    if (i < roots)
      for (const auto& rule : prefixes)
        if (starts_with(symbol, rule.first)) { symbol = rule.second + symbol.substr(rule.first.size()); break; }
    if (symbol.size() > 255) { *error = "A renamed symbol is too long."; return false; }
    put_be32(rewritten.data() + table + i * 8 + 4, (uint32_t)(rewritten.size() - names));
    rewritten.insert(rewritten.end(), symbol.begin(), symbol.end());
    rewritten.push_back(0);
  }
  put_be32(rewritten.data(), (uint32_t)rewritten.size());
  *out = std::move(rewritten);
  return true;
}

// The old served form's call: the skin's colour to the target's, both as the root symbols spell them.
inline bool rename_colour(const std::vector<uint8_t>& bytes, const std::string& fighter, const std::string& from,
                          const std::string& to, std::vector<uint8_t>* out, std::string* error) {
  return rename_roots(bytes, {{"Ply" + fighter + "5K" + from + "_", "Ply" + fighter + "5K" + to + "_"},
                              {"Ply" + fighter + from + "Hat_", "Ply" + fighter + to + "Hat_"}},
                      out, error);
}

}  // namespace old_rename
