// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace disc_fixture {
// A file of a GameCube disc by name (its file table at 0x424).
inline bool disc_file(const std::filesystem::path& iso, const std::string& name, std::vector<uint8_t>* out) {
  std::ifstream in(iso, std::ios::binary);
  if (!in) return false;
  uint8_t head[8]{};
  in.seekg(0x424);
  in.read(reinterpret_cast<char*>(head), 8);
  const auto be = [](const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; };
  const uint32_t at = be(head), size = be(head + 4);
  if (!in || size > (16u << 20)) return false;
  std::vector<uint8_t> fst(size);
  in.seekg(at);
  in.read(reinterpret_cast<char*>(fst.data()), size);
  if (!in || size < 12) return false;
  const uint32_t count = be(fst.data() + 8);
  if (uint64_t(count) * 12 > size) return false;
  const size_t names = size_t(count) * 12;
  for (uint32_t i = 1; i < count; ++i) {
    const uint8_t* e = fst.data() + i * 12;
    if (e[0]) continue;
    const size_t n = names + (be(e) & 0xFFFFFF);
    if (n >= size) continue;
    const std::string file(reinterpret_cast<const char*>(fst.data() + n), strnlen(reinterpret_cast<const char*>(fst.data() + n), size - n));
    if (file != name) continue;
    if (be(e + 8) > (64u << 20)) return false;
    out->resize(be(e + 8));
    in.seekg(be(e + 4));
    in.read(reinterpret_cast<char*>(out->data()), out->size());
    return bool(in);
  }
  return false;
}

}  // namespace disc_fixture
