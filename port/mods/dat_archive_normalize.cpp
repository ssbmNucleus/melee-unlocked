// SPDX-License-Identifier: GPL-3.0-or-later
#include "dat_archive_normalize.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace dat_archive {
namespace {

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

void put_be32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

}  // namespace

// The public and external symbol names (sorted), or false when the archive's tables do not lie inside it. Every
// relocated pointer must point inside the data block or just past it, as the game's own reader takes
// (sysdolphin/baselib/archive.c HSD_ArchiveCheck); `loose`: also to a picture after the tables
// (normalize() makes such a file one the game reads).
bool archive_names(const std::vector<uint8_t>& b, std::vector<std::string>* roots, std::vector<std::string>* refs,
                   std::string* why, bool loose) {
  const auto fail = [&](const char* text) { if (why) *why = text; return false; };
  if (b.size() < 0x20) return fail("It is not a menu file (too short).");
  const uint64_t file_size = be32(&b[0]), data_size = be32(&b[4]), relocs = be32(&b[8]), nroots = be32(&b[12]),
                 nrefs = be32(&b[16]);
  if (file_size < 0x20 || file_size > b.size()) return fail("Its header says another size than the file has.");
  if (relocs > (1u << 20) || nroots > 256 || nrefs > 256) return fail("Its tables are larger than a menu file's.");
  const uint64_t reloc_at = 0x20 + data_size, root_at = reloc_at + relocs * 4, ref_at = root_at + nroots * 8,
                 strings_at = ref_at + nrefs * 8;
  if (data_size == 0 || strings_at > file_size) return fail("Its tables run past the end of the file.");
  const uint64_t strings_size = file_size - strings_at;
  uint64_t names_end = strings_at;   // the end of the last symbol name: where the tables end
  for (uint64_t i = 0; i < nroots + nrefs; ++i) {
    const uint8_t* e = &b[(size_t)(root_at + i * 8)];
    const uint64_t at = be32(e), name = be32(e + 4);
    if (at >= data_size) return fail("A symbol of it lies outside its data.");
    if (name >= strings_size) return fail("A symbol's name lies outside the file.");
    std::string text;
    for (uint64_t k = strings_at + name; k < file_size && b[(size_t)k] != 0; ++k) {
      if (text.size() >= 96 || b[(size_t)k] < 0x20 || b[(size_t)k] > 0x7E) return fail("A symbol's name is not a name.");
      text += (char)b[(size_t)k];
    }
    if (strings_at + name + text.size() >= file_size) return fail("A symbol's name runs past the end of the file.");
    names_end = std::max(names_end, strings_at + name + text.size() + 1);
    (i < nroots ? roots : refs)->push_back(text);
  }
  // Every relocated pointer: its place inside the data, what it points to inside the data (or just past
  // it). Loose: also a picture after the tables, where DAT Texture Wizard puts a texture the file grew by:
  // past the last symbol name, 32-byte aligned as GX image data is, inside the file. Never into the
  // tables themselves.
  const uint64_t tail_from = names_end - 0x20, tail_to = file_size - 0x20;
  std::vector<bool> relocated((data_size + 3) / 4);
  for (uint64_t i = 0; i < relocs; ++i) {
    const uint64_t at = be32(&b[(size_t)(reloc_at + i * 4)]);
    if (at + 4 > data_size || (at & 3)) return fail("A pointer of it lies outside its data.");
    if (relocated[at / 4]) return fail("A word of it is relocated twice.");
    relocated[at / 4] = true;
    const uint64_t to = be32(&b[(size_t)(0x20 + at)]);
    if (to <= data_size) continue;
    if (!loose || to < tail_from || to >= tail_to || (to & 31)) return fail("A pointer of it points outside its data.");
  }
  std::sort(roots->begin(), roots->end());
  std::sort(refs->begin(), refs->end());
  return true;
}

bool normalize(std::vector<uint8_t>* bytes) {
  std::vector<std::string> roots, refs;
  if (archive_names(*bytes, &roots, &refs, nullptr)) return true;   // read as it is
  roots.clear(); refs.clear();
  if (!archive_names(*bytes, &roots, &refs, nullptr, true)) return false;
  // Pointers past the data block (a texture DAT Texture Wizard put after the tables): the data block
  // becomes the whole file after the header, so every pointer is inside it at the same offset, and the
  // tables are written again after it (the old copies stay inside it, unread).
  const std::vector<uint8_t>& b = *bytes;
  const uint32_t file_size = be32(&b[0]), data_size = be32(&b[4]);
  const uint64_t tables_at = 0x20ull + data_size, tables_end = (uint64_t)file_size;
  const uint64_t grown = ((uint64_t)file_size - 0x20 + 31) & ~31ull;
  const uint64_t new_size = 0x20 + grown + (tables_end - tables_at);
  if (new_size > kMaxNormalizedBytes || grown > 0xFFFFFFFFull) return false;
  std::vector<uint8_t> out((size_t)new_size, 0);
  std::memcpy(out.data(), b.data(), 0x20);
  std::memcpy(out.data() + 0x20, b.data() + 0x20, (size_t)file_size - 0x20);
  std::memcpy(out.data() + 0x20 + grown, b.data() + tables_at, (size_t)(tables_end - tables_at));
  put_be32(&out[0], (uint32_t)new_size);
  put_be32(&out[4], (uint32_t)grown);
  roots.clear(); refs.clear();
  if (!archive_names(out, &roots, &refs, nullptr)) return false;
  *bytes = std::move(out);
  return true;
}

}  // namespace dat_archive
