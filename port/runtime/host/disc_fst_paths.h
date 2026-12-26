#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#ifndef _WIN32
#include <strings.h>
#endif
#include <vector>

namespace host::disc_fst {
inline bool read_table_at(bool (*read)(uint32_t, void*, uint32_t), uint32_t offset, uint32_t size,
                          std::vector<uint8_t>* fst) {
  std::vector<uint8_t> table(size);
  if (!read(offset, table.data(), size)) return false;
  *fst = std::move(table);
  return true;
}

// Search nested files by basename, preferring exact case over the first case-insensitive match.
inline bool find_file(const std::vector<uint8_t>& fst, const std::string& name, uint32_t* offset, uint32_t* size) {
  const auto be32 = [&](size_t o) {
    return uint32_t(fst[o]) << 24 | uint32_t(fst[o + 1]) << 16 | uint32_t(fst[o + 2]) << 8 | fst[o + 3];
  };
  if (fst.size() < 12) return false;
  const uint32_t entries = be32(8);
  if (entries > fst.size() / 12) return false;
  const size_t strings = size_t(entries) * 12;
  size_t match = 0;
  for (uint32_t i = 1; i < entries; ++i) {
    const size_t entry = size_t(i) * 12;
    const uint32_t type_name = be32(entry);
    const size_t at = strings + (type_name & 0xFFFFFFu);
    if (type_name >> 24 || at >= fst.size()) continue;
    const char* text = reinterpret_cast<const char*>(fst.data() + at);
    const auto* end = static_cast<const char*>(std::memchr(text, 0, fst.size() - at));
    if (!end || size_t(end - text) != name.size()) continue;
    if (std::memcmp(text, name.data(), name.size()) == 0) { match = entry; break; }
#ifdef _WIN32
    if (!match && _strnicmp(text, name.c_str(), name.size()) == 0) match = entry;
#else
    if (!match && strncasecmp(text, name.c_str(), name.size()) == 0) match = entry;
#endif
  }
  if (!match) return false;
  if (offset) *offset = be32(match + 4);
  if (size) *size = be32(match + 8);
  return true;
}

using PathVisitor = int32_t (*)(void*, const char*, uint32_t);
bool visit_paths(const std::vector<uint8_t>& fst, PathVisitor visit, void* user);

}  // namespace host::disc_fst
